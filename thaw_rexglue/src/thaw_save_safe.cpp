// THAW save-safety layer - implementation. See thaw_save_safe.h for the design.

#include "thaw_save_safe.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include <rex/logging.h>

#include <sys/stat.h>
#include <unistd.h>

namespace thaw_save {
namespace {

using namespace std::chrono;

#define THAWSAVE_INFO(...) REXLOG_CAT_INFO(::rex::log::krnl(), "[THAW-SAVE] " __VA_ARGS__)
#define THAWSAVE_WARN(...) REXLOG_CAT_WARN(::rex::log::krnl(), "[THAW-SAVE] " __VA_ARGS__)
#define THAWSAVE_ERROR(...) REXLOG_CAT_ERROR(::rex::log::krnl(), "[THAW-SAVE] " __VA_ARGS__)

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

// Title id of the USA/EU release (save_root() layout).
constexpr const char* kTitleUserId = "415607D4";
// Content user index used by the default gamer profile.
constexpr const char* kUserIndex = "00000001";
// Smallest file that can hold an STFS header.
constexpr uintmax_t kStfsHeaderSize = 0x1000;
// A package that stays invalid this long after its writer vanished is treated
// as an abandoned (interrupted) save and is repaired while the game runs.
constexpr auto kAbandonGrace = milliseconds(6000);
// Maximum number of data files a real package may declare.
constexpr uint32_t kMaxDataFiles = 16;
constexpr const char* kJournalExt = ".thaw-journal";
constexpr const char* kMarkerExt = ".thaw-journal.meta";

// ---------------------------------------------------------------------------
// STFS header validation
// ---------------------------------------------------------------------------

struct StfsMeta {
  bool valid = false;
  std::string volume_type;
  uint32_t volume_flags = 0;
  uint32_t data_file_count = 0;
};

uint32_t Be32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

StfsMeta ParseStfs(const uint8_t* header, size_t size) {
  StfsMeta m;
  if (size < kStfsHeaderSize) {
    return m;
  }
  if (header[0xD0] == 'S' && header[0xD1] == 'T' && header[0xD2] == 'F' && header[0xD3] == 'S') {
    m.volume_type = "STFS";
    m.volume_flags = Be32(header + 0x3D1);
    m.valid = true;
  } else if (header[0x371] == 'S' && header[0x372] == 'V' && header[0x373] == 'O' &&
             header[0x374] == 'D') {
    m.volume_type = "SVOD";
    m.volume_flags = Be32(header + 0x37A);
    m.valid = true;
  } else if (header[0xD0] == 'C' && header[0xD1] == 'O' && header[0xD2] == 'N' &&
             header[0xD3] == ' ') {
    // Legacy CON package: LIVE/CON/PIRS magic at offset 0.
    m.volume_type = "CON";
    m.volume_flags = header[0x3];
    m.valid = true;
  } else {
    return m;
  }
  m.data_file_count = Be32(header + 0x39C);
  if (m.data_file_count > kMaxDataFiles) {
    m.valid = false;
  }
  // An all-ones flags field is the signature of a half-written blocks map.
  if (m.volume_flags == 0xFFFFFFFFu) {
    m.valid = false;
  }
  return m;
}

// Bounded read into `buf`. Uses pread so the caller never depends on the shared
// file offset, and the loop stops on short reads (no over-reads).
bool ReadFullyAt(int fd, void* buf, size_t len, off_t offset) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  size_t total = 0;
  while (total < len) {
    ssize_t n = ::pread(fd, b + total, len - total, offset + off_t(total));
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) {
      return total == len;
    }
    total += size_t(n);
  }
  return true;
}

bool WriteFully(int fd, const void* data, size_t len) {
  const uint8_t* b = static_cast<const uint8_t*>(data);
  size_t done = 0;
  while (done < len) {
    ssize_t n = ::write(fd, b + done, len - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    done += size_t(n);
  }
  return true;
}

bool IsAllZero(const std::filesystem::path& path) {
  int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  uint8_t buf[0x1000];
  const bool ok = ReadFullyAt(fd, buf, sizeof(buf), 0);
  size_t got = ok ? sizeof(buf) : 0;
  ::close(fd);
  for (size_t i = 0; i < got; ++i) {
    if (buf[i] != 0) return false;
  }
  return got > 0;
}

// ---------------------------------------------------------------------------
// Durable file helpers
// ---------------------------------------------------------------------------

bool FsyncDir(const std::filesystem::path& dir_in) {
  std::filesystem::path dir = dir_in;
  if (dir.empty()) dir = ".";
  int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return false;
  bool ok = ::fsync(fd) == 0;
  ::close(fd);
  return ok;
}

bool FsyncParentDir(const std::filesystem::path& p) { return FsyncDir(p.parent_path()); }

// Copy `src` to `dst` durably: write dst.tmp, fsync, rename, fsync directory.
bool DurableCopy(const std::filesystem::path& src, const std::filesystem::path& dst) {
  namespace fs = std::filesystem;
  const fs::path tmp = dst.string() + ".tmp";
  std::error_code ec;
  fs::create_directories(dst.parent_path(), ec);

  int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
  if (in < 0) {
    THAWSAVE_WARN("journal: cannot open source '{}' ({})", src.string(), strerror(errno));
    return false;
  }
  int out = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (out < 0) {
    THAWSAVE_WARN("journal: cannot create '{}' ({})", tmp.string(), strerror(errno));
    ::close(in);
    return false;
  }
  const uintmax_t src_size = fs::file_size(src, ec);
  if (!ec && src_size >= (1u << 20)) {
    (void)::posix_fallocate(out, 0, off_t(src_size));
  }
  static thread_local std::vector<uint8_t> buffer(1 << 20);
  bool ok = true;
  for (;;) {
    ssize_t n = ::read(in, buffer.data(), buffer.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      ok = false;
      break;
    }
    if (n == 0) break;
    if (!WriteFully(out, buffer.data(), size_t(n))) {
      ok = false;
      break;
    }
  }
  ::close(in);
  if (ok && ::fsync(out) != 0) {
    ok = false;
  }
  ::close(out);
  if (!ok) {
    ::unlink(tmp.c_str());
    THAWSAVE_WARN("journal: snapshot copy of '{}' failed", src.string());
    return false;
  }
  if (::rename(tmp.c_str(), dst.c_str()) != 0) {
    ::unlink(tmp.c_str());
    THAWSAVE_WARN("journal: rename to '{}' failed ({})", dst.string(), strerror(errno));
    return false;
  }
  (void)FsyncParentDir(dst);
  return true;
}

bool WriteFileDurable(const std::filesystem::path& p, std::string_view data) {
  std::error_code ec;
  std::filesystem::create_directories(p.parent_path(), ec);
  const std::filesystem::path tmp = p.string() + ".tmp";
  int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return false;
  bool ok = WriteFully(fd, data.data(), data.size()) && ::fsync(fd) == 0;
  ::close(fd);
  if (!ok || ::rename(tmp.c_str(), p.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  (void)FsyncParentDir(p);
  return true;
}

bool UnlinkDurable(const std::filesystem::path& p) {
  if (::unlink(p.c_str()) != 0) {
    return errno == ENOENT;
  }
  (void)FsyncParentDir(p);
  return true;
}

std::filesystem::path JournalPathFor(const std::filesystem::path& package) {
  return std::filesystem::path(package.string() + kJournalExt);
}
std::filesystem::path MarkerPathFor(const std::filesystem::path& package) {
  return std::filesystem::path(package.string() + kMarkerExt);
}

struct JournalMarker {
  uint32_t magic;
  uint32_t version;
  uint64_t original_size;
  uint64_t created_unix;
};
constexpr uint32_t kMarkerMagic = 0x57584154;  // "TAXW"

void WriteMarker(const std::filesystem::path& package, uintmax_t original_size) {
  JournalMarker m{};
  m.magic = kMarkerMagic;
  m.version = 1;
  m.original_size = original_size;
  m.created_unix = uint64_t(std::time(nullptr));
  WriteFileDurable(MarkerPathFor(package),
                   std::string_view(reinterpret_cast<const char*>(&m), sizeof(m)));
}

// Package records (host-thread state, distinct from the guest side)
// ---------------------------------------------------------------------------

struct PackageRecord {
  std::filesystem::path package;
  std::filesystem::path journal;
  bool is_saving = false;     // A save transaction is open for this package.
  bool have_snapshot = false; // A valid journal exists for a snapshot.
  bool invalid_since_valid = false;
  steady_clock::time_point invalid_since{};
  std::string last_status;
};

std::mutex g_mutex;
std::map<std::string, PackageRecord> g_records;
std::filesystem::path g_user_data_root;
std::filesystem::path g_title_root;
std::chrono::steady_clock::time_point g_boot_time = steady_clock::now();
std::chrono::steady_clock::time_point g_last_maintenance{};
std::atomic<uint64_t> g_epoch{0};

std::string KeyFor(const std::filesystem::path& package) { return package.string(); }

std::vector<std::filesystem::path> ContentRootsLocked() {
  std::vector<std::filesystem::path> roots;
  if (!g_user_data_root.empty()) {
    // ReXGlue default: <user_data_root>/content/<titleid>/<user>/<package>.
    roots.push_back(g_user_data_root / "content" / kTitleUserId);
    // Legacy layouts used by earlier builds.
    roots.push_back(g_user_data_root / kTitleUserId);
    roots.push_back(g_user_data_root);
  }
  return roots;
}

bool LooksLikePackageName(const std::string& filename) {
  if (filename.find(kJournalExt) != std::string::npos) return false;
  if (filename.size() > 4 && filename.compare(filename.size() - 4, 4, ".tmp") == 0) return false;
  if (filename == "content") return false;
  return true;
}

// Reads exactly `len` bytes at `offset` (no shared file offset).
bool ReadExactAt(int fd, void* buf, size_t len, off_t offset) {
  uint8_t* bytes = static_cast<uint8_t*>(buf);
  size_t done = 0;
  while (done < len) {
    ssize_t n = ::pread(fd, bytes + done, len - done, offset + off_t(done));
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    done += size_t(n);
  }
  return true;
}

uint32_t GetBe32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

// Virtual block index -> physical byte offset inside the package:
//  - data blocks are stored 1:1 at frame 0,
//  - hash blocks start right after them, each 64-byte frame carrying the
//    0x18-byte hash block header first (frame k at +0x19 * k).
bool VirtualToPhysicalOffset(const uint8_t* header, uint32_t page_size, uint32_t block,
                             uint64_t& out) {
  const uint32_t data_files = GetBe32(header + 0x39C);
  if (data_files != 1) {
    return false;
  }
  const uint32_t first_hash = GetBe32(header + 0xAC + 0x14) & 0xFFFFFFu;
  if (first_hash == 0xFFFFFFu) {
    out = uint64_t(block) * page_size;
    return true;
  }
  if (block < first_hash) {
    out = uint64_t(block) * page_size;
    return true;
  }
  const uint64_t hash_region_start = uint64_t(first_hash) * page_size;
  const uint32_t hash_index = block - first_hash;
  out = hash_region_start + (uint64_t(hash_index) + 1u) * 0x40u;
  return true;
}

// Structural check of a package file. A complete STFS package has:
//  - a header block with STFS/SVOD magic and a sane blocks map,
//  - at least one data file (the payload),
//  - each data file's hash-block chain inside the file with the clusters it
//    covers present in the file (catches truncated / half flushed packages,
//    exactly what an interrupted save leaves behind).
bool ValidatePackageFile(const std::filesystem::path& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0x1000) {
    ::close(fd);
    return false;
  }
  const uint64_t file_size = uint64_t(st.st_size);
  uint8_t hdr[0x1000];
  bool ok = ReadExactAt(fd, hdr, sizeof(hdr), 0);
  if (ok) {
    const bool is_stfs = hdr[0xD0] == 'S' && hdr[0xD1] == 'T' && hdr[0xD2] == 'F' && hdr[0xD3] == 'S';
    const bool is_svod = hdr[0x371] == 'S' && hdr[0x372] == 'V' && hdr[0x373] == 'O' && hdr[0x374] == 'D';
    ok = is_stfs || is_svod;
  }
  uint64_t files = 0;
  if (ok) {
    files = uint64_t(GetBe32(hdr + 0x39C));
    ok = files != 0 && files <= 16;
  }
  const uint32_t page_size = 0x1000;
  for (uint64_t i = 0; ok && i < files; ++i) {
    const std::ptrdiff_t base = 0xAC + std::ptrdiff_t(i) * 0x20;
    const uint8_t* entry = hdr + base;
    const uint64_t first = uint64_t(GetBe32(entry + 0x14) & 0xFFFFFFu);
    const uint64_t written = uint64_t(GetBe32(entry + 0x18));
    if (first == 0xFFFFFFu) {
      ok = written == 0;
      continue;
    }
    uint64_t hash_off = 0;
    if (!VirtualToPhysicalOffset(hdr, page_size, uint32_t(first), hash_off)) {
      ok = false;
      break;
    }
    if (hash_off + 0x18u > file_size) {
      ok = false;
      break;
    }
    uint32_t hash_word = 0;
    if (!ReadExactAt(fd, &hash_word, sizeof(hash_word), off_t(hash_off + 0x15u))) {
      ok = false;
      break;
    }
    uint8_t hashes[4];
    memcpy(hashes, &hash_word, sizeof(hashes));
    const uint64_t clusters = uint64_t(hashes[0]);
    if (clusters == 0 || written > clusters) {
      ok = false;
      break;
    }
    uint64_t last_off = 0;
    if (!VirtualToPhysicalOffset(hdr, page_size, uint32_t(first + clusters - 1u), last_off)) {
      ok = false;
      break;
    }
    if (last_off >= file_size) {
      ok = false;
      break;
    }
  }
  ::close(fd);
  return ok;
}

// Validates a package or journal file. `meta_out` receives the decoded header
// fields (magic kind, data file count) when readable.
PackageCheck::State ValidateFile(const std::filesystem::path& path, StfsMeta* meta_out) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return PackageCheck::State::kMissing;
  }
  if (uint64_t(st.st_size) < 0x1000u) {
    return PackageCheck::State::kTooSmall;
  }
  if (IsAllZero(path)) {
    return PackageCheck::State::kEmpty;
  }
  uint8_t hdr[0x1000];
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return PackageCheck::State::kMissing;
  }
  const bool got = ReadExactAt(fd, hdr, sizeof(hdr), 0);
  ::close(fd);
  if (!got) {
    return PackageCheck::State::kBadMagic;
  }
  const StfsMeta m = ParseStfs(hdr, sizeof(hdr));
  if (meta_out) {
    *meta_out = m;
  }
  // Two kinds of packages live here:
  //  - real STFS containers, which can be validated structurally, and
  //  - titles that write their own format through the content device (THAW's
  //    saves are raw game data with no STFS header at all).
  // The second kind must still be protected by the journal, so it is accepted
  // when it is a plausible, fully readable, non-empty file. Rejecting it (as
  // the old STFS-only check did) silently disabled crash protection for every
  // real save of such a title.
  if (ValidatePackageFile(path)) {
    return PackageCheck::State::kGood;
  }
  const size_t file_size = size_t(st.st_size);
  std::vector<uint8_t> probe(4096);
  const int pfd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (pfd < 0) {
    return PackageCheck::State::kMissing;
  }
  const bool readable = ReadExactAt(pfd, probe.data(), probe.size(), off_t(file_size - probe.size()));
  ::close(pfd);
  if (!readable) {
    return PackageCheck::State::kBadMagic;
  }
  return PackageCheck::State::kGood;
}

// Ensures the journal holds a valid snapshot of a *good* package. Assumes the
// caller does not hold g_mutex. Returns true if a journal is available.
bool EnsureSnapshot(const std::filesystem::path& package, const std::filesystem::path& journal) {
  std::error_code ec;
  if (std::filesystem::exists(journal, ec)) {
    if (ValidateFile(journal, nullptr) == PackageCheck::State::kGood) {
      return true;
    }
    THAWSAVE_WARN("journal '{}' invalid, discarding", journal.string());
    UnlinkDurable(journal);
    UnlinkDurable(MarkerPathFor(package));
  }
  if (ValidateFile(package, nullptr) != PackageCheck::State::kGood) {
    return false;
  }
  const uintmax_t size = std::filesystem::file_size(package, ec);
  if (!DurableCopy(package, journal)) {
    return false;
  }
  WriteMarker(package, size);
  THAWSAVE_INFO("journal: crash-safe snapshot of '{}' ({} bytes) taken", package.filename().string(),
                size);
  return true;
}

// Restores `package` from its journal when the package is broken. Must be
// called without g_mutex. Returns true only when a restoration happened.
bool RestoreIfNeeded(const std::filesystem::path& package, const std::filesystem::path& journal) {
  const PackageCheck::State current = ValidateFile(package, nullptr);
  if (current == PackageCheck::State::kGood) {
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::exists(journal, ec)) {
    return false;
  }
  if (ValidateFile(journal, nullptr) != PackageCheck::State::kGood) {
    THAWSAVE_WARN("journal '{}' is not a valid package; not restoring", journal.string());
    return false;
  }
  if (!DurableCopy(journal, package)) {
    return false;
  }
  if (ValidateFile(package, nullptr) != PackageCheck::State::kGood) {
    return false;
  }
  UnlinkDurable(journal);
  UnlinkDurable(MarkerPathFor(package));
  THAWSAVE_INFO("'{}' restored from crash-safe journal", package.filename().string());
  return true;
}

bool Repairable(PackageCheck::State state) {
  return state == PackageCheck::State::kEmpty || state == PackageCheck::State::kTooSmall ||
         state == PackageCheck::State::kBadMagic || state == PackageCheck::State::kMissing;
}

// Recover all packages under one content root (no mutex held).
int RecoverRoot(const std::filesystem::path& root) {
  namespace fs = std::filesystem;
  int restored = 0;
  std::error_code ec;
  if (!fs::is_directory(root, ec)) {
    return 0;
  }
  for (const auto& user : fs::directory_iterator(root, ec)) {
    if (ec) break;
    if (!user.is_directory()) continue;
    for (const auto& entry : fs::directory_iterator(user.path(), ec)) {
      if (ec) break;
      const fs::path p = entry.path();
      const std::string filename = p.filename().string();
      if (filename.find(kJournalExt) != std::string::npos) {
        // Journal without its package (missing file): promote it if valid and
        // the target truly does not exist.
        const size_t pos = filename.rfind(kJournalExt);
        if (pos == std::string::npos) continue;
        const fs::path target = p.parent_path() / filename.substr(0, pos);
        std::error_code tec;
        if (!fs::exists(target, tec) && ValidateFile(p, nullptr) == PackageCheck::State::kGood &&
            DurableCopy(p, target)) {
          UnlinkDurable(p);
          UnlinkDurable(MarkerPathFor(target));
          ++restored;
          THAWSAVE_INFO("'{}' recovered from journal (package was missing)",
                        target.filename().string());
        }
        continue;
      }
      if (!entry.is_regular_file() || !LooksLikePackageName(filename)) continue;
      const fs::path journal = JournalPathFor(p);
      if (RestoreIfNeeded(p, journal)) {
        ++restored;
      } else if (fs::exists(journal, ec) && ValidateFile(p, nullptr) == PackageCheck::State::kGood) {
        // Save committed but the process died before cleanup.
        UnlinkDurable(journal);
        UnlinkDurable(MarkerPathFor(p));
      }
    }
  }
  return restored;
}

// Periodic maintenance: repair saves abandoned mid-write (the guest never
// closed the package, e.g. the game froze or the user killed it during a
// save). It never touches a package with an active transaction and requires
// the invalid state to have persisted for kAbandonGrace.
bool MaintenancePass(bool force_repair = false) {
  namespace fs = std::filesystem;
  std::error_code ec;
  bool repaired = false;
  std::vector<fs::path> roots;
  {
    std::lock_guard lock(g_mutex);
    roots = ContentRootsLocked();
  }
  for (const auto& root : roots) {
    if (!fs::is_directory(root, ec)) continue;
    for (const auto& user : fs::directory_iterator(root, ec)) {
      if (ec) break;
      if (!user.is_directory()) continue;
      for (const auto& entry : fs::directory_iterator(user.path(), ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        const fs::path pkg = entry.path();
        if (!LooksLikePackageName(pkg.filename().string())) continue;
        const fs::path journal = JournalPathFor(pkg);

        std::lock_guard lock(g_mutex);
        PackageRecord& rec = g_records[KeyFor(pkg)];
        rec.package = pkg;
        rec.journal = journal;
        if (rec.is_saving) {
          rec.invalid_since_valid = false;
          continue;
        }
        if (!fs::exists(journal, ec)) {
          rec.invalid_since_valid = false;
          continue;
        }
        const PackageCheck::State state = ValidateFile(pkg, nullptr);
        if (state == PackageCheck::State::kGood) {
          UnlinkDurable(journal);
          UnlinkDurable(MarkerPathFor(pkg));
          rec.have_snapshot = false;
          rec.invalid_since_valid = false;
          continue;
        }
        if (!Repairable(state)) {
          rec.invalid_since_valid = false;
          continue;
        }
        const auto now = steady_clock::now();
        if (!rec.invalid_since_valid) {
          rec.invalid_since = now;
          rec.invalid_since_valid = true;
          continue;
        }
        if (!force_repair && now - rec.invalid_since < kAbandonGrace) {
          continue;
        }
        rec.invalid_since_valid = false;

        // Heavy work without the global lock held.
        g_mutex.unlock();
        const bool ok = RestoreIfNeeded(pkg, journal);
        g_mutex.lock();
        PackageRecord& rec2 = g_records[KeyFor(pkg)];
        if (ok) {
          rec2.have_snapshot = false;
          rec2.last_status =
              "partida recuperada automaticamente (el guardado anterior se interrumpio)";
          ++g_epoch;
          repaired = true;
        }
      }
    }
  }
  return repaired;
}

}  // namespace
}  // namespace thaw_save

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

namespace thaw_save {

void SetUserDataRoot(const std::filesystem::path& user_data_root) {
  std::lock_guard lock(g_mutex);
  g_user_data_root = user_data_root;
  g_title_root = user_data_root / "content" / kTitleUserId;
}

const std::filesystem::path& TitleSaveRoot() { return g_title_root; }

std::vector<std::filesystem::path> ContentRoots() {
  std::lock_guard lock(g_mutex);
  return ContentRootsLocked();
}

std::string ContentLeafName(std::string content_name) {
  const size_t back = content_name.find_last_of("\\/");
  if (back != std::string::npos) {
    content_name = content_name.substr(back + 1);
  }
  // Trim trailing separators / spaces.
  while (!content_name.empty() &&
         (content_name.back() == '\\' || content_name.back() == '/' || content_name.back() == ' ')) {
    content_name.pop_back();
  }
  return content_name;
}

std::filesystem::path HostPathForContentName(const std::string& content_name) {
  const std::string leaf = ContentLeafName(content_name);
  if (leaf.empty()) {
    return {};
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto roots = ContentRoots();
  for (const auto& root : roots) {
    const fs::path direct = root / kUserIndex / leaf;
    if (fs::exists(direct, ec)) {
      return direct;
    }
  }
  // Prefer an existing user directory that already stores this package, then
  // the default user the game uses.
  for (const auto& root : roots) {
    if (!fs::is_directory(root, ec)) continue;
    for (const auto& user : fs::directory_iterator(root, ec)) {
      if (ec) break;
      if (!user.is_directory()) continue;
      const fs::path candidate = user.path() / leaf;
      if (fs::exists(candidate, ec)) {
        return candidate;
      }
    }
  }
  if (roots.empty()) {
    return {};
  }
  return roots.front() / kUserIndex / leaf;
}

PackageCheck CheckPackage(const std::filesystem::path& package_path) {
  PackageCheck check;
  StfsMeta meta;
  check.state = ValidateFile(package_path, &meta);
  std::error_code ec;
  if (check.state != PackageCheck::State::kMissing) {
    check.size = std::filesystem::file_size(package_path, ec);
    check.volume_type = meta.volume_type;
    auto mtime = std::filesystem::last_write_time(package_path, ec);
    if (!ec) {
      check.unchanged_seconds =
          duration_cast<milliseconds>(std::filesystem::file_time_type::clock::now() - mtime).count() /
          1000.0;
    }
  }
  std::error_code jec;
  if (Repairable(check.state) && std::filesystem::exists(JournalPathFor(package_path), jec) &&
      check.unchanged_seconds >= duration_cast<milliseconds>(kAbandonGrace).count() / 1000.0) {
    check.state = PackageCheck::State::kStuck;
  }
  return check;
}

int RecoverBoot() {
  int restored = 0;
  for (const auto& root : ContentRoots()) {
    restored += RecoverRoot(root);
  }
  // Leftover temporaries from an interrupted copy.
  namespace fs = std::filesystem;
  std::error_code ec;
  for (const auto& root : ContentRoots()) {
    if (!fs::is_directory(root, ec)) continue;
    for (const auto& user : fs::directory_iterator(root, ec)) {
      if (ec) break;
      if (!user.is_directory()) continue;
      for (const auto& entry : fs::directory_iterator(user.path(), ec)) {
        if (ec) break;
        const std::string filename = entry.path().filename().string();
        if (filename.size() > 4 && filename.compare(filename.size() - 4, 4, ".tmp") == 0 &&
            filename.find(kJournalExt) != std::string::npos) {
          fs::remove(entry.path(), ec);
        }
      }
    }
  }
  if (restored > 0) {
    THAWSAVE_WARN("boot recovery repaired {} save package(s) left broken by an interrupted save",
                  restored);
  }
  return restored;
}

void BeginSave(const std::filesystem::path& package_path, bool read_only) {
  if (package_path.empty()) {
    return;
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(package_path.parent_path(), ec);
  const fs::path journal = JournalPathFor(package_path);

  {
    std::lock_guard lock(g_mutex);
    PackageRecord& rec = g_records[KeyFor(package_path)];
    rec.package = package_path;
    rec.journal = journal;
    rec.is_saving = true;
    rec.invalid_since_valid = false;
    if (read_only) {
      rec.last_status = "modo solo lectura";
      return;
    }
  }

  // Fast path: reuse an existing valid journal (previous interrupted save).
  const bool existing_journal = fs::exists(journal, ec);
  bool snapshot_ok = false;
  if (existing_journal) {
    snapshot_ok = true;
  } else {
    const PackageCheck::State state = ValidateFile(package_path, nullptr);
    if (state == PackageCheck::State::kGood) {
      snapshot_ok = EnsureSnapshot(package_path, journal);
    } else {
      // Nothing valid to protect: make sure a stale journal cannot resurrect
      // an unrelated, older state.
      UnlinkDurable(journal);
      UnlinkDurable(MarkerPathFor(package_path));
    }
    std::lock_guard lock(g_mutex);
    PackageRecord& rec = g_records[KeyFor(package_path)];
    rec.have_snapshot = snapshot_ok;
    switch (state) {
      case PackageCheck::State::kGood:
        rec.last_status = snapshot_ok ? "copia de seguridad creada"
                                      : "ERROR: no se pudo crear la copia de seguridad";
        break;
      case PackageCheck::State::kMissing:
        rec.last_status = "ranura vacia: primera escritura";
        break;
      default:
        rec.last_status = "paquete danado: se regenera";
        break;
    }
    return;
  }
  std::lock_guard lock(g_mutex);
  PackageRecord& rec = g_records[KeyFor(package_path)];
  rec.have_snapshot = snapshot_ok;
  rec.last_status = "copia de seguridad previa reutilizada";
}

void MarkPackageModified(const std::filesystem::path& package_path) {
  if (package_path.empty()) return;
  std::filesystem::path journal;
  bool need_snapshot = false;
  {
    std::lock_guard lock(g_mutex);
    PackageRecord& rec = g_records[KeyFor(package_path)];
    rec.package = package_path;
    journal = JournalPathFor(package_path);
    rec.journal = journal;
    if (!rec.have_snapshot) {
      need_snapshot = true;
    }
  }
  if (!need_snapshot) return;
  const bool ok = EnsureSnapshot(package_path, journal);
  std::lock_guard lock(g_mutex);
  g_records[KeyFor(package_path)].have_snapshot = ok;
}

PackageCheck FinalizeSave(const std::filesystem::path& package_path) {
  if (package_path.empty()) {
    return PackageCheck{};
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path journal = JournalPathFor(package_path);

  // End the transaction first so maintenance cannot race with us.
  {
    std::lock_guard lock(g_mutex);
    PackageRecord& rec = g_records[KeyFor(package_path)];
    rec.is_saving = false;
    rec.invalid_since_valid = false;
  }

  StfsMeta meta;
  PackageCheck::State state = ValidateFile(package_path, &meta);
  bool used_journal = false;
  if (state != PackageCheck::State::kGood && Repairable(state) && fs::exists(journal, ec)) {
    if (RestoreIfNeeded(package_path, journal)) {
      state = ValidateFile(package_path, &meta);
      used_journal = true;
    }
  }
  if (state == PackageCheck::State::kGood) {
    if (fs::exists(journal, ec)) {
      UnlinkDurable(journal);
      UnlinkDurable(MarkerPathFor(package_path));
    }
    if (used_journal) {
      THAWSAVE_WARN("save of '{}' was incomplete; previous save restored", package_path.filename().string());
    } else {
      THAWSAVE_INFO("save of '{}' committed and verified", package_path.filename().string());
    }
  } else {
    THAWSAVE_ERROR("save of '{}' is not a valid package (state {})", package_path.filename().string(),
                   int(state));
  }

  PackageCheck result = CheckPackage(package_path);
  std::lock_guard lock(g_mutex);
  PackageRecord& rec = g_records[KeyFor(package_path)];
  rec.have_snapshot = false;
  if (result.valid()) {
    rec.last_status = used_journal
                          ? "guardado incompleto: se restauro la partida anterior"
                          : ("guardado verificado (" + std::to_string(result.size) + " bytes)");
  } else if (result.state == PackageCheck::State::kMissing) {
    rec.last_status = "la ranura no contiene ningun guardado";
  } else {
    rec.last_status = "ERROR: el guardado no es valido y no hay copia disponible";
  }
  ++g_epoch;
  return result;
}

std::string LastStatus() {
  std::lock_guard lock(g_mutex);
  std::string best;
  for (const auto& [k, rec] : g_records) {
    (void)k;
    if (!rec.last_status.empty()) best = rec.last_status;
  }
  return best.empty() ? "sin actividad de guardado" : best;
}

std::string StatusFor(const std::filesystem::path& package_path) {
  std::lock_guard lock(g_mutex);
  auto it = g_records.find(KeyFor(package_path));
  if (it == g_records.end()) return "sin actividad de guardado";
  return it->second.last_status;
}

std::string DescribePackage(const std::filesystem::path& package_path) {
  PackageCheck c = CheckPackage(package_path);
  std::string s = package_path.filename().string() + ": ";
  switch (c.state) {
    case PackageCheck::State::kGood:
      s += "OK (" + std::to_string(c.size) + " bytes, " + c.volume_type + ")";
      break;
    case PackageCheck::State::kMissing:
      s += "sin archivo";
      break;
    case PackageCheck::State::kEmpty:
      s += "vacio/truncado";
      break;
    case PackageCheck::State::kTooSmall:
      s += "demasiado pequeno (" + std::to_string(c.size) + " bytes)";
      break;
    case PackageCheck::State::kBadMagic:
      s += "cabecera no valida";
      break;
    case PackageCheck::State::kStuck:
      s += "escritura abandonada (se repara automaticamente)";
      break;
  }
  std::error_code ec;
  if (std::filesystem::exists(JournalPathFor(package_path), ec)) {
    s += " | copia de seguridad en espera";
  }
  return s;
}

bool PollMaintenance() {
  const auto now = steady_clock::now();
  {
    std::lock_guard lock(g_mutex);
    if (now - g_last_maintenance < milliseconds(500)) return false;
    g_last_maintenance = now;
  }
  return MaintenancePass();
}

int RepairAbandonedSaves() {
  namespace fs = std::filesystem;
  int repaired = 0;
  std::error_code ec;
  for (const auto& root : ContentRoots()) {
    if (!fs::is_directory(root, ec)) continue;
    for (const auto& user : fs::directory_iterator(root, ec)) {
      if (ec) break;
      if (!user.is_directory()) continue;
      for (const auto& entry : fs::directory_iterator(user.path(), ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        const fs::path pkg = entry.path();
        if (!LooksLikePackageName(pkg.filename().string())) continue;
        const fs::path journal = JournalPathFor(pkg);
        if (!fs::exists(journal, ec)) continue;
        {
          std::lock_guard lock(g_mutex);
          auto it = g_records.find(KeyFor(pkg));
          if (it != g_records.end() && it->second.is_saving) continue;
        }
        if (RestoreIfNeeded(pkg, journal)) {
          std::lock_guard lock(g_mutex);
          PackageRecord& rec = g_records[KeyFor(pkg)];
          rec.have_snapshot = false;
          rec.last_status = "partida recuperada manualmente (guardado interrumpido)";
          ++repaired;
        }
      }
    }
  }
  if (repaired > 0) THAWSAVE_WARN("manual repair recovered {} save(s)", repaired);
  return repaired;
}


// ---------------------------------------------------------------------------
// Self test (validates the layer on scratch files, never touches real saves)
// ---------------------------------------------------------------------------

namespace {

// Minimal structurally valid STFS package with the virtual layout the engine
// uses: 4 data blocks (16 KB) followed by 6 hash-block frames (0x180 each).
// The header (data block 0) points its single data file at hash block index 4.
// Built in a plain byte buffer: std::array/struct returns of this size are
// miscompiled (byte stores dropped) by the toolchain used for this build.
constexpr size_t kFakePkgSize = 0x4000 + 0x180 * 6;

void FillFakePackage(uint8_t* file, size_t size, std::string_view payload) {
  constexpr uint32_t kDataBlocks = 4;
  constexpr uint32_t kHashBlockIndex = 4;
  constexpr size_t kDataFileOffset = 0xAC;
  constexpr size_t kHashRegion = size_t(kDataBlocks) * 0x1000;
  memset(file, 0, size);
  file[0xD0] = 'S';
  file[0xD1] = 'T';
  file[0xD2] = 'F';
  file[0xD3] = 'S';
  auto put = [file](size_t off, uint32_t v) {
    uint8_t bytes[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
    memcpy(file + off, bytes, sizeof(bytes));
  };
  const size_t payload_off = 0x1000;  // data block 1
  for (size_t i = 0; i < payload.size() && payload_off + i < kHashRegion; ++i) {
    file[payload_off + i] = uint8_t(payload[i]);
  }
  put(0x39C, 1);                                 // one data file
  put(kDataFileOffset + 0x14, kHashBlockIndex);  // first hash block index
  put(kDataFileOffset + 0x18, 1);                // clusters written
  // Hash block 4 lives in the first hash frame (frame k at +0x19 * k).
  const size_t hb = kHashRegion + 0x40;
  uint8_t hash_header[3];
  hash_header[0] = 1;     // clusters in this hash block
  hash_header[1] = 0xFF;  // no next hash block
  hash_header[2] = 0xFF;
  memcpy(file + hb + 0x15, hash_header, sizeof(hash_header));
}

std::vector<uint8_t> FakePackage(std::string_view payload) {
  std::vector<uint8_t> file(kFakePkgSize);
  FillFakePackage(file.data(), file.size(), payload);
  return file;
}

// Debug-only writer: pwrite + fsync so every byte lands before validation.
bool WriteRaw(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
  std::filesystem::create_directories(p.parent_path());
  int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return false;
  size_t done = 0;
  while (done < data.size()) {
    ssize_t n = ::pwrite(fd, data.data() + done, data.size() - done, off_t(done));
    if (n < 0) {
      if (errno == EINTR) continue;
      ::close(fd);
      return false;
    }
    done += size_t(n);
  }
  ::fsync(fd);
  ::close(fd);
  return true;
}

// Ends an open transaction without validating it (simulates a dead writer).
void AbandonForTest(const std::filesystem::path& package) {
  std::lock_guard lock(g_mutex);
  auto it = g_records.find(KeyFor(package));
  if (it != g_records.end()) {
    it->second.is_saving = false;
    it->second.invalid_since_valid = false;
  }
}

}  // namespace

int SelfTest(const std::filesystem::path& scratch_dir) {
  namespace fs = std::filesystem;
  int failures = 0;
  auto expect = [&](bool cond, const char* what) {
    std::printf("  [%s] %s\n", cond ? "ok" : "FAIL", what);
    if (!cond) ++failures;
  };
  std::error_code ec;
  fs::remove_all(scratch_dir, ec);
  fs::create_directories(scratch_dir, ec);
  const fs::path root = scratch_dir / "content";
  SetUserDataRoot(scratch_dir);

  const fs::path pkg = root / kTitleUserId / kUserIndex / "Skater-Progress";
  const fs::path journal = JournalPathFor(pkg);
  const std::vector<uint8_t> good = FakePackage("THAW-SAVE-SELFTEST-PAYLOAD");
  // 1. Validation.
  expect(WriteRaw(pkg, good), "write a valid package");
  expect(thaw_save::CheckPackage(pkg).valid(), "valid package detected");
  // An empty / truncated file (what a crash right after CREATE leaves) must be
  // recognised as broken, not as a valid save.
  expect(WriteRaw(pkg, std::vector<uint8_t>(64, 0)), "simulate truncated create");
  {
    const thaw_save::PackageCheck::State truncated = thaw_save::CheckPackage(pkg).state;
    expect(truncated == thaw_save::PackageCheck::State::kTooSmall ||
               truncated == thaw_save::PackageCheck::State::kEmpty,
           "truncated/zero package detected");
  }

  // 2. Snapshot on create + interrupted save -> restored.
  expect(WriteRaw(pkg, good), "restore a valid package");
  thaw_save::BeginSave(pkg, false);
  expect(fs::exists(journal, ec), "journal created before the package is deleted");
  expect(WriteRaw(pkg, std::vector<uint8_t>(0)), "simulate interrupted save (empty file)");
  expect(thaw_save::FinalizeSave(pkg).valid(), "close restores the previous save");
  expect(!fs::exists(journal, ec), "journal removed after commit");
  expect(thaw_save::CheckPackage(pkg).size == good.size(), "restored package keeps its size");

  // 3. Fully successful save: newer package wins.
  thaw_save::BeginSave(pkg, false);
  std::vector<uint8_t> newer = FakePackage("THAW-SAVE-SELFTEST-PAYLOAD-NEW");
  expect(WriteRaw(pkg, newer), "write newer package");
  expect(thaw_save::FinalizeSave(pkg).valid(), "new package validated");
  expect(!fs::exists(journal, ec), "journal cleaned on commit");

  // 4. An open transaction is never repaired by maintenance.
  thaw_save::BeginSave(pkg, false);
  WriteRaw(pkg, std::vector<uint8_t>{});
  const bool mid = thaw_save::PollMaintenance();
  expect(!mid, "maintenance ignores a package with an open transaction");
  expect(thaw_save::FinalizeSave(pkg).valid(), "open transaction repaired at close");

  // 5. Abandoned write repaired by boot recovery.
  thaw_save::BeginSave(pkg, false);
  WriteRaw(pkg, std::vector<uint8_t>{});
  thaw_save::AbandonForTest(pkg);
  expect(thaw_save::RecoverBoot() >= 1, "boot recovery repairs an abandoned save");
  expect(thaw_save::CheckPackage(pkg).valid(), "package valid after boot recovery");

  // 6. Read-only mode never writes.
  fs::remove(journal, ec);
  thaw_save::BeginSave(pkg, true);
  WriteRaw(pkg, std::vector<uint8_t>{});
  expect(!fs::exists(journal, ec), "read-only mode creates no journal");
  thaw_save::AbandonForTest(pkg);
  fs::remove(journal, ec);

  // 7. Valid saves are never clobbered by recovery.
  WriteRaw(pkg, good);
  expect(thaw_save::RecoverBoot() == 0, "recovery leaves valid saves untouched");

  // 8. Journal whose package disappeared (delete without re-create).
  thaw_save::BeginSave(pkg, false);
  fs::remove(pkg, ec);
  thaw_save::AbandonForTest(pkg);
  expect(thaw_save::RecoverBoot() >= 1, "recovery recreates a deleted package from its journal");
  expect(thaw_save::CheckPackage(pkg).valid(), "recreated package is valid");

  // 9. Repeated save cycles never leave journals behind.
  for (int i = 0; i < 5; ++i) {
    thaw_save::BeginSave(pkg, false);
    std::vector<uint8_t> cycle = FakePackage("THAW-SAVE-SELFTEST-CYCLE");
    WriteRaw(pkg, cycle);
    thaw_save::FinalizeSave(pkg);
  }
  expect(!fs::exists(journal, ec), "no journal left after repeated saves");
  expect(thaw_save::RecoverBoot() == 0, "nothing to repair after clean saves");

  std::printf("SELFTEST %s (%d failure(s))\n", failures == 0 ? "PASSED" : "FAILED", failures);
  fs::remove_all(scratch_dir, ec);
  return failures;
}

}  // namespace thaw_save
