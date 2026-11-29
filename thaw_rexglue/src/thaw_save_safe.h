// THAW save-safety layer.
//
// Tony Hawk's American Wasteland stores its progress (safety.bin) inside a
// signed STFS content package ("Skater-Progress"). The package is rewritten
// with a delete + re-create sequence wrapped in a guest-side transaction:
//
//   XamContentCreate(..., CREATE_ALWAYS)  -> truncates / deletes the old pkg
//        payload written through NtWriteFile
//   XamContentSetThumbnail(...)           -> small data file
//   XamContentClose(...)                  -> commits
//
// Every step between the delete and the commit is a corruption window: if the
// host process dies (Alt+F4, crash, power loss, OOM kill) or a guest step
// fails half-way (bad handle, disk full), the slot is left empty or with a
// zero-length / invalid package and the game reports a corrupt save.
//
// This module makes that sequence crash-safe and self-healing:
//
//  1. Before the old package is deleted (or first modified) it is copied to a
//     journal file next to the package (".thaw-journal"). The copy is fsync'ed
//     and renamed into place, so it survives a hard kill.
//  2. The journal is independent from the guest's own host handle, so the
//     guest can keep writing/rewriting its package.
//  3. When the new package is complete (header + STFS block chain validated)
//     and the content handle is closed, the journal is removed.
//  4. If the new package is broken at close, or a package is found broken at
//     startup / abandoned mid-write during play, the journal is restored.
//
// The layer only ever overwrites packages that are clearly broken (missing,
// truncated, zero filled or with an invalid header). It never deletes or
// replaces a valid save.

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace thaw_save {

// Result of validating one content package file.
struct PackageCheck {
  enum class State {
    kMissing,   // File does not exist
    kGood,      // Complete, structurally valid STFS package
    kEmpty,     // Exists but is empty / zero filled (truncated create)
    kTooSmall,  // Smaller than an STFS header
    kBadMagic,  // Has data but no STFS signature / broken block chain
    kStuck,     // Broken, unchanged for the grace period (abandoned write)
  };
  State state = State::kMissing;
  uintmax_t size = 0;
  double unchanged_seconds = 0.0;
  std::string volume_type;  // "STFS" / "SVOD" / "CON" when known
  bool valid() const { return state == State::kGood; }
};

// Root of all save work (the ReXGlue user_data_root()). Packages are expected
// under <root>/content/<titleid>/<user>/<package> (old layouts are scanned too).
void SetUserDataRoot(const std::filesystem::path& user_data_root);
const std::filesystem::path& TitleSaveRoot();
std::vector<std::filesystem::path> ContentRoots();

// Leaf package name from any content root spelling: "Skater-Progress",
// "save:\Skater-Progress", "\Device\Content\00000001\Skater-Progress".
std::string ContentLeafName(std::string content_name);

// Resolves the host path of a content package for a mounted root name.
std::filesystem::path HostPathForContentName(const std::string& content_name);

// Validates a package file (blocking, read only).
PackageCheck CheckPackage(const std::filesystem::path& package_path);

// Boot-time recovery of every package under every content root. Returns the
// number of packages repaired.
int RecoverBoot();

// Called on the guest thread right before XamContentCreate. Takes a
// crash-safe snapshot of the package that is about to be overwritten (when it
// is still valid), or records that there is nothing to protect.
void BeginSave(const std::filesystem::path& package_path, bool read_only);

// Called before the first guest write to a newly created package handle;
// guarantees the snapshot exists before the package is mutated.
void MarkPackageModified(const std::filesystem::path& package_path);

// Called after the content handle was closed (commit). Restores the snapshot
// when the new package is broken, drops the journal when it is complete and
// returns the resulting package state.
PackageCheck FinalizeSave(const std::filesystem::path& package_path);

// Cheap periodic maintenance driven by the overlay frame hook. Repairs saves
// abandoned mid-write once they have been stable for the grace period.
bool PollMaintenance();

// Immediate repair pass for saves abandoned mid-write (settings menu button):
// same rules as the periodic pass but without waiting the grace period.
int RepairAbandonedSaves();

// Status strings for the settings menu.
std::string LastStatus();
std::string StatusFor(const std::filesystem::path& package_path);
std::string DescribePackage(const std::filesystem::path& package_path);

// Self-contained test of the layer on a throw-away directory. Never touches
// real saves. Returns the number of failures (0 = all good).
int SelfTest(const std::filesystem::path& scratch_dir);

}  // namespace thaw_save
