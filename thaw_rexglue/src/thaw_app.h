// thaw - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include <rex/graphics/native_renderer.h>
#include <rex/platform/seh.h>
#include <rex/rex_app.h>
#include <rex/system/native_interface.h>
#include "thaw_key_recorder.h"
#include "thaw_paths.h"
#include "thaw_menu.h"
#include "thaw_pause.h"
#include "thaw_save_fix.h"

// Window used by the guest-thread watchdog (see thaw_save_fix.cpp).
inline rex::ui::Window* g_watchdog_window = nullptr;

// Phase 0 diagnostic: arms the recompiled-code call tracer when
// THAW_D3D_TRACE=1 (see thaw_d3d_trace.cpp). No-op otherwise.
extern "C" void ThawD3DTraceStart();
extern "C" void ThawD3DScanSetters();
extern "C" void ThawD3DInstallStateTrace();
extern "C" void ThawSetNativeRenderer(rex::graphics::INativeRenderer* renderer);

#ifdef __linux__
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <ucontext.h>
#include <unistd.h>
#include <xmmintrin.h>

static void ThawCrashSignalHandler(int sig, siginfo_t* info, void* uctx) {
  char buf[512];
  void* fault_addr = info ? info->si_addr : nullptr;
  int si_code = info ? info->si_code : 0;
  unsigned long rip = 0;
  unsigned long rsp = 0;
#if defined(__x86_64__)
  if (uctx) {
    auto* uc = reinterpret_cast<ucontext_t*>(uctx);
    rip = static_cast<unsigned long>(uc->uc_mcontext.gregs[REG_RIP]);
    rsp = static_cast<unsigned long>(uc->uc_mcontext.gregs[REG_RSP]);
  }
#endif
  Dl_info dli{};
  unsigned long exe_base = 0;
  if (dladdr(reinterpret_cast<void*>(&ThawCrashSignalHandler), &dli) && dli.dli_fbase) {
    exe_base = reinterpret_cast<unsigned long>(dli.dli_fbase);
  }
  int n = snprintf(buf, sizeof(buf),
                   "\n================ THAW CRASH HANDLER ================\n"
                   "Signal: %d | si_code: %d | fault_addr: %p | RIP: 0x%lx (off 0x%lx) | RSP: 0x%lx | exe_base: 0x%lx\n"
                   "Backtrace:\n",
                   sig, si_code, fault_addr, rip, (rip >= exe_base ? rip - exe_base : 0), rsp, exe_base);
  if (n > 0) {
    [[maybe_unused]] auto w1 = write(STDERR_FILENO, buf, static_cast<size_t>(n));
  }
  void* frames[64];
  int num_frames = backtrace(frames, 64);
  backtrace_symbols_fd(frames, num_frames, STDERR_FILENO);

  int fd = open("/tmp/thaw_crash.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    if (n > 0) {
      [[maybe_unused]] auto w2 = write(fd, buf, static_cast<size_t>(n));
    }
    backtrace_symbols_fd(frames, num_frames, fd);
    close(fd);
  }

  signal(sig, SIG_DFL);
  raise(sig);
}

static void InstallCrashHandler() {
  struct sigaction sa{};
  sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
  sa.sa_sigaction = ThawCrashSignalHandler;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);
  sigaction(SIGABRT, &sa, nullptr);
  sigaction(SIGILL, &sa, nullptr);
}

static void InstallFPEHandler() {
  _MM_SET_EXCEPTION_MASK(_MM_MASK_MASK);
  struct sigaction sa{};
  sa.sa_flags = SA_SIGINFO;
  sa.sa_sigaction = [](int, siginfo_t*, void* uctx) {
    if (uctx) {
      auto* uc = reinterpret_cast<ucontext_t*>(uctx);
      if (uc->uc_mcontext.fpregs) {
        uc->uc_mcontext.fpregs->mxcsr |= 0x1F80;
      }
    }
    _MM_SET_EXCEPTION_MASK(_MM_MASK_MASK);
  };
  sigaction(SIGFPE, &sa, nullptr);
}
#endif

class ThawApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  // Guest-memory files touched more recently than this are considered owned by
  // a running instance and are never reclaimed.
  static constexpr int kStaleSharedMemorySeconds = 2;

  static bool WatchdogClose() {
    if (!g_watchdog_window) return false;
    g_watchdog_window->RequestClose();
    return true;
  }

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
#ifdef __linux__
    InstallFPEHandler();
    InstallCrashHandler();
#endif
    return std::unique_ptr<ThawApp>(new ThawApp(ctx, "thaw",
        PPCImageConfig));
  }

  void OnPreSetup(rex::RuntimeConfig& config) override {
    ThawD3DTraceStart();
#ifdef __linux__
    InstallFPEHandler();
    InstallCrashHandler();
    // A previous crash/kill can leave its 4.5 GiB guest-memory file in
    // /dev/shm; when it fills up the guest memory initialization dies with
    // SIGBUS. Reclaim stale files before the runtime maps its arena.
    ThawReclaimStaleSharedMemoryNow(kStaleSharedMemorySeconds);
#endif
    (void)config;
  }

  void OnConfigurePaths(rex::PathConfig& paths) override {
    paths.config_path = thaw_paths::Path("thaw_config.toml");
    // The save layer needs the user data root before any guest code runs.
    ThawSetSaveUserDataRoot(paths.user_data_root);
  }

  void OnPostSetup() override {
#ifdef __linux__
    // Initialize SEH once now so lazy seh_initialize() cannot overwrite our
    // SIGFPE MXCSR handler later when guest audio/DSP threads run.
    rex::platform::seh_initialize();
    InstallFPEHandler();
#endif
    // Recover packages left half-written by a previous crash/kill and drop
    // stale ghost entries before the guest enumerates its save slots.
    ThawCleanRogueSaveHeaders();
    // Let the stall watchdog close a frozen game through the normal window
    // close path instead of leaving it hanging for ever.
    g_watchdog_window = this->window();
    ThawSetWatchdogCloseHandler(&ThawApp::WatchdogClose);
    auto* native_renderer = static_cast<rex::graphics::INativeRenderer*>(
        rex::system::GetNativeInterface(rex::graphics::kThawNativeRendererInterfaceName));
    ThawSetNativeRenderer(native_renderer);
    if (native_renderer) {
      REXLOG_CAT_INFO(::rex::log::core(), "[THAW] native renderer interface connected");
    }
    if (auto* rt = this->runtime()) {
      thaw_menu::SetAudioSystem(rt->audio_system());
      thaw_menu::SetInputSystem(rt->input_system());
    }
    ThawD3DScanSetters();
    ThawD3DInstallStateTrace();
  }

  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
    thaw_menu::Attach(drawer, window(), &app_context(), thaw_paths::Path("thaw_config.toml"));
    thaw_key_recorder::Attach(window());
  }

  void OnShutdown() override {
    thaw_key_recorder::Detach();
    thaw_menu::Detach();
  }
};
