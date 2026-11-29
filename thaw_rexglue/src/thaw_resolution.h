// Hot (in-game) resolution scaling for THAW. See thaw_resolution.cpp.

#pragma once

#include <string>

namespace thaw_res {

// Installs the cvar change callback and syncs the initial state. Call once
// after the cvars are finalised (from the app, before the menu is attached).
void RegisterHooks();

// Removes the callback (shutdown).
void Shutdown();

// Scale currently requested by the player (1..3).
int ActiveScale();

// Applies a scale immediately (writes resolution_scale + draw_resolution_scale_x/y).
void SetScale(int scale);

// Cycles 1x -> 2x -> 3x -> 1x (F8 quick switch).
void CyclePreset();

// Returns true when a hot change is waiting to be consumed by the UI (used to
// show the confirmation banner). Also keeps ActiveScale() in sync.
bool ApplyPending();

// Human readable description of the last change (e.g. "2x").
std::string LastChange();

// True when the current scale was changed at runtime and is not saved yet.
bool NeedsPersist();
void ClearNeedsPersist();

}  // namespace thaw_res
