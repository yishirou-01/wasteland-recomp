// Hot (in-game) resolution scaling for THAW.
//
// ReXGlue's resolution model: the GPU plugin reads `resolution_scale` once at
// startup and derives `draw_resolution_scale_x/y` from it; the swap packet is
// then resized with the scaled render target. Changing the cvars at runtime is
// therefore a *render* resolution change, while the guest still believes it
// renders 1280x720. That is exactly what the in-game menu needs: any scale can
// be applied on the fly without restarting the game.
//
// This module adds:
//  - `thaw_hot_resolution` (bool, default on): makes the `resolution_scale`
//    cvar a single knob. Setting it from the console or the menu instantly
//    pushes the value into `draw_resolution_scale_x/y` and records the change
//    so it is persisted in the config file.
//  - Temp scaler presets (1x..3x) used by the F8 quick switch.
//  - A small state object the settings UI reads to show the live scale.

#include "thaw_resolution.h"

#include <atomic>
#include <mutex>
#include <string>

#include <rex/cvar.h>
#include <rex/logging.h>

REXCVAR_DEFINE_BOOL(thaw_hot_resolution, true, "THAW",
                    "Apply resolution_scale changes immediately in game (hot resolution)");

namespace thaw_res {

namespace {

std::atomic<int> g_active_scale{1};
std::atomic<bool> g_pending{false};
std::atomic<bool> g_dirty{false};
std::mutex g_mutex;
std::string g_last_change;

int ClampScale(int scale) { return scale < 1 ? 1 : (scale > 3 ? 3 : scale); }

int ScaleFromCvars() {
  int scale = static_cast<int>(rex::cvar::Query<int32_t>("resolution_scale"));
  if (scale < 1) {
    scale = static_cast<int>(rex::cvar::Query<int32_t>("draw_resolution_scale_x"));
  }
  return ClampScale(scale);
}

// Pushes the scale into every cvar the GPU plugin reads at init. Must be
// called on the UI thread (the console command and the menu both do).
void PushScaleToCvars(int scale) {
  const std::string value = std::to_string(scale);
  rex::cvar::SetFlagByName("resolution_scale", value);
  rex::cvar::SetFlagByName("draw_resolution_scale_x", value);
  rex::cvar::SetFlagByName("draw_resolution_scale_y", value);
}

void OnResolutionScaleChanged(std::string_view /*name*/, std::string_view value) {
  if (!REXCVAR_GET(thaw_hot_resolution)) {
    return;
  }
  int scale = 1;
  try {
    scale = ClampScale(std::stoi(std::string(value)));
  } catch (...) {
    return;
  }
  {
    std::lock_guard lock(g_mutex);
    g_last_change = std::to_string(scale) + "x";
  }
  g_pending.store(true);
  g_dirty.store(true);
  g_active_scale.store(scale);
  REXLOG_INFO("THAW: hot resolution scale requested ({}x)", scale);
}

}  // namespace

void RegisterHooks() {
  g_active_scale.store(ScaleFromCvars());
  rex::cvar::RegisterChangeCallback("resolution_scale", OnResolutionScaleChanged);
  REXLOG_INFO("THAW: hot resolution ready at {}x (render {}x{})", g_active_scale.load(),
              1280 * g_active_scale.load(), 720 * g_active_scale.load());
}

void Shutdown() { rex::cvar::UnregisterChangeCallbacks("resolution_scale"); }

int ActiveScale() { return g_active_scale.load(); }

void SetScale(int scale) {
  scale = ClampScale(scale);
  PushScaleToCvars(scale);
}

void CyclePreset() {
  int next = ActiveScale() + 1;
  if (next > 3) {
    next = 1;
  }
  SetScale(next);
}

bool ApplyPending() {
  if (!g_pending.exchange(false)) {
    return false;
  }
  const int scale = ClampScale(static_cast<int>(rex::cvar::Query<int32_t>("resolution_scale")));
  g_active_scale.store(scale);
  return true;
}

std::string LastChange() {
  std::lock_guard lock(g_mutex);
  return g_last_change;
}

bool NeedsPersist() { return g_dirty.load(); }

void ClearNeedsPersist() { g_dirty.store(false); }

}  // namespace thaw_res
