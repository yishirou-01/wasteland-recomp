#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

struct PPCContext;

extern "C" {

void ThawHook_XamContentCreate(PPCContext& ctx, uint8_t* base);
void ThawHook_XamContentDelete(PPCContext& ctx, uint8_t* base);
void ThawHook_XamContentClose(PPCContext& ctx, uint8_t* base);
void ThawHook_XamContentSetThumbnail(PPCContext& ctx, uint8_t* base);
void ThawHook_XamContentCreateEnumerator(PPCContext& ctx, uint8_t* base);
void ThawHook_XamEnumerate(PPCContext& ctx, uint8_t* base);

void ThawHook_NtCreateFile(PPCContext& ctx, uint8_t* base);
void ThawHook_NtWriteFile(PPCContext& ctx, uint8_t* base);

// Performance hooks (GPU fence backoff, worker parking, presentation tick).
void sub_822FB5C8_real(PPCContext& ctx, uint8_t* base);
void ThawHook_GpuFenceWait(PPCContext& ctx, uint8_t* base);
void ThawWorkerIdlePause();
void ThawHook_VdSwap(PPCContext& ctx, uint8_t* base);
}

// Save layer helpers used by the app (C++ linkage; they return std::string).
void ThawCleanRogueSaveHeaders();
void ThawSetSaveUserDataRoot(const std::filesystem::path& root);
std::string ThawSaveStatus();
std::string ThawSaveDescribe();
void ThawRepairSavesNow();
// Registers the callback the guest-thread watchdog uses to close the title when
// the game is wedged (typically `[] { window()->RequestClose(); return true; }`).
void ThawSetWatchdogCloseHandler(bool (*fn)());
// Frame governor telemetry (for the settings menu / diagnostics).
// Removes /dev/shm guest-memory files left by crushed instances (keeps files
// younger than `delay_seconds`, which is why startup uses a small value).
void ThawReclaimStaleSharedMemoryNow(int delay_seconds);
// Real presented-frame counter (VdSwap observation) for the HUD.
void ThawGetFrameClock(uint64_t* frames_presented, int64_t* last_present_ns);
void ThawGetGraphStats(uint64_t* fence_probes, uint64_t* fence_blocked, uint64_t* fences_flushed,
                       uint64_t* soft_skips);
