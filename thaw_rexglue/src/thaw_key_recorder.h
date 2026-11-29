#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>

#include <rex/logging.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

#ifdef __linux__
#include <linux/input-event-codes.h>
#include <time.h>
#endif

namespace thaw_key_recorder {

struct KeyMapEntry {
  int linux_code;
  const char* name;
};

inline KeyMapEntry MapVirtualKey(rex::ui::VirtualKey vk) {
#ifdef __linux__
  using VK = rex::ui::VirtualKey;
  switch (vk) {
    case VK::kBack: return {KEY_BACKSPACE, "KEY_BACKSPACE"};
    case VK::kTab: return {KEY_TAB, "KEY_TAB"};
    case VK::kReturn: return {KEY_ENTER, "KEY_ENTER"};
    case VK::kShift: return {KEY_LEFTSHIFT, "KEY_LEFTSHIFT"};
    case VK::kControl: return {KEY_LEFTCTRL, "KEY_LEFTCTRL"};
    case VK::kMenu: return {KEY_LEFTALT, "KEY_LEFTALT"};
    case VK::kPause: return {KEY_PAUSE, "KEY_PAUSE"};
    case VK::kCapital: return {KEY_CAPSLOCK, "KEY_CAPSLOCK"};
    case VK::kEscape: return {KEY_ESC, "KEY_ESC"};
    case VK::kSpace: return {KEY_SPACE, "KEY_SPACE"};
    case VK::kPrior: return {KEY_PAGEUP, "KEY_PAGEUP"};
    case VK::kNext: return {KEY_PAGEDOWN, "KEY_PAGEDOWN"};
    case VK::kEnd: return {KEY_END, "KEY_END"};
    case VK::kHome: return {KEY_HOME, "KEY_HOME"};
    case VK::kLeft: return {KEY_LEFT, "KEY_LEFT"};
    case VK::kUp: return {KEY_UP, "KEY_UP"};
    case VK::kRight: return {KEY_RIGHT, "KEY_RIGHT"};
    case VK::kDown: return {KEY_DOWN, "KEY_DOWN"};
    case VK::kSnapshot: return {KEY_SYSRQ, "KEY_SYSRQ"};
    case VK::kInsert: return {KEY_INSERT, "KEY_INSERT"};
    case VK::kDelete: return {KEY_DELETE, "KEY_DELETE"};

    case VK::k0: return {KEY_0, "KEY_0"};
    case VK::k1: return {KEY_1, "KEY_1"};
    case VK::k2: return {KEY_2, "KEY_2"};
    case VK::k3: return {KEY_3, "KEY_3"};
    case VK::k4: return {KEY_4, "KEY_4"};
    case VK::k5: return {KEY_5, "KEY_5"};
    case VK::k6: return {KEY_6, "KEY_6"};
    case VK::k7: return {KEY_7, "KEY_7"};
    case VK::k8: return {KEY_8, "KEY_8"};
    case VK::k9: return {KEY_9, "KEY_9"};

    case VK::kA: return {KEY_A, "KEY_A"};
    case VK::kB: return {KEY_B, "KEY_B"};
    case VK::kC: return {KEY_C, "KEY_C"};
    case VK::kD: return {KEY_D, "KEY_D"};
    case VK::kE: return {KEY_E, "KEY_E"};
    case VK::kF: return {KEY_F, "KEY_F"};
    case VK::kG: return {KEY_G, "KEY_G"};
    case VK::kH: return {KEY_H, "KEY_H"};
    case VK::kI: return {KEY_I, "KEY_I"};
    case VK::kJ: return {KEY_J, "KEY_J"};
    case VK::kK: return {KEY_K, "KEY_K"};
    case VK::kL: return {KEY_L, "KEY_L"};
    case VK::kM: return {KEY_M, "KEY_M"};
    case VK::kN: return {KEY_N, "KEY_N"};
    case VK::kO: return {KEY_O, "KEY_O"};
    case VK::kP: return {KEY_P, "KEY_P"};
    case VK::kQ: return {KEY_Q, "KEY_Q"};
    case VK::kR: return {KEY_R, "KEY_R"};
    case VK::kS: return {KEY_S, "KEY_S"};
    case VK::kT: return {KEY_T, "KEY_T"};
    case VK::kU: return {KEY_U, "KEY_U"};
    case VK::kV: return {KEY_V, "KEY_V"};
    case VK::kW: return {KEY_W, "KEY_W"};
    case VK::kX: return {KEY_X, "KEY_X"};
    case VK::kY: return {KEY_Y, "KEY_Y"};
    case VK::kZ: return {KEY_Z, "KEY_Z"};

    case VK::kLWin: return {KEY_LEFTMETA, "KEY_LEFTMETA"};
    case VK::kRWin: return {KEY_RIGHTMETA, "KEY_RIGHTMETA"};
    case VK::kApps: return {KEY_COMPOSE, "KEY_COMPOSE"};

    case VK::kNumpad0: return {KEY_KP0, "KEY_KP0"};
    case VK::kNumpad1: return {KEY_KP1, "KEY_KP1"};
    case VK::kNumpad2: return {KEY_KP2, "KEY_KP2"};
    case VK::kNumpad3: return {KEY_KP3, "KEY_KP3"};
    case VK::kNumpad4: return {KEY_KP4, "KEY_KP4"};
    case VK::kNumpad5: return {KEY_KP5, "KEY_KP5"};
    case VK::kNumpad6: return {KEY_KP6, "KEY_KP6"};
    case VK::kNumpad7: return {KEY_KP7, "KEY_KP7"};
    case VK::kNumpad8: return {KEY_KP8, "KEY_KP8"};
    case VK::kNumpad9: return {KEY_KP9, "KEY_KP9"};
    case VK::kMultiply: return {KEY_KPASTERISK, "KEY_KPASTERISK"};
    case VK::kAdd: return {KEY_KPPLUS, "KEY_KPPLUS"};
    case VK::kSubtract: return {KEY_KPMINUS, "KEY_KPMINUS"};
    case VK::kDecimal: return {KEY_KPDOT, "KEY_KPDOT"};
    case VK::kDivide: return {KEY_KPSLASH, "KEY_KPSLASH"};

    case VK::kF1: return {KEY_F1, "KEY_F1"};
    case VK::kF2: return {KEY_F2, "KEY_F2"};
    case VK::kF3: return {KEY_F3, "KEY_F3"};
    case VK::kF4: return {KEY_F4, "KEY_F4"};
    case VK::kF5: return {KEY_F5, "KEY_F5"};
    case VK::kF6: return {KEY_F6, "KEY_F6"};
    case VK::kF7: return {KEY_F7, "KEY_F7"};
    case VK::kF8: return {KEY_F8, "KEY_F8"};
    case VK::kF9: return {KEY_F9, "KEY_F9"};
    case VK::kF10: return {KEY_F10, "KEY_F10"};
    case VK::kF11: return {KEY_F11, "KEY_F11"};
    case VK::kF12: return {KEY_F12, "KEY_F12"};

    case VK::kNumLock: return {KEY_NUMLOCK, "KEY_NUMLOCK"};
    case VK::kScroll: return {KEY_SCROLLLOCK, "KEY_SCROLLLOCK"};

    case VK::kOem1: return {KEY_SEMICOLON, "KEY_SEMICOLON"};
    case VK::kOemPlus: return {KEY_EQUAL, "KEY_EQUAL"};
    case VK::kOemComma: return {KEY_COMMA, "KEY_COMMA"};
    case VK::kOemMinus: return {KEY_MINUS, "KEY_MINUS"};
    case VK::kOemPeriod: return {KEY_DOT, "KEY_DOT"};
    case VK::kOem2: return {KEY_SLASH, "KEY_SLASH"};
    case VK::kOem3: return {KEY_GRAVE, "KEY_GRAVE"};
    case VK::kOem4: return {KEY_LEFTBRACE, "KEY_LEFTBRACE"};
    case VK::kOem5: return {KEY_BACKSLASH, "KEY_BACKSLASH"};
    case VK::kOem6: return {KEY_RIGHTBRACE, "KEY_RIGHTBRACE"};
    case VK::kOem7: return {KEY_APOSTROPHE, "KEY_APOSTROPHE"};
    default: return {0, "UNKNOWN"};
  }
#else
  (void)vk;
  return {0, "UNKNOWN"};
#endif
}

inline int64_t MonoMs() {
#ifdef __linux__
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000 + int64_t(ts.tv_nsec) / 1000000;
#else
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
#endif
}

class KeyRecorder final : public rex::ui::WindowInputListener, public rex::ui::WindowListener {
 public:
  bool Attach(rex::ui::Window* window) {
    const char* out_path = std::getenv("THAW_RECORD_KEYS");
    if (!out_path || !*out_path || !window) {
      return false;
    }
    std::lock_guard lock(mu_);
    if (attached_) {
      return true;
    }
    fp_ = std::fopen(out_path, "w");
    if (!fp_) {
      REXLOG_WARN("[THAW-REC] failed to open '{}' for key recording", out_path);
      return false;
    }
    const int64_t now_ms = MonoMs();
    start_mono_ms_ = now_ms;
    if (const char* env_start = std::getenv("THAW_RECORD_START_MS"); env_start && *env_start) {
      int64_t parsed = std::strtoll(env_start, nullptr, 10);
      if (parsed > 0 && parsed <= now_ms) {
        start_mono_ms_ = parsed;
      }
    }
    last_event_mono_ms_ = start_mono_ms_;
    const int64_t attach_offset_ms = now_ms - start_mono_ms_;
    std::fprintf(fp_, "# THAW_KEY_REC v1\n");
    std::fprintf(fp_, "# attach_launch_ms=%lld\n", static_cast<long long>(attach_offset_ms));
    std::fprintf(fp_, "# columns: t_launch_ms dt_ms state linux_code key_name vk_hex\n");
    std::fflush(fp_);

    window_ = window;
    window_->AddInputListener(this, std::numeric_limits<size_t>::max());
    window_->AddListener(this);
    attached_ = true;
    REXLOG_INFO("[THAW-REC] recording keys to '{}' (attach_offset_ms={})", out_path,
                attach_offset_ms);
    return true;
  }

  void Detach() {
    rex::ui::Window* win = nullptr;
    {
      std::lock_guard lock(mu_);
      if (!attached_) return;
      ReleaseAllHeldLocked();
      win = window_;
      window_ = nullptr;
      if (fp_) {
        std::fflush(fp_);
        std::fclose(fp_);
        fp_ = nullptr;
      }
      attached_ = false;
    }
    if (win) {
      win->RemoveInputListener(this);
      win->RemoveListener(this);
    }
  }

  void OnKeyDown(rex::ui::KeyEvent& e) override { HandleKey(e.virtual_key(), true); }
  void OnKeyUp(rex::ui::KeyEvent& e) override { HandleKey(e.virtual_key(), false); }

  void OnLostFocus(rex::ui::UISetupEvent&) override {
    std::lock_guard lock(mu_);
    ReleaseAllHeldLocked();
  }

  void OnClosing(rex::ui::UIEvent&) override {
    std::lock_guard lock(mu_);
    ReleaseAllHeldLocked();
  }

 private:
  void HandleKey(rex::ui::VirtualKey vk, bool down) {
    uint16_t idx = static_cast<uint16_t>(vk);
    if (idx == 0 || idx >= 256) return;
    KeyMapEntry mapped = MapVirtualKey(vk);
    if (mapped.linux_code <= 0) return;

    std::lock_guard lock(mu_);
    if (!fp_) return;
    if (held_[idx] == down) return;
    held_[idx] = down;
    WriteEventLocked(idx, mapped, down ? 1 : 0);
  }

  void ReleaseAllHeldLocked() {
    if (!fp_) return;
    for (uint16_t i = 1; i < 256; ++i) {
      if (held_[i]) {
        held_[i] = false;
        KeyMapEntry mapped = MapVirtualKey(static_cast<rex::ui::VirtualKey>(i));
        if (mapped.linux_code > 0) {
          WriteEventLocked(i, mapped, 0);
        }
      }
    }
  }

  void WriteEventLocked(uint16_t vk_idx, const KeyMapEntry& mapped, int state) {
    const int64_t now_ms = MonoMs();
    const int64_t t_launch = now_ms - start_mono_ms_;
    const int64_t dt = now_ms - last_event_mono_ms_;
    last_event_mono_ms_ = now_ms;
    std::fprintf(fp_, "%lld %lld %d %d %s 0x%02X\n",
                 static_cast<long long>(t_launch), static_cast<long long>(dt), state,
                 mapped.linux_code, mapped.name, static_cast<unsigned>(vk_idx));
    std::fflush(fp_);
  }

  std::mutex mu_;
  rex::ui::Window* window_ = nullptr;
  std::FILE* fp_ = nullptr;
  int64_t start_mono_ms_ = 0;
  int64_t last_event_mono_ms_ = 0;
  bool held_[256]{};
  bool attached_ = false;
};

inline KeyRecorder& Instance() {
  static KeyRecorder recorder;
  return recorder;
}

inline void Attach(rex::ui::Window* window) { Instance().Attach(window); }
inline void Detach() { Instance().Detach(); }

}  // namespace thaw_key_recorder
