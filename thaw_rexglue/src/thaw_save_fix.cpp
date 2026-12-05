// THAW save system hooks.
//
// Guest side glue for the crash-safe save layer (thaw_save_safe.*).
//
// The guest (Neversoft save code) writes a progress package like this:
//
//   XamContentCreateEx(user, save:<Package>, ..., OPEN_EXISTING)   probe
//   XamContentCreateEx(user, save:<Package>, ..., CREATE_ALWAYS)   delete + re-create
//     payload written through NtWriteFile on the new handle
//   XamContentSetThumbnail(...)                                    extra data file
//   XamContentClose(...)                                           commit
//
// The hooks drive the journal: a crash-safe snapshot is taken right before the
// package is deleted/re-created, and the committed package is validated (and
// repaired from the snapshot if the write was incomplete) when the content
// handle is closed.

#include "thaw_save_fix.h"
#include "thaw_music_probe.h"
#include "thaw_black_frame_detector.h"

namespace thaw::highpoly {
uint32_t GetLastStagedSlot();
}

#include <array>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <dirent.h>
#include <sys/stat.h>
#include <filesystem>
#include <immintrin.h>
#include <mutex>
#include <unordered_map>
#include <set>
#include <string>
#include <thread>

#include <rex/ppc.h>

#include "thaw_app_state.h"
#include "thaw_save_safe.h"

extern "C" {
void __imp__XamContentCreate(PPCContext& ctx, uint8_t* base);
void __imp__XamContentDelete(PPCContext& ctx, uint8_t* base);
void __imp__XamContentClose(PPCContext& ctx, uint8_t* base);
void __imp__XamContentSetThumbnail(PPCContext& ctx, uint8_t* base);
void __imp__XamContentCreateEnumerator(PPCContext& ctx, uint8_t* base);
void __imp__XamEnumerate(PPCContext& ctx, uint8_t* base);
void __imp__NtCreateFile(PPCContext& ctx, uint8_t* base);
void __imp__NtWriteFile(PPCContext& ctx, uint8_t* base);
void __imp__NtReadFile(PPCContext& ctx, uint8_t* base);
void __imp__NtOpenFile(PPCContext& ctx, uint8_t* base);
void __imp__VdSwap(PPCContext& ctx, uint8_t* base);
}

namespace {
std::mutex g_handle_mutex;
std::unordered_map<uint32_t, std::string> g_handle_paths;

void TrackHandle(uint32_t handle, std::string path) {
  std::lock_guard lock(g_handle_mutex);
  g_handle_paths[handle] = std::move(path);
}
void ForgetHandle(uint32_t handle) {
  std::lock_guard lock(g_handle_mutex);
  g_handle_paths.erase(handle);
}
std::string PathForHandle(uint32_t handle) {
  std::lock_guard lock(g_handle_mutex);
  auto it = g_handle_paths.find(handle);
  return it == g_handle_paths.end() ? std::string() : it->second;
}
}  // namespace

REXCVAR_DEFINE_BOOL(thaw_save_layer, true, "THAW",
                    "Journal/recovery layer for saves (off: pass everything straight through)");
REXCVAR_DEFINE_BOOL(thaw_save_trace, false, "THAW",
                    "Log save/VFS operations performed on save packages (also enabled by THAW_DEBUG_VFS=1)");
REXCVAR_DEFINE_BOOL(thaw_unlock_gameplay_60fps, true, "THAW",
                    "Unlock 60 FPS in open world gameplay (bypass 30 FPS cap)");

namespace {

bool IsSaveTraceEnabled() {
  static const bool env_enabled = []() {
    const char* v = std::getenv("THAW_DEBUG_VFS");
    return v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0;
  }();
  return env_enabled || FLAGS_thaw_save_trace_storage_();
}

// NTSTATUS values relevant to the save code.
constexpr uint32_t kStatusSuccess = 0x00000000u;
constexpr uint32_t kStatusObjectNameNotFound = 0xC0000034u;
constexpr uint32_t kStatusObjectPathNotFound = 0xC000003Au;

// XamContentCreateEx dispositions.
constexpr uint32_t kXamCreateNew = 1;
constexpr uint32_t kXamCreateAlways = 2;
constexpr uint32_t kXamOpenExisting = 3;
constexpr uint32_t kXamOpenAlways = 4;
constexpr uint32_t kXamTruncateExisting = 5;

// Win32 errors produced by the content API.
constexpr uint32_t kErrorSuccess = 0u;
constexpr uint32_t kErrorFileNotFound = 2u;
constexpr uint32_t kErrorPathNotFound = 3u;
constexpr uint32_t kErrorIoPending = 0x000003E5u;

// Mapping from common NTSTATUS failures to Win32, used to normalise results
// for the guest.
uint32_t StatusToWin32(uint32_t status) {
  switch (status) {
    case kStatusSuccess:
      return 0;
    case kStatusObjectNameNotFound:
    case kStatusObjectPathNotFound:
      return kErrorFileNotFound;
    case 0xC0000035u:  // OBJECT_NAME_COLLISION
      return 80u;      // ERROR_FILE_EXISTS
    case 0xC0000008u:  // INVALID_HANDLE
    case 0xC000000Du:  // INVALID_PARAMETER
      return 87u;      // ERROR_INVALID_PARAMETER
    case 0xC0000022u:  // ACCESS_DENIED
      return 5u;       // ERROR_ACCESS_DENIED
    case 0xC0000033u:  // OBJECT_NAME_INVALID
    case 0xC0000039u:  // OBJECT_PATH_INVALID
      return 123u;     // ERROR_INVALID_NAME
    default:
      return 1117u;  // ERROR_IO_DEVICE
  }
}

bool IsMissingWin32(uint32_t hr) { return hr == kErrorFileNotFound || hr == kErrorPathNotFound; }

struct SaveHookState {
  std::mutex mutex;
  bool active = false;
  std::filesystem::path package;
  std::string root;
  bool read_only = false;
  bool boot_recovered = false;
  bool dirty = false;
};

SaveHookState& State() {
  static SaveHookState state;
  return state;
}

// Content root names used by the game for this title ("save:" is the memory
// unit / hard drive content device, "cache:" is never persistent).
bool IsSaveContentRoot(const char* root) {
  if (!root || !root[0]) return false;
  const char* colon = strchr(root, ':');
  if (!colon) return false;
  std::string scheme(root, size_t(colon - root));
  for (char& c : scheme) {
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  }
  return scheme == "save" || scheme == "content" || scheme == "game" || scheme == "e";
}

std::string PackageLeaf(std::string name) {
  const size_t back = name.find_last_of("\\/");
  if (back != std::string::npos) name = name.substr(back + 1);
  while (!name.empty() && name.back() == ' ') name.pop_back();
  return name;
}

std::filesystem::path PackagePathFor(const char* root) {
  if (!root) return {};
  const std::string leaf = PackageLeaf(root);
  if (leaf.empty()) return {};
  return thaw_save::HostPathForContentName(leaf);
}

void EnsureBootRecovery() {
  SaveHookState& s = State();
  {
    std::lock_guard lock(s.mutex);
    if (s.boot_recovered) return;
    s.boot_recovered = true;
  }
  thaw_save::RecoverBoot();
}

bool ShouldLogFileEvent() {
  static std::chrono::steady_clock::time_point last{};
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(1)) return false;
  last = now;
  return true;
}

const char* XamDispName(uint32_t flags) {
  switch (flags & 0xFu) {
    case 1: return "CREATE_NEW";
    case 2: return "CREATE_ALWAYS";
    case 3: return "OPEN_EXISTING";
    case 4: return "OPEN_ALWAYS";
    case 5: return "TRUNCATE_EXISTING";
    default: return "UNKNOWN";
  }
}

const char* NtDispName(uint32_t disp) {
  switch (disp) {
    case 0: return "FILE_SUPERSEDE";
    case 1: return "FILE_OPEN";
    case 2: return "FILE_CREATE";
    case 3: return "FILE_OPEN_IF";
    case 4: return "FILE_OVERWRITE";
    case 5: return "FILE_OVERWRITE_IF";
    default: return "UNKNOWN";
  }
}

std::string ReadXContentFileName(const uint8_t* base, uint32_t cdata) {
  if (!base || cdata == 0) return {};
  const char* raw = reinterpret_cast<const char*>(base + cdata + 0x108);
  size_t len = 0;
  while (len < 42 && raw[len] != '\0') ++len;
  return std::string(raw, len);
}

std::string ReadGuestAnsiPath(const uint8_t* base, uint32_t obj_attr) {
  if (!base || obj_attr == 0) return {};
  const uint32_t name_ptr =
      __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + obj_attr + 4));
  if (name_ptr == 0 || name_ptr >= 0xFFFF0000u) return {};
  const uint16_t len =
      __builtin_bswap16(*reinterpret_cast<const uint16_t*>(base + name_ptr + 0));
  const uint32_t buf_ptr =
      __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + name_ptr + 4));
  if (buf_ptr == 0 || buf_ptr >= 0xFFFF0000u) return {};
  const char* s = reinterpret_cast<const char*>(base + buf_ptr);
  if (len > 0 && len < 1024) {
    return std::string(s, len);
  }
  return std::string(s);
}

std::string FormatOverlappedState(const uint8_t* base, uint32_t ovl) {
  if (!base || ovl == 0) return "ovl=NULL";
  const uint32_t res = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ovl + 0x00));
  const uint32_t len = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ovl + 0x04));
  const uint32_t ext = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ovl + 0x18));
  char buf[128];
  snprintf(buf, sizeof(buf), "ovl=0x%08X(res=0x%08X ext=0x%08X len=%u)", ovl, res, ext, len);
  return std::string(buf);
}

std::string FormatHostSavePaths(const std::string& fname) {
  if (fname.empty()) return "data=(none)";
  const auto roots = thaw_save::ContentRoots();
  std::error_code ec;
  std::filesystem::path content_root = roots.empty() ? std::filesystem::path() : roots[0];
  for (const auto& r : roots) {
    if (std::filesystem::exists(r / "00000001" / fname, ec) ||
        std::filesystem::exists(r / "Headers" / "00000001" / (fname + ".header"), ec)) {
      content_root = r;
      break;
    }
    if (std::filesystem::is_directory(r, ec)) {
      content_root = r;
    }
  }
  std::filesystem::path data_path = content_root / "00000001" / fname;
  std::filesystem::path thumb_path = std::filesystem::path(data_path.string() + ".__thumbnail.png");
  std::filesystem::path header_path = content_root / "Headers" / "00000001" / (fname + ".header");
  const bool data_ex = std::filesystem::exists(data_path, ec);
  const bool thumb_ex = std::filesystem::exists(thumb_path, ec);
  const bool hdr_ex = std::filesystem::exists(header_path, ec);
  char buf[1024];
  snprintf(buf, sizeof(buf), "data='%s'(exists=%d) thumb='%s'(exists=%d) header='%s'(exists=%d)",
           data_path.c_str(), data_ex ? 1 : 0, thumb_path.c_str(), thumb_ex ? 1 : 0,
           header_path.c_str(), hdr_ex ? 1 : 0);
  return std::string(buf);
}

bool IsSaveRelatedGuestPath(const std::string& p) {
  if (p.empty()) return false;
  if (p.rfind("save:", 0) == 0 || p.rfind("SAVE:", 0) == 0 || p.rfind("Save:", 0) == 0) {
    return true;
  }
  return p.find("Progress") != std::string::npos || p.find("ContentRoot") != std::string::npos;
}

}  // namespace

// ---------------------------------------------------------------------------
// App-facing helpers
// ---------------------------------------------------------------------------

void ThawSetSaveUserDataRoot(const std::filesystem::path& root) {
  thaw_save::SetUserDataRoot(root);
}

std::string ThawSaveStatus() { return thaw_save::LastStatus(); }

std::string ThawSaveDescribe() {
  EnsureBootRecovery();
  std::string out;
  for (const auto& root : thaw_save::ContentRoots()) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) continue;
    for (const auto& user : std::filesystem::directory_iterator(root, ec)) {
      if (ec) break;
      if (!user.is_directory()) continue;
      for (const auto& entry : std::filesystem::directory_iterator(user.path(), ec)) {
        if (ec) break;
        const std::string filename = entry.path().filename().string();
        if (filename.find(".thaw-journal") != std::string::npos) continue;
        if (!entry.is_regular_file()) continue;
        out += thaw_save::DescribePackage(entry.path()) + "\n";
      }
    }
  }
  if (out.empty()) out = "No se encontro ninguna ranura de guardado.\n";
  return out;
}

void ThawRepairSavesNow() {
  const int fixed = thaw_save::RecoverBoot();
  printf("[THAW-SAVE] repair pass finished (%d package(s) repaired)\n", fixed);
}

void ThawCleanRogueSaveHeaders() {
  // Older builds could leave "__thumbnail.png.header" style entries next to a
  // package; they confuse slot enumeration, so drop them on boot.
  for (const auto& root : thaw_save::ContentRoots()) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) continue;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
      if (ec) break;
      if (!entry.is_regular_file()) continue;
      const std::string filename = entry.path().filename().string();
      if (filename.find("__thumbnail") != std::string::npos &&
          filename.find(".header") != std::string::npos) {
        printf("[THAW-SAVE] Purging rogue thumbnail header: %s\n", entry.path().c_str());
        std::filesystem::remove(entry.path(), ec);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// XamContentCreate / XamContentClose / XamContentSetThumbnail
// ---------------------------------------------------------------------------

void ThawHook_XamContentCreate(PPCContext& ctx, uint8_t* base) {
  if (!FLAGS_thaw_save_layer_storage_()) {
    __imp__XamContentCreate(ctx, base);
    return;
  }
  EnsureBootRecovery();
  SaveHookState& s = State();
  const bool trace = IsSaveTraceEnabled();

  const uint32_t user = ctx.r3.u32;
  const char* root = (ctx.r4.u32 != 0) ? reinterpret_cast<const char*>(base + ctx.r4.u32) : "";
  const uint32_t cdata = ctx.r5.u32;
  const uint32_t disp = ctx.r6.u32;   // flags (bits 0..3 = creation disposition)
  const uint32_t disp_out_ptr = ctx.r7.u32;
  const uint32_t license = ctx.r8.u32;
  const uint32_t ovl = ctx.r9.u32;
  const uint32_t caller_lr = ctx.lr;

  std::string fname_str;
  if (trace) {
    const uint32_t dev_id =
        (cdata != 0) ? __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cdata + 0x0))
                     : 0;
    const uint32_t ctype =
        (cdata != 0) ? __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cdata + 0x4))
                     : 0;
    fname_str = ReadXContentFileName(base, cdata);
    printf("[THAW-SAVE] XamContentCreate ENTER: user=%u root='%s' file='%s' dev=%u type=%u "
           "flags=0x%08X(%s) disp_out=0x%08X ovl=0x%08X lr=0x%08X | %s\n",
           user, root ? root : "", fname_str.c_str(), dev_id, ctype, disp, XamDispName(disp),
           disp_out_ptr, ovl, caller_lr, FormatHostSavePaths(fname_str).c_str());
    fflush(stdout);

    // Display name is a UTF-16 array at +8; file name is ASCII at +0x108.
    std::string display;
    if (cdata != 0) {
      const uint16_t* dn = reinterpret_cast<const uint16_t*>(base + cdata + 8);
      for (int i = 0; i < 128 && __builtin_bswap16(dn[i]) != 0; ++i) {
        display.push_back(char(__builtin_bswap16(dn[i]) & 0x7F));
      }
    }
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[THAW-SAVE] XamContentCreate root='{}' type={} disp={} display='{}' file='{}' "
                    "lr=0x{:08X} sp=0x{:08X}",
                    root ? root : "", ctype, disp, display, fname_str, ctx.lr, ctx.r1.u32);
  }

  std::filesystem::path package;
  if (IsSaveContentRoot(root)) {
    package = PackagePathFor(root);
  }

  if (!package.empty()) {
    const bool read_only = (disp == kXamOpenExisting);
    {
      std::lock_guard lock(s.mutex);
      s.active = true;
      s.package = package;
      s.root = root ? root : "";
      s.read_only = read_only;
      s.dirty = false;
    }
    thaw_save::BeginSave(package, read_only);
  }

  __imp__XamContentCreate(ctx, base);

  const uint32_t hr = ctx.r3.u32;
  if (trace) {
    const uint32_t disp_out_val =
        (disp_out_ptr != 0)
            ? __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + disp_out_ptr))
            : 0;
    printf("[THAW-SAVE] XamContentCreate EXIT:  root='%s' file='%s' flags=0x%08X(%s) -> hr=0x%08X "
           "disp_out=%u %s | %s\n",
           root ? root : "", fname_str.c_str(), disp, XamDispName(disp), hr, disp_out_val,
           FormatOverlappedState(base, ovl).c_str(), FormatHostSavePaths(fname_str).c_str());
    fflush(stdout);
  }

  if (hr == kErrorSuccess || hr == kErrorIoPending) {
    if (trace) {
      REXLOG_CAT_INFO(::rex::log::core(), "[THAW-SAVE] XamContentCreate -> 0x{:08X}", hr);
    }
    return;
  }

  // Failure. When the slot simply does not exist yet, the game must see
  // ERROR_FILE_NOT_FOUND so it proceeds to CREATE_ALWAYS. ReXGlue/rexruntim
  // may return ERROR_PATH_NOT_FOUND or an IO device error in that case.
  uint32_t normalised = hr;
  if (IsMissingWin32(hr) || hr == 0x80070002u || hr == 0x80070003u) {
    normalised = kErrorFileNotFound;
  } else if (hr != 0x80004005u && (hr & 0xFFFF0000u) == 0x80070000u) {
    // Any other win32 failure wrapped as HRESULT: unwrap it.
    normalised = hr & 0xFFFFu;
  }
  {
    std::lock_guard lock(s.mutex);
    s.active = false;
    s.package.clear();
    s.root.clear();
    s.read_only = false;
    s.dirty = false;
  }
  if (trace) {
    printf("[THAW-SAVE] XamContentCreate FAILED: file='%s' hr=0x%08X (reported to guest as 0x%08X)\n",
           fname_str.c_str(), hr, normalised);
    fflush(stdout);
  }
  ctx.r3.u64 = normalised;
  (void)license;
}

void ThawHook_XamContentDelete(PPCContext& ctx, uint8_t* base) {
  if (!IsSaveTraceEnabled()) {
    __imp__XamContentDelete(ctx, base);
    return;
  }
  const uint32_t user = ctx.r3.u32;
  const uint32_t cdata = ctx.r4.u32;
  const uint32_t ovl = ctx.r5.u32;
  const uint32_t dev_id =
      (cdata != 0) ? __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cdata + 0x0)) : 0;
  const uint32_t ctype =
      (cdata != 0) ? __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cdata + 0x4)) : 0;
  const std::string fname_str = ReadXContentFileName(base, cdata);
  const uint32_t caller_lr = ctx.lr;

  printf("[THAW-SAVE] XamContentDelete ENTER: user=%u file='%s' dev=%u type=%u ovl=0x%08X "
         "lr=0x%08X | %s\n",
         user, fname_str.c_str(), dev_id, ctype, ovl, caller_lr,
         FormatHostSavePaths(fname_str).c_str());
  fflush(stdout);

  __imp__XamContentDelete(ctx, base);

  printf("[THAW-SAVE] XamContentDelete EXIT:  file='%s' -> hr=0x%08X %s | %s\n",
         fname_str.c_str(), ctx.r3.u32, FormatOverlappedState(base, ovl).c_str(),
         FormatHostSavePaths(fname_str).c_str());
  fflush(stdout);
}

void ThawHook_XamContentClose(PPCContext& ctx, uint8_t* base) {
  if (!FLAGS_thaw_save_layer_storage_()) {
    __imp__XamContentClose(ctx, base);
    return;
  }
  SaveHookState& s = State();
  const bool trace = IsSaveTraceEnabled();
  const char* root = (ctx.r3.u32 != 0) ? reinterpret_cast<const char*>(base + ctx.r3.u32) : "";
  const uint32_t ovl = ctx.r4.u32;
  const uint32_t caller_lr = ctx.lr;

  std::filesystem::path package;
  bool tracked = false;
  {
    std::lock_guard lock(s.mutex);
    const std::filesystem::path closing = PackagePathFor(root);
    if (s.active && (s.package == closing)) {
      package = s.package;
      tracked = true;
      s.active = false;
      s.package.clear();
      s.root.clear();
      s.read_only = false;
      s.dirty = false;
    }
  }

  if (trace) {
    printf("[THAW-SAVE] XamContentClose ENTER: root='%s' ovl=0x%08X lr=0x%08X\n",
           root ? root : "", ovl, caller_lr);
    fflush(stdout);
  }

  __imp__XamContentClose(ctx, base);

  if (tracked && !package.empty()) {
    // Verify what the guest just committed; restore the snapshot when the
    // write was interrupted or produced an invalid package.
    thaw_save::FinalizeSave(package);
  }
  if (trace) {
    printf("[THAW-SAVE] XamContentClose EXIT:  root='%s' -> hr=0x%08X %s\n",
           root ? root : "", ctx.r3.u32, FormatOverlappedState(base, ovl).c_str());
    fflush(stdout);
  }
  ThawProbe_NotifySaveLoaded();
}

void ThawHook_XamContentSetThumbnail(PPCContext& ctx, uint8_t* base) {
  if (!FLAGS_thaw_save_layer_storage_()) {
    __imp__XamContentSetThumbnail(ctx, base);
    return;
  }
  const bool trace = IsSaveTraceEnabled();
  const uint32_t user = ctx.r3.u32;
  const uint32_t cdata = ctx.r4.u32;
  // r6 is the thumbnail size value (not a pointer): never dereference it.
  const uint32_t bytes = ctx.r6.u32;
  const uint32_t ovl = ctx.r7.u32;
  const uint32_t caller_lr = ctx.lr;

  std::filesystem::path package;
  {
    std::lock_guard lock(State().mutex);
    if (State().active) package = State().package;
  }
  std::string fname_str;
  if (trace) {
    fname_str = ReadXContentFileName(base, cdata);
    printf("[THAW-SAVE] XamContentSetThumbnail ENTER: user=%u file='%s' size=%u ovl=0x%08X "
           "lr=0x%08X | %s\n",
           user, fname_str.c_str(), bytes, ovl, caller_lr, FormatHostSavePaths(fname_str).c_str());
    fflush(stdout);
  }
  if (!package.empty()) {
    thaw_save::MarkPackageModified(package);
  }

  __imp__XamContentSetThumbnail(ctx, base);
  if (trace) {
    printf("[THAW-SAVE] XamContentSetThumbnail EXIT:  file='%s' -> hr=0x%08X %s | %s\n",
           fname_str.c_str(), ctx.r3.u32, FormatOverlappedState(base, ovl).c_str(),
           FormatHostSavePaths(fname_str).c_str());
    fflush(stdout);
  }
}

void ThawHook_XamContentCreateEnumerator(PPCContext& ctx, uint8_t* base) {
  if (!FLAGS_thaw_save_layer_storage_()) {
    __imp__XamContentCreateEnumerator(ctx, base);
    return;
  }
  const bool trace = IsSaveTraceEnabled();
  if (trace) {
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[THAW-SAVE] XamContentCreateEnumerator: user={} dev={} type={} flags={} max={} "
                    "lr=0x{:08X}",
                    ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.lr);
  }
  __imp__XamContentCreateEnumerator(ctx, base);
  // X_RESULT returns in r3. The wrapper reports a missing device/root with
  // ERROR_PATH_NOT_FOUND variants; the title expects plain FILE_NOT_FOUND for
  // an empty device. Never touch r4 here: it is the device id argument.
  const uint32_t hr = ctx.r3.u32;
  if (IsMissingWin32(hr) || hr == 0x80070002u || hr == 0x80070003u) {
    ctx.r3.u64 = kErrorFileNotFound;
  }
  if (trace) {
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[THAW-SAVE] XamContentCreateEnumerator -> hr=0x{:08X} handle=0x{:08X}",
                    ctx.r3.u32, ctx.r8.u32);
  }
}

// XamEnumerate(handle, flags, buffer, buffer_size, items_returned, overlapped).
// The only sanitising done here is removing ghost "__thumbnail" entries that
// older layouts could leave behind in the slot list.
//
// The register layout matters: buffer is r5 and buffer_size is r6. Treating r6
// as the returned-count pointer (as an earlier revision did) read and wrote
// guest address 30800 and shifted the whole item array, which is what made the
// in-game slot list show phantom and damaged entries.
void ThawHook_XamEnumerate(PPCContext& ctx, uint8_t* base) {
  if (!FLAGS_thaw_save_layer_storage_()) {
    __imp__XamEnumerate(ctx, base);
    return;
  }
  const uint32_t handle = ctx.r3.u32;
  const uint32_t buffer = ctx.r5.u32;
  const uint32_t buffer_size = ctx.r6.u32;
  const uint32_t returned_ptr = ctx.r7.u32;

  __imp__XamEnumerate(ctx, base);
  const uint32_t hr = ctx.r3.u32;
  if (hr != kErrorSuccess || buffer == 0 || returned_ptr == 0) {
    if (ShouldLogFileEvent()) {
      REXLOG_CAT_INFO(::rex::log::core(), "[THAW-SAVE] XamEnumerate: handle=0x{:08X} -> 0x{:08X}",
                      handle, hr);
    }
    return;
  }

  constexpr size_t kContentDataSize = 0x134;
  uint8_t* out = base + buffer;
  uint8_t* count_out = base + returned_ptr;
  // The guest field is big-endian: the runtime writes a be<uint32_t> through
  // the mapped pointer. Reading it as little-endian yields 0x02000000 for two
  // items and made this hook walk (and re-pack) a hundred non-existent items,
  // which is what corrupted the slot list.
  uint32_t count = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(count_out));
  if (count > buffer_size / kContentDataSize) {
    count = uint32_t(buffer_size / kContentDataSize);
  }

  uint32_t kept = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t* item = out + size_t(i) * kContentDataSize;
    const char* fname = reinterpret_cast<const char*>(item + 0x108);
    if (strstr(fname, "__thumbnail") != nullptr) {
      continue;
    }
    if (kept != i) {
      memmove(out + size_t(kept) * kContentDataSize, item, kContentDataSize);
    }
    kept++;
  }
  if (kept != count) {
    *reinterpret_cast<uint32_t*>(count_out) = __builtin_bswap32(kept);
  }
  if (IsSaveTraceEnabled()) {
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[THAW-SAVE] XamEnumerate: handle=0x{:08X} buffer_size={} returned={} kept={} "
                    "lr=0x{:08X}",
                    handle, buffer_size, count, kept, ctx.lr);
    for (uint32_t i = 0; i < kept; ++i) {
      const char* item = reinterpret_cast<const char*>(out + size_t(i) * kContentDataSize + 0x108);
      REXLOG_CAT_INFO(::rex::log::core(), "[THAW-SAVE]   enumerator item '{}'", item);
    }
  }
}

// ---------------------------------------------------------------------------
// NtCreateFile / NtWriteFile
// ---------------------------------------------------------------------------

namespace {
std::mutex g_active_zone_mutex;
std::string g_active_zone = "boot";

void UpdateActiveZoneFromPath(const std::string& path) {
  if (path.empty()) return;
  std::string low;
  low.reserve(path.size());
  for (unsigned char c : path) {
    low.push_back(char(std::tolower(c)));
  }
  const bool is_pak = (low.find(".pak") != std::string::npos);
  if (!is_pak) return;
  size_t pos = low.find("worldzones\\");
  if (pos == std::string::npos) pos = low.find("worldzones/");
  if (pos != std::string::npos) {
    pos += 11;
  } else {
    if (low.find("\\cas") != std::string::npos || low.find("/cas") != std::string::npos) {
      std::lock_guard<std::mutex> lock(g_active_zone_mutex);
      g_active_zone = "cas";
    }
    return;
  }
  size_t end = low.find_first_of("\\/.", pos);
  std::string zone = (end == std::string::npos) ? low.substr(pos) : low.substr(pos, end - pos);
  const bool is_shop = (zone.find("_shop") != std::string::npos ||
                        zone.find("shop") != std::string::npos);
  const bool is_connector = (zone.size() == 6 && zone.rfind("z_", 0) == 0);
  if (zone.empty() || zone == "z_world" || zone == "z_bus" || zone == "z_viewer" ||
      zone == "z_pickup" || is_shop || is_connector ||
      zone.find("navmesh") != std::string::npos) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_active_zone_mutex);
  if (g_active_zone != zone) {
    g_active_zone = zone;
    REXLOG_CAT_INFO(::rex::log::core(), "[THAW-ZONE] active='{}' (path='{}')", zone, path);
  }
}

std::string GetActiveZoneSnapshot() {
  std::lock_guard<std::mutex> lock(g_active_zone_mutex);
  return g_active_zone;
}
}  // namespace

void ThawHook_NtCreateFile(PPCContext& ctx, uint8_t* base) {
  const bool save_layer_enabled = FLAGS_thaw_save_layer_storage_();
  (void)save_layer_enabled;
  const bool trace = IsSaveTraceEnabled();
  const uint32_t handle_ptr = ctx.r3.u32;
  const uint32_t access = ctx.r4.u32;
  const uint32_t obj_attr = ctx.r5.u32;
  const uint32_t io_status_ptr = ctx.r6.u32;
  const uint32_t share_access = ctx.r9.u32;
  const uint32_t creation_disp = ctx.r10.u32;
  const uint32_t caller_lr = ctx.lr;

  const std::string path = ReadGuestAnsiPath(base, obj_attr);
  const bool is_save = trace && IsSaveRelatedGuestPath(path);

  __imp__NtCreateFile(ctx, base);

  const uint32_t status = ctx.r3.u32;
  uint32_t out_handle = 0;
  if (status == kStatusSuccess && handle_ptr != 0) {
    out_handle = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + handle_ptr));
    if (!path.empty()) {
      TrackHandle(out_handle, path);
      UpdateActiveZoneFromPath(path);
    }
  }
  if (is_save) {
    uint32_t iosb_status = 0;
    uint32_t iosb_info = 0;
    if (io_status_ptr != 0) {
      iosb_status = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + io_status_ptr + 0));
      iosb_info = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + io_status_ptr + 4));
    }
    printf("[THAW-SAVE] NtCreateFile path='%s' access=0x%08X share=0x%08X disp=%u(%s) "
           "-> status=0x%08X iosb=(0x%08X,action=%u) handle=0x%08X lr=0x%08X\n",
           path.c_str(), access, share_access, creation_disp, NtDispName(creation_disp), status,
           iosb_status, iosb_info, out_handle, caller_lr);
    fflush(stdout);
  }
  if (status != kStatusSuccess) {
    if (!is_save && ShouldLogFileEvent()) {
      printf("[THAW-FILE] NtCreateFile '%s' access=0x%08X disp=%u -> 0x%08X\n", path.c_str(),
             access, creation_disp, status);
    }
    // Always report a missing file as OBJECT_NAME_NOT_FOUND: the save code
    // distinguishes "not found" (empty slot -> create it) from every other
    // failure (-> abort the save). Older ReXGlue builds returned PATH_NOT_FOUND
    // or INVALID_HANDLE for the same condition, which made the game abort or
    // take a broken error path.
    if (StatusToWin32(status) == kErrorFileNotFound) {
      ctx.r3.u64 = kStatusObjectNameNotFound;
    }
  }
}

// NtOpenFile(handle_out, desired_access, object_attributes, io_status_block, share_access,
//            open_options) - the game opens existing files (including saves) through here.
extern "C" void ThawHook_NtOpenFile(PPCContext& ctx, uint8_t* base) {
  const bool trace = IsSaveTraceEnabled();
  const uint32_t handle_ptr = ctx.r3.u32;
  const uint32_t access = ctx.r4.u32;
  const uint32_t obj_attr = ctx.r5.u32;
  const uint32_t caller_lr = ctx.lr;
  const std::string path = ReadGuestAnsiPath(base, obj_attr);
  const bool is_save = trace && IsSaveRelatedGuestPath(path);

  __imp__NtOpenFile(ctx, base);
  const uint32_t status = ctx.r3.u32;
  uint32_t out_handle = 0;
  if (status == kStatusSuccess && handle_ptr != 0) {
    out_handle = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + handle_ptr));
    if (!path.empty()) {
      TrackHandle(out_handle, path);
      UpdateActiveZoneFromPath(path);
    }
  }
  if (is_save) {
    printf("[THAW-SAVE] NtOpenFile path='%s' access=0x%08X -> status=0x%08X handle=0x%08X "
           "lr=0x%08X\n",
           path.c_str(), access, status, out_handle, caller_lr);
    fflush(stdout);
  }
  if (trace && (path.find("Progress") != std::string::npos || status != kStatusSuccess)) {
    REXLOG_CAT_INFO(::rex::log::core(), "[THAW-SAVE-IO] open '{}' -> 0x{:08X} (handle {})",
                    path.empty() ? "(sin ruta)" : path, status, out_handle);
  }
}

extern "C" void ThawHook_NtReadFile(PPCContext& ctx, uint8_t* base) {
  // X_STATUS NtReadFile(handle, event, apc_routine, apc_context, io_status_block,
  //                     buffer, buffer_length, byte_offset_ptr)
  if (IsSaveTraceEnabled()) {
    const uint32_t buffer_length = ctx.r9.u32;
    const uint32_t byte_offset_ptr = ctx.r10.u32;
    uint64_t offset = uint64_t(-1);
    if (byte_offset_ptr != 0) {
      const uint32_t lo = *reinterpret_cast<const uint32_t*>(base + byte_offset_ptr);
      const uint32_t hi = *reinterpret_cast<const uint32_t*>(base + byte_offset_ptr + 4);
      offset = (uint64_t(__builtin_bswap32(hi)) << 32) | __builtin_bswap32(lo);
    }
    const uint32_t handle = ctx.r3.u32;
    const std::string file_path = PathForHandle(handle);
    __imp__NtReadFile(ctx, base);
    const uint32_t status = ctx.r3.u32;
    // Read the byte count the kernel reported back through the I/O status block.
    uint32_t info = 0;
    const uint32_t io_status = ctx.r7.u32;
    if (io_status != 0) {
      info = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + io_status + 4));
    }
    // Reverse-engineering aid: when a save read happens, the guest link
    // register (ctx.lr) is the return address inside the calling game function,
    // which maps to a recompiled sub_XXXXXXXX symbol.
    if (buffer_length == 120 || buffer_length == 98304) {
      REXLOG_CAT_INFO(::rex::log::core(), "[THAW-SAVE-IO] save read {} bytes (lr=0x{:08X})",
                      buffer_length, ctx.lr);
    }
    if (buffer_length >= 4096 || file_path.find("Progress") != std::string::npos ||
        status != kStatusSuccess) {
      REXLOG_CAT_INFO(::rex::log::core(),
                      "[THAW-SAVE-IO] read {} bytes at {} -> 0x{:08X} (got {})  file='{}'",
                      buffer_length, offset == uint64_t(-1) ? -1 : int64_t(offset), status, info,
                      file_path.empty() ? "(handle no registrado)" : file_path);
    }
    return;
  }
  __imp__NtReadFile(ctx, base);
}

void ThawHook_NtWriteFile(PPCContext& ctx, uint8_t* base) {
  const bool save_layer_enabled = FLAGS_thaw_save_layer_storage_();
  (void)save_layer_enabled;
  // X_STATUS NtWriteFile(handle, event, apc_routine, apc_context, io_status_block,
  //                      buffer, buffer_length, byte_offset_ptr)
  const uint32_t buffer_length = ctx.r9.u32;
  const uint32_t byte_offset_ptr = ctx.r10.u32;
  uint64_t offset = uint64_t(-1);
  if (byte_offset_ptr != 0) {
    // FILE_USE_FILE_POINTER_POSITION == -1 means "append at current position".
    const uint32_t lo = *reinterpret_cast<const uint32_t*>(base + byte_offset_ptr);
    const uint32_t hi = *reinterpret_cast<const uint32_t*>(base + byte_offset_ptr + 4);
    offset = (uint64_t(__builtin_bswap32(hi)) << 32) | __builtin_bswap32(lo);
  }

  {
    SaveHookState& s = State();
    std::filesystem::path package;
    {
      std::lock_guard lock(s.mutex);
      if (save_layer_enabled && s.active && !s.dirty && !s.read_only) {
        package = s.package;
        s.dirty = true;
      }
    }
    if (!package.empty()) {
      thaw_save::MarkPackageModified(package);
    }
  }

  __imp__NtWriteFile(ctx, base);

  const uint32_t status = ctx.r3.u32;
  if (IsSaveTraceEnabled() && (buffer_length >= 4096 ||
                               PathForHandle(ctx.r3.u32).find("Progress") != std::string::npos)) {
    const std::string file_path = PathForHandle(ctx.r3.u32);
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[THAW-SAVE-IO] write {} bytes at offset {} -> 0x{:08X}  file='{}'",
                    buffer_length, offset == uint64_t(-1) ? -1 : int64_t(offset), status,
                    file_path.empty() ? "(handle no registrado)" : file_path);
  } else if (status != kStatusSuccess) {
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[THAW-SAVE-IO] write {} bytes -> 0x{:08X} (handle {}) file='{}'", buffer_length,
                    status, ctx.r3.u32, PathForHandle(ctx.r3.u32));
  }
}

// ---------------------------------------------------------------------------
// Presentation / performance helpers
// ---------------------------------------------------------------------------

// Frame governor statistics (exposed to the settings menu).
struct ThawGraphStatsData {
  std::atomic<uint32_t> fence_probes{0};
  std::atomic<uint32_t> fence_blocked{0};
  std::atomic<uint32_t> fences_flushed{0};
  std::atomic<uint32_t> soft_skips{0};
};
static ThawGraphStatsData g_graph_stats;

// Frame pacing governor.
//
// The guest waits on GPU fences (sub_822FB5C8) between rendering and presenting.
// When the guest is running ahead of the display (the intro can produce more
// frames than the 60 Hz swap path), those waits spin for the whole frame time
// and starve the command processor thread that has to retire the fences.
//
// The governor bounds how long a single guest frame may spend in fence waits:
//  - short waits keep the low-latency hybrid backoff,
//  - when the accumulated wait of the current frame exceeds the budget, the
//    wait is completed with a yield instead of hammering the GPU thread, and
//  - the accumulated wait is reset every frame (finished by a successful
//    probe, which is what ends the in-game wait loop).
// Counters are exposed through ThawGraphStats() for the settings menu.
constexpr auto kFrameWaitBudget = std::chrono::microseconds(4000);
constexpr uint32_t kMaxSoftSkipsPerFrame = 8;

REXCVAR_DEFINE_BOOL(thaw_fps_log, false, "THAW",
                    "Log presented frame rate and frame-time breakdown every 2 s (benchmarking)");

std::atomic<uint64_t> g_fence_wait_ns{0};
std::atomic<uint64_t> g_fence_calls{0};
std::atomic<uint32_t> g_gpu_counter_min{0xFFFFFFFFu};
std::atomic<uint32_t> g_gpu_counter_max{0};
std::atomic<uint64_t> g_frame_wait_ns{0};
std::atomic<uint32_t> g_frame_soft_skips{0};

inline void GovernorResetFrame() {
  g_frame_wait_ns.store(0, std::memory_order_relaxed);
  g_frame_soft_skips.store(0, std::memory_order_relaxed);
}

// Runs one probe with the low-latency backoff. Returns true when the fence was
// already complete.
bool ThawProbeWithBackoff(PPCContext& ctx, uint8_t* base, uint64_t orig_r3) {
  sub_822FB5C8_real(ctx, base);
  if (ctx.r3.u32 == 0) {
    return true;
  }
  for (int i = 0; i < 32; ++i) {
    _mm_pause();
    ctx.r3.u64 = orig_r3;
    sub_822FB5C8_real(ctx, base);
    if (ctx.r3.u32 == 0) {
      return true;
    }
  }
  return false;
}

// GPU fence wait wrapper for sub_822FB5C8.
REXCVAR_DEFINE_BOOL(thaw_fence_governor, true, "THAW",
                    "Pace GPU fence waiting (off: pass straight through to the engine)");

std::atomic<int64_t> g_vdswap_end_ns{0};
std::atomic<int64_t> g_first_fence_start_ns{0};
std::atomic<int64_t> g_last_fence_end_ns{0};
std::atomic<uint64_t> g_accum_cpu_ns{0};
std::atomic<uint64_t> g_accum_post_fence_ns{0};
std::atomic<uint32_t> g_last_vdswap_lr{0};
std::atomic<uint64_t> g_bfe10_t0_1{0};
std::atomic<uint64_t> g_bfe10_t1_2{0};
std::atomic<uint64_t> g_bfe10_t2_3{0};
std::atomic<uint64_t> g_bfe10_t3_4{0};
std::atomic<uint64_t> g_bfe10_t4_5{0};
std::atomic<uint64_t> g_bfe10_t5_6{0};

thread_local int g_thaw_e2d8_depth = 0;
thread_local int g_thaw_render_depth = 0;

std::atomic<uint64_t> g_e2d8_total_ns{0};
std::atomic<uint64_t> g_e2d8_fence_ns{0};
std::atomic<uint64_t> g_e2d8_fence_calls{0};
std::atomic<uint64_t> g_e2d8_fence_blocked{0};
std::atomic<uint64_t> g_e2d8_ring_alloc_ns{0};
std::atomic<uint64_t> g_e2d8_ring_stalls{0};
std::atomic<uint64_t> g_e2d8_vbl_ns{0};
std::atomic<uint64_t> g_e2d8_ba830_ns{0};

std::atomic<uint64_t> g_ren_total_ns{0};
std::atomic<uint64_t> g_ren_pre_swap_ns{0};
std::atomic<uint64_t> g_ren_64c0_ns{0};
std::atomic<uint64_t> g_ren_vdswap_ns{0};
std::atomic<uint64_t> g_ren_post_swap_ns{0};
std::atomic<uint64_t> g_ren_vbl_ns{0};
std::atomic<uint64_t> g_ren_fence_ns{0};

struct ThawPerFrameDiag {
  uint64_t bfe10_cur_ns[7]{};
  uint64_t bfe10_last_ns[7]{};
  bool bfe10_has_cur{false};
  uint64_t geom_cur_ns[7]{};
  uint64_t geom_last_ns[7]{};
  bool geom_has_cur{false};
  uint64_t e2d8_cur_ns[4]{};
  uint64_t e2d8_last_ns[4]{};
  bool e2d8_has_cur{false};
  uint64_t fence_wait_ns{0};
  uint64_t fence_max_wait_ns{0};
  uint64_t ba830_ns{0};
  uint64_t p21_ns{0};
  uint32_t fence_probes{0};
  uint32_t fence_blocked{0};
  uint32_t ba830_calls{0};
  uint32_t c2870_calls{0};
  uint32_t ring_stalls{0};
  uint64_t ring_wait_ns{0};
  uint64_t e2d8_total_ns{0};
  uint64_t e2d8_fence_ns{0};
  uint64_t e2d8_ba830_ns{0};
  int64_t ren_enter_ns{0};
  int64_t ren_swap_begin_ns{0};
  int64_t ren_swap_end_ns{0};
  uint64_t ren_cur_64c0_ns{0};
  uint64_t ren_cur_vdswap_ns{0};
  uint64_t ren_cur_vbl_ns{0};
  uint64_t ren_cur_fence_ns{0};
  uint64_t last_ren_total_ns{0};
  uint64_t last_ren_pre_swap_ns{0};
  uint64_t last_ren_64c0_ns{0};
  uint64_t last_ren_vdswap_ns{0};
  uint64_t last_ren_post_swap_ns{0};
  uint64_t last_ren_vbl_ns{0};
  uint64_t last_ren_fence_ns{0};
};
thread_local ThawPerFrameDiag g_frame_diag;

extern "C" void ThawTraceBfe10(int step) {
  static thread_local std::chrono::steady_clock::time_point t_prev;
  const auto now = std::chrono::steady_clock::now();
  if (step == 0) {
    t_prev = now;
    g_frame_diag.bfe10_has_cur = false;
    std::memset(g_frame_diag.bfe10_cur_ns, 0, sizeof(g_frame_diag.bfe10_cur_ns));
    return;
  }
  const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - t_prev).count();
  t_prev = now;
  if (step >= 1 && step <= 6) {
    g_frame_diag.bfe10_cur_ns[step] = ns;
    g_frame_diag.bfe10_has_cur = true;
    if (step == 6) {
      std::memcpy(g_frame_diag.bfe10_last_ns, g_frame_diag.bfe10_cur_ns,
                  sizeof(g_frame_diag.bfe10_last_ns));
    }
  }
  switch (step) {
    case 1: g_bfe10_t0_1.fetch_add(ns, std::memory_order_relaxed); break;
    case 2: g_bfe10_t1_2.fetch_add(ns, std::memory_order_relaxed); break;
    case 3: g_bfe10_t2_3.fetch_add(ns, std::memory_order_relaxed); break;
    case 4: g_bfe10_t3_4.fetch_add(ns, std::memory_order_relaxed); break;
    case 5: g_bfe10_t4_5.fetch_add(ns, std::memory_order_relaxed); break;
    case 6: g_bfe10_t5_6.fetch_add(ns, std::memory_order_relaxed); break;
  }
}

std::atomic<uint64_t> g_geom_step[7]{0};
extern "C" void ThawTraceGeom(int step) {
  static thread_local std::chrono::steady_clock::time_point t_prev;
  const auto now = std::chrono::steady_clock::now();
  if (step == 0) {
    t_prev = now;
    g_frame_diag.geom_has_cur = false;
    std::memset(g_frame_diag.geom_cur_ns, 0, sizeof(g_frame_diag.geom_cur_ns));
    return;
  }
  const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - t_prev).count();
  t_prev = now;
  if (step >= 1 && step <= 6) {
    g_geom_step[step].fetch_add(ns, std::memory_order_relaxed);
    g_frame_diag.geom_cur_ns[step] = ns;
    g_frame_diag.geom_has_cur = true;
    if (step == 6) {
      std::memcpy(g_frame_diag.geom_last_ns, g_frame_diag.geom_cur_ns,
                  sizeof(g_frame_diag.geom_last_ns));
    }
  }
}

std::atomic<uint64_t> g_e2d8_sec[4]{0};
extern "C" void ThawTraceE2d8(int sec) {
  static thread_local std::chrono::steady_clock::time_point t_prev;
  const auto now = std::chrono::steady_clock::now();
  if (sec == 0) {
    t_prev = now;
    g_frame_diag.e2d8_has_cur = false;
    std::memset(g_frame_diag.e2d8_cur_ns, 0, sizeof(g_frame_diag.e2d8_cur_ns));
    return;
  }
  const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - t_prev).count();
  t_prev = now;
  if (sec >= 1 && sec <= 3) {
    g_e2d8_sec[sec].fetch_add(ns, std::memory_order_relaxed);
    g_frame_diag.e2d8_cur_ns[sec] = ns;
    g_frame_diag.e2d8_has_cur = true;
    if (sec == 3) {
      std::memcpy(g_frame_diag.e2d8_last_ns, g_frame_diag.e2d8_cur_ns,
                  sizeof(g_frame_diag.e2d8_last_ns));
    }
  }
}

void ThawHook_GpuFenceWait(PPCContext& ctx, uint8_t* base) {
  if (!FLAGS_thaw_fence_governor_storage_()) {
    // Pass-through: exactly what the recompiled engine would do on its own.
    g_graph_stats.fence_probes.fetch_add(1, std::memory_order_relaxed);
    const bool log_fps = FLAGS_thaw_fps_log_storage_();
    if (log_fps) {
      // Sample the engine's GPU progress counter (thread TLS + 256, then + 88)
      // to see whether it advances continuously or jumps once per frame.
      const uint32_t tls = __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + ctx.r13.u32 + 256));
      if (tls != 0) {
        const uint32_t raw = *reinterpret_cast<uint32_t*>(base + tls + 88);
        const uint32_t counter = __builtin_bswap32(raw);
        if (counter < g_gpu_counter_min.load(std::memory_order_relaxed)) {
          g_gpu_counter_min.store(counter, std::memory_order_relaxed);
        }
        if (counter > g_gpu_counter_max.load(std::memory_order_relaxed)) {
          g_gpu_counter_max.store(counter, std::memory_order_relaxed);
        }
      }
      ++g_frame_diag.fence_probes;
      if (g_thaw_e2d8_depth > 0) {
        g_e2d8_fence_calls.fetch_add(1, std::memory_order_relaxed);
      }
    }
    const int64_t t0 = log_fps ? std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count()
                               : 0;
    sub_822FB5C8_real(ctx, base);
    if (log_fps) {
      const int64_t t1 = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
      const uint64_t dt = t1 > t0 ? uint64_t(t1 - t0) : 0;
      if (ctx.r3.u32 != 0 || dt > 10000) {
        g_fence_wait_ns.fetch_add(dt, std::memory_order_relaxed);
        g_fence_calls.fetch_add(1, std::memory_order_relaxed);
        ++g_frame_diag.fence_blocked;
        g_frame_diag.fence_wait_ns += dt;
        if (dt > g_frame_diag.fence_max_wait_ns) {
          g_frame_diag.fence_max_wait_ns = dt;
        }
      }
      if (g_thaw_e2d8_depth > 0) {
        g_e2d8_fence_ns.fetch_add(dt, std::memory_order_relaxed);
        g_frame_diag.e2d8_fence_ns += dt;
        if (ctx.r3.u32 != 0 || dt > 10000) {
          g_e2d8_fence_blocked.fetch_add(1, std::memory_order_relaxed);
        }
      }
      if (g_thaw_render_depth > 0) {
        g_ren_fence_ns.fetch_add(dt, std::memory_order_relaxed);
        g_frame_diag.ren_cur_fence_ns += dt;
      }
    }
    return;
  }
  const int64_t fence_begin_ns = FLAGS_thaw_fps_log_storage_()
                                     ? std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count()
                                     : 0;

  if (fence_begin_ns != 0) {
    int64_t zero_start = 0;
    if (g_first_fence_start_ns.compare_exchange_strong(zero_start, fence_begin_ns, std::memory_order_relaxed)) {
      const int64_t swap_end = g_vdswap_end_ns.load(std::memory_order_relaxed);
      if (swap_end > 0 && fence_begin_ns > swap_end) {
        g_accum_cpu_ns.fetch_add(uint64_t(fence_begin_ns - swap_end), std::memory_order_relaxed);
      }
    }
  }

  const uint64_t orig_r3 = ctx.r3.u64;
  g_graph_stats.fence_probes.fetch_add(1, std::memory_order_relaxed);
  if (fence_begin_ns != 0) {
    ++g_frame_diag.fence_probes;
    if (g_thaw_e2d8_depth > 0) {
      g_e2d8_fence_calls.fetch_add(1, std::memory_order_relaxed);
    }
  }

  if (ThawProbeWithBackoff(ctx, base, orig_r3)) {
    if (fence_begin_ns != 0 && (g_thaw_e2d8_depth > 0 || g_thaw_render_depth > 0)) {
      const int64_t fence_end_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count();
      const uint64_t dt = fence_end_ns > fence_begin_ns ? uint64_t(fence_end_ns - fence_begin_ns) : 0;
      if (g_thaw_e2d8_depth > 0) {
        g_e2d8_fence_ns.fetch_add(dt, std::memory_order_relaxed);
        g_frame_diag.e2d8_fence_ns += dt;
      }
      if (g_thaw_render_depth > 0) {
        g_ren_fence_ns.fetch_add(dt, std::memory_order_relaxed);
        g_frame_diag.ren_cur_fence_ns += dt;
      }
    }
    GovernorResetFrame();
    return;
  }
  g_graph_stats.fence_blocked.fetch_add(1, std::memory_order_relaxed);
  if (fence_begin_ns != 0 && g_thaw_e2d8_depth > 0) {
    g_e2d8_fence_blocked.fetch_add(1, std::memory_order_relaxed);
  }

  auto record_blocked_fence = [&]() {
    if (fence_begin_ns != 0) {
      const int64_t fence_end_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count();
      const uint64_t dt = fence_end_ns > fence_begin_ns ? uint64_t(fence_end_ns - fence_begin_ns) : 0;
      g_last_fence_end_ns.store(fence_end_ns, std::memory_order_relaxed);
      g_fence_wait_ns.fetch_add(dt, std::memory_order_relaxed);
      g_fence_calls.fetch_add(1, std::memory_order_relaxed);
      ++g_frame_diag.fence_blocked;
      g_frame_diag.fence_wait_ns += dt;
      if (dt > g_frame_diag.fence_max_wait_ns) {
        g_frame_diag.fence_max_wait_ns = dt;
      }
      if (g_thaw_e2d8_depth > 0) {
        g_e2d8_fence_ns.fetch_add(dt, std::memory_order_relaxed);
        g_frame_diag.e2d8_fence_ns += dt;
      }
      if (g_thaw_render_depth > 0) {
        g_ren_fence_ns.fetch_add(dt, std::memory_order_relaxed);
        g_frame_diag.ren_cur_fence_ns += dt;
      }
    }
  };

  // Hand the CPU to the command processor thread with yield() instead of
  // nanosleep, avoiding kernel timer scheduler latency (50-100us per sleep).
  std::this_thread::yield();
  ctx.r3.u64 = orig_r3;
  sub_822FB5C8_real(ctx, base);
  if (ctx.r3.u32 == 0) {
    GovernorResetFrame();
    record_blocked_fence();
    return;
  }

  for (int p = 0; p < 64; ++p) {
    _mm_pause();
  }
  ctx.r3.u64 = orig_r3;
  sub_822FB5C8_real(ctx, base);
  if (ctx.r3.u32 == 0) {
    GovernorResetFrame();
    record_blocked_fence();
    return;
  }

  const uint64_t waited = g_frame_wait_ns.load(std::memory_order_relaxed);
  if (waited >= uint64_t(kFrameWaitBudget.count() * 1000) &&
      g_frame_soft_skips.load(std::memory_order_relaxed) < kMaxSoftSkipsPerFrame) {
    g_frame_soft_skips.fetch_add(1, std::memory_order_relaxed);
    g_graph_stats.soft_skips.fetch_add(1, std::memory_order_relaxed);
    std::this_thread::yield();
    ctx.r3.u64 = orig_r3;
    sub_822FB5C8_real(ctx, base);
    if (ctx.r3.u32 != 0) {
      record_blocked_fence();
      return;
    }
  }
  g_frame_wait_ns.fetch_add(2000, std::memory_order_relaxed);

  ctx.r3.u64 = orig_r3;
  sub_822FB5C8_real(ctx, base);
  if (ctx.r3.u32 == 0) {
    GovernorResetFrame();
  }
  record_blocked_fence();
}

// Reclaims guest memory files left behind by hard-killed instances.
//
// ReXGlue backs the 4 GiB guest arena with a file in /dev/shm
// ("xenia_memory_<id>", ~4.5 GiB). Deleting the file normally is enough, but a
// crashed or SIGKILLed game leaves it behind; after a few such runs /dev/shm
// fills up and every new launch dies with SIGBUS while initializing memory.
//
// Files belonging to a live instance are protected: we never delete a file that
// was modified in the last few seconds. Files that nobody touched for a while
// are provably stale (the arena is written constantly during play), so they are
// removed at startup (delay_seconds > 0) or when needed.
static void ThawReclaimStaleSharedMemory(int delay_seconds) {
  DIR* shm = opendir("/dev/shm");
  if (!shm) return;

  // Files genuinely mapped by a running game must never be touched: collect the
  // guest-memory files referenced by every live process' mappings.
  std::set<std::string> live;
  DIR* proc = opendir("/proc");
  if (proc) {
    for (struct dirent* ent = readdir(proc); ent; ent = readdir(proc)) {
      if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
      char maps_path[64];
      snprintf(maps_path, sizeof(maps_path), "/proc/%s/maps", ent->d_name);
      FILE* f = fopen(maps_path, "re");
      if (!f) continue;
      char line[512];
      while (fgets(line, sizeof(line), f)) {
        const char* hit = strstr(line, "/dev/shm/xenia_memory_");
        if (!hit) continue;
        std::string name(hit);
        while (!name.empty() && (name.back() == '\n' || name.back() == ' ')) name.pop_back();
        const std::string deleted = " (deleted)";
        if (name.size() > deleted.size() &&
            name.compare(name.size() - deleted.size(), deleted.size(), deleted) == 0) {
          name.resize(name.size() - deleted.size());
        }
        live.insert(name);
      }
      fclose(f);
    }
    closedir(proc);
  }

  const auto now = std::chrono::system_clock::now();
  int removed = 0;
  for (struct dirent* ent = readdir(shm); ent; ent = readdir(shm)) {
    if (strncmp(ent->d_name, "xenia_memory_", 13) != 0) continue;
    char path[320];
    snprintf(path, sizeof(path), "/dev/shm/%s", ent->d_name);
    if (live.count(path) != 0) continue;  // owned by a running game
    struct stat st{};
    if (stat(path, &st) != 0) continue;
    const auto mtime = std::chrono::system_clock::from_time_t(st.st_mtime);
    if (now - mtime < std::chrono::seconds(delay_seconds)) continue;
    if (unlink(path) == 0) ++removed;
  }
  closedir(shm);
  if (removed > 0) {
    printf("[THAW-STABILITY] reclaimed %d stale guest-memory file(s) from /dev/shm\n", removed);
  }
}

// Close path for a frozen guest, registered by the app. Returns false when no
// window is available (e.g. tool/headless modes).
static std::atomic<bool (*)()> g_close_window_fn(nullptr);

static bool ThawCloseWindow() {
  auto fn = g_close_window_fn.load();
  return fn != nullptr && fn();
}

// Reads utime+stime (clock ticks) of task `tid` from /proc.
static bool ThawReadThreadCpuTicks(int tid, uint64_t* out) {
  char path[64];
  snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
  FILE* f = fopen(path, "r");
  if (!f) return false;
  char buf[1024];
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  if (n == 0) return false;
  buf[n] = '\0';
  // Skip "pid (comm) " where comm may contain spaces/parentheses.
  const char* rp = strrchr(buf, ')');
  if (!rp) return false;
  const char* p = rp + 2;
  // Fields after comm: state (3) ... utime is field 14, stime 15.
  int field = 3;
  unsigned long long utime = 0, stime = 0;
  while (*p) {
    while (*p == ' ') ++p;
    if (!*p) break;
    if (field == 14 || field == 15) {
      unsigned long long v = strtoull(p, nullptr, 10);
      if (field == 14) {
        utime = v;
      } else {
        stime = v;
        break;
      }
    }
    while (*p && *p != ' ') ++p;
    ++field;
  }
  *out = utime + stime;
  return true;
}

// Finds the tid of the main guest (title entry-point) thread.
// The SDK names it "Main XThread (...)"; other tasks are "XThread...", "GPU ...",
// "Audio ..." etc. Falls back to -1 if the task is not found yet.
static int ThawFindMainGuestThreadTid() {
  static int cached = -1;
  if (cached > 0) return cached;
  DIR* dir = opendir("/proc/self/task");
  if (!dir) return -1;
  int found = -1;
  for (struct dirent* ent = readdir(dir); ent && found < 0; ent = readdir(dir)) {
    if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
    char path[96];
    snprintf(path, sizeof(path), "/proc/self/task/%s/comm", ent->d_name);
    FILE* f = fopen(path, "r");
    if (!f) continue;
    char comm[64] = {0};
    if (!fgets(comm, sizeof(comm), f)) comm[0] = '\0';
    fclose(f);
    if (strncmp(comm, "Main XThread", 12) == 0) found = atoi(ent->d_name);
  }
  closedir(dir);
  cached = found;
  return found;
}

// Watchdog for a wedged guest thread.
//
// When the guest main thread faults (an unhandled access violation) it is
// re-executed at the same guest instruction; if the fault is permanent the whole
// game freezes with that thread spinning inside the exception handler (no
// frames, no input, no save) and the only way out is killing the process, which
// leaves a half-written save behind.
//
// The watchdog runs on the host main (presentation) thread. It samples the main
// guest thread's on-CPU time through /proc/self/task/<tid>/stat: a healthy game
// advances that time constantly, a frozen guest thread does not. Once it has
// been frozen for long enough the title is closed through the normal window
// close path, so the save layer finishes and the last valid save is kept.
static void ThawWatchdogTick() {
  using namespace std::chrono;
  static steady_clock::time_point last_sample{};
  static int last_tid = 0;
  static uint64_t last_cpu = 0;
  static int frozen_samples = 0;
  static bool fired = false;
  if (fired) return;

  const auto now = steady_clock::now();
  if (last_sample.time_since_epoch().count() != 0 && now - last_sample < seconds(1)) return;
  last_sample = now;

  const int tid = ThawFindMainGuestThreadTid();
  if (tid < 0) return;
  uint64_t cpu = 0;
  if (!ThawReadThreadCpuTicks(tid, &cpu) || tid != last_tid) {
    last_tid = tid;
    last_cpu = cpu;
    frozen_samples = 0;
    return;
  }
  const bool advanced = cpu > last_cpu;
  last_cpu = cpu;
  if (advanced) {
    frozen_samples = 0;
    return;
  }
  if (++frozen_samples < 20) return;  // ~20 s with the guest main thread frozen
  fired = true;
  printf("[THAW-WATCHDOG] guest main thread (tid %d) has not executed for %d s; closing the "
         "title cleanly so the save layer can finish\n",
         tid, frozen_samples);
  // Close the window through the platform thread, exactly like Alt+F4: the app
  // shuts the title down in order and the save layer completes cleanly.
  if (ThawCloseWindow()) {
    printf("[THAW-WATCHDOG] close request posted\n");
  } else {
    // No host close path available (headless/tool mode). Terminating here would
    // leave a half-written package, so only the journal protects the save; log
    // loudly and stop the guest thread instead of exiting the process.
    printf("[THAW-WATCHDOG] WARNING: guest main thread frozen and no window to close; the "
           "journal will restore the last valid save on next start\n");
    fflush(stdout);
  }
}

// Parking for idle Neversoft job workers (otherwise they spin at 100% CPU).
void ThawWorkerIdlePause() {
  for (int i = 0; i < 32; ++i) {
    _mm_pause();
  }
  std::this_thread::sleep_for(std::chrono::microseconds(200));
}

// Frame clock published to the rest of the app.
//
// The VBlank value written back to the guest is what the engine uses as its
// time base. ReXGlue's own swap path already provides a presentation-locked
// counter; overwriting it with a count advanced by the wall clock *and* capped
// made the engine spin far ahead of the display (CPU-bound, ~2000 "fps" while
// the panel still received ~60), which is exactly what produced tearing and
// fps drops. The hook therefore does not touch the guest counter any more: it
// only *observes* the swaps to publish a real presented-frame counter for the
// HUD and for diagnostics.
std::atomic<uint64_t> g_frames_presented{0};
std::atomic<int64_t> g_last_present_ns{0};

// Logs the real presented-frame rate every 2 s (diagnostics / benchmarking).

// Frame diagnostics. The interesting question for a 30 fps scene is *why*:
//  - a large "present" time means the frame misses the 16.7 ms vsync deadline
//    and half-rate presentation halves the rate (a vsync cliff), or
//  - a ~33 ms frame interval with little present time means the game genuinely
//    needs that long to build the frame (CPU/engine bound).
namespace {
constexpr int kIntervalBuckets = 128;  // 1 ms buckets, up to 128 ms
std::atomic<uint32_t> g_interval_hist[kIntervalBuckets];
std::atomic<int64_t> g_interval_max_ns{0};
std::atomic<uint64_t> g_present_block_ns{0};
std::atomic<int64_t> g_prev_present_ns{0};
}  // namespace

extern "C" void ThawGetDrawStats(uint32_t* dpup, uint32_t* dv, uint32_t* dip, uint32_t* tex, uint32_t* stream);
extern "C" void ThawGetApiTimes(uint64_t* ns, uint32_t* calls);
extern "C" bool ThawApiTimingEnabled();
extern "C" void ThawGetE2d8ApiTimes(uint64_t* ns);

struct ThawSwapDiag {
  int64_t cpu_ns{0};
  int64_t post_fence_ns{0};
  int64_t present_ns{0};
};

#include "thaw_highpoly_probe.h"

namespace {
std::atomic<uint64_t> g_hp_prev_skin_ns{0};
std::atomic<uint64_t> g_hp_prev_skin_calls{0};
std::atomic<uint64_t> g_hp_window_skin_ns{0};
}  // namespace

void ThawLogPresentedFps(const ThawSwapDiag& sd) {
  if (!FLAGS_thaw_fps_log_storage_()) {
    return;
  }
  static int64_t last_report_ns = 0;
  static uint64_t last_frames = 0;

  const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch()).count();

  uint64_t cur_hp_ns = 0, cur_hp_calls = 0;
  extern void HighpolyProbe_GetSkinStats(uint64_t* total_skin_ns, uint64_t* total_calls);
  HighpolyProbe_GetSkinStats(&cur_hp_ns, &cur_hp_calls);
  const uint64_t prev_hp_ns = g_hp_prev_skin_ns.exchange(cur_hp_ns, std::memory_order_relaxed);
  const uint64_t prev_hp_calls = g_hp_prev_skin_calls.exchange(cur_hp_calls, std::memory_order_relaxed);
  const uint64_t frame_hp_ns = (cur_hp_ns >= prev_hp_ns) ? (cur_hp_ns - prev_hp_ns) : 0;
  const uint64_t frame_hp_calls = (cur_hp_calls >= prev_hp_calls) ? (cur_hp_calls - prev_hp_calls) : 0;
  g_hp_window_skin_ns.fetch_add(frame_hp_ns, std::memory_order_relaxed);

  // Record the interval between consecutive presented frames.
  const int64_t prev = g_prev_present_ns.exchange(now_ns, std::memory_order_relaxed);
  const uint64_t frames = g_frames_presented.load(std::memory_order_relaxed);
  if (prev != 0) {
    const int64_t interval_ns = now_ns - prev;
    const int64_t interval_ms = interval_ns / 1000000;
    const int bucket = int(std::min<int64_t>(interval_ms, kIntervalBuckets - 1));
    g_interval_hist[bucket].fetch_add(1, std::memory_order_relaxed);
    int64_t prev_max = g_interval_max_ns.load(std::memory_order_relaxed);
    while (interval_ns > prev_max &&
           !g_interval_max_ns.compare_exchange_weak(prev_max, interval_ns, std::memory_order_relaxed)) {
    }

    static uint32_t minor_spike_logs = 0;
    const bool major_spike = (frames >= 60 && interval_ns >= 50000000);
    const bool minor_spike =
        (!major_spike && frames >= 1000 && interval_ns >= 19000000 && minor_spike_logs < 200);
    if (major_spike || minor_spike) {
      if (minor_spike) ++minor_spike_logs;
      extern std::atomic<uint32_t> g_last_present_caller_lr;
      const uint64_t* b =
          g_frame_diag.bfe10_has_cur ? g_frame_diag.bfe10_cur_ns : g_frame_diag.bfe10_last_ns;
      const uint64_t* g =
          g_frame_diag.geom_has_cur ? g_frame_diag.geom_cur_ns : g_frame_diag.geom_last_ns;
      const uint64_t* e =
          g_frame_diag.e2d8_has_cur ? g_frame_diag.e2d8_cur_ns : g_frame_diag.e2d8_last_ns;
      const double cur_ren_pre_ms =
          (g_frame_diag.ren_enter_ns > 0 && now_ns > g_frame_diag.ren_enter_ns)
              ? double(now_ns - g_frame_diag.ren_enter_ns) / 1e6
              : 0.0;
      const std::string msg = fmt::format(
          "[THAW-SPIKE] f={} dt={:.2f}ms cpu={:.2f}ms wait={:.2f}ms(max={:.2f}ms,blk={},pr={}) "
          "ring={:.2f}ms(st={}) post={:.2f}ms pres={:.2f}ms | "
          "bfe=({:.2f},{:.2f},{:.2f},{:.2f},prev_r={:.2f},prev_cl={:.2f}) "
          "geom=({:.2f},{:.2f},{:.2f},{:.2f},{:.2f},s6={:.2f}) "
          "e2d8=(l1={:.2f},l2={:.2f},l3={:.2f}|tot={:.2f},fw={:.2f},ba={:.2f}) "
          "cur_ren_pre={:.2f}ms prev_ren=(tot={:.2f},pre={:.2f},64c0={:.2f},post={:.2f},vbl={:.2f},fw={:.2f}) "
          "ba={:.2f}ms/{} hp_skin={:.2f}ms/{} p21={:.2f}ms c2870={} lr=0x{:08X} plr=0x{:08X}",
          frames, double(interval_ns) / 1e6, double(sd.cpu_ns) / 1e6,
          double(g_frame_diag.fence_wait_ns) / 1e6, double(g_frame_diag.fence_max_wait_ns) / 1e6,
          g_frame_diag.fence_blocked, g_frame_diag.fence_probes,
          double(g_frame_diag.ring_wait_ns) / 1e6, g_frame_diag.ring_stalls,
          double(sd.post_fence_ns) / 1e6, double(sd.present_ns) / 1e6,
          double(b[1]) / 1e6, double(b[2]) / 1e6, double(b[3]) / 1e6, double(b[4]) / 1e6,
          double(g_frame_diag.bfe10_last_ns[5]) / 1e6, double(g_frame_diag.bfe10_last_ns[6]) / 1e6,
          double(g[1]) / 1e6, double(g[2]) / 1e6, double(g[3]) / 1e6, double(g[4]) / 1e6,
          double(g[5]) / 1e6, double(g[6]) / 1e6,
          double(e[1]) / 1e6, double(e[2]) / 1e6, double(e[3]) / 1e6,
          double(g_frame_diag.e2d8_total_ns) / 1e6, double(g_frame_diag.e2d8_fence_ns) / 1e6,
          double(g_frame_diag.e2d8_ba830_ns) / 1e6,
          cur_ren_pre_ms,
          double(g_frame_diag.last_ren_total_ns) / 1e6,
          double(g_frame_diag.last_ren_pre_swap_ns) / 1e6,
          double(g_frame_diag.last_ren_64c0_ns) / 1e6,
          double(g_frame_diag.last_ren_post_swap_ns) / 1e6,
          double(g_frame_diag.last_ren_vbl_ns) / 1e6,
          double(g_frame_diag.last_ren_fence_ns) / 1e6,
          double(g_frame_diag.ba830_ns) / 1e6, g_frame_diag.ba830_calls,
          double(frame_hp_ns) / 1e6, frame_hp_calls,
          double(g_frame_diag.p21_ns) / 1e6, g_frame_diag.c2870_calls,
          g_last_vdswap_lr.load(std::memory_order_relaxed),
          g_last_present_caller_lr.load(std::memory_order_relaxed));
      if (major_spike) {
        REXLOG_CAT_WARN(::rex::log::core(), "{}", msg);
      } else {
        REXLOG_CAT_INFO(::rex::log::core(), "{}", msg);
      }
    }
  }
  g_frame_diag.fence_wait_ns = 0;
  g_frame_diag.fence_max_wait_ns = 0;
  g_frame_diag.fence_probes = 0;
  g_frame_diag.fence_blocked = 0;
  g_frame_diag.ba830_ns = 0;
  g_frame_diag.ba830_calls = 0;
  g_frame_diag.p21_ns = 0;
  g_frame_diag.c2870_calls = 0;
  g_frame_diag.ring_stalls = 0;
  g_frame_diag.ring_wait_ns = 0;
  g_frame_diag.e2d8_total_ns = 0;
  g_frame_diag.e2d8_fence_ns = 0;
  g_frame_diag.e2d8_ba830_ns = 0;

  if (last_report_ns == 0) {
    last_report_ns = now_ns;
    last_frames = frames;
    return;
  }
  if (now_ns - last_report_ns < 2000000000LL) {
    return;
  }

  const uint64_t n = frames - last_frames;
  const double fps = double(n) * 1e9 / double(now_ns - last_report_ns);
  last_report_ns = now_ns;
  last_frames = frames;

  // Percentiles over the intervals collected during this window.
  uint32_t hist[kIntervalBuckets];
  uint64_t total = 0;
  for (int i = 0; i < kIntervalBuckets; ++i) {
    hist[i] = g_interval_hist[i].exchange(0, std::memory_order_relaxed);
    total += hist[i];
  }
  auto percentile_ms = [&](int p) -> double {
    if (total == 0) return 0.0;
    const uint64_t want = (total * uint64_t(p) + 99) / 100;
    uint64_t acc = 0;
    for (int i = 0; i < kIntervalBuckets; ++i) {
      acc += hist[i];
      if (acc >= want) return double(i);
    }
    return double(kIntervalBuckets - 1);
  };

  const double present_ms = n ? double(g_present_block_ns.exchange(0)) / 1e6 / double(n) : 0.0;
  const uint64_t fence_ns = g_fence_wait_ns.exchange(0, std::memory_order_relaxed);
  g_fence_calls.exchange(0, std::memory_order_relaxed);
  const double fence_per_frame_ms = n ? double(fence_ns) / 1e6 / double(n) : 0.0;
  const uint64_t probes = g_graph_stats.fence_probes.exchange(0, std::memory_order_relaxed);
  const double probes_per_frame = n ? double(probes) / double(n) : 0.0;
  const uint32_t cmin = g_gpu_counter_min.exchange(0xFFFFFFFFu, std::memory_order_relaxed);
  const uint32_t cmax = g_gpu_counter_max.exchange(0, std::memory_order_relaxed);
  extern std::atomic<uint64_t> g_accum_cpu_ns;
  extern std::atomic<uint64_t> g_accum_post_fence_ns;
  extern std::atomic<uint32_t> g_last_vdswap_lr;
  const double cpu_ms = n ? double(g_accum_cpu_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double post_fence_ms = n ? double(g_accum_post_fence_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const uint32_t swap_lr = g_last_vdswap_lr.load(std::memory_order_relaxed);
  extern std::atomic<uint32_t> g_last_present_caller_lr;
  extern std::atomic<uint64_t> g_vblank_wait_calls;
  extern std::atomic<uint64_t> g_sub_820C2870_calls;
  extern std::atomic<uint64_t> g_sub_820C2870_r3_1;
  const uint32_t present_lr = g_last_present_caller_lr.load(std::memory_order_relaxed);
  const uint64_t vblank_waits = g_vblank_wait_calls.exchange(0, std::memory_order_relaxed);
  const uint64_t c2870_calls = g_sub_820C2870_calls.exchange(0, std::memory_order_relaxed);
  const uint64_t c2870_r3_1 = g_sub_820C2870_r3_1.exchange(0, std::memory_order_relaxed);
  const double max_ms = double(g_interval_max_ns.exchange(0, std::memory_order_relaxed)) / 1e6;
  uint32_t d_dpup = 0, d_dv = 0, d_dip = 0, d_tex = 0, d_stream = 0;
  ThawGetDrawStats(&d_dpup, &d_dv, &d_dip, &d_tex, &d_stream);
  extern std::atomic<uint64_t> g_world_draw_calls;
  const uint64_t wdraws_pf = n ? g_world_draw_calls.exchange(0, std::memory_order_relaxed) / n : 0;
  const uint64_t dip_pf = n ? d_dip / n : 0;
  const uint64_t dv_pf = n ? d_dv / n : 0;
  const uint64_t dpup_pf = n ? d_dpup / n : 0;
  const uint64_t stream_pf = n ? d_stream / n : 0;
  const std::string active_zone = GetActiveZoneSnapshot();
  REXLOG_CAT_WARN(::rex::log::core(),
                  "[THAW-FPS] {:5.1f} fps  frame p50={:.1f}ms p99={:.1f}ms max={:.1f}ms  cpu={:.2f}ms  gpu-wait={:.2f}ms  "
                  "post-wait={:.2f}ms  present={:.2f}ms  probes={:.0f}  lr=0x{:08X}  present_lr=0x{:08X}  vblanks={}  c2870={}/{}  zone={}  wdraws={}  dip={}",
                  fps, percentile_ms(50), percentile_ms(99), max_ms, cpu_ms, fence_per_frame_ms,
                  post_fence_ms, present_ms, probes_per_frame, swap_lr, present_lr, vblank_waits, c2870_r3_1, c2870_calls,
                  active_zone, wdraws_pf, dip_pf);
  const double t0_1 = n ? double(g_bfe10_t0_1.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double t1_2 = n ? double(g_bfe10_t1_2.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double t2_3 = n ? double(g_bfe10_t2_3.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double t3_4 = n ? double(g_bfe10_t3_4.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double t4_5 = n ? double(g_bfe10_t4_5.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double t5_6 = n ? double(g_bfe10_t5_6.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  REXLOG_CAT_INFO(::rex::log::core(),
                  "[THAW-BFE10] script={:.2f}ms task={:.2f}ms geom={:.2f}ms cam={:.2f}ms render={:.2f}ms clamp={:.2f}ms (total={:.2f}ms)",
                  t0_1, t1_2, t2_3, t3_4, t4_5, t5_6, t0_1 + t1_2 + t2_3 + t3_4 + t4_5 + t5_6);
  const double g1 = n ? double(g_geom_step[1].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double g2 = n ? double(g_geom_step[2].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double g3 = n ? double(g_geom_step[3].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double g4 = n ? double(g_geom_step[4].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double g5 = n ? double(g_geom_step[5].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double g6 = n ? double(g_geom_step[6].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  REXLOG_CAT_INFO(::rex::log::core(),
                  "[THAW-GEOM] s1=0x8216FF90:{:.2f}ms s2=0x82172078:{:.2f}ms s3=0x82173FA8:{:.2f}ms s4=0x82171B40:{:.2f}ms s5=0x8215DD38:{:.2f}ms s6=0x8218E2D8:{:.2f}ms",
                  g1, g2, g3, g4, g5, g6);
  const double e1 = n ? double(g_e2d8_sec[1].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double e2 = n ? double(g_e2d8_sec[2].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double e3 = n ? double(g_e2d8_sec[3].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  REXLOG_CAT_INFO(::rex::log::core(),
                  "[THAW-E2D8] loop1={:.2f}ms loop2={:.2f}ms loop3={:.2f}ms (total={:.2f}ms)",
                  e1, e2, e3, e1 + e2 + e3);
  extern std::atomic<uint64_t> g_dff0_calls;
  extern std::atomic<uint64_t> g_dff0_time_ns[32];
  extern std::atomic<uint64_t> g_ba830_calls;
  extern std::atomic<uint64_t> g_ba830_time_ns;
  const double p11 = n ? double(g_dff0_time_ns[11].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double p21 = n ? double(g_dff0_time_ns[21].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double p6  = n ? double(g_dff0_time_ns[6].exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const uint64_t ba_calls = n ? g_ba830_calls.exchange(0, std::memory_order_relaxed) / n : 0;
  const double ba_time = n ? double(g_ba830_time_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  extern std::atomic<uint64_t> g_ring_alloc_calls;
  extern std::atomic<uint64_t> g_ring_alloc_dwords;
  extern std::atomic<uint64_t> g_ring_alloc_stalls;
  extern std::atomic<uint64_t> g_ring_alloc_time_ns;
  const uint64_t r_calls = n ? g_ring_alloc_calls.exchange(0, std::memory_order_relaxed) / n : 0;
  const uint64_t r_dwords = n ? g_ring_alloc_dwords.exchange(0, std::memory_order_relaxed) / n : 0;
  const uint64_t r_stalls = n ? g_ring_alloc_stalls.exchange(0, std::memory_order_relaxed) / n : 0;
  const double r_time = n ? double(g_ring_alloc_time_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  REXLOG_CAT_INFO(::rex::log::core(),
                  "[THAW-MESH] pass11={:.2f}ms pass21={:.2f}ms pass6={:.2f}ms ba830={}/frame ({:.2f}ms) dip={} dv={} dpup={} stream={}",
                  p11, p21, p6, ba_calls, ba_time, dip_pf, dv_pf, dpup_pf, stream_pf);
  REXLOG_CAT_INFO(::rex::log::core(),
                  "[THAW-RING] alloc_calls={} alloc_kb={} stalls={}/frame wait_time={:.2f}ms",
                  r_calls, (r_dwords * 4) / 1024, r_stalls, r_time);
  // Per-D3D9-entry-point wall clock. This is where a heavy guest frame goes
  // before the command processor ever sees a packet.
  uint64_t api_ns[8] = {};
  uint32_t api_calls[8] = {};
  ThawGetApiTimes(api_ns, api_calls);
  REXLOG_CAT_INFO(::rex::log::core(),
                  "[THAW-API] stream={:.2f}ms/{} dip={:.2f}ms/{} dpup={:.2f}ms/{} "
                  "idx={:.2f}ms/{} tex={:.2f}ms/{} rt={:.2f}ms/{} decl={:.2f}ms/{} "
                  "ring={:.2f}ms/{}",
                  double(api_ns[0]) / 1e6 / double(n), api_calls[0] / n,
                  double(api_ns[1]) / 1e6 / double(n), api_calls[1] / n,
                  double(api_ns[2]) / 1e6 / double(n), api_calls[2] / n,
                  double(api_ns[3]) / 1e6 / double(n), api_calls[3] / n,
                  double(api_ns[4]) / 1e6 / double(n), api_calls[4] / n,
                  double(api_ns[5]) / 1e6 / double(n), api_calls[5] / n,
                  double(api_ns[6]) / 1e6 / double(n), api_calls[6] / n,
                  double(api_ns[7]) / 1e6 / double(n), api_calls[7] / n);

  uint64_t e2d8_api_ns[9] = {};
  ThawGetE2d8ApiTimes(e2d8_api_ns);
  const double e2_tot = n ? double(g_e2d8_total_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double e2_fw = n ? double(g_e2d8_fence_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const uint64_t e2_fcalls = n ? g_e2d8_fence_calls.exchange(0, std::memory_order_relaxed) / n : 0;
  const uint64_t e2_fblk = n ? g_e2d8_fence_blocked.exchange(0, std::memory_order_relaxed) / n : 0;
  const double e2_ra = n ? double(g_e2d8_ring_alloc_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const uint64_t e2_rstl = g_e2d8_ring_stalls.exchange(0, std::memory_order_relaxed);
  const double e2_vbl = n ? double(g_e2d8_vbl_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double e2_ba = n ? double(g_e2d8_ba830_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double e2_skin = n ? double(g_hp_window_skin_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double e2_rw = n ? double(e2d8_api_ns[7]) / 1e6 / double(n) : 0.0;
  const double e2_res = n ? double(e2d8_api_ns[8]) / 1e6 / double(n) : 0.0;
  const double e2_d3d =
      n ? double(e2d8_api_ns[0] + e2d8_api_ns[1] + e2d8_api_ns[2] + e2d8_api_ns[3] +
                 e2d8_api_ns[4] + e2d8_api_ns[5] + e2d8_api_ns[6]) /
              1e6 / double(n)
        : 0.0;
  const double e2_wait_sum = e2_fw + e2_ra + e2_rw + e2_res + e2_vbl;
  const double e2_resid = std::max(0.0, e2_tot - e2_wait_sum - e2_d3d - e2_skin);
  REXLOG_CAT_INFO(
      ::rex::log::core(),
      "[THAW-E2D8-DETAIL] total={:.2f}ms waits(fence={:.2f}ms[{}/{}],ring_alloc={:.2f}ms[stl={}],ring_wr={:.2f}ms,resolve={:.2f}ms,vbl={:.2f}ms) "
      "| work(ba830={:.2f}ms,hp_skin={:.2f}ms,d3d_api={:.2f}ms,ppc_resid={:.2f}ms) api_timed={}",
      e2_tot, e2_fw, e2_fblk, e2_fcalls, e2_ra, e2_rstl, e2_rw, e2_res, e2_vbl,
      e2_ba, e2_skin, e2_d3d, e2_resid, ThawApiTimingEnabled() ? 1 : 0);

  const double r_tot = n ? double(g_ren_total_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double r_pre = n ? double(g_ren_pre_swap_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double r_64 = n ? double(g_ren_64c0_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double r_swap = n ? double(g_ren_vdswap_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double r_post = n ? double(g_ren_post_swap_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double r_vbl = n ? double(g_ren_vbl_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  const double r_fw = n ? double(g_ren_fence_ns.exchange(0, std::memory_order_relaxed)) / 1e6 / double(n) : 0.0;
  REXLOG_CAT_INFO(
      ::rex::log::core(),
      "[THAW-RENDER-DETAIL] total={:.2f}ms pre_swap={:.2f}ms wrap_64c0={:.2f}ms vdswap={:.2f}ms post_swap={:.2f}ms vbl={:.2f}ms fence={:.2f}ms",
      r_tot, r_pre, r_64, r_swap, r_post, r_vbl, r_fw);
}

void ThawGetFrameClock(uint64_t* frames_presented, int64_t* last_present_ns) {
  if (frames_presented) *frames_presented = g_frames_presented.load();
  if (last_present_ns) *last_present_ns = g_last_present_ns.load();
}

extern void HighpolyProbe_OnFrame(PPCContext& ctx, uint8_t* base);
extern "C" void ThawEndNative2DFrame();
void ThawHook_VdSwap(PPCContext& ctx, uint8_t* base) {
  ThawEndNative2DFrame();
  HighpolyProbe_OnFrame(ctx, base);
  ThawProbe_OnFrame(ctx, base);
  g_last_vdswap_lr.store(uint32_t(ctx.lr), std::memory_order_relaxed);

  // Sync THAW's internal NTSC/PAL VBlank Hz globals so physics, timers, and
  // animations run at exact 1x real-time speed at 30 / 60 / 90 / 120 / 144 FPS.
  //   0x825224DC (0x82520000 + 9436): uint32_t g_vblank_hz (default 60)
  //   0x825225B0 (0x82520000 + 9648): float    g_vblank_hz_float (default 60.0f)
  if (base) {
    constexpr uint32_t kGuestVblankHzInt = 0x825224DCu;
    constexpr uint32_t kGuestVblankHzFlt = 0x825225B0u;
    uint32_t cur_hz_be = 0;
    std::memcpy(&cur_hz_be, base + kGuestVblankHzInt, 4);
    const uint32_t cur_hz = __builtin_bswap32(cur_hz_be);
    if (cur_hz >= 20u && cur_hz <= 360u) {
      const int target_fps = rex::cvar::Query<int32_t>("gpu_target_fps");
      uint32_t desired_hz = 60u;
      float desired_hz_f = 60.0f;
      if (target_fps > 0) {
        desired_hz = uint32_t(std::clamp(target_fps, 20, 360));
        desired_hz_f = float(desired_hz);
      } else {
        // Unlocked mode: track smoothed real frame rate so physics stays ~1x.
        static float s_ema_fps = 60.0f;
        const int64_t prev_end = g_vdswap_end_ns.load(std::memory_order_relaxed);
        const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count();
        if (prev_end > 0 && now_ns > prev_end) {
          const float inst_fps =
              std::clamp(1e9f / float(now_ns - prev_end), 30.0f, 360.0f);
          s_ema_fps = s_ema_fps * 0.70f + inst_fps * 0.30f;
        }
        desired_hz_f = std::clamp(s_ema_fps, 30.0f, 360.0f);
        desired_hz = uint32_t(desired_hz_f + 0.5f);
      }
      if (cur_hz != desired_hz || target_fps == 0) {
        const uint32_t new_hz_be = __builtin_bswap32(desired_hz);
        uint32_t flt_bits = 0;
        std::memcpy(&flt_bits, &desired_hz_f, 4);
        const uint32_t new_flt_be = __builtin_bswap32(flt_bits);
        std::memcpy(base + kGuestVblankHzInt, &new_hz_be, 4);
        std::memcpy(base + kGuestVblankHzFlt, &new_flt_be, 4);
      }
    }
  }
  // Drain requests published by the settings UI before presenting.
  if (ThawAppStateInstance().pending_save_repair.exchange(false)) {
    thaw_save::RepairAbandonedSaves();
  }
  const int64_t present_begin_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count();
  if (g_thaw_render_depth > 0 && g_frame_diag.ren_swap_begin_ns == 0) {
    g_frame_diag.ren_swap_begin_ns = present_begin_ns;
  }

  const int64_t prev_vdswap_end = g_vdswap_end_ns.load(std::memory_order_relaxed);
  const int64_t first_fence = g_first_fence_start_ns.load(std::memory_order_relaxed);
  const int64_t last_fence = g_last_fence_end_ns.load(std::memory_order_relaxed);
  if (last_fence > 0 && present_begin_ns > last_fence) {
    g_accum_post_fence_ns.fetch_add(uint64_t(present_begin_ns - last_fence), std::memory_order_relaxed);
  }
  if (first_fence == 0 && prev_vdswap_end > 0 && present_begin_ns > prev_vdswap_end) {
    g_accum_cpu_ns.fetch_add(uint64_t(present_begin_ns - prev_vdswap_end), std::memory_order_relaxed);
  }

  __imp__VdSwap(ctx, base);
  const int64_t present_end_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count();
  g_vdswap_end_ns.store(present_end_ns, std::memory_order_relaxed);
  if (g_thaw_render_depth > 0) {
    g_frame_diag.ren_swap_end_ns = present_end_ns;
    const uint64_t swap_dt = present_end_ns > present_begin_ns ? uint64_t(present_end_ns - present_begin_ns) : 0;
    g_frame_diag.ren_cur_vdswap_ns += swap_dt;
    g_ren_vdswap_ns.fetch_add(swap_dt, std::memory_order_relaxed);
  }
  g_first_fence_start_ns.store(0, std::memory_order_relaxed);
  g_last_fence_end_ns.store(0, std::memory_order_relaxed);

  ThawSwapDiag sd;
  if (prev_vdswap_end > 0) {
    if (first_fence > prev_vdswap_end) {
      sd.cpu_ns = first_fence - prev_vdswap_end;
    } else if (present_begin_ns > prev_vdswap_end) {
      sd.cpu_ns = present_begin_ns - prev_vdswap_end;
    }
  }
  if (last_fence > 0 && present_begin_ns > last_fence) {
    sd.post_fence_ns = present_begin_ns - last_fence;
  }
  sd.present_ns = present_end_ns - present_begin_ns;

  if (FLAGS_thaw_fps_log_storage_()) {
    g_present_block_ns.fetch_add(uint64_t(sd.present_ns),
                                 std::memory_order_relaxed);
  }

  g_frames_presented.fetch_add(1, std::memory_order_relaxed);
  thaw::detector::OnPresent(g_frames_presented.load(std::memory_order_relaxed),
                            thaw::highpoly::GetLastStagedSlot());
  ThawLogPresentedFps(sd);
  g_last_present_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count(),
                          std::memory_order_relaxed);

  // Cheap housekeeping every few frames (repairs abandoned saves in place).
  static uint32_t tick = 0;
  if ((++tick & 7) == 0) {
    thaw_save::PollMaintenance();
  }
  ThawWatchdogTick();
}



void ThawSetWatchdogCloseHandler(bool (*fn)()) {
  g_close_window_fn.store(fn);
}

void ThawReclaimStaleSharedMemoryNow(int delay_seconds) {
  ThawReclaimStaleSharedMemory(delay_seconds);
}

void ThawGetGraphStats(uint64_t* fence_probes, uint64_t* fence_blocked, uint64_t* fences_flushed,
                       uint64_t* soft_skips) {
  if (fence_probes) *fence_probes = g_graph_stats.fence_probes.load();
  if (fence_blocked) *fence_blocked = g_graph_stats.fence_blocked.load();
  if (fences_flushed) *fences_flushed = g_graph_stats.fences_flushed.load();
  if (soft_skips) *soft_skips = g_graph_stats.soft_skips.load();
}

extern "C" {
void ThawGetDrawStats(uint32_t* dpup, uint32_t* dv, uint32_t* dip, uint32_t* tex, uint32_t* stream);
void __imp__sub_820C2870(PPCContext& ctx, uint8_t* base);
void __imp__sub_820C28B0(PPCContext& ctx, uint8_t* base);
void __imp__sub_822D8BC8(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E64C0(PPCContext& ctx, uint8_t* base);
void sub_820C6160(PPCContext& ctx, uint8_t* base);
void sub_820C25F0(PPCContext& ctx, uint8_t* base);
}

std::atomic<uint32_t> g_last_present_caller_lr{0};
std::atomic<uint64_t> g_vblank_wait_calls{0};
std::atomic<uint64_t> g_vblank_wait_ns{0};
std::atomic<uint64_t> g_sub_820C2870_calls{0};
std::atomic<uint64_t> g_sub_820C2870_r3_1{0};

extern "C" void sub_822E64C0(PPCContext& ctx, uint8_t* base) {
  g_last_present_caller_lr.store(uint32_t(ctx.lr), std::memory_order_relaxed);
  const auto t0 = std::chrono::steady_clock::now();
  __imp__sub_822E64C0(ctx, base);
  if (g_thaw_render_depth > 0) {
    const uint64_t dt = uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    g_frame_diag.ren_cur_64c0_ns += dt;
    g_ren_64c0_ns.fetch_add(dt, std::memory_order_relaxed);
  }
}

extern "C" void sub_822D8BC8(PPCContext& ctx, uint8_t* base) {
  const auto t0 = std::chrono::steady_clock::now();
  g_vblank_wait_calls.fetch_add(1, std::memory_order_relaxed);
  __imp__sub_822D8BC8(ctx, base);
  const auto t1 = std::chrono::steady_clock::now();
  const uint64_t dt = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
  g_vblank_wait_ns.fetch_add(dt, std::memory_order_relaxed);
  if (g_thaw_e2d8_depth > 0) {
    g_e2d8_vbl_ns.fetch_add(dt, std::memory_order_relaxed);
  }
  if (g_thaw_render_depth > 0) {
    g_ren_vbl_ns.fetch_add(dt, std::memory_order_relaxed);
    g_frame_diag.ren_cur_vbl_ns += dt;
  }
}

// NOTE: sub_820C2870 (IsCutsceneStreamReady) and sub_820C28B0
// (StartPreloadedCutsceneStream) are cutscene audio preload/start functions,
// NOT a 60 FPS gameplay throttle. Overriding them skipped loading default
// cutscene volume (f1 = *(r10+8) when f1 < 0) and bypassed pre-buffer checks,
// which muted all 30 mocap cinematic cutscenes (ho_1a, bh_4, etc.).
extern "C" void sub_820C2870(PPCContext& ctx, uint8_t* base) {
  g_sub_820C2870_calls.fetch_add(1, std::memory_order_relaxed);
  ++g_frame_diag.c2870_calls;
  __imp__sub_820C2870(ctx, base);
  if (ctx.r3.u32 == 1) {
    g_sub_820C2870_r3_1.fetch_add(1, std::memory_order_relaxed);
  }
}

extern "C" void sub_820C28B0(PPCContext& ctx, uint8_t* base) {
  __imp__sub_820C28B0(ctx, base);
}

extern "C" {
void __imp__sub_8218DFF0(PPCContext& ctx, uint8_t* base);
void __imp__sub_821BA830(PPCContext& ctx, uint8_t* base);
void __imp__sub_821BBAF0(PPCContext& ctx, uint8_t* base);
void __imp__sub_8218E2D8(PPCContext& ctx, uint8_t* base);
void __imp__sub_8218CCC8(PPCContext& ctx, uint8_t* base);
void ThawGetActiveProjectionOverrides(float* out_aspect, float* out_fov_deg);
}

// Hook THAW's frustum builder (sub_821BBAF0) which writes [s_x, s_y, c_x, c_y] to
// 0x825D72AC..0x825D72B8. Widening these 4 floats right after the game computes them
// fixes CPU frustum culling for ALL world geometry, NPCs, movable objects, and particles
// in ultrawide (> 16:9) or high FOV (> 60 deg).
extern "C" void sub_821BBAF0(PPCContext& ctx, uint8_t* base) {
  __imp__sub_821BBAF0(ctx, base);
  if (!base) return;
  float native_aspect = 0.0f, native_fov_deg = 60.0f;
  ThawGetActiveProjectionOverrides(&native_aspect, &native_fov_deg);
  if (native_aspect <= 1.78f && native_fov_deg <= 60.5f) return;

  constexpr uint32_t kFrustumBase = 0x825D72ACu;  // [s_x, s_y, c_x, c_y]
  auto read_be_f32 = [base](uint32_t addr) -> float {
    uint32_t raw_be = 0;
    std::memcpy(&raw_be, base + addr, 4);
    const uint32_t h = __builtin_bswap32(raw_be);
    float f = 0.0f;
    std::memcpy(&f, &h, 4);
    return f;
  };
  auto write_be_f32 = [base](uint32_t addr, float f) {
    uint32_t h = 0;
    std::memcpy(&h, &f, 4);
    const uint32_t be = __builtin_bswap32(h);
    std::memcpy(base + addr, &be, 4);
  };
  const float sx = read_be_f32(kFrustumBase + 0u);
  const float sy = read_be_f32(kFrustumBase + 4u);
  const float cx = read_be_f32(kFrustumBase + 8u);
  const float cy = read_be_f32(kFrustumBase + 12u);
  if (sx > 0.05f && sx < 0.999f && cx > 0.05f && cx < 0.999f &&
      sy > 0.05f && sy < 0.999f && cy > 0.05f && cy < 0.999f) {
    const float game_tan_x = sx / cx;
    const float game_tan_y = sy / cy;
    const float game_aspect = (game_tan_y > 1e-4f) ? (game_tan_x / game_tan_y) : (16.0f / 9.0f);
    const float fov_scale = (native_fov_deg > 60.0f)
                                ? (std::tan(native_fov_deg * 0.5f * 3.14159265f / 180.0f) /
                                   std::tan(60.0f * 0.5f * 3.14159265f / 180.0f))
                                : 1.0f;
    const float target_aspect = std::max(game_aspect, native_aspect);
    const float new_tan_y = std::min(11.4f, game_tan_y * std::max(1.0f, fov_scale) * 1.08f);
    const float new_tan_x = std::min(11.4f, std::max(game_tan_x, new_tan_y * target_aspect) * 1.08f);
    const float inv_lx = 1.0f / std::sqrt(1.0f + new_tan_x * new_tan_x);
    const float inv_ly = 1.0f / std::sqrt(1.0f + new_tan_y * new_tan_y);
    write_be_f32(kFrustumBase + 0u, new_tan_x * inv_lx);
    write_be_f32(kFrustumBase + 4u, new_tan_y * inv_ly);
    write_be_f32(kFrustumBase + 8u, inv_lx);
    write_be_f32(kFrustumBase + 12u, inv_ly);
  }
}

std::atomic<uint64_t> g_dff0_calls{0};
std::atomic<uint64_t> g_dff0_time_ns[32]{0};
std::atomic<uint64_t> g_ba830_calls{0};
std::atomic<uint64_t> g_ba830_time_ns{0};

extern "C" void sub_8218DFF0(PPCContext& ctx, uint8_t* base) {
  const auto t0 = std::chrono::steady_clock::now();
  const uint32_t pass = uint32_t(ctx.r6.u32) & 31;
  g_dff0_calls.fetch_add(1, std::memory_order_relaxed);
  __imp__sub_8218DFF0(ctx, base);
  const auto t1 = std::chrono::steady_clock::now();
  const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
  g_dff0_time_ns[pass].fetch_add(ns, std::memory_order_relaxed);
  if (pass == 21) {
    g_frame_diag.p21_ns += ns;
  }
}

#include "thaw_highpoly_probe.h"

extern "C" void sub_821BA830(PPCContext& ctx, uint8_t* base) {
  const auto t0 = std::chrono::steady_clock::now();
  g_ba830_calls.fetch_add(1, std::memory_order_relaxed);
  ++g_frame_diag.ba830_calls;

  static std::atomic<uint32_t> s_ba_log{0};
  if (s_ba_log.fetch_add(1, std::memory_order_relaxed) < 20) {
    REXLOG_CAT_INFO(::rex::log::core(), "[BA830-ENTRY] mesh={:#010x} flags={:#010x} bones_ctx={:#010x} lr={:#010x}",
                    (uint32_t)ctx.r3.u32, (uint32_t)ctx.r4.u32, (uint32_t)ctx.r6.u32, (uint32_t)ctx.lr);
  }

  g_in_character_mesh = true;
  __imp__sub_821BA830(ctx, base);
  g_in_character_mesh = false;

  const auto t1 = std::chrono::steady_clock::now();
  const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
  g_ba830_time_ns.fetch_add(ns, std::memory_order_relaxed);
  g_frame_diag.ba830_ns += ns;
  if (g_thaw_e2d8_depth > 0) {
    g_e2d8_ba830_ns.fetch_add(ns, std::memory_order_relaxed);
    g_frame_diag.e2d8_ba830_ns += ns;
  }
}

extern "C" void sub_8218E2D8(PPCContext& ctx, uint8_t* base) {
  const auto t0 = std::chrono::steady_clock::now();
  ++g_thaw_e2d8_depth;
  __imp__sub_8218E2D8(ctx, base);
  --g_thaw_e2d8_depth;
  const uint64_t ns = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  g_e2d8_total_ns.fetch_add(ns, std::memory_order_relaxed);
  g_frame_diag.e2d8_total_ns += ns;
}

extern "C" void sub_8218CCC8(PPCContext& ctx, uint8_t* base) {
  const bool top = (g_thaw_render_depth == 0);
  const int64_t enter_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
  if (top) {
    g_frame_diag.ren_enter_ns = enter_ns;
    g_frame_diag.ren_swap_begin_ns = 0;
    g_frame_diag.ren_swap_end_ns = 0;
    g_frame_diag.ren_cur_64c0_ns = 0;
    g_frame_diag.ren_cur_vdswap_ns = 0;
    g_frame_diag.ren_cur_vbl_ns = 0;
    g_frame_diag.ren_cur_fence_ns = 0;
  }
  ++g_thaw_render_depth;
  __imp__sub_8218CCC8(ctx, base);
  --g_thaw_render_depth;
  if (top) {
    const int64_t exit_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
    const uint64_t total_ns = exit_ns > enter_ns ? uint64_t(exit_ns - enter_ns) : 0;
    const uint64_t pre_ns = (g_frame_diag.ren_swap_begin_ns > enter_ns)
                                ? uint64_t(g_frame_diag.ren_swap_begin_ns - enter_ns)
                                : total_ns;
    const uint64_t post_ns = (g_frame_diag.ren_swap_end_ns > 0 && exit_ns > g_frame_diag.ren_swap_end_ns)
                                 ? uint64_t(exit_ns - g_frame_diag.ren_swap_end_ns)
                                 : 0;
    g_ren_total_ns.fetch_add(total_ns, std::memory_order_relaxed);
    g_ren_pre_swap_ns.fetch_add(pre_ns, std::memory_order_relaxed);
    g_ren_post_swap_ns.fetch_add(post_ns, std::memory_order_relaxed);
    g_frame_diag.last_ren_total_ns = total_ns;
    g_frame_diag.last_ren_pre_swap_ns = pre_ns;
    g_frame_diag.last_ren_64c0_ns = g_frame_diag.ren_cur_64c0_ns;
    g_frame_diag.last_ren_vdswap_ns = g_frame_diag.ren_cur_vdswap_ns;
    g_frame_diag.last_ren_post_swap_ns = post_ns;
    g_frame_diag.last_ren_vbl_ns = g_frame_diag.ren_cur_vbl_ns;
    g_frame_diag.last_ren_fence_ns = g_frame_diag.ren_cur_fence_ns;
  }
}

extern "C" {
void __imp__sub_822EA450(PPCContext& ctx, uint8_t* base);
}

std::atomic<uint64_t> g_ring_alloc_calls{0};
std::atomic<uint64_t> g_ring_alloc_dwords{0};
std::atomic<uint64_t> g_ring_alloc_stalls{0};
std::atomic<uint64_t> g_ring_alloc_time_ns{0};

extern "C" void sub_822EA450(PPCContext& ctx, uint8_t* base) {
  const auto t0 = std::chrono::steady_clock::now();
  const uint32_t dwords = ctx.r5.u32;
  g_ring_alloc_calls.fetch_add(1, std::memory_order_relaxed);
  g_ring_alloc_dwords.fetch_add(dwords, std::memory_order_relaxed);
  __imp__sub_822EA450(ctx, base);
  const auto t1 = std::chrono::steady_clock::now();
  const uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
  g_ring_alloc_time_ns.fetch_add(ns, std::memory_order_relaxed);
  g_frame_diag.ring_wait_ns += ns;
  if (g_thaw_e2d8_depth > 0) {
    g_e2d8_ring_alloc_ns.fetch_add(ns, std::memory_order_relaxed);
  }
  if (ns > 100000) {
    g_ring_alloc_stalls.fetch_add(1, std::memory_order_relaxed);
    ++g_frame_diag.ring_stalls;
    if (g_thaw_e2d8_depth > 0) {
      g_e2d8_ring_stalls.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

extern "C" {
void __imp__sub_821B5488(PPCContext& ctx, uint8_t* base);
}

std::atomic<uint64_t> g_world_draw_calls{0};

extern bool HighpolyProbe_TryHandleWorldChunk(PPCContext& ctx, uint8_t* base);

extern "C" void sub_821B5488(PPCContext& ctx, uint8_t* base) {
  g_world_draw_calls.fetch_add(1, std::memory_order_relaxed);
  if (HighpolyProbe_TryHandleWorldChunk(ctx, base)) return;
  __imp__sub_821B5488(ctx, base);
}
