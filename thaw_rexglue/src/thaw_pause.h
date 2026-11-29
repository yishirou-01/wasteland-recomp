#pragma once

#include <atomic>
#include <chrono>
#include <thread>

inline std::atomic<bool> g_thaw_game_paused{false};
inline std::atomic<int> g_thaw_target_fps{0}; // 0 = no frame cap

extern "C" void ThawCheckPause();
