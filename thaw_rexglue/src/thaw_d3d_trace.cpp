// Recompiled-code call tracer for Phase 0 (D3D9 API discovery).
//
// Build with -DTHAW_TRACE_D3D_CALLS=ON. The generated functions are compiled
// with -finstrument-functions, so every entry calls __cyg_profile_func_enter.
// We map the host function address back to its guest address through
// PPCFuncMappings and count entries in the 0x822E0000..0x82300000 range, where
// the statically linked XDK D3D9 library lives.
//
// This is an opt-in diagnostic build: it trades speed for complete call
// counts. The normal build does not instrument generated code.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <rex/ppc.h>
#include <rex/runtime.h>

extern PPCFuncMapping PPCFuncMappings[];

namespace {

constexpr uint32_t kD3DBegin = 0x822E0000;
constexpr uint32_t kD3DEnd = 0x82300000;
constexpr size_t kSlots = (kD3DEnd - kD3DBegin) / 4;

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_ready{false};
std::atomic<bool> g_stop{false};
std::mutex g_init_mutex;
std::unordered_map<uintptr_t, uint32_t> g_host_to_guest;
std::atomic<uint32_t> g_counts[kSlots];
std::atomic<uint32_t> g_external[kSlots];
std::atomic<uint64_t> g_total{0};

const char* g_out_path = nullptr;

void Dump() {
  const char* path = g_out_path ? g_out_path : ".diagnostics/d3d_calltrace.csv";
  FILE* f = std::fopen(path, "w");
  if (!f) return;
  std::fprintf(f, "guest,count,external\n");
  for (size_t i = 0; i < kSlots; ++i) {
    const uint32_t n = g_counts[i].load(std::memory_order_relaxed);
    if (n != 0) {
      std::fprintf(f, "0x%08X,%u,%u\n", kD3DBegin + static_cast<uint32_t>(i) * 4, n,
                   g_external[i].load(std::memory_order_relaxed));
    }
  }
  std::fclose(f);
}

void DumpLoop() {
  while (!g_stop.load(std::memory_order_relaxed)) {
    std::this_thread::sleep_for(std::chrono::seconds(5));
    Dump();
  }
}

__attribute__((no_instrument_function)) void InitOnce() {
  std::lock_guard lock(g_init_mutex);
  if (g_ready.load(std::memory_order_relaxed)) return;
  // The table ends with {0, nullptr}.
  for (PPCFuncMapping* m = PPCFuncMappings; m->guest != 0; ++m) {
    if (m->host) {
      g_host_to_guest.emplace(reinterpret_cast<uintptr_t>(m->host), static_cast<uint32_t>(m->guest));
    }
  }
  const char* out = std::getenv("THAW_D3D_TRACE_OUT");
  g_out_path = out && *out ? out : nullptr;
  g_ready.store(true, std::memory_order_release);
  std::thread(DumpLoop).detach();
}

__attribute__((no_instrument_function)) uint32_t GuestForHost(void* p) {
  auto it = g_host_to_guest.find(reinterpret_cast<uintptr_t>(p));
  return it == g_host_to_guest.end() ? 0 : it->second;
}

}  // namespace

extern "C" __attribute__((no_instrument_function)) void __cyg_profile_func_enter(
    void* this_fn, void* call_site) {
  if (!g_enabled.load(std::memory_order_relaxed)) return;
  if (!g_ready.load(std::memory_order_acquire)) {
    InitOnce();
  }
  const uint32_t guest = GuestForHost(this_fn);
  if (guest < kD3DBegin || guest >= kD3DEnd) return;
  const size_t slot = (guest - kD3DBegin) / 4;
  g_counts[slot].fetch_add(1, std::memory_order_relaxed);
  g_total.fetch_add(1, std::memory_order_relaxed);
  const uint32_t caller = GuestForHost(call_site);
  if (caller < kD3DBegin || caller >= kD3DEnd) {
    g_external[slot].fetch_add(1, std::memory_order_relaxed);
  }
}

extern "C" __attribute__((no_instrument_function)) void ThawD3DTraceStart() {
  const char* enable = std::getenv("THAW_D3D_TRACE");
  if (!enable || !*enable || std::strcmp(enable, "0") == 0) return;
  InitOnce();
  g_enabled.store(true, std::memory_order_release);
  std::atexit([] {
    g_stop.store(true, std::memory_order_relaxed);
    Dump();
  });
}

// Phase 0 helper: the XDK's generic D3DDevice_SetRenderState dispatches through
// a table of per-state setter functions in guest .rdata. The recompiled code
// never references those addresses directly, so find the table by scanning the
// loaded image for the addresses we identified statically.
extern "C" __attribute__((no_instrument_function)) void ThawD3DScanSetters() {
  if (!std::getenv("THAW_D3D_SCAN")) return;
  auto* rt = rex::Runtime::instance();
  if (!rt || !rt->memory()) return;
  uint8_t* base = rt->memory()->virtual_membase();
  const uint32_t kSetters[] = {
      0x822EC4B0, 0x822EC418, 0x822EC5E0, 0x822EC378, 0x822EC6D0, 0x822EC658,
      0x822EC748, 0x822EC548, 0x822ECF10, 0x822ECE50, 0x822EC890, 0x822ED5D8,
      0x822ED5F8, 0x822ED020, 0x822ED0B0, 0x822ED068, 0x822ED0F8, 0x822EC9B0,
      0x822ECA80, 0x822EDCD8, 0x822EDBD8, 0x822EDC68, 0x822EDD38, 0x822EDDA8,
      0x822EDDD8, 0x822EDE08, 0x822EDF38, 0x822EE048, 0x822EE4B8, 0x822EE578,
      0x822EE708, 0x822EE7D8, 0x822EE8C8, 0x822EEAE0, 0x822EEBE0, 0x822EF090,
      0x822EF428,
  };
  const uint32_t kBegin = 0x82000000;
  const uint32_t kEnd = 0x82780000;
  int hits = 0;
  for (uint32_t addr = kBegin; addr + 4 <= kEnd; addr += 4) {
    const uint32_t v = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + addr));
    bool known = false;
    for (uint32_t s : kSetters) {
      if (v == s) {
        known = true;
        break;
      }
    }
    if (!known) continue;
    ++hits;
    REXLOG_CAT_INFO(::rex::log::core(), "[D3D-SCAN] 0x{:08X} -> 0x{:08X}", addr, v);
    if (hits <= 64) {
      const uint32_t start = addr - 64;
      std::string line;
      for (uint32_t p = start; p < addr + 128; p += 4) {
        const uint32_t w = __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + p));
        line += fmt::format("{}{:08X}:{:08X}", (p == addr ? " [" : " "), p, w);
        if (((p - start) / 4) % 4 == 3) {
          REXLOG_CAT_INFO(::rex::log::core(), "[D3D-SCAN] {}", line);
          line.clear();
        }
      }
      if (!line.empty()) {
        REXLOG_CAT_INFO(::rex::log::core(), "[D3D-SCAN] {}", line);
      }
    }
  }
  REXLOG_CAT_INFO(::rex::log::core(), "[D3D-SCAN] {} setter-table hits", hits);
}
