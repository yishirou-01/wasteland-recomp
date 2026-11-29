// Phase 0 follow-up: identify the generic D3DDevice_SetRenderState path.
//
// The XDK keeps 28-entry descriptor tables in guest .data:
//   { getter, setter, type/default }
// The setters are called indirectly through the table. Replacing their guest
// entries in the FunctionDispatcher lets one host thunk observe every call
// without touching the generated code. ctx.ctr still carries the guest target
// and ctx.lr is the return address inside the generic dispatcher, which is the
// address we need to find and hook next.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>

namespace {

struct Setter {
  uint32_t index;
  uint32_t guest;
};

// Table #1 at 0x82522730 (setter is the second word of each 12-byte entry).
constexpr Setter kSetters[] = {
    {0, 0x822EC9B0},  {1, 0x822ECA38},  {2, 0x822ECA00},  {3, 0x822EC2F8},
    {4, 0x822EC2C0},  {5, 0x822EC378},  {6, 0x822EC748},  {7, 0x822EC890},
    {8, 0x822EC4B0},  {9, 0x822EC548},  {10, 0x822EC418}, {11, 0x822EC658},
    {12, 0x822EC6D0}, {13, 0x822EC5E0}, {14, 0x822EC330}, {15, 0x822EC7E8},
    {16, 0x822EC858}, {17, 0x822ECA80}, {18, 0x822ECAD0}, {19, 0x822ECB50},
    {20, 0x822ECB98}, {21, 0x822ECBE0}, {22, 0x822ECB18}, {23, 0x822ECD18},
    {24, 0x822ECD40}, {25, 0x822ECD68}, {26, 0x822ECC50}, {27, 0x822ECC98},
};

std::unordered_map<uint32_t, PPCFunc*> g_orig;
std::atomic<uint32_t> g_counts[28];
std::atomic<bool> g_installed{false};

inline uint32_t IndexFor(uint32_t guest) {
  for (const auto& s : kSetters) {
    if (s.guest == guest) return s.index;
  }
  return 0xFFFFFFFFu;
}

// One thunk for every table entry. ctx.ctr is the guest setter address.
extern "C" void ThawStateSetterHook(PPCContext& ctx, uint8_t* base) {
  const uint32_t target = ctx.ctr.u32;
  auto it = g_orig.find(target);
  if (it == g_orig.end()) {
    // Should not happen: only installed targets are redirected here.
    return;
  }
  const uint32_t index = IndexFor(target);
  const uint32_t n = ++g_counts[index];
  if (n <= 8 || (n % 1000) == 0) {
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[D3D-STATE] idx={} setter=0x{:08X} value=0x{:08X} f1={:.6f} "
                    "ctr=0x{:08X} lr=0x{:08X}",
                    index, target, ctx.r4.u32, ctx.f1.f64, ctx.ctr.u32, ctx.lr);
  }
  it->second(ctx, base);
}

}  // namespace

extern "C" void ThawD3DInstallStateTrace() {
  const char* enable = std::getenv("THAW_D3D_STATE_TRACE");
  if (!enable || !*enable || std::strcmp(enable, "0") == 0) return;
  if (g_installed.exchange(true)) return;

  auto* runtime = rex::Runtime::instance();
  auto* dispatcher = runtime ? runtime->function_dispatcher() : nullptr;
  if (!dispatcher) {
    REXLOG_WARN("[D3D-STATE] no function dispatcher; state trace disabled");
    return;
  }

  uint32_t installed = 0;
  for (const auto& setter : kSetters) {
    PPCFunc* original = dispatcher->GetFunction(setter.guest);
    if (!original) {
      REXLOG_WARN("[D3D-STATE] no original for 0x{:08X}", setter.guest);
      continue;
    }
    g_orig[setter.guest] = original;
    if (dispatcher->SetFunction(setter.guest, &ThawStateSetterHook)) {
      ++installed;
    } else {
      REXLOG_WARN("[D3D-STATE] SetFunction failed for 0x{:08X}", setter.guest);
    }
  }
  REXLOG_CAT_INFO(::rex::log::core(), "[D3D-STATE] installed {}/{} table #1 hooks", installed,
                  static_cast<uint32_t>(std::size(kSetters)));
}
