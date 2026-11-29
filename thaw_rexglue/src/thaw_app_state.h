// Shared state between the UI thread (settings menu) and the guest thread.
//
// The ImGui menu runs on the UI thread; the values the guest code must consume
// (save housekeeping, target frame rate) live here so both sides see a single
// consistent snapshot without sharing UI objects.

#pragma once

#include <atomic>

struct ThawAppState {
  // Frame-rate target (0 = unlocked).
  std::atomic<int> target_fps{60};
  // Set by the menu to ask the guest thread to run a save repair pass.
  std::atomic<bool> pending_save_repair{false};
  // Number of save repairs performed since boot (informational).
  std::atomic<int> save_repairs{0};
};

inline ThawAppState& ThawAppStateInstance() {
  static ThawAppState state;
  return state;
}
