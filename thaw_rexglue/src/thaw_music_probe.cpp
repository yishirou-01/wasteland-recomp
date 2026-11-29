#include "thaw_music_probe.h"
#include "thaw_paths.h"

#include <rex/logging/macros.h>
#include <rex/audio/xma/context.h>
#include <rex/system/kernel_state.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <filesystem>
#include "thaw_audio_loader.h"

#include "generated/default/thaw_pch.h"

static inline bool IsProbeVerbose() {
  static const bool s_verbose = (getenv("THAW_PROBE_VERBOSE") != nullptr);
  return s_verbose;
}

#define PROBE_LOG(fmt, ...) do { \
    REXKRNL_INFO("[MUSICPROBE] " fmt, ##__VA_ARGS__); \
    fprintf(stdout, "[MUSICPROBE] " fmt "\n", ##__VA_ARGS__); \
    fflush(stdout); \
} while (0)

#define PROBE_VERBOSE_LOG(fmt, ...) do { \
    if (IsProbeVerbose()) { \
        REXKRNL_INFO("[MUSICPROBE] " fmt, ##__VA_ARGS__); \
        fprintf(stdout, "[MUSICPROBE] " fmt "\n", ##__VA_ARGS__); \
        fflush(stdout); \
    } \
} while (0)

// Forward declare real implementations and functions from recompiled code
DECLARE_REX_FUNC(sub_820C2F30_real);
DECLARE_REX_FUNC(sub_820C30C0_real);
DECLARE_REX_FUNC(sub_820C7590_real);
DECLARE_REX_FUNC(sub_82114F08_real);
DECLARE_REX_FUNC(sub_821198F0_real);
DECLARE_REX_FUNC(sub_82114B98);
DECLARE_REX_FUNC(sub_822CFCC0);
DECLARE_REX_FUNC(__imp__XMAInitializeContext);
DECLARE_REX_FUNC(sub_8209C4B0);
DECLARE_REX_FUNC(sub_82080B78);
DECLARE_REX_FUNC(sub_8209F5D0);
DECLARE_REX_FUNC(sub_820A3480);
DECLARE_REX_FUNC(sub_820C4D68);
DECLARE_REX_FUNC(sub_820C4D68_real);
DECLARE_REX_FUNC(sub_820C5498);
DECLARE_REX_FUNC(__imp__sub_820C8178);
DECLARE_REX_FUNC(__imp__sub_820C83D0);

// Forward declare __imp__ for user soundtrack functions to call original code
bool GuestRangeReadable(uint32_t address, uint32_t size);
DECLARE_REX_FUNC(__imp__sub_8224A648);
DECLARE_REX_FUNC(__imp__sub_8224A690);
DECLARE_REX_FUNC(__imp__sub_82119C30);
DECLARE_REX_FUNC(__imp__sub_8210CE10);

static inline bool IsValidGuestPtr(uint32_t addr) {
  return addr >= 0x00010000 && addr < 0xF0000000;
}

static inline const char* SafeGuestStr(uint8_t* base, uint32_t addr, size_t max_len = 100) {
  if (!IsValidGuestPtr(addr)) return "<invalid_ptr>";
  const char* s = reinterpret_cast<const char*>(base + addr);
  for (size_t i = 0; i < max_len; ++i) {
    if (s[i] == '\0') return s;
    if (uint8_t(s[i]) < 32 || (uint8_t(s[i]) > 126 && uint8_t(s[i]) < 160)) return "<non_ascii>";
  }
  return "<unterminated>";
}

static const char* XmaSampleRateToStr(uint32_t rate_id) {
  switch (rate_id) {
    case 0: return "24000 Hz";
    case 1: return "32000 Hz";
    case 2: return "44100 Hz";
    case 3: return "48000 Hz";
    default: return "Unknown";
  }
}

static auto g_probe_start_time = std::chrono::steady_clock::now();
static uint64_t GetProbeMs() {
  auto now = std::chrono::steady_clock::now();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now - g_probe_start_time).count();
}

static uint32_t g_getarraysize_total_calls = 0;
static uint32_t g_addmusictrack_cfunc_total_calls = 0;
static uint32_t g_sub_820C2F30_calls = 0;

static void DumpHex256(const char* label, uint32_t guest_addr, const uint8_t* ptr) {
  PROBE_VERBOSE_LOG("=== RAW 256 BYTES DUMP: %s (guest 0x%08X) ===", label, guest_addr);
  for (int row = 0; row < 16; ++row) {
    char hex_str[64] = {0};
    char ascii_str[17] = {0};
    for (int col = 0; col < 16; ++col) {
      uint8_t b = ptr[row * 16 + col];
      snprintf(hex_str + col * 3, 4, "%02X ", b);
      ascii_str[col] = (b >= 32 && b <= 126) ? b : '.';
    }
    PROBE_VERBOSE_LOG("  0x%08X: %-48s |%s|", guest_addr + row * 16, hex_str, ascii_str);
  }
}

// Custom User Track Management
static std::vector<thaw::audio::TrackMetadata> g_user_tracks;
static thaw::audio::IncrementalAudioDecoder g_active_decoder;
static bool g_user_tracks_scanned = false;
static std::atomic<bool> s_save_loaded_pending{false};

extern "C" void ThawProbe_NotifySaveLoaded() {
  s_save_loaded_pending = true;
}

// Route B (§95): Separate track names and titles buffer queries (expanded to 512 tracks!)
static uint32_t g_playlist_names_guest_addr[2] = {0, 0};
static uint32_t g_reallocated_titles_guest_addr = 0;
static bool g_extra_forbidden[2][thaw::audio::kMaxTotalTracks] = {};
static bool g_extra_played[2][thaw::audio::kMaxTotalTracks] = {};

extern "C" uint32_t Thaw_GetTrackNameBase(uint32_t playlist_idx) {
  uint32_t idx = playlist_idx ? 1 : 0;
  if (g_playlist_names_guest_addr[idx] != 0) {
    return g_playlist_names_guest_addr[idx];
  }
  return 0x8254FC18 + idx * 3248;
}

extern "C" uint32_t Thaw_GetTitlesGuestAddr() {
  if (g_reallocated_titles_guest_addr != 0) {
    return g_reallocated_titles_guest_addr;
  }
  return 0x82551578;
}

extern "C" uint32_t Thaw_IsTrackForbidden(uint32_t playlist_idx, uint32_t track_idx, const uint8_t* base) {
  uint32_t pl = playlist_idx ? 1 : 0;
  if (track_idx >= static_cast<uint32_t>(thaw::audio::kMaxTotalTracks)) return 1;
  if (track_idx < 128 && base) {
    uint32_t pl_base = 0x8254FC18 + pl * 3248;
    uint64_t mask = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(
        base + pl_base + (track_idx < 64 ? 3208 : 3216)));
    return (mask & (1ULL << (track_idx & 63))) ? 1u : 0u;
  }
  return g_extra_forbidden[pl][track_idx] ? 1u : 0u;
}

extern "C" uint32_t Thaw_IsTrackPlayed(uint32_t playlist_idx, uint32_t track_idx, const uint8_t* base) {
  uint32_t pl = playlist_idx ? 1 : 0;
  if (track_idx >= static_cast<uint32_t>(thaw::audio::kMaxTotalTracks)) return 1;
  if (track_idx < 128 && base) {
    uint32_t pl_base = 0x8254FC18 + pl * 3248;
    uint64_t mask = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(
        base + pl_base + (track_idx < 64 ? 3224 : 3232)));
    return (mask & (1ULL << (track_idx & 63))) ? 1u : 0u;
  }
  return g_extra_played[pl][track_idx] ? 1u : 0u;
}

extern "C" void Thaw_MarkTrackPlayed(uint32_t playlist_idx, uint32_t track_idx, uint8_t* base) {
  uint32_t pl = playlist_idx ? 1 : 0;
  if (track_idx >= static_cast<uint32_t>(thaw::audio::kMaxTotalTracks)) return;
  if (track_idx < 128 && base) {
    uint32_t pl_base = 0x8254FC18 + pl * 3248;
    auto* ptr = reinterpret_cast<uint64_t*>(base + pl_base + (track_idx < 64 ? 3224 : 3232));
    uint64_t mask = __builtin_bswap64(*ptr) | (1ULL << (track_idx & 63));
    *ptr = __builtin_bswap64(mask);
    return;
  }
  g_extra_played[pl][track_idx] = true;
}

extern "C" void Thaw_ClearPlayedFlags(uint32_t playlist_idx) {
  uint32_t pl = playlist_idx ? 1 : 0;
  memset(g_extra_played[pl], 0, sizeof(g_extra_played[pl]));
}

extern "C" void Thaw_ClearAllTrackFlags(uint32_t playlist_idx) {
  uint32_t pl = playlist_idx ? 1 : 0;
  memset(g_extra_forbidden[pl], 0, sizeof(g_extra_forbidden[pl]));
  memset(g_extra_played[pl], 0, sizeof(g_extra_played[pl]));
}

static void EnsureUserTracksScanned() {
  if (!g_user_tracks_scanned) {
    g_user_tracks_scanned = true;
    g_user_tracks = thaw::audio::DiscoverAndAssignMusicSlots(
        thaw_paths::Path("mods/music"),
        thaw_paths::Path("custom_music"));
  }
}

static uint32_t GuestAlloc(PPCContext& ctx, uint8_t* base, uint32_t size) {
  PPCContext saved_ctx = ctx; // Full bitwise snapshot of all registers, CR, CTR, XER, LR, etc.
  ctx.r3.u64 = size;
  sub_822CFCC0(ctx, base);
  uint32_t allocated_ptr = ctx.r3.u32;
  ctx = saved_ctx; // Full bitwise restore
  return allocated_ptr;
}

// F1: Transcode UTF-8 strings (e.g. from ID3 tags or Linux filenames) to ISO-8859-1 (Latin-1)
// Neversoft THAW uses Latin-1 bitmap fonts. Characters outside Latin-1 fall back to '?'
static std::string Utf8ToLatin1(const std::string& input) {
  std::string result;
  result.reserve(input.size());

  size_t i = 0;
  while (i < input.size()) {
    unsigned char c = static_cast<unsigned char>(input[i]);

    if (c < 0x80) {
      // 1-byte ASCII (0x00..0x7F)
      result.push_back(static_cast<char>(c));
      i++;
    } else if ((c & 0xE0) == 0xC0) {
      // 2-byte UTF-8 sequence (U+0080..U+07FF)
      if (i + 1 < input.size() && (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80) {
        uint32_t cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(input[i + 1]) & 0x3F);
        if (cp <= 0xFF) {
          result.push_back(static_cast<char>(cp));
        } else {
          result.push_back('?');
        }
        i += 2;
      } else {
        result.push_back(static_cast<char>(c));
        i++;
      }
    } else if ((c & 0xF0) == 0xE0) {
      // 3-byte UTF-8 sequence (U+0800..U+FFFF)
      if (i + 2 < input.size() &&
          (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80 &&
          (static_cast<unsigned char>(input[i + 2]) & 0xC0) == 0x80) {
        uint32_t cp = ((c & 0x0F) << 12) |
                      ((static_cast<unsigned char>(input[i + 1]) & 0x3F) << 6) |
                      (static_cast<unsigned char>(input[i + 2]) & 0x3F);
        if (cp == 0x2013 || cp == 0x2014) {
          result.push_back('-');
        } else if (cp == 0x2018 || cp == 0x2019) {
          result.push_back('\'');
        } else if (cp == 0x201C || cp == 0x201D) {
          result.push_back('"');
        } else {
          result.push_back('?');
        }
        i += 3;
      } else {
        result.push_back('?');
        i++;
      }
    } else if ((c & 0xF8) == 0xF0) {
      // 4-byte UTF-8 sequence (U+10000..U+10FFFF)
      if (i + 3 < input.size() &&
          (static_cast<unsigned char>(input[i + 1]) & 0xC0) == 0x80 &&
          (static_cast<unsigned char>(input[i + 2]) & 0xC0) == 0x80 &&
          (static_cast<unsigned char>(input[i + 3]) & 0xC0) == 0x80) {
        result.push_back('?');
        i += 4;
      } else {
        result.push_back('?');
        i++;
      }
    } else {
      result.push_back(static_cast<char>(c));
      i++;
    }
  }

  return result;
}

static uint32_t AllocGuestString(PPCContext& ctx, uint8_t* base, const char* str) {
  std::string latin1 = Utf8ToLatin1(str ? str : "");
  if (latin1 != (str ? str : "")) {
    PROBE_VERBOSE_LOG("[ENCODING F1] Transcoded UTF-8 '%s' -> Latin-1 '%s'", str, latin1.c_str());
  }
  size_t len = latin1.length() + 1;
  uint32_t guest_addr = GuestAlloc(ctx, base, (uint32_t)len);
  if (guest_addr && IsValidGuestPtr(guest_addr)) {
    memcpy(base + guest_addr, latin1.c_str(), len);
  }
  return guest_addr;
}

static uint32_t BuildTrackStruct(PPCContext& ctx, uint8_t* base,
                                 const char* artist,
                                 const char* title,
                                 const char* path,
                                 uint32_t genre) {
  uint32_t artist_guest = AllocGuestString(ctx, base, artist);
  uint32_t title_guest = AllocGuestString(ctx, base, title);
  uint32_t path_guest = AllocGuestString(ctx, base, path);

  PROBE_VERBOSE_LOG("[STRINGS ALLOC] track '%s' - artist=0x%08X title=0x%08X path=0x%08X (heap 0xB3xxxxxx..0xBFxxxxxx, valid=%s)",
            title, artist_guest, title_guest, path_guest,
            (artist_guest >= 0xB3000000 && path_guest < 0xC0000000) ? "YES" : "NO");

  // 8 bytes struct header + 4 * 16 bytes nodes = 72 bytes
  uint32_t s_mem = GuestAlloc(ctx, base, 72);
  if (!s_mem || !IsValidGuestPtr(s_mem)) {
    PROBE_LOG("[INJECT] Failed to allocate memory for track struct!");
    return 0;
  }

  uint8_t* p = base + s_mem;
  memset(p, 0, 72);

  // Struct Header: offset +0
  p[2] = 0x01; // struct type header
  uint32_t head_node = s_mem + 8;
  *reinterpret_cast<uint32_t*>(p + 4) = __builtin_bswap32(head_node);

  // Node 1: band (offset +8)
  uint8_t* n1 = p + 8;
  n1[1] = 0x83; // STRING
  *reinterpret_cast<uint32_t*>(n1 + 4) = __builtin_bswap32(0xB7205D14); // band
  *reinterpret_cast<uint32_t*>(n1 + 8) = __builtin_bswap32(artist_guest);
  *reinterpret_cast<uint32_t*>(n1 + 12) = __builtin_bswap32(s_mem + 24); // next: Node 2

  // Node 2: track_title (offset +24)
  uint8_t* n2 = p + 24;
  n2[1] = 0x83; // STRING
  *reinterpret_cast<uint32_t*>(n2 + 4) = __builtin_bswap32(0xA43E2533); // track_title
  *reinterpret_cast<uint32_t*>(n2 + 8) = __builtin_bswap32(title_guest);
  *reinterpret_cast<uint32_t*>(n2 + 12) = __builtin_bswap32(s_mem + 40); // next: Node 3

  // Node 3: genre (offset +40)
  uint8_t* n3 = p + 40;
  n3[1] = 0x81; // INTEGER
  *reinterpret_cast<uint32_t*>(n3 + 4) = __builtin_bswap32(0x7CAFCC07); // genre
  *reinterpret_cast<uint32_t*>(n3 + 8) = __builtin_bswap32(genre);
  *reinterpret_cast<uint32_t*>(n3 + 12) = __builtin_bswap32(s_mem + 56); // next: Node 4

  // Node 4: path (offset +56)
  uint8_t* n4 = p + 56;
  n4[1] = 0x83; // STRING
  *reinterpret_cast<uint32_t*>(n4 + 4) = __builtin_bswap32(0xF4AB74F0); // path
  *reinterpret_cast<uint32_t*>(n4 + 8) = __builtin_bswap32(path_guest);
  *reinterpret_cast<uint32_t*>(n4 + 12) = 0x00000000; // NULL terminator

  return s_mem;
}

static uint32_t ResolveSymbolNode(uint8_t* base, uint32_t csum) {
  if (!base) return 0;

  // 1. Check global hash table at 0x82542DA4 (disassembly of sub_820A3480)
  uint32_t table_ptr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82542DA4));
  if (IsValidGuestPtr(table_ptr)) {
    uint32_t bucket = ((csum << 2) & 0x3FFC);
    uint32_t node = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + table_ptr + bucket));
    while (node && IsValidGuestPtr(node)) {
      uint32_t node_csum = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 4));
      if (node_csum == csum) {
        return node;
      }
      node = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 16));
    }
  }

  // 2. Check sym_mgr at 0x82542C54
  uint32_t sym_mgr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82542C54));
  if (IsValidGuestPtr(sym_mgr)) {
    uint32_t table = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + sym_mgr + 20));
    if (IsValidGuestPtr(table)) {
      uint32_t shift = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + table + 0));
      uint32_t bucket_array = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + table + 4));
      uint32_t num_buckets = (shift > 0 && shift <= 20) ? (1u << shift) : 0;
      if (IsValidGuestPtr(bucket_array) && num_buckets > 0) {
        uint32_t mask = num_buckets - 1;
        uint32_t b = csum & mask;
        for (int stride : {12, 16}) {
          uint32_t entry = bucket_array + b * stride;
          while (entry && IsValidGuestPtr(entry)) {
            uint32_t node_csum = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + entry + 0));
            uint32_t sym_entry = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + entry + 4));
            if (node_csum == csum) {
              return IsValidGuestPtr(sym_entry) ? sym_entry : entry;
            }
            uint32_t next = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + entry + (stride == 16 ? 12 : 8)));
            if (next == entry) break;
            entry = next;
          }
        }
      }
    }
  }

  // 3. Full guest memory scan fallback (0xB3000000 .. 0xB6000000)
  for (uint32_t addr = 0xB3000000; addr < 0xB6000000; addr += 4) {
    if (!GuestRangeReadable(addr, 4)) {
      addr = (addr + 0x10000) & ~0xFFFF;
      continue;
    }
    uint32_t val = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr));
    if (val == csum) {
      PROBE_VERBOSE_LOG("[SCAN HIT] Symbol csum=0x%08X found at guest 0x%08X (+4=0x%08X +8=0x%08X)",
                csum, addr,
                __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr + 4)),
                __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr + 8)));
      return addr;
    }
  }

  // Also scan 0x82000000 .. 0x82600000
  for (uint32_t addr = 0x82400000; addr < 0x82600000; addr += 4) {
    if (!GuestRangeReadable(addr, 4)) {
      addr = (addr + 0x10000) & ~0xFFFF;
      continue;
    }
    uint32_t val = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr));
    if (val == csum) {
      PROBE_VERBOSE_LOG("[SCAN HIT] Symbol csum=0x%08X found at guest 0x%08X (+4=0x%08X +8=0x%08X)",
                csum, addr,
                __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr + 4)),
                __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr + 8)));
      return addr;
    }
  }

  return 0;
}

static uint32_t LookupSymbolHashTable(uint8_t* base, uint32_t target_csum) {
  if (!base || !IsValidGuestPtr(0x82542DA4)) return 0;
  uint32_t script_table = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82542DA4));
  if (!IsValidGuestPtr(script_table)) return 0;

  uint32_t offset = (target_csum << 2) & 0x3FFC;
  uint32_t cur = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + script_table + offset));

  PROBE_VERBOSE_LOG("[QB HASH LOOKUP] target_csum=0x%08X table=0x%08X offset=0x%04X head=0x%08X",
            target_csum, script_table, offset, cur);

  for (int step = 0; step < 64 && cur && IsValidGuestPtr(cur); ++step) {
    uint32_t csum = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cur + 4));
    uint32_t next = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cur + 16));
    if (csum == target_csum) {
      uint32_t target = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cur + 12));
      PROBE_VERBOSE_LOG("   [QB HASH HIT] step=%d node=0x%08X csum=0x%08X -> target=0x%08X (next=0x%08X)",
                step, cur, csum, target, next);
      return target;
    }
    cur = next;
  }

  PROBE_VERBOSE_LOG("[QB HASH LOOKUP] target_csum=0x%08X NOT FOUND in bucket 0x%04X", target_csum, offset);
  return 0;
}

static void InjectCustomTracks(PPCContext& ctx, uint8_t* base, uint32_t carray_ptr, uint32_t custom_count) {
  EnsureUserTracksScanned();
  if (g_user_tracks.empty() || custom_count == 0) {
    PROBE_LOG("[INJECT HOOK 1] No custom tracks present. CArray unmodified (100%% vanilla).");
    return;
  }
  if (custom_count > g_user_tracks.size()) custom_count = static_cast<uint32_t>(g_user_tracks.size());
  if (custom_count > static_cast<uint32_t>(thaw::audio::kMaxCustomSlots)) {
    custom_count = static_cast<uint32_t>(thaw::audio::kMaxCustomSlots);
  }

  // Route B (v3): Allocate 512-track names and titles buffers if not already allocated
  constexpr uint32_t kBufTracks = static_cast<uint32_t>(thaw::audio::kMaxTotalTracks);
  if (g_playlist_names_guest_addr[0] == 0) {
    g_playlist_names_guest_addr[0] = GuestAlloc(ctx, base, kBufTracks * 40);
    g_playlist_names_guest_addr[1] = GuestAlloc(ctx, base, kBufTracks * 40);
    g_reallocated_titles_guest_addr = GuestAlloc(ctx, base, kBufTracks * 100);

    if (g_playlist_names_guest_addr[0] && IsValidGuestPtr(g_playlist_names_guest_addr[0])) {
      memset(base + g_playlist_names_guest_addr[0], 0, kBufTracks * 40);
    }
    if (g_playlist_names_guest_addr[1] && IsValidGuestPtr(g_playlist_names_guest_addr[1])) {
      memset(base + g_playlist_names_guest_addr[1], 0, kBufTracks * 40);
    }
    if (g_reallocated_titles_guest_addr && IsValidGuestPtr(g_reallocated_titles_guest_addr)) {
      memset(base + g_reallocated_titles_guest_addr, 0, kBufTracks * 100);
    }

    PROBE_LOG("[ROUTE B] Allocated %u-track buffers: playlist0_names=0x%08X, playlist1_names=0x%08X, titles=0x%08X",
              kBufTracks, g_playlist_names_guest_addr[0], g_playlist_names_guest_addr[1],
              g_reallocated_titles_guest_addr);
  }

  uint32_t old_size = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + carray_ptr + 4));
  uint32_t old_data_ptr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + carray_ptr + 8));

  if (old_size != 63) {
    PROBE_LOG("[INJECT HOOK 1] Aborting: carray size=%u != 63", old_size);
    return;
  }

  PROBE_LOG("[INJECT HOOK 1] Inyectando M=%u canciones custom en playlist_tracks (carray=0x%08X, old_size=%u, old_data=0x%08X)...",
            custom_count, carray_ptr, old_size, old_data_ptr);

  uint32_t new_size = 63 + custom_count;
  uint32_t new_data_ptr = GuestAlloc(ctx, base, new_size * 4);
  if (!new_data_ptr || !IsValidGuestPtr(new_data_ptr)) {
    PROBE_LOG("[INJECT HOOK 1] Error: GuestAlloc fallo al asignar nuevo data_ptr!");
    return;
  }

  // Copiar 63 punteros originales
  memcpy(base + new_data_ptr, base + old_data_ptr, 63 * 4);

  // Crear y apendear los structs custom
  for (uint32_t i = 0; i < custom_count; ++i) {
    const auto& def = g_user_tracks[i];
    char path_buf[128];
    std::string slot_name = thaw::audio::FormatCustomSlotName(static_cast<int>(i));
    snprintf(path_buf, sizeof(path_buf), "music\\vag\\songs\\%s", slot_name.c_str());
    uint32_t track_struct = BuildTrackStruct(ctx, base, def.artist.c_str(), def.title.c_str(), path_buf, 2);
    *reinterpret_cast<uint32_t*>(base + new_data_ptr + (63 + i) * 4) = __builtin_bswap32(track_struct);
    PROBE_LOG("   [HOOK 1] Pista Custom %02u (Slot %02u): struct=0x%08X '%s: %s' path='%s' (active=%s)",
              i, 63 + i, track_struct, def.artist.c_str(), def.title.c_str(), path_buf,
              def.is_active ? "YES" : "NO_EMPTY");
  }

  // Actualizar CArray
  *reinterpret_cast<uint32_t*>(base + carray_ptr + 4) = __builtin_bswap32(new_size);
  *reinterpret_cast<uint32_t*>(base + carray_ptr + 8) = __builtin_bswap32(new_data_ptr);

  PROBE_LOG("[INJECT HOOK 1] Inyeccion completada exitosamente! CArray actualizado: size 63 -> %u, data_ptr 0x%08X -> 0x%08X",
            new_size, old_data_ptr, new_data_ptr);
}

static uint32_t s_cached_target = 0;
static bool s_injecting = false;

// 37.1 / 37.2 GetArraySize Hook (F2 compliant)
extern "C" void ThawProbe_GetArraySize(PPCContext& ctx, uint8_t* base) {
  g_getarraysize_total_calls++;
  uint32_t pParams = ctx.r3.u32;
  uint32_t pScript = ctx.r4.u32;

  // 5) Flag anti-reentrancia activo durante la inyeccion
  if (s_injecting) {
    sub_82114F08_real(ctx, base);
    return;
  }

  if (base && IsValidGuestPtr(pParams) && IsValidGuestPtr(pScript)) {
    PPCContext probe_ctx = ctx;
    probe_ctx.r5.s64 = 1;
    probe_ctx.r30.u64 = probe_ctx.r3.u64;
    probe_ctx.r29.u64 = probe_ctx.r4.u64;
    sub_82114B98(probe_ctx, base);
    uint32_t carray_addr = probe_ctx.r3.u32;

    if (IsValidGuestPtr(carray_addr)) {
      // 1) Fast-path por comparacion con puntero cacheado de target
      if (s_cached_target != 0) {
        if (carray_addr != s_cached_target) {
          sub_82114F08_real(ctx, base);
          return;
        }
      } else {
        // 2) Re-resolver el simbolo por tabla hash formal (Round 11 §46.1)
        s_cached_target = LookupSymbolHashTable(base, 0x34E4D9E2);

        // 3) Si no se encontro o carray != target -> salir inmediatamente
        if (s_cached_target == 0 || carray_addr != s_cached_target) {
          sub_82114F08_real(ctx, base);
          return;
        }
      }

      // 4) Si elem_type != 10 || size != 63 -> salir inmediatamente
      uint8_t elem_type = base[carray_addr + 2];
      uint32_t arr_size = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + carray_addr + 4));

      PROBE_VERBOSE_LOG("[GETARRAYSIZE TARGET MATCH] carray=0x%08X target=0x%08X elem_type=0x%02X size=%u",
                carray_addr, s_cached_target, elem_type, arr_size);

      if (elem_type != 10 || arr_size != 63) {
        sub_82114F08_real(ctx, base);
        return;
      }

      EnsureUserTracksScanned();
      if (g_user_tracks.empty()) {
        PROBE_LOG("[GETARRAYSIZE] No custom tracks found. Running 100%% VANILLA mode.");
        sub_82114F08_real(ctx, base);
        return;
      }
      uint32_t m_count = static_cast<uint32_t>(g_user_tracks.size());
      if (m_count > static_cast<uint32_t>(thaw::audio::kMaxCustomSlots)) {
        m_count = static_cast<uint32_t>(thaw::audio::kMaxCustomSlots);
      }
      const char* env_m = getenv("THAW_CUSTOM_M");
      if (env_m) {
        int m_val = atoi(env_m);
        if (m_val >= 1 && m_val <= thaw::audio::kMaxCustomSlots) m_count = (uint32_t)m_val;
      }

      s_injecting = true;
      InjectCustomTracks(ctx, base, carray_addr, m_count);
      s_injecting = false;
    }
  }

  // Dejar correr sub_82114F08_real SIN tocar r3!
  sub_82114F08_real(ctx, base);
}

// 37.1 / 37.3 AddMusicTrack CFunc Hook
extern "C" void ThawProbe_AddMusicTrackCFunc(PPCContext& ctx, uint8_t* base) {
  g_addmusictrack_cfunc_total_calls++;
  uint32_t pParams = ctx.r3.u32;
  uint32_t pScript = ctx.r4.u32;
  uint32_t lr = uint32_t(ctx.lr);
  uint64_t ms = GetProbeMs();

  PROBE_VERBOSE_LOG("[ADDMUSICTRACK CFUNC #%u @ %llums] pParams=0x%08X pScript=0x%08X lr=0x%08X",
                    g_addmusictrack_cfunc_total_calls, (unsigned long long)ms,
                    pParams, pScript, lr);

  if (base && IsValidGuestPtr(pScript) && g_addmusictrack_cfunc_total_calls <= 3) {
    uint32_t s_w0 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 0));
    uint32_t s_w1 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 4));
    uint32_t s_w2 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 8));
    uint32_t s_w3 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 12));
    uint32_t s_w4 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 16));
    uint32_t s_w5 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 20));
    uint32_t s_w6 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 24));
    uint32_t s_w7 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pScript + 28));
    PROBE_VERBOSE_LOG("   [CALLER SCRIPT] pScript=0x%08X: [0]=0x%08X [4]=0x%08X [8]=0x%08X [12]=0x%08X [16]=0x%08X [20]=0x%08X [24]=0x%08X [28]=0x%08X",
                      pScript, s_w0, s_w1, s_w2, s_w3, s_w4, s_w5, s_w6, s_w7);

    for (uint32_t cand : {s_w2, s_w3, s_w4, s_w5}) {
      if (IsValidGuestPtr(cand)) {
        char hex_bc[129] = {0};
        for (int b = 0; b < 32; ++b) {
          snprintf(hex_bc + (b * 2), 3, "%02X", base[cand + b]);
        }
        PROBE_VERBOSE_LOG("     caller_bc 0x%08X: %s", cand, hex_bc);
      }
    }
  }

  sub_821198F0_real(ctx, base);
}

// 25.1 / 31.4 / 31.5 AddMusicTrack (sub_820C2F30)
void ThawProbe_sub_820C2F30(PPCContext& ctx, uint8_t* base) {
  g_sub_820C2F30_calls++;
  uint32_t r3 = ctx.r3.u32;
  uint32_t playlist_idx = ctx.r4.u32;
  uint32_t r5 = ctx.r5.u32;
  uint64_t ms = GetProbeMs();

  uint32_t p0_tracks_before = 0;
  uint32_t p1_tracks_before = 0;
  if (base) {
    p0_tracks_before = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3200));
    p1_tracks_before = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3248 + 3200));
  }

  const char* name_str = SafeGuestStr(base, r3, 40);
  const char* title_str = SafeGuestStr(base, r5, 100);

  PROBE_VERBOSE_LOG("AddMusicTrack ENTER (#%u @ %llums): name_ptr=0x%08X ('%s') playlist_idx=%u title_ptr=0x%08X ('%s') | P0_before=%u P1_before=%u",
                    g_sub_820C2F30_calls, (unsigned long long)ms,
                    r3, name_str, playlist_idx, r5, title_str, p0_tracks_before, p1_tracks_before);

  sub_820C2F30_real(ctx, base);

  uint32_t p0_tracks_after = 0;
  uint32_t p1_tracks_after = 0;
  if (base) {
    p0_tracks_after = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3200));
    p1_tracks_after = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3248 + 3200));
  }

  PROBE_VERBOSE_LOG("AddMusicTrack EXIT (#%u): ret=%llu | P0_after=%u P1_after=%u",
                    g_sub_820C2F30_calls, (unsigned long long)ctx.r3.u64, p0_tracks_after, p1_tracks_after);
}

// 25.2 / 31.4 ClearMusicTrackList (sub_820C30C0)
void ThawProbe_sub_820C30C0(PPCContext& ctx, uint8_t* base) {
  uint32_t playlist_idx = ctx.r3.u32;
  uint32_t p0_tracks_before = 0;
  uint32_t p1_tracks_before = 0;
  if (base) {
    p0_tracks_before = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3200));
    p1_tracks_before = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3248 + 3200));
  }

  PROBE_VERBOSE_LOG("ClearMusicTrackList ENTER: playlist_idx=%u | P0_before=%u P1_before=%u",
                    playlist_idx, p0_tracks_before, p1_tracks_before);

  sub_820C30C0_real(ctx, base);

  uint32_t p0_tracks_after = 0;
  uint32_t p1_tracks_after = 0;
  if (base) {
    p0_tracks_after = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3200));
    p1_tracks_after = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3248 + 3200));
  }

  PROBE_VERBOSE_LOG("ClearMusicTrackList EXIT | P0_after=%u P1_after=%u",
                    p0_tracks_after, p1_tracks_after);
}

static uint32_t g_PendingCustomChecksum = 0;
static int g_PendingCustomIndex = -1;
static uint32_t g_BoundMusicContext = 0;

static int g_ActiveCustomIndex = -1;
static bool g_CustomAudioEOFReached = false;
static int g_CustomAudioDrainFrames = 0;
static bool g_CustomAudioEOFFired = false;
static uint8_t* g_GuestBase = nullptr;
static uint32_t g_swaps_count = 0;
static std::chrono::steady_clock::time_point g_track_start_time{};

static bool LoadCustomAudio(int custom_idx) {
  g_CustomAudioEOFReached = false;
  g_CustomAudioDrainFrames = 0;
  g_CustomAudioEOFFired = false;
  g_ActiveCustomIndex = custom_idx;

  if (custom_idx < 0 || custom_idx >= static_cast<int>(g_user_tracks.size())) {
    PROBE_LOG("[CUSTOM AUDIO] Invalid custom_idx %d", custom_idx);
    g_active_decoder.Close();
    return false;
  }

  const auto& track = g_user_tracks[custom_idx];
  if (!track.is_active || track.filepath.empty()) {
    PROBE_LOG("[CUSTOM AUDIO] Slot %d is EMPTY/INACTIVE. Skipping playback.", custom_idx);
    g_active_decoder.Close();
    g_CustomAudioEOFReached = true;
    return false;
  }
  PROBE_LOG("[CUSTOM AUDIO] Loading custom track %d: '%s' - '%s' from '%s'",
            custom_idx, track.artist.c_str(), track.title.c_str(), track.filepath.c_str());

  if (!g_active_decoder.Open(track.filepath)) {
    PROBE_LOG("[CUSTOM AUDIO] Failed to open audio decoder for '%s'!", track.filepath.c_str());
    return false;
  }

  return true;
}

static bool VirtualHook_IsVirtual(uint32_t guest_ptr) {
  return (g_BoundMusicContext != 0 && guest_ptr == g_BoundMusicContext && g_ActiveCustomIndex >= 0);
}

static size_t VirtualHook_GetPcmData(uint32_t guest_ptr, uint8_t* out_buffer, size_t max_bytes, bool* out_eof) {
  if (guest_ptr != g_BoundMusicContext || !g_active_decoder.IsOpen()) {
    if (out_eof) *out_eof = true;
    return 0;
  }

  size_t bytes_read = g_active_decoder.ReadPcm(out_buffer, max_bytes, out_eof);

  // 56.1: Isolation test support - force digital silence if requested
  if (getenv("THAW_SILENCE_TEST") != nullptr && bytes_read > 0) {
    memset(out_buffer, 0, bytes_read);
  }

  static bool s_logged_first_24 = false;
  if (!s_logged_first_24 && bytes_read >= 24) {
    s_logged_first_24 = true;
    char hex_dump[128] = {0};
    for (int b = 0; b < 24; ++b) {
      snprintf(hex_dump + b * 3, 4, "%02x ", out_buffer[b]);
    }
    PROBE_VERBOSE_LOG("[57.1 OUTPUT_RB DUMP] First 24 bytes written to output_rb: %s", hex_dump);
  }

  if (out_eof && *out_eof) {
    if (!g_CustomAudioEOFReached) {
      g_CustomAudioEOFReached = true;
      PROBE_VERBOSE_LOG("[66.2 EOF STEP 1 @ %llums] get_pcm_data: is_eof=true (total_bytes_fed=%zu)",
                (unsigned long long)GetProbeMs(), g_active_decoder.total_bytes_fed());
    }
  }

  return bytes_read;
}

static void VirtualHook_OnSwapInput(uint32_t guest_ptr) {
  g_swaps_count++;
  PROBE_VERBOSE_LOG("[VIRTUAL PCM] SwapInputBuffer consumed (total swaps=%u): THAW guest WAD streaming pump cycled (context 0x%08X).",
                    g_swaps_count, guest_ptr);
}

static void VirtualHook_OnStreamEnd(uint32_t guest_ptr, uint32_t read_offset, uint32_t write_offset) {
  PROBE_LOG("[66.2 EOF STEP 4 @ %llums] on_stream_end: Ring buffer empty & drained (read_offset=%u, write_offset=%u)! Custom song %d finished. Triggering native EOF...",
            (unsigned long long)GetProbeMs(), read_offset, write_offset, g_ActiveCustomIndex);

  g_active_decoder.Close();

  if (g_GuestBase && IsValidGuestPtr(0x82554F50)) {
    uint32_t ctrl = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(g_GuestBase + 0x82554F50));
    if (ctrl && IsValidGuestPtr(ctrl)) {
      uint32_t old_inflight = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(g_GuestBase + ctrl + 136));
      uint32_t voice = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(g_GuestBase + ctrl + 60));
      // Set is_eof (+121) = 1 in guest music controller
      *reinterpret_cast<uint8_t*>(g_GuestBase + ctrl + 121) = 1;
      // Ensure in_flight_xma (+136) is 0 so sub_820C83D0 returns 1 (track finished)
      *reinterpret_cast<uint32_t*>(g_GuestBase + ctrl + 136) = 0;
      PROBE_LOG("[66.2 EOF STEP 4 @ %llums] Successfully signaled is_eof (+121) = 1 and in_flight (+136) = 0 (old inflight=%u) on music_ctrl 0x%08X (voice=0x%08X)!",
                (unsigned long long)GetProbeMs(), old_inflight, ctrl, voice);
    }
  }

  g_BoundMusicContext = 0;
  g_PendingCustomIndex = -1;
  PROBE_LOG("[58.2 VIRTUAL COUNT] Number of active virtual XMA contexts: 0 (stream ended)");
}

extern "C" void ThawProbe_sub_820C83D0(PPCContext& ctx, uint8_t* base, uint32_t ctrl_ptr) {
  (void)ctx;
  uint32_t music_ctrl = 0;
  if (base && IsValidGuestPtr(0x82554F50)) {
    music_ctrl = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82554F50));
  }
  if (ctrl_ptr == music_ctrl) {
    PROBE_LOG("[66.2 EOF STEP 5 @ %llums] sub_820C83D0 returned 1 for music_ctrl=0x%08X (is_eof=1, inflight=0)! Signaling EOF to THAW sequencer.",
              (unsigned long long)GetProbeMs(), ctrl_ptr);
  }
}

extern "C" void ThawProbe_sub_820C6F68(PPCContext& ctx, uint8_t* base, uint32_t slot_ptr) {
  (void)ctx;
  (void)base;
  PROBE_LOG("[66.2 EOF STEP 6 @ %llums] sub_820C6F68 called for slot_ptr=0x%08X: destroying controller and advancing sequencer.",
            (unsigned long long)GetProbeMs(), slot_ptr);
}

static void VirtualHook_OnRelease(uint32_t guest_ptr) {
  if (guest_ptr == g_BoundMusicContext) {
    PROBE_LOG("[58.3 XMA RELEASE] Context 0x%08X released from pool! Cleared music virtual binding.", guest_ptr);
    g_BoundMusicContext = 0;
    PROBE_LOG("[58.2 VIRTUAL COUNT] Number of active virtual XMA contexts: 0 (context released)");
  }
}

// 25.3 PlayMusicTrack (sub_820C7590)
void ThawProbe_sub_820C7590(PPCContext& ctx, uint8_t* base) {
  uint32_t track_checksum = ctx.r3.u32;
  float vol = ctx.f1.f32;
  uint32_t p0_tracks = 0;
  if (base) {
    p0_tracks = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3200));
  }

  EnsureUserTracksScanned();

  int custom_idx = -1;
  for (size_t i = 0; i < g_user_tracks.size(); ++i) {
    if (g_user_tracks[i].checksum == track_checksum) {
      custom_idx = static_cast<int>(i);
      break;
    }
  }

  // Hook 1b: Expand catalog table g_pMusicTrackTable at 0x82554EB4
  if (base && IsValidGuestPtr(0x82554EB4) && IsValidGuestPtr(0x82554EB8)) {
    uint32_t table_count = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82554EB8));
    uint32_t table_ptr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82554EB4));
    if (table_count == 111 && table_ptr && IsValidGuestPtr(table_ptr)) {
      uint32_t custom_m = static_cast<uint32_t>(g_user_tracks.size());
      if (custom_m > static_cast<uint32_t>(thaw::audio::kMaxCustomSlots)) {
        custom_m = static_cast<uint32_t>(thaw::audio::kMaxCustomSlots);
      }
      if (custom_m > 0) {
        uint32_t new_count = 111 + custom_m;
        uint32_t new_table = GuestAlloc(ctx, base, new_count * 20);
        if (new_table && IsValidGuestPtr(new_table)) {
          // Copy 111 original entries
          memcpy(base + new_table, base + table_ptr, 111 * 20);
          // Append M custom entries
          for (uint32_t i = 0; i < custom_m; ++i) {
            uint8_t* entry = base + new_table + (111 + i) * 20;
            *reinterpret_cast<uint32_t*>(entry + 0) = __builtin_bswap32(g_user_tracks[i].checksum);
            *reinterpret_cast<uint32_t*>(entry + 4) = __builtin_bswap32(0); // offset = 0 in WAD
            *reinterpret_cast<uint32_t*>(entry + 8) = __builtin_bswap32(0xFFFFF800); // 4 GB (aligned 2048) -> 32767 swaps
            *reinterpret_cast<uint32_t*>(entry + 12) = __builtin_bswap32(48000); // 48000 Hz
            entry[16] = 1; // byte16
            entry[17] = 0;
            entry[18] = 0;
            entry[19] = 2; // stereo
          }
          *reinterpret_cast<uint32_t*>(base + 0x82554EB4) = __builtin_bswap32(new_table);
          *reinterpret_cast<uint32_t*>(base + 0x82554EB8) = __builtin_bswap32(new_count);
          PROBE_LOG("[HOOK 1b] Expanded music catalog table: 0x%08X (111 entries) -> 0x%08X (%u entries) with length=0xFFFFF800",
                    table_ptr, new_table, new_count);
        }
      }
    }
  }

  if (custom_idx >= 0) {
    g_PendingCustomChecksum = track_checksum;
    g_PendingCustomIndex = custom_idx;
    g_swaps_count = 0;
    g_track_start_time = std::chrono::steady_clock::now();
    LoadCustomAudio(custom_idx);
  } else {
    g_PendingCustomChecksum = 0;
    g_PendingCustomIndex = -1;
    g_BoundMusicContext = 0;
  }

  static uint32_t s_play_music_track_calls = 0;
  s_play_music_track_calls++;
  if (s_play_music_track_calls > 1) {
    PROBE_LOG("[66.2 EOF STEP 7] Sequencer advanced: PlayMusicTrack called for track=0x%08X (custom=%s%d, call #%u)",
              track_checksum, (custom_idx >= 0 ? "YES idx=" : "NO"), custom_idx, s_play_music_track_calls);
  }

  PROBE_LOG("[PLAYMUSICTRACK ENTER @ %llums] track_csum=0x%08X (custom=%s%d) vol=%.3f | P0 num_tracks=%u",
            (unsigned long long)GetProbeMs(), track_checksum,
            (custom_idx >= 0 ? "YES idx=" : "NO"), custom_idx,
            vol, p0_tracks);

  sub_820C7590_real(ctx, base);

  uint32_t play_state = 0;
  if (base && IsValidGuestPtr(0x82553E54)) {
    play_state = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82553E54));
  }

  PROBE_LOG("[PLAYMUSICTRACK EXIT @ %llums] ret=%llu (csum=0x%08X custom=%s%d) | State=%u",
            (unsigned long long)GetProbeMs(), (unsigned long long)ctx.r3.u64, track_checksum,
            (custom_idx >= 0 ? "YES idx=" : "NO"), custom_idx, play_state);
}

// 25.4 XMAInitializeContext (sub_824AE7E8)
void ThawProbe_XMAInitializeContext(PPCContext& ctx, uint8_t* base) {
  uint32_t pContext = ctx.r3.u32;
  uint32_t pInit = ctx.r4.u32;
  uint32_t lr = ctx.lr;
  uint32_t caller_voice = ctx.r29.u32; // In sub_824AE7E8, r29 is the Voice Object pointer

  int matched_slot = -1;
  const char* slot_names[5] = { "Ambient (0)", "Voice 1 (1)", "Voice 2 (2)", "Music (3)", "SFX/Other (4)" };
  uint32_t slot_ctrls[5] = {0};
  uint32_t slot_voices[5] = {0};
  uint32_t slot_ib0s[5] = {0};

  uint32_t pInit_ib0 = 0;
  if (base && pInit != 0 && IsValidGuestPtr(pInit)) {
    pInit_ib0 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + pInit + 0));
  }

  if (base) {
    for (int s = 0; s < 5; ++s) {
      if (IsValidGuestPtr(0x82554ED8 + s * 40)) {
        uint32_t s_ctrl = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82554ED8 + s * 40));
        slot_ctrls[s] = s_ctrl;
        if (s_ctrl && IsValidGuestPtr(s_ctrl)) {
          uint32_t s_ib0 = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + s_ctrl + 4));
          uint32_t s_voice = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + s_ctrl + 60));
          slot_ib0s[s] = s_ib0;
          slot_voices[s] = s_voice;
          if (caller_voice != 0 && s_voice == caller_voice) {
            matched_slot = s;
          } else if (pInit_ib0 != 0 && s_ib0 == pInit_ib0) {
            matched_slot = s;
          }
        }
      }
    }
  }

  bool is_music_stream = (matched_slot == 3) ||
                         (slot_voices[3] != 0 && caller_voice == slot_voices[3]) ||
                         (slot_ib0s[3] != 0 && pInit_ib0 == slot_ib0s[3]);

  PROBE_VERBOSE_LOG("[58.1 XMA INIT] pContext=0x%08X lr=0x%08X voice=0x%08X ib0=0x%08X -> Stream Slot: %s | music_ctrl=0x%08X music_ib0=0x%08X music_voice=0x%08X | custom_pending=0x%08X (idx=%d)",
                    pContext, lr, caller_voice, pInit_ib0,
                    (matched_slot >= 0 ? slot_names[matched_slot] : "Non-stream / Generic SFX"),
                    slot_ctrls[3], slot_ib0s[3], slot_voices[3], g_PendingCustomChecksum, g_PendingCustomIndex);

  // Exclusive binding: ONLY bind if this initialization belongs to Stream Slot 3 (Music)
  // AND a custom track has been requested (g_PendingCustomChecksum != 0)
  if (is_music_stream && g_PendingCustomIndex >= 0) {
    g_BoundMusicContext = pContext;
    PROBE_LOG("   [HOOK 2 BINDING SUCCESS] Exclusively bound Slot 3 Music track idx=%d (csum=0x%08X) to pContext=0x%08X (ib0=0x%08X)",
              g_PendingCustomIndex, g_PendingCustomChecksum, pContext, pInit_ib0);
    PROBE_VERBOSE_LOG("[58.2 VIRTUAL COUNT] Number of active virtual XMA contexts: 1 (exclusive context 0x%08X)",
                      g_BoundMusicContext);
    // Immediately clear pending request so NO OTHER STREAM can hijack this binding
    g_PendingCustomChecksum = 0;
    g_PendingCustomIndex = -1;
  } else {
    PROBE_VERBOSE_LOG("[58.2 VIRTUAL COUNT] Number of active virtual XMA contexts: %u (pContext 0x%08X not music custom)",
                      (g_BoundMusicContext != 0 ? 1 : 0), pContext);
  }

  PROBE_VERBOSE_LOG("XMAInitializeContext ENTER: pContext=0x%08X pInit=0x%08X", pContext, pInit);

  if (base && pInit != 0 && IsValidGuestPtr(pInit)) {
    const uint8_t* raw = base + pInit;
    uint32_t ib0_ptr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 0));
    uint32_t ib0_pkts = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 4));
    uint32_t ib1_ptr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 8));
    uint32_t ib1_pkts = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 12));
    uint32_t ib_read_offset = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 16));
    uint32_t ob_ptr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 20));
    uint32_t ob_blocks = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 24));
    uint32_t work_buf = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 28));
    uint32_t subframe_decode_count = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 32));
    uint32_t channel_count = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 36));
    uint32_t sample_rate = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 40));
    uint32_t loop_start = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 44));
    uint32_t loop_end = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(raw + 48));
    uint8_t loop_count = raw[52];
    uint8_t loop_subframe_end = raw[53];
    uint8_t loop_subframe_skip = raw[54];

    PROBE_VERBOSE_LOG("  XMA_CONTEXT_INIT PARSED: ib0=0x%08X (pkts=%u) ib1=0x%08X (pkts=%u) read_off=%u | ob_ptr=0x%08X ob_blocks=%u (%u bytes) | work_buf=0x%08X | ch=%u srate=%u (%s) | subframes=%u",
                      ib0_ptr, ib0_pkts, ib1_ptr, ib1_pkts, ib_read_offset,
                      ob_ptr, ob_blocks, ob_blocks * 256,
                      work_buf, channel_count, sample_rate, XmaSampleRateToStr(sample_rate),
                      subframe_decode_count);
    PROBE_VERBOSE_LOG("  XMA_CONTEXT_INIT LOOP: start=%u end=%u count=%u subframe_end=%u subframe_skip=%u",
                      loop_start, loop_end, loop_count, loop_subframe_end, loop_subframe_skip);
  }

  __imp__XMAInitializeContext(ctx, base);

  if (base && pContext != 0 && IsValidGuestPtr(pContext)) {
    rex::audio::XMA_CONTEXT_DATA cdata(base + pContext);
    uint32_t ob_phys = cdata.output_buffer_ptr;
    uint32_t ob_blocks = cdata.output_buffer_block_count;
    uint32_t ob_valid = cdata.output_buffer_valid;
    uint32_t stereo = cdata.is_stereo;
    uint32_t srate_enum = cdata.sample_rate;
    PROBE_VERBOSE_LOG("  XMA_CONTEXT_DATA: ob_ptr_phys=0x%08X ob_blocks=%u valid=%u stereo=%u srate_enum=%u (%s)",
                      ob_phys, ob_blocks, ob_valid, stereo, srate_enum,
                      XmaSampleRateToStr(srate_enum));
  }
}

// 52.2: Instrument sub_820C8178 (voice destruction check) and sub_820C83D0 (EOF controller check)
extern "C" void sub_820C8178(PPCContext& ctx, uint8_t* base) {
  uint32_t ctrl = ctx.r3.u32;
  uint32_t voice_before = 0;
  if (base && IsValidGuestPtr(ctrl)) {
    voice_before = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctrl + 64));
  }
  __imp__sub_820C8178(ctx, base);
  uint32_t voice_after = 0;
  if (base && IsValidGuestPtr(ctrl)) {
    voice_after = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctrl + 64));
  }
  if (voice_before != 0 && voice_after == 0) {
    PROBE_VERBOSE_LOG("[PATH B: SUB_820C8178 VOICE DESTROYED] ctrl=0x%08X: voice 0x%08X closed by sub_820C8178 (voice starvation detected)",
                      ctrl, voice_before);
  }
}

extern "C" void sub_820C83D0(PPCContext& ctx, uint8_t* base) {
  uint32_t ctrl = ctx.r3.u32;
  uint8_t is_eof = 0;
  uint32_t inflight = 0;
  if (base && IsValidGuestPtr(ctrl)) {
    is_eof = *reinterpret_cast<const uint8_t*>(base + ctrl + 121);
    inflight = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctrl + 136));
  }
  __imp__sub_820C83D0(ctx, base);
  if (ctx.r3.u32 == 1) {
    PROBE_VERBOSE_LOG("[PATH A: SUB_820C83D0 EOF RETURNED 1] ctrl=0x%08X: is_eof=%u inflight=%u -> drives loc_820C66C0 controller destruction!",
                      ctrl, is_eof, inflight);
  }
}

static bool g_crc_test_done = false;
static bool g_full_catalog_dumped = false;
static bool g_playlist_tracks_dumped = false;
static uint32_t g_last_stable_tracks = 0;
static int g_stable_frames = 0;
static uint32_t g_frame_counter = 0;

static void DumpScriptStruct(uint8_t* base, uint32_t struct_addr, const char* prefix) {
  if (!IsValidGuestPtr(struct_addr)) return;
  // If struct_addr points to CScriptStructure, head is at +4
  uint32_t node = struct_addr;
  uint32_t possible_head = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + struct_addr + 4));
  if (IsValidGuestPtr(possible_head)) {
    node = possible_head;
  }

  int count = 0;
  while (node && IsValidGuestPtr(node) && count < 20) {
    uint8_t type_byte = *(base + node + 1);
    uint8_t elem_type = type_byte & 0x7F;
    uint32_t key_csum = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 4));
    uint32_t val = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 8));
    uint32_t next = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 12));

    const char* key_name = "unknown";
    if (key_csum == 0xB7205D14) key_name = "band";
    else if (key_csum == 0xA43E2533) key_name = "track_title";
    else if (key_csum == 0x7CAFCC07) key_name = "genre";
    else if (key_csum == 0xF4AB74F0) key_name = "path";
    else if (key_csum == 0x14BADF8A) key_name = "tracktitle";
    else if (key_csum == 0x389129E4) key_name = "flag_perm";
    else if (key_csum == 0x7321A8D6) key_name = "type";
    else if (key_csum == 0x40C698AF) key_name = "id";

    if (elem_type == 3 && IsValidGuestPtr(val)) {
      const char* s = SafeGuestStr(base, val, 120);
      PROBE_VERBOSE_LOG("%s node 0x%08X: key=0x%08X (%s) type=STRING(3) [raw_type=0x%02X] ptr=0x%08X str='%s'",
                        prefix, node, key_csum, key_name, type_byte, val, s);
    } else if (elem_type == 1) {
      PROBE_VERBOSE_LOG("%s node 0x%08X: key=0x%08X (%s) type=INT(1) [raw_type=0x%02X] val=%u (0x%X)",
                        prefix, node, key_csum, key_name, type_byte, val, val);
    } else if (elem_type == 10) {
      PROBE_VERBOSE_LOG("%s node 0x%08X: key=0x%08X (%s) type=STRUCT(10) [raw_type=0x%02X] ptr=0x%08X",
                        prefix, node, key_csum, key_name, type_byte, val);
    } else if (elem_type == 12) {
      PROBE_VERBOSE_LOG("%s node 0x%08X: key=0x%08X (%s) type=ARRAY(12) [raw_type=0x%02X] ptr=0x%08X",
                        prefix, node, key_csum, key_name, type_byte, val);
    } else if (elem_type == 13) {
      PROBE_VERBOSE_LOG("%s node 0x%08X: key=0x%08X (%s) type=CHECKSUM(13) [raw_type=0x%02X] val=0x%08X",
                        prefix, node, key_csum, key_name, type_byte, val);
    } else {
      PROBE_VERBOSE_LOG("%s node 0x%08X: key=0x%08X (%s) type=%u [raw_type=0x%02X] val=0x%08X",
                        prefix, node, key_csum, key_name, elem_type, type_byte, val);
    }
    node = next;
    count++;
  }
}

static void Probe_InspectArray(uint8_t* base, uint32_t sym_csum, uint32_t sym_entry, uint32_t sym_data) {
  DumpHex256("sym_data", sym_data, base + sym_data);

  uint8_t byte0 = *(base + sym_data + 0);
  uint8_t byte1 = *(base + sym_data + 1);
  uint8_t arr_type = *(base + sym_data + 2);
  uint8_t byte3 = *(base + sym_data + 3);
  uint32_t arr_size = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + sym_data + 4));
  uint32_t data_ptr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + sym_data + 8));

  PROBE_VERBOSE_LOG(">>> [ARRAY DETAIL] csum=0x%08X sym_entry=0x%08X sym_data=0x%08X | byte0=0x%02X byte1=0x%02X type=%u byte3=0x%02X | size=%u data_ptr=0x%08X",
                    sym_csum, sym_entry, sym_data, byte0, byte1, arr_type, byte3, arr_size, data_ptr);

  if (!IsValidGuestPtr(data_ptr) || arr_size == 0) {
    PROBE_VERBOSE_LOG("  [ARRAY DETAIL] invalid data_ptr=0x%08X or size=0", data_ptr);
    return;
  }

  // Dump preceding memory around 0xB424E190 to inspect genre strings table
  if (sym_entry >= 0x100) {
    DumpHex256("PRECEDING_MEM_256B", sym_entry - 0x100, base + sym_entry - 0x100);
  }

  // Dump COMPLETE catalogue with genres (all 63 tracks)
  PROBE_VERBOSE_LOG("================== FULL PLAYLIST_TRACKS DUMP (N=%u) ==================", arr_size);
  for (uint32_t idx = 0; idx < arr_size; ++idx) {
    uint32_t elem_val = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + data_ptr + idx * 4));
    if (!IsValidGuestPtr(elem_val)) continue;

    uint32_t head = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + elem_val + 4));
    uint32_t node = head ? head : elem_val;

    std::string band_str = "<none>";
    std::string title_str = "<none>";
    std::string path_str = "<none>";
    int genre_val = -1;

    int ncnt = 0;
    while (node && IsValidGuestPtr(node) && ncnt < 10) {
      uint8_t tbyte = *(base + node + 1);
      uint8_t etype = tbyte & 0x7F;
      uint32_t kcsum = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 4));
      uint32_t val = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 8));
      uint32_t nxt = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + node + 12));

      if (kcsum == 0xB7205D14 && etype == 3) band_str = SafeGuestStr(base, val, 60);
      else if (kcsum == 0xA43E2533 && etype == 3) title_str = SafeGuestStr(base, val, 60);
      else if (kcsum == 0xF4AB74F0 && etype == 3) path_str = SafeGuestStr(base, val, 60);
      else if (kcsum == 0x7CAFCC07 && etype == 1) genre_val = int(val);

      node = nxt;
      ncnt++;
    }

    const char* genre_name = "UNKNOWN";
    if (genre_val == 0) genre_name = "PUNK";
    else if (genre_val == 1) genre_name = "HIP HOP";
    else if (genre_val == 2) genre_name = "ROCK/OTHER";

    PROBE_VERBOSE_LOG("  [TRACK %02u] genre=%d (%s) band='%s' title='%s' path='%s'",
                      idx, genre_val, genre_name, band_str.c_str(), title_str.c_str(), path_str.c_str());
  }
  PROBE_VERBOSE_LOG("================== END OF PLAYLIST_TRACKS DUMP ==================");
}

static void Probe_ScanSymbols(uint8_t* base) {
  uint32_t sym_mgr = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82542C54));
  if (!IsValidGuestPtr(sym_mgr)) {
    PROBE_VERBOSE_LOG("[SYMBOLS] sym_mgr at 0x82542C54 is 0x%08X (not valid yet)", sym_mgr);
    return;
  }

  uint32_t table = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + sym_mgr + 20));
  if (!IsValidGuestPtr(table)) {
    PROBE_VERBOSE_LOG("[SYMBOLS] sym_mgr=0x%08X table at +20 is 0x%08X (not valid)", sym_mgr, table);
    return;
  }

  uint32_t shift = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + table + 0));
  uint32_t bucket_array = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + table + 4));
  uint32_t num_buckets = (shift > 0 && shift <= 20) ? (1u << shift) : 0;

  PROBE_VERBOSE_LOG("[SYMBOLS] sym_mgr=0x%08X table=0x%08X shift=%u num_buckets=%u bucket_array=0x%08X",
                    sym_mgr, table, shift, num_buckets, bucket_array);

  if (!IsValidGuestPtr(bucket_array) || num_buckets == 0) return;

  uint32_t target_csum = 0x34E4D9E2; // playlist_tracks
  bool target_found = false;

  uint32_t mask = num_buckets - 1;
  uint32_t target_bucket = target_csum & mask;
  uint32_t entry = bucket_array + target_bucket * 12;

  while (entry && IsValidGuestPtr(entry)) {
    uint32_t csum = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + entry + 0));
    uint32_t sym_data = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + entry + 4));
    uint32_t next = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + entry + 8));
    if (csum == target_csum) {
      PROBE_VERBOSE_LOG("[SYMBOLS] DIRECT LOOKUP HIT: csum=0x%08X sym_entry=0x%08X sym_data=0x%08X next=0x%08X",
                        csum, entry, sym_data, next);
      target_found = true;
      g_playlist_tracks_dumped = true;
      Probe_InspectArray(base, csum, entry, sym_data);
      break;
    }
    entry = next;
  }

  if (!target_found) {
    for (uint32_t b = 0; b < num_buckets; ++b) {
      uint32_t cur = bucket_array + b * 12;
      while (cur && IsValidGuestPtr(cur)) {
        uint32_t csum = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cur + 0));
        uint32_t sym_data = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cur + 4));
        uint32_t next = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + cur + 8));
        if (csum == target_csum) {
          PROBE_VERBOSE_LOG("[SYMBOLS] FULL SCAN HIT for 0x34E4D9E2: bucket=%u entry=0x%08X sym_data=0x%08X",
                            b, cur, sym_data);
          target_found = true;
          g_playlist_tracks_dumped = true;
          Probe_InspectArray(base, csum, cur, sym_data);
          break;
        }
        cur = next;
      }
      if (target_found) break;
    }
  }

  // Memory scan fallback
  if (!target_found) {
    PROBE_VERBOSE_LOG("--- SCANNING GUEST MEMORY FOR 0x34E4D9E2 ---");
    uint32_t scan_ranges[][2] = {
      { 0x82000000, 0x82600000 },
      { 0xB3000000, 0xB6000000 },
    };
    int hits = 0;
    for (auto& range : scan_ranges) {
      for (uint32_t addr = range[0]; addr < range[1] - 4; addr += 4) {
        if (!GuestRangeReadable(addr, 4)) {
          addr = (addr + 0x10000) & ~0xFFFF;
          continue;
        }
        uint32_t val = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr));
        if (val == target_csum) {
          hits++;
          PROBE_VERBOSE_LOG("[HIT %d] 0x%08X found at guest 0x%08X", hits, target_csum, addr);
          if (hits == 1 && !g_playlist_tracks_dumped) {
            uint32_t sym_data = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr + 8));
            g_playlist_tracks_dumped = true;
            Probe_InspectArray(base, target_csum, addr, sym_data);
          }
        }
      }
    }
  }
}

// 39.2 Test Runtime SDK Memory Allocation API
static void Probe_TestKernelMemoryAlloc() {
  static bool tested = false;
  if (tested) return;
  tested = true;
  try {
    auto* mem = rex::system::kernel_memory();
    if (mem) {
      uint32_t guest_alloc = mem->SystemHeapAlloc(1024, 0x20);
      PROBE_VERBOSE_LOG("[SDK ALLOC TEST] rex::system::kernel_memory()->SystemHeapAlloc(1024) returned guest addr=0x%08X (success=%s)",
                        guest_alloc, (guest_alloc != 0 ? "YES" : "NO"));
    } else {
      PROBE_VERBOSE_LOG("[SDK ALLOC TEST] rex::system::kernel_memory() is nullptr");
    }
  } catch (const std::exception& e) {
    PROBE_VERBOSE_LOG("[SDK ALLOC TEST] Exception: %s", e.what());
  }
}

static void DumpForbiddenFlags(uint8_t* base, const char* label) {
  if (!base) return;
  uint64_t f0_63 = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + 0x8254FC18 + 3208));
  uint64_t f64_127 = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + 0x8254FC18 + 3216));

  uint32_t w0 = uint32_t(f0_63 & 0xFFFFFFFF);
  uint32_t w1 = uint32_t((f0_63 >> 32) & 0xFFFFFFFF);
  uint32_t w2 = uint32_t(f64_127 & 0xFFFFFFFF);
  uint32_t w3 = uint32_t((f64_127 >> 32) & 0xFFFFFFFF);

  PROBE_VERBOSE_LOG("[FLAGS] %s | P0 flags_0_63=0x%016llX (w0=0x%08X w1=0x%08X) flags_64_127=0x%016llX (w2=0x%08X w3=0x%08X)",
                    label, (unsigned long long)f0_63, w0, w1, (unsigned long long)f64_127, w2, w3);
}

// F3: Hook for sub_820C4D68 (SetTrackForbiddenStatus)
// Detects when the user manually changes the toggle in the Soundtrack menu UI
extern "C" void ThawProbe_sub_820C4D68(PPCContext& ctx, uint8_t* base) {
  uint32_t track_idx = ctx.r3.u32;
  uint32_t forbidden = ctx.r4.u32;
  uint32_t playlist = ctx.r5.u32;

  // If the user manually changes the toggle for a custom track in the menu, clear was_newly_activated
  if (playlist == 0 && track_idx >= 63 &&
      track_idx < static_cast<uint32_t>(thaw::audio::kMaxTotalTracks)) {
    size_t custom_idx = track_idx - 63;
    if (custom_idx < g_user_tracks.size()) {
      if (g_user_tracks[custom_idx].was_newly_activated) {
        g_user_tracks[custom_idx].was_newly_activated = false;
        PROBE_LOG("[F3 TOGGLE] Manual toggle change detected for Slot %02zu (Track %u, forbidden=%u) -> was_newly_activated cleared.",
                  custom_idx, track_idx, forbidden);
      }
    }
  }

  // Tracks >= 128 use host-side flag table so native 128-bit save bitmask is never overflowed
  if (track_idx >= 128 && track_idx < static_cast<uint32_t>(thaw::audio::kMaxTotalTracks)) {
    uint32_t pl = playlist ? 1 : 0;
    g_extra_forbidden[pl][track_idx] = (forbidden != 0);
    return;
  }

  sub_820C4D68_real(ctx, base);
}

static bool ToggleCustomTrackFlag(PPCContext& ctx, uint8_t* base, uint32_t track_idx) {
  if (!base || track_idx >= static_cast<uint32_t>(thaw::audio::kMaxTotalTracks)) return false;
  if (track_idx >= 128) {
    g_extra_forbidden[0][track_idx] = !g_extra_forbidden[0][track_idx];
    return true;
  }
  uint64_t before_0 = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + 0x8254FC18 + 3208));
  uint64_t before_64 = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + 0x8254FC18 + 3216));

  bool is_currently_forbidden = false;
  if (track_idx < 64) {
    is_currently_forbidden = (before_0 & (1ULL << track_idx)) != 0;
  } else {
    is_currently_forbidden = (before_64 & (1ULL << (track_idx - 64))) != 0;
  }

  uint32_t new_forbidden = is_currently_forbidden ? 0 : 1;

  // Invocar funcion nativa del motor sub_820C4D68 (SetTrackForbiddenStatus) con el stack valido de ctx
  PPCContext toggle_ctx = ctx;
  toggle_ctx.r3.u64 = track_idx;
  toggle_ctx.r4.u64 = new_forbidden;
  toggle_ctx.r5.u64 = 0; // Playlist 0
  sub_820C4D68(toggle_ctx, base);

  uint64_t after_0 = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + 0x8254FC18 + 3208));
  uint64_t after_64 = __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + 0x8254FC18 + 3216));

  PROBE_VERBOSE_LOG("[FLAGS TOGGLE] sub_820C4D68(track=%u, forbidden=%u, playlist=0): Track %s (flags_0_63=0x%016llX, flags_64_127=0x%016llX)",
                    track_idx, new_forbidden, (new_forbidden ? "DISABLED" : "ENABLED"),
                    (unsigned long long)after_0, (unsigned long long)after_64);
  return true;
}

void ThawProbe_OnFrame(PPCContext& ctx, uint8_t* base) {
  g_frame_counter++;
  if (!base) return;

  g_GuestBase = base;

  static bool s_vhook_init = false;
  if (!s_vhook_init) {
    s_vhook_init = true;
    EnsureUserTracksScanned();
    rex::audio::XmaVirtualContextHook vhook{};
    vhook.is_virtual = VirtualHook_IsVirtual;
    vhook.get_pcm_data = VirtualHook_GetPcmData;
    vhook.on_swap_input = VirtualHook_OnSwapInput;
    vhook.on_stream_end = VirtualHook_OnStreamEnd;
    vhook.on_release = VirtualHook_OnRelease;
    rex::audio::RegisterXmaVirtualHook(vhook);
    PROBE_VERBOSE_LOG("[VIRTUAL PCM] Registered Hook 3 Virtual Mode handler with ReXGlue APU (with on_release callback)");
  }

  Probe_TestKernelMemoryAlloc();

  if (!g_crc_test_done) {
    g_crc_test_done = true;
    PPCContext test_ctx1{};
    PPCContext test_ctx2{};
    test_ctx1.r3.u64 = 0x82014688;
    test_ctx2.r3.u64 = 0x82014688;
    sub_8209C4B0(test_ctx1, base);
    sub_82080B78(test_ctx2, base);
    PROBE_VERBOSE_LOG("[CRC TEST] string='AddMusicTrack' sub_8209C4B0=0x%08X sub_82080B78=0x%08X (match=%s)",
              test_ctx1.r3.u32, test_ctx2.r3.u32,
              (test_ctx1.r3.u32 == test_ctx2.r3.u32) ? "YES" : "NO");
  }

  const uint8_t* p0 = base + 0x8254FC18;
  uint32_t cur_tracks = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(p0 + 3200));
  if (cur_tracks > 0 && cur_tracks == g_last_stable_tracks) {
    g_stable_frames++;
  } else {
    g_last_stable_tracks = cur_tracks;
    g_stable_frames = 0;
  }

  if (!g_full_catalog_dumped && g_stable_frames >= 60 && cur_tracks > 0) {
    g_full_catalog_dumped = true;
    uint32_t names_base = Thaw_GetTrackNameBase(0);
    uint32_t titles_base = Thaw_GetTitlesGuestAddr();
    uint32_t empty_names = 0;
    uint32_t empty_titles = 0;
    PROBE_VERBOSE_LOG("================== STABLE PLAYLIST 0 CATALOG DUMP (N=%u, names=0x%08X, titles=0x%08X) ==================",
                      cur_tracks, names_base, titles_base);
    for (uint32_t i = 0; i < cur_tracks; ++i) {
      char stream_name[41] = {0};
      memcpy(stream_name, base + names_base + i * 40, 40);
      char track_title[101] = {0};
      memcpy(track_title, base + titles_base + i * 100, 100);
      if (stream_name[0] == '\0') {
        empty_names++;
        PROBE_LOG("[ROUTE B EMPTY NAME] Track %03u has EMPTY stream_name at 0x%08X!", i, names_base + i * 40);
      }
      if (track_title[0] == '\0') {
        empty_titles++;
        PROBE_LOG("[ROUTE B EMPTY TITLE] Track %03u has EMPTY track_title at 0x%08X!", i, titles_base + i * 100);
      }
      PROBE_VERBOSE_LOG("  [CATALOG] Track %03u: stream='%s' title='%s'", i, stream_name, track_title);
    }
    PROBE_LOG("[ROUTE B VERIFY] Verified N=%u tracks in names=0x%08X titles=0x%08X: empty_names=%u empty_titles=%u",
              cur_tracks, names_base, titles_base, empty_names, empty_titles);
    PROBE_VERBOSE_LOG("================== END OF STABLE CATALOG DUMP ==================");

    // Test y log de flags de Soundtrack / Savegame (45.1 / 45.4)
    DumpForbiddenFlags(base, "FLAGS NATIVOS AL BOOT (SIN TOGGLE)");

    // Ensure all inactive custom slots are flagged forbidden=1 in native/extended playlist
    for (size_t i = 0; i < g_user_tracks.size(); ++i) {
      if (!g_user_tracks[i].is_active) {
        PPCContext dis_ctx = ctx;
        dis_ctx.r3.u64 = 63 + i;
        dis_ctx.r4.u64 = 1; // forbidden = 1
        dis_ctx.r5.u64 = 0; // playlist 0
        ThawProbe_sub_820C4D68(dis_ctx, base);
        PROBE_VERBOSE_LOG("[INACTIVE SLOT] Slot %03zu (Track %03zu) flagged forbidden=1 in playlist",
                          i, 63 + i);
      }
    }

    if (getenv("THAW_TOGGLE_TEST") != nullptr) {
      if (cur_tracks > 63) {
        PROBE_LOG("[TEST UI TOGGLE] Simulando toggle de usuario en el menu Soundtrack para Track 63 (bit 63 de flags_0_63)...");
        ToggleCustomTrackFlag(ctx, base, 63);
        DumpForbiddenFlags(base, "FLAGS TRAS TOGGLE OFF DE PISTA CUSTOM 63");
        ToggleCustomTrackFlag(ctx, base, 63);
        DumpForbiddenFlags(base, "FLAGS TRAS TOGGLE ON (RESTAURADO) DE PISTA CUSTOM 63");
      }
      if (cur_tracks > 64) {
        PROBE_LOG("[TEST UI TOGGLE] Simulando toggle de usuario para Track 64 (bit 0 de flags_64_127)...");
        ToggleCustomTrackFlag(ctx, base, 64);
        DumpForbiddenFlags(base, "FLAGS TRAS TOGGLE OFF DE PISTA CUSTOM 64");
        ToggleCustomTrackFlag(ctx, base, 64);
        DumpForbiddenFlags(base, "FLAGS TRAS TOGGLE ON (RESTAURADO) DE PISTA CUSTOM 64");
      }
    }

    // 47.1 / 47.2 TEST DEL STALL PARA HOOK 2
    if (cur_tracks == (63 + g_user_tracks.size()) && (getenv("THAW_FORCE_CUSTOM_ORDER") != nullptr || getenv("THAW_STALL_TEST") != nullptr)) {
      PROBE_LOG("================== EXECUTE SECTION 47 STALL TEST ==================");
      PROBE_LOG("[STALL TEST] Disabling all 63 original tracks (0..62) via sub_820C4D68(i, 1, 0)...");
      for (uint32_t i = 0; i < 63; ++i) {
        PPCContext set_ctx = ctx;
        set_ctx.r3.u64 = i;
        set_ctx.r4.u64 = 1; // forbidden = 1
        set_ctx.r5.u64 = 0; // playlist 0
        sub_820C4D68_real(set_ctx, base);
      }
      PROBE_LOG("[STALL TEST] Enabling Track 63 (custom_00, 440 Hz test sine) first via sub_820C4D68(63, 0, 0)...");
      PPCContext set_ctx63 = ctx;
      set_ctx63.r3.u64 = 63;
      set_ctx63.r4.u64 = 0; // forbidden = 0
      set_ctx63.r5.u64 = 0; // playlist 0
      sub_820C4D68_real(set_ctx63, base);

      for (uint32_t i = 64; i < cur_tracks; ++i) {
        PPCContext set_ctx = ctx;
        set_ctx.r3.u64 = i;
        set_ctx.r4.u64 = 1; // forbidden = 1
        set_ctx.r5.u64 = 0; // playlist 0
        sub_820C4D68_real(set_ctx, base);
      }
      DumpForbiddenFlags(base, "FLAGS FOR SECTION 47 STALL TEST (Track 63 ENABLED, all others DISABLED)");
      PROBE_LOG("[STALL TEST] Stall test armed: only custom_00 enabled initially. Sequencer will pick custom_00.");
    }
  }

  // 86.2: Sync track flags when a savegame is loaded
  if (s_save_loaded_pending && cur_tracks >= (63 + g_user_tracks.size())) {
    s_save_loaded_pending = false;
    PROBE_VERBOSE_LOG("[86.2 SAVE LOAD] Savegame loaded. Syncing custom track states...");
    for (size_t i = 0; i < g_user_tracks.size(); ++i) {
      if (g_user_tracks[i].is_active && g_user_tracks[i].was_newly_activated) {
        g_user_tracks[i].was_newly_activated = false;
        PPCContext en_ctx = ctx;
        en_ctx.r3.u64 = 63 + i;
        en_ctx.r4.u64 = 0; // forbidden = 0 (enabled)
        en_ctx.r5.u64 = 0; // playlist 0
        ThawProbe_sub_820C4D68(en_ctx, base);
        PROBE_LOG("[86.2 SAVE LOAD FIX] Slot %03zu (Track %03zu) was newly activated; cleared forbidden=0 after savegame load",
                  i, 63 + i);
      } else if (!g_user_tracks[i].is_active) {
        PPCContext dis_ctx = ctx;
        dis_ctx.r3.u64 = 63 + i;
        dis_ctx.r4.u64 = 1; // forbidden = 1 (disabled)
        dis_ctx.r5.u64 = 0; // playlist 0
        ThawProbe_sub_820C4D68(dis_ctx, base);
      }
    }
    DumpForbiddenFlags(base, "FLAGS TRAS CARGA DE SAVEGAME (APLICADO FIX 86.2)");
  }

  static bool s_track64_armed = false;
  if (!s_track64_armed && g_frame_counter >= 220 && (getenv("THAW_FORCE_CUSTOM_ORDER") != nullptr || getenv("THAW_STALL_TEST") != nullptr)) {
    s_track64_armed = true;
    PROBE_LOG("[STALL TEST] Enabling Track 64 (custom_01) so it is queued when custom_00 finishes...");
    PPCContext set_ctx64 = ctx;
    set_ctx64.r3.u64 = 64;
    set_ctx64.r4.u64 = 0; // forbidden = 0
    set_ctx64.r5.u64 = 0; // playlist 0
    sub_820C4D68_real(set_ctx64, base);
  }

  // 52.3: Ring buffer drain margin (3 frames = ~50ms) before triggering native EOF
  if (g_CustomAudioEOFReached && !g_CustomAudioEOFFired) {
    g_CustomAudioDrainFrames++;
    if (g_CustomAudioDrainFrames >= 3) {
      g_CustomAudioEOFFired = true;
      VirtualHook_OnStreamEnd(g_BoundMusicContext, 0, 0);
    }
  }

  // 53.2: 1-second audio monitor for duration, bytes_read, swaps, PCM fed
  auto now = std::chrono::steady_clock::now();
  static auto last_monitor_time = std::chrono::steady_clock::now();
  if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_monitor_time).count() >= 1000) {
    last_monitor_time = now;
    if (g_ActiveCustomIndex >= 0 && base && IsValidGuestPtr(0x82554F50)) {
      uint32_t ctrl = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x82554F50));
      if (ctrl && IsValidGuestPtr(ctrl)) {
        uint32_t bytes_read = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctrl + 196));
        uint32_t stream_len = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctrl + 128));
        uint32_t voice = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctrl + 60));
        uint8_t is_eof = *reinterpret_cast<const uint8_t*>(base + ctrl + 121);
        uint32_t inflight = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctrl + 136));
        auto elapsed_s = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_track_start_time).count() / 1000.0;
        uint64_t margin = (stream_len > bytes_read) ? (stream_len - bytes_read) : 0;
        PROBE_VERBOSE_LOG("[1s AUDIO MONITOR @ %.1fs] song_idx=%d | pcm_fed=%zu B | swaps=%u | bytes_read=%u B (length=0x%08X, margin=%llu B) | is_eof=%u inflight=%u | ctrl=0x%08X voice=0x%08X",
                          elapsed_s, g_ActiveCustomIndex, g_active_decoder.total_bytes_fed(), g_swaps_count,
                          bytes_read, stream_len, (unsigned long long)margin, is_eof, inflight, ctrl, voice);
      }
    }
  }

  static auto last_log_time = std::chrono::steady_clock::now();
  if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_log_time).count() >= 500) {
    last_log_time = now;

    if (!g_playlist_tracks_dumped && cur_tracks > 0) {
      Probe_ScanSymbols(base);
    }

    uint32_t p0_tracks = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3200));
    uint32_t p1_tracks = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x8254FC18 + 3248 + 3200));

    PROBE_VERBOSE_LOG("[PLAYLIST STATUS frame=%u @ %llums] P0 num_tracks=%u (max %d, free=%u) | P1 num_tracks=%u",
                      g_frame_counter, (unsigned long long)GetProbeMs(),
                      p0_tracks, thaw::audio::kMaxTotalTracks,
                      (p0_tracks <= static_cast<uint32_t>(thaw::audio::kMaxTotalTracks)
                           ? static_cast<uint32_t>(thaw::audio::kMaxTotalTracks) - p0_tracks
                           : 0),
                      p1_tracks);
  }
}
