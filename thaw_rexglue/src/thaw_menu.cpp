#include "thaw_menu.h"
#include "thaw_paths.h"

#include "thaw_app_state.h"
#include "thaw_pause.h"
#include "thaw_resolution.h"
#include "thaw_save_fix.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/graphics/native_renderer.h>
#include <rex/logging.h>
#include <rex/ui/flags.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>
#include <rex/ui/windowed_app_context.h>

extern "C" rex::graphics::INativeRenderer* ThawGetNativeRenderer();

// Exported by the recompiled title (patched into sub_82088208, the per-frame
// game callback) - parks the guest thread while the settings menu is open.
extern "C" void ThawCheckPause() {
  while (g_thaw_game_paused.load(std::memory_order_relaxed)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
  }
}

// Fast lock-free squared distance multiplier for CSuspendComponent & Model LOD
// (patched into sub_82100330 and sub_82100118). 1.0 = vanilla Xbox 360.
static std::atomic<float> g_thaw_draw_dist_sq_scale{1.0f};
extern "C" float ThawGetDrawDistSqScale() {
  return g_thaw_draw_dist_sq_scale.load(std::memory_order_relaxed);
}

namespace thaw_menu {

// Xbox 360-faithful default values shared between CVar definitions and ResetDefaults().
namespace defaults {
constexpr bool kFpsOverlay = false;
constexpr int32_t kPresentMode = 0;  // 0=Mailbox
constexpr double kNativeResScale = 0.0;  // 0=follow resolution_scale (1x = 720p)
constexpr int32_t kResolutionScale = 1;  // 720p (original Xbox 360)
constexpr int32_t kNativeMsaa = 2;       // 2x MSAA (original Xbox 360 EDRAM)
constexpr int32_t kNativeAniso = 4;      // 4x AF (original Xbox 360)
constexpr double kNativeShadowScale = 1.0;  // 1x Normal (original Xbox 360)
constexpr bool kNativeBloom = true;
constexpr double kNativeBloomThreshold = 0.85;
constexpr double kNativeBloomIntensity = 0.30;
constexpr double kNativeExposure = 1.00;
constexpr double kNativeContrast = 1.00;
constexpr double kNativeSaturation = 1.00;
constexpr double kNativeVignette = 0.00;
constexpr bool kNativeSsao = false;      // Off (Xbox 360 THAW has no SSAO)
constexpr double kNativeSsaoIntensity = 0.65;
constexpr double kNativeSsaoRadius = 1.00;
constexpr double kNativeFov = 60.0;      // 60 deg (original Xbox 360)
constexpr int32_t kNativeAspectMode = 0; // 0=16:9 Original
constexpr bool kSkipIntro = false;       // Intro videos visible by default
constexpr bool kFullscreen = false;
constexpr bool kPresentLetterbox = true;
constexpr const char* kPresentEffect = "bilinear";
constexpr int32_t kTargetFps = 60;
constexpr bool kAsyncShaderCompilation = true;
constexpr bool kSubmitOnPrimaryBufferEnd = true;
constexpr uint32_t kUserLanguage = 1;    // English
constexpr const char* kMenuLang = "en";  // F1 UI language ("en" or "es")
}  // namespace defaults

REXCVAR_DEFINE_BOOL(thaw_menu_open, false, "THAW", "Open the THAW settings menu on startup");
REXCVAR_DEFINE_STRING(thaw_menu_lang, defaults::kMenuLang, "THAW",
                      "F1 settings menu UI language (en or es)");
REXCVAR_DEFINE_BOOL(thaw_fps_overlay, defaults::kFpsOverlay, "THAW",
                    "Show the THAW FPS overlay (F2 toggles)");
REXCVAR_DEFINE_INT32(thaw_present_mode, defaults::kPresentMode, "THAW",
                     "Presentation mode: 0=Mailbox, 1=V-Sync (FIFO), 2=Immediate");

// Native Vulkan visual upgrade cvars (persisted in thaw_config.toml; CLI/env
// THAW_NATIVE_* variables override at startup when explicitly provided).
REXCVAR_DEFINE_DOUBLE(thaw_native_res_scale, defaults::kNativeResScale, "THAW/Native",
                      "Native 3D internal resolution scale (0=follow resolution_scale, 1..3)");
REXCVAR_DEFINE_INT32(thaw_native_msaa, defaults::kNativeMsaa, "THAW/Native",
                     "Native 3D MSAA sample count (1, 2, or 4)");
REXCVAR_DEFINE_INT32(thaw_native_aniso, defaults::kNativeAniso, "THAW/Native",
                     "Native anisotropic filtering level (1..16)");
REXCVAR_DEFINE_DOUBLE(thaw_native_shadow_scale, defaults::kNativeShadowScale, "THAW/Native",
                      "Native shadow map resolution multiplier (1..4)");
REXCVAR_DEFINE_BOOL(thaw_native_bloom, defaults::kNativeBloom, "THAW/Native",
                    "Enable lightweight native Vulkan compute bloom");
REXCVAR_DEFINE_DOUBLE(thaw_native_bloom_threshold, defaults::kNativeBloomThreshold, "THAW/Native",
                      "Native bloom brightness threshold (0.1..2.0)");
REXCVAR_DEFINE_DOUBLE(thaw_native_bloom_intensity, defaults::kNativeBloomIntensity, "THAW/Native",
                      "Native bloom intensity (0.0..2.0)");
REXCVAR_DEFINE_DOUBLE(thaw_native_exposure, defaults::kNativeExposure, "THAW/Native",
                      "Native color grading exposure (0.5..1.6)");
REXCVAR_DEFINE_DOUBLE(thaw_native_contrast, defaults::kNativeContrast, "THAW/Native",
                      "Native color grading contrast (0.6..1.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_saturation, defaults::kNativeSaturation, "THAW/Native",
                      "Native color grading saturation/vibrance (0.0..1.8)");
REXCVAR_DEFINE_DOUBLE(thaw_native_vignette, defaults::kNativeVignette, "THAW/Native",
                      "Native color grading vignette strength (0.0..0.8)");
REXCVAR_DEFINE_BOOL(thaw_native_ssao, defaults::kNativeSsao, "THAW/Native",
                    "Enable native Vulkan compute SSAO (ambient occlusion)");
REXCVAR_DEFINE_DOUBLE(thaw_native_ssao_intensity, defaults::kNativeSsaoIntensity, "THAW/Native",
                      "Native SSAO intensity (0.0..1.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_ssao_radius, defaults::kNativeSsaoRadius, "THAW/Native",
                      "Native SSAO sample radius multiplier (0.4..2.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_fov, defaults::kNativeFov, "THAW/Native",
                      "Native 3D vertical field of view in degrees (45..110)");
REXCVAR_DEFINE_INT32(thaw_native_aspect_mode, defaults::kNativeAspectMode, "THAW/Native",
                     "Aspect ratio mode: 0=16:9, 1=Auto(Window), 2=16:10, 3=21:9, 4=32:9");
REXCVAR_DEFINE_BOOL(thaw_native_cel, false, "THAW/Native",
                    "Enable native Vulkan Cel-Shading / Comic-Book mode");
REXCVAR_DEFINE_DOUBLE(thaw_native_cel_outline, 1.0, "THAW/Native",
                      "Cel-Shading ink outline strength (0.0..1.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_cel_thickness, 1.15, "THAW/Native",
                      "Cel-Shading ink outline thickness (0.5..2.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_cel_bands, 5.0, "THAW/Native",
                      "Cel-Shading tonal bands (0=outlines only, 2..8)");
REXCVAR_DEFINE_DOUBLE(thaw_native_cel_boost, 0.35, "THAW/Native",
                      "Cel-Shading comic color boost (0.0..1.0)");
REXCVAR_DEFINE_BOOL(thaw_native_godrays, false, "THAW/Native",
                    "Enable Volumetric Sun Shafts (God Rays)");
REXCVAR_DEFINE_DOUBLE(thaw_native_godrays_intensity, 0.65, "THAW/Native",
                      "God Rays intensity (0.0..1.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_godrays_decay, 0.94, "THAW/Native",
                      "God Rays beam length / decay (0.85..0.99)");
REXCVAR_DEFINE_DOUBLE(thaw_native_godrays_sun_x, 0.50, "THAW/Native",
                      "God Rays sun horizontal anchor (0.0..1.0)");
REXCVAR_DEFINE_DOUBLE(thaw_native_godrays_sun_y, 0.20, "THAW/Native",
                      "God Rays sun vertical anchor (0.0..0.6)");
REXCVAR_DEFINE_BOOL(thaw_native_dof, false, "THAW/Native",
                    "Enable Cinematic Bokeh Depth of Field (DoF)");
REXCVAR_DEFINE_DOUBLE(thaw_native_dof_strength, 0.20, "THAW/Native",
                      "DoF bokeh blur strength (0.0..2.0)");
REXCVAR_DEFINE_DOUBLE(thaw_native_dof_focus, 8.8, "THAW/Native",
                      "DoF focus distance in meters (1.5..60.0)");
REXCVAR_DEFINE_DOUBLE(thaw_native_dof_range, 15.8, "THAW/Native",
                      "DoF sharp focus range in meters (1.0..25.0)");
REXCVAR_DEFINE_BOOL(thaw_native_fog, false, "THAW/Native",
                    "Enable Atmospheric Distance Haze / Golden Hour Fog");
REXCVAR_DEFINE_DOUBLE(thaw_native_fog_density, 0.55, "THAW/Native",
                      "Atmospheric fog density (0.0..1.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_fog_start, 18.0, "THAW/Native",
                      "Atmospheric fog start distance in meters (5.0..80.0)");
REXCVAR_DEFINE_INT32(thaw_native_fog_preset, 0, "THAW/Native",
                     "Atmospheric fog palette: 0=Golden Hour, 1=Coastal Mist, 2=Sunset Dusk");
REXCVAR_DEFINE_BOOL(thaw_native_contact_shadows, false, "THAW/Native",
                    "Enable Screen-Space Contact Shadows (skater/board grounding)");
REXCVAR_DEFINE_DOUBLE(thaw_native_contact_shadows_intensity, 0.65, "THAW/Native",
                      "Screen-Space Contact Shadows strength (0.0..1.0)");
REXCVAR_DEFINE_BOOL(thaw_native_aces, false, "THAW/Native",
                    "Enable ACES Filmic Tonemapping");
REXCVAR_DEFINE_DOUBLE(thaw_native_color_temp, 0.0, "THAW/Native",
                      "Color temperature shift (-1.0 cool .. +1.0 warm)");
REXCVAR_DEFINE_DOUBLE(thaw_native_film_grain, 0.0, "THAW/Native",
                      "Cinematic animated film grain intensity (0.0..0.5)");
REXCVAR_DEFINE_DOUBLE(thaw_native_chromatic_aberration, 0.0, "THAW/Native",
                      "Radial chromatic aberration intensity (0.0..1.0)");
REXCVAR_DEFINE_DOUBLE(thaw_native_draw_distance, 1.0, "THAW/Native",
                      "NPC & dynamic object draw/suspend distance multiplier (1.0..10.0)");

namespace {

constexpr const char* kBindMenu = "bind_thaw_menu";
constexpr const char* kBindMenuKey = "F1";
constexpr const char* kBindOverlay = "bind_thaw_overlay";
constexpr const char* kBindOverlayKey = "F2";
constexpr const char* kBindScale = "bind_thaw_scale";
constexpr const char* kBindScaleKey = "F8";

void ApplyPresentMode(int mode) {
  rex::cvar::SetFlagByName("vulkan_allow_present_mode_mailbox", mode == 0 ? "true" : "false");
  rex::cvar::SetFlagByName("vulkan_allow_present_mode_immediate", mode == 2 ? "true" : "false");
  rex::cvar::SetFlagByName("vulkan_allow_present_mode_fifo_relaxed", "false");
}

inline bool IsEs() { return REXCVAR_GET(thaw_menu_lang) == "es"; }
inline const char* Tr(const char* en, const char* es) { return IsEs() ? es : en; }

struct KeyAction {
  const char* label_en;
  const char* label_es;
  const char* cvar_name;
  const char* default_key;
};

const std::vector<KeyAction> kKeyActions = {
    {"Ollie / Jump / Accept (A)", "Ollie / Saltar / Aceptar (A)", "keybind_a", "Space"},
    {"Grab / Cancel (B)", "Agarre / Cancelar (B)", "keybind_b", "C"},
    {"Flip Tricks / Kick (X)", "Flip Tricks / Patada (X)", "keybind_x", "V"},
    {"Grind / Slide (Y)", "Grind / Deslizar (Y)", "keybind_y", "B"},
    {"Nollie / Switch (LB)", "Nollie / Switch (LB)", "keybind_left_shoulder", "Q"},
    {"Spin / Rotate (RB)", "Girar / Spin (RB)", "keybind_right_shoulder", "E"},
    {"Crouch / Brake (LT)", "Agacharse / Freno (LT)", "keybind_left_trigger", "LShift"},
    {"Revert / Spine (RT)", "Revert / Rotar (RT)", "keybind_right_trigger", "RShift"},
    {"Forward (Left Stick Up)", "Adelante (Stick L Arriba)", "keybind_lstick_up", "W"},
    {"Backward (Left Stick Down)", "Atrás (Stick L Abajo)", "keybind_lstick_down", "S"},
    {"Left (Left Stick Left)", "Izquierda (Stick L Izq.)", "keybind_lstick_left", "A"},
    {"Right (Left Stick Right)", "Derecha (Stick L Der.)", "keybind_lstick_right", "D"},
    {"Camera Up (Right Stick)", "Cámara Arriba (Stick R)", "keybind_rstick_up", "Up"},
    {"Camera Down (Right Stick)", "Cámara Abajo (Stick R)", "keybind_rstick_down", "Down"},
    {"Camera Left (Right Stick)", "Cámara Izq. (Stick R)", "keybind_rstick_left", "Left"},
    {"Camera Right (Right Stick)", "Cámara Der. (Stick R)", "keybind_rstick_right", "Right"},
    {"Pause / Menu (Start)", "Pausa / Menú (Start)", "keybind_start", "Return"},
    {"Camera / Select (Back)", "Cámara / Select (Back)", "keybind_back", "Back"},
};

std::string KeyNameFromImGui(int key) {
  const char* name = ImGui::GetKeyName(static_cast<ImGuiKey>(key));
  if (!name || !name[0]) return {};
  std::string key_str = name;
  if (key_str == "Enter" || key_str == "Return") return "Return";
  if (key_str == "LeftShift") return "LShift";
  if (key_str == "RightShift") return "RShift";
  if (key_str == "LeftCtrl") return "LCtrl";
  if (key_str == "RightCtrl") return "RCtrl";
  if (key_str == "LeftAlt") return "LAlt";
  if (key_str == "RightAlt") return "RAlt";
  if (key_str == "Backspace") return "Back";
  if (key_str == "UpArrow") return "Up";
  if (key_str == "DownArrow") return "Down";
  if (key_str == "LeftArrow") return "Left";
  if (key_str == "RightArrow") return "Right";
  return key_str;
}

float ResolveAspectRatioForMode(int mode, float window_aspect) {
  switch (mode) {
    case 1:  // Auto (Window)
      return (window_aspect > 0.5f) ? std::clamp(window_aspect, 1.0f, 4.0f) : 0.0f;
    case 2:
      return 16.0f / 10.0f;
    case 3:
      return 21.0f / 9.0f;
    case 4:
      return 32.0f / 9.0f;
    default:  // 0 = 16:9 Original
      return 0.0f;
  }
}

// Builds NativeVisualSettings from cvars, honoring THAW_NATIVE_* env overrides
// on initial sync when requested.
rex::graphics::NativeVisualSettings BuildVisualSettings(bool apply_env_overrides,
                                                        float window_aspect = 0.0f) {
  rex::graphics::NativeVisualSettings s{};
  s.res_scale = static_cast<float>(REXCVAR_GET(thaw_native_res_scale));
  s.msaa_samples = static_cast<uint32_t>(std::clamp(int(REXCVAR_GET(thaw_native_msaa)), 1, 4));
  s.aniso_level = static_cast<uint32_t>(std::clamp(int(REXCVAR_GET(thaw_native_aniso)), 1, 16));
  s.shadow_scale =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_shadow_scale)), 1.0f, 4.0f);
  s.bloom_enabled = REXCVAR_GET(thaw_native_bloom);
  s.bloom_threshold =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_bloom_threshold)), 0.1f, 2.0f);
  s.bloom_intensity =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_bloom_intensity)), 0.0f, 2.0f);
  s.exposure = std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_exposure)), 0.5f, 1.6f);
  s.contrast = std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_contrast)), 0.6f, 1.5f);
  s.saturation = std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_saturation)), 0.0f, 1.8f);
  s.vignette = std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_vignette)), 0.0f, 0.8f);
  s.ssao_enabled = REXCVAR_GET(thaw_native_ssao);
  s.ssao_intensity =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_ssao_intensity)), 0.0f, 1.5f);
  s.ssao_radius =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_ssao_radius)), 0.4f, 2.5f);
  s.fov_degrees =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_fov)), 45.0f, 110.0f);
  const int aspect_mode = std::clamp(int(REXCVAR_GET(thaw_native_aspect_mode)), 0, 4);
  s.aspect_ratio = ResolveAspectRatioForMode(aspect_mode, window_aspect);
  s.cel_enabled = REXCVAR_GET(thaw_native_cel);
  s.cel_outline = std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_cel_outline)), 0.0f, 1.5f);
  s.cel_thickness =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_cel_thickness)), 0.5f, 2.5f);
  s.cel_bands = std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_cel_bands)), 0.0f, 8.0f);
  s.cel_color_boost =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_cel_boost)), 0.0f, 1.0f);
  s.godrays_enabled = REXCVAR_GET(thaw_native_godrays);
  s.godrays_intensity =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_godrays_intensity)), 0.0f, 1.5f);
  s.godrays_decay =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_godrays_decay)), 0.85f, 0.99f);
  s.godrays_sun_x =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_godrays_sun_x)), 0.0f, 1.0f);
  s.godrays_sun_y =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_godrays_sun_y)), 0.0f, 0.6f);
  s.dof_enabled = REXCVAR_GET(thaw_native_dof);
  s.dof_strength =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_dof_strength)), 0.0f, 2.0f);
  s.dof_focus_dist =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_dof_focus)), 1.5f, 60.0f);
  s.dof_focus_range =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_dof_range)), 1.0f, 25.0f);
  s.fog_enabled = REXCVAR_GET(thaw_native_fog);
  s.fog_density =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_fog_density)), 0.0f, 1.5f);
  s.fog_start =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_fog_start)), 5.0f, 80.0f);
  s.fog_preset = std::clamp(int(REXCVAR_GET(thaw_native_fog_preset)), 0, 2);
  s.contact_shadows_enabled = REXCVAR_GET(thaw_native_contact_shadows);
  s.contact_shadows_intensity =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_contact_shadows_intensity)), 0.0f, 1.0f);
  s.aces_enabled = REXCVAR_GET(thaw_native_aces);
  s.color_temp =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_color_temp)), -1.0f, 1.0f);
  s.film_grain =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_film_grain)), 0.0f, 0.5f);
  s.chromatic_aberration =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_chromatic_aberration)), 0.0f, 1.0f);
  const float dd_scale =
      std::clamp(static_cast<float>(REXCVAR_GET(thaw_native_draw_distance)), 1.0f, 10.0f);
  g_thaw_draw_dist_sq_scale.store(dd_scale * dd_scale, std::memory_order_relaxed);

  if (apply_env_overrides) {
    if (const char* env = std::getenv("THAW_NATIVE_RES_SCALE"); env && *env) {
      s.res_scale = std::clamp(float(std::atof(env)), 1.0f, 3.0f);
      REXCVAR_SET(thaw_native_res_scale, double(s.res_scale));
    }
    if (const char* env = std::getenv("THAW_NATIVE_MSAA"); env && *env) {
      s.msaa_samples = uint32_t(std::clamp(std::atoi(env), 1, 4));
      REXCVAR_SET(thaw_native_msaa, int32_t(s.msaa_samples));
    }
    if (const char* env = std::getenv("THAW_NATIVE_ANISO"); env && *env) {
      s.aniso_level = uint32_t(std::clamp(std::atoi(env), 1, 16));
      REXCVAR_SET(thaw_native_aniso, int32_t(s.aniso_level));
    }
    if (const char* env = std::getenv("THAW_NATIVE_SHADOW_SCALE"); env && *env) {
      s.shadow_scale = std::clamp(float(std::atof(env)), 1.0f, 4.0f);
      REXCVAR_SET(thaw_native_shadow_scale, double(s.shadow_scale));
    }
    if (const char* env = std::getenv("THAW_NATIVE_BLOOM"); env && *env) {
      s.bloom_enabled = std::strcmp(env, "0") != 0;
      REXCVAR_SET(thaw_native_bloom, s.bloom_enabled);
    }
    if (const char* env = std::getenv("THAW_NATIVE_BLOOM_THRESHOLD"); env && *env) {
      s.bloom_threshold = std::clamp(float(std::atof(env)), 0.1f, 2.0f);
      REXCVAR_SET(thaw_native_bloom_threshold, double(s.bloom_threshold));
    }
    if (const char* env = std::getenv("THAW_NATIVE_BLOOM_INTENSITY"); env && *env) {
      s.bloom_intensity = std::clamp(float(std::atof(env)), 0.0f, 2.0f);
      REXCVAR_SET(thaw_native_bloom_intensity, double(s.bloom_intensity));
    }
    if (const char* env = std::getenv("THAW_NATIVE_EXPOSURE"); env && *env) {
      s.exposure = std::clamp(float(std::atof(env)), 0.5f, 1.6f);
      REXCVAR_SET(thaw_native_exposure, double(s.exposure));
    }
    if (const char* env = std::getenv("THAW_NATIVE_CONTRAST"); env && *env) {
      s.contrast = std::clamp(float(std::atof(env)), 0.6f, 1.5f);
      REXCVAR_SET(thaw_native_contrast, double(s.contrast));
    }
    if (const char* env = std::getenv("THAW_NATIVE_SSAO"); env && *env) {
      s.ssao_enabled = std::strcmp(env, "0") != 0;
      REXCVAR_SET(thaw_native_ssao, s.ssao_enabled);
    }
    if (const char* env = std::getenv("THAW_NATIVE_SSAO_INTENSITY"); env && *env) {
      s.ssao_intensity = std::clamp(float(std::atof(env)), 0.0f, 1.5f);
      REXCVAR_SET(thaw_native_ssao_intensity, double(s.ssao_intensity));
    }
    if (const char* env = std::getenv("THAW_NATIVE_SSAO_RADIUS"); env && *env) {
      s.ssao_radius = std::clamp(float(std::atof(env)), 0.4f, 2.5f);
      REXCVAR_SET(thaw_native_ssao_radius, double(s.ssao_radius));
    }
    if (const char* env = std::getenv("THAW_NATIVE_FOV"); env && *env) {
      s.fov_degrees = std::clamp(float(std::atof(env)), 45.0f, 110.0f);
      REXCVAR_SET(thaw_native_fov, double(s.fov_degrees));
    }
    if (const char* env = std::getenv("THAW_NATIVE_ASPECT"); env && *env) {
      const float a = float(std::atof(env));
      s.aspect_ratio = a > 0.1f ? std::clamp(a, 1.0f, 4.0f) : 0.0f;
    }
    if (const char* env = std::getenv("THAW_NATIVE_SATURATION"); env && *env) {
      s.saturation = std::clamp(float(std::atof(env)), 0.0f, 1.8f);
      REXCVAR_SET(thaw_native_saturation, double(s.saturation));
    }
    if (const char* env = std::getenv("THAW_NATIVE_VIGNETTE"); env && *env) {
      s.vignette = std::clamp(float(std::atof(env)), 0.0f, 0.8f);
      REXCVAR_SET(thaw_native_vignette, double(s.vignette));
    }
  }
  return s;
}

void PushVisualSettings(bool apply_env_overrides = false, float window_aspect = 0.0f) {
  static float s_last_window_aspect = 16.0f / 9.0f;
  if (window_aspect > 0.5f) {
    s_last_window_aspect = window_aspect;
  }
  const auto s = BuildVisualSettings(apply_env_overrides, s_last_window_aspect);
  // Map AF level (1, 2, 4, 8, 16) to Xenos AnisoFilter enum (0, 2, 3, 4, 5)
  // so VulkanTextureCache hot-swaps samplers on the very next frame.
  int aniso_enum = 0;
  if (s.aniso_level >= 16u) aniso_enum = 5;
  else if (s.aniso_level >= 8u) aniso_enum = 4;
  else if (s.aniso_level >= 4u) aniso_enum = 3;
  else if (s.aniso_level >= 2u) aniso_enum = 2;
  rex::cvar::SetFlagByName("anisotropic_override", std::to_string(aniso_enum));

  auto* native = ThawGetNativeRenderer();
  if (!native) return;
  native->SetNativeVisualSettings(s);
}

float EffectiveResScale() {
  const float override_scale = static_cast<float>(REXCVAR_GET(thaw_native_res_scale));
  if (override_scale >= 1.0f) {
    return std::clamp(override_scale, 1.0f, 3.0f);
  }
  int scale = static_cast<int>(rex::cvar::Query<int32_t>("resolution_scale"));
  if (scale < 1) {
    scale = static_cast<int>(rex::cvar::Query<int32_t>("draw_resolution_scale_x"));
  }
  return float(std::clamp(scale, 1, 3));
}

// Scoped modern dark-slate theme so other ImGui windows stay untouched.
struct ModernThemeGuard {
  ModernThemeGuard() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 18.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 9.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.055f, 0.067f, 0.094f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.086f, 0.106f, 0.149f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.17f, 0.21f, 0.29f, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.145f, 0.20f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.16f, 0.20f, 0.27f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.20f, 0.24f, 0.33f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.13f, 0.16f, 0.22f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.19f, 0.23f, 0.32f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.96f, 0.62f, 0.04f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(0.96f, 0.62f, 0.04f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.96f, 0.62f, 0.04f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(1.0f, 0.72f, 0.20f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.96f, 0.62f, 0.04f, 0.22f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.96f, 0.62f, 0.04f, 0.34f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.96f, 0.62f, 0.04f, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(0.18f, 0.22f, 0.30f, 0.8f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.93f, 0.95f, 0.98f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.55f, 0.61f, 0.71f, 1.0f));
  }
  ~ModernThemeGuard() {
    ImGui::PopStyleColor(18);
    ImGui::PopStyleVar(10);
  }
};

bool SegmentedButton(const char* label, bool selected, float width = 0.0f) {
  if (selected) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.96f, 0.62f, 0.04f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.68f, 0.14f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.06f, 0.08f, 1.0f));
  }
  const bool clicked = ImGui::Button(label, ImVec2(width, 30.0f));
  if (selected) {
    ImGui::PopStyleColor(3);
  }
  return clicked;
}

void SectionHeader(const char* title, const char* badge = nullptr,
                   ImVec4 badge_color = ImVec4(0.13f, 0.77f, 0.37f, 1.0f)) {
  ImGui::Spacing();
  ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "%s", title);
  if (badge) {
    ImGui::SameLine();
    ImGui::TextColored(badge_color, "  [%s]", badge);
  }
  ImGui::Separator();
  ImGui::Spacing();
}

}  // namespace

class ThawMenuDialog final : public rex::ui::ImGuiDialog, public rex::ui::WindowInputListener {
 public:
  explicit ThawMenuDialog(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window,
                          std::filesystem::path config_path)
      : rex::ui::ImGuiDialog(drawer), window_(window), config_path_(std::move(config_path)) {
    if (config_path_.empty()) {
      config_path_ = thaw_paths::Path("thaw_config.toml");
    }
    if (window_) {
      window_->AddInputListener(this, 100);
    }
  }

  ~ThawMenuDialog() override {
    if (dirty_ || thaw_res::NeedsPersist()) {
      rex::cvar::SaveConfig(config_path_);
      thaw_res::ClearNeedsPersist();
      dirty_ = false;
    }
    if (window_) {
      window_->RemoveInputListener(this);
    }
  }

  void OnKeyDown(rex::ui::KeyEvent& e) override {
    if (e.virtual_key() == rex::ui::VirtualKey::kF1) {
      set_visible(!visible_);
      e.set_handled(true);
    }
  }

  void set_visible(bool visible) {
    visible_ = visible;
    g_thaw_game_paused.store(visible_, std::memory_order_relaxed);
    if (visible_) {
      RefreshSaveInfo();
    } else {
      capturing_cvar_.clear();
      if (dirty_ || thaw_res::NeedsPersist()) {
        rex::cvar::SaveConfig(config_path_);
        thaw_res::ClearNeedsPersist();
        dirty_ = false;
      }
    }
  }

  bool visible() const { return visible_; }

  void CycleNativeResolution() {
    const float cur = EffectiveResScale();
    float next = 1.0f;
    if (cur < 1.25f) {
      next = 1.5f;
    } else if (cur < 1.75f) {
      next = 2.0f;
    } else if (cur < 2.5f) {
      next = 3.0f;
    } else {
      next = 1.0f;
    }
    ApplyResolutionPreset(next);
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    const float cur_win_aspect =
        (io.DisplaySize.y > 1.0f) ? (io.DisplaySize.x / io.DisplaySize.y) : (16.0f / 9.0f);
    // Sync initial settings to the native renderer once it is registered.
    if (!renderer_synced_ && ThawGetNativeRenderer() != nullptr) {
      last_window_aspect_ = cur_win_aspect;
      const int amode = std::clamp(int(REXCVAR_GET(thaw_native_aspect_mode)), 0, 4);
      rex::cvar::SetFlagByName("present_letterbox", amode == 0 ? "true" : "false");
      PushVisualSettings(/*apply_env_overrides=*/true, cur_win_aspect);
      renderer_synced_ = true;
    } else if (renderer_synced_ && REXCVAR_GET(thaw_native_aspect_mode) == 1 &&
               std::abs(cur_win_aspect - last_window_aspect_) > 0.005f) {
      last_window_aspect_ = cur_win_aspect;
      PushVisualSettings(/*apply_env_overrides=*/false, cur_win_aspect);
    }

    // Debounced auto-save: persist any change ~0.35s after user stops dragging a slider.
    if (dirty_ || thaw_res::NeedsPersist()) {
      if (!ImGui::IsAnyItemActive()) {
        if (++autosave_delay_frames_ >= 20) {
          rex::cvar::SaveConfig(config_path_);
          thaw_res::ClearNeedsPersist();
          dirty_ = false;
          autosave_delay_frames_ = 0;
          autosave_badge_timer_ = 150;
        }
      } else {
        autosave_delay_frames_ = 0;
      }
    } else {
      autosave_delay_frames_ = 0;
    }
    if (autosave_badge_timer_ > 0) --autosave_badge_timer_;

    if (thaw_res::ApplyPending()) {
      ShowToast(Tr("Resolution updated live", "Resolución actualizada en vivo"));
    }

    if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) {
      set_visible(!visible_);
    }

    DrawFpsOverlay(io);
    if (!visible_) return;

    if (capturing_cvar_.empty() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      set_visible(false);
      return;
    }

    HandleKeyCapture();

    // Subtle full-screen dim backdrop behind the modal panel.
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.02f, 0.03f, 0.05f, 0.55f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##ThawBackdrop", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ModernThemeGuard theme;

    const float win_w = std::min(920.0f, io.DisplaySize.x - 48.0f);
    const float win_h = std::min(640.0f, io.DisplaySize.y - 48.0f);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);

    const ImGuiWindowFlags win_flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##ThawModernMenu", nullptr, win_flags)) {
      DrawHeader();
      ImGui::Separator();
      ImGui::Spacing();

      const float footer_h = 52.0f;
      const float body_h = std::max(200.0f, ImGui::GetContentRegionAvail().y - footer_h);

      // Left navigation sidebar.
      ImGui::BeginChild("##Sidebar", ImVec2(195.0f, body_h), true);
      DrawSidebar();
      ImGui::EndChild();

      ImGui::SameLine(0.0f, 14.0f);

      // Right content panel.
      ImGui::BeginChild("##Content", ImVec2(0.0f, body_h), true);
      switch (active_page_) {
        case Page::kGraphics:
          DrawGraphicsPage();
          break;
        case Page::kDisplay:
          DrawDisplayPage();
          break;
        case Page::kControls:
          DrawControlsPage();
          break;
        case Page::kSaves:
          DrawSavesPage();
          break;
      }
      ImGui::EndChild();

      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();
      DrawFooter();
    }
    ImGui::End();
  }

 private:
  enum class Page { kGraphics = 0, kDisplay = 1, kControls = 2, kSaves = 3 };

  void ShowToast(std::string msg, int frames = 180) {
    toast_message_ = std::move(msg);
    toast_timer_ = frames;
  }

  void ApplyResolutionPreset(float scale) {
    REXCVAR_SET(thaw_native_res_scale, double(scale));
    if (std::abs(scale - 1.0f) < 0.05f) {
      thaw_res::SetScale(1);
    } else if (std::abs(scale - 2.0f) < 0.05f) {
      thaw_res::SetScale(2);
    } else if (std::abs(scale - 3.0f) < 0.05f) {
      thaw_res::SetScale(3);
    }
    PushVisualSettings();
    dirty_ = true;
    const int w = int(std::lround(1280.0f * scale));
    const int h = int(std::lround(720.0f * scale));
    char buf[96];
    std::snprintf(buf, sizeof(buf),
                  Tr("Internal resolution: %dx%d (%.1fx) applied live",
                     "Resolución interna: %dx%d (%.1fx) aplicada en vivo"),
                  w, h, scale);
    ShowToast(buf);
  }

  void DrawFpsOverlay(ImGuiIO& io) {
    if (!REXCVAR_GET(thaw_fps_overlay)) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 6.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.06f, 0.09f, 0.78f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.20f, 0.25f, 0.34f, 0.8f));

    const float margin = 14.0f;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - margin, margin), ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##ThawFpsPill", nullptr, flags)) {
      ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "THAW VULKAN");
      ImGui::SameLine();
      ImGui::TextDisabled("|");
      ImGui::SameLine();
      if (g_thaw_game_paused.load(std::memory_order_relaxed)) {
        ImGui::TextColored(ImVec4(0.98f, 0.80f, 0.20f, 1.0f), "%s", Tr("PAUSED", "PAUSADO"));
      } else {
        static uint64_t s_prev_frames = 0;
        static auto s_prev_time = std::chrono::steady_clock::now();
        static float s_presented_fps = 0.0f;
        uint64_t frames = 0;
        ThawGetFrameClock(&frames, nullptr);
        const auto now = std::chrono::steady_clock::now();
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::microseconds>(now - s_prev_time).count();
        if (elapsed >= 400000) {
          s_presented_fps = float(frames - s_prev_frames) * 1e6f / float(elapsed);
          s_prev_frames = frames;
          s_prev_time = now;
        }
        const float fps = s_presented_fps > 0.0f ? s_presented_fps : io.Framerate;
        const float ms = fps > 0.0f ? 1000.0f / fps : 0.0f;
        const ImVec4 color = fps >= 57.0f   ? ImVec4(0.18f, 0.88f, 0.45f, 1.0f)
                             : fps >= 30.0f ? ImVec4(0.98f, 0.78f, 0.18f, 1.0f)
                                            : ImVec4(0.96f, 0.30f, 0.30f, 1.0f);
        ImGui::TextColored(color, "%.1f FPS", fps);
        ImGui::SameLine();
        ImGui::TextDisabled("(%.1f ms)", ms);
      }
      ImGui::SameLine();
      const float scale = EffectiveResScale();
      const int h = int(std::lround(720.0f * scale));
      const int msaa = std::clamp(int(REXCVAR_GET(thaw_native_msaa)), 1, 4);
      if (msaa > 1) {
        ImGui::TextDisabled("| %dp · MSAA %dx", h, msaa);
      } else {
        ImGui::TextDisabled("| %dp", h);
      }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
  }

  void DrawHeader() {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "THAW");
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::TextUnformatted(Tr("//  NATIVE VULKAN RENDERER", "//  RENDERER NATIVO VULKAN"));
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.18f, 0.88f, 0.45f, 1.0f), "%s",
                       Tr("   [PAUSED]", "   [PAUSADO]"));

    const float right_x = ImGui::GetWindowWidth() - 410.0f;
    if (right_x > ImGui::GetCursorPosX() + 10.0f) {
      ImGui::SameLine(right_x);
      ImGui::TextDisabled("%s", Tr("F1/Esc: close  ·  F2: FPS  ·  F8: scale",
                                   "F1/Esc: cerrar  ·  F2: FPS  ·  F8: escala"));
      ImGui::SameLine(0.0f, 12.0f);
      const bool es = IsEs();
      if (SegmentedButton("EN##lang", !es, 34.0f)) {
        REXCVAR_SET(thaw_menu_lang, std::string("en"));
        dirty_ = true;
      }
      ImGui::SameLine(0.0f, 4.0f);
      if (SegmentedButton("ES##lang", es, 34.0f)) {
        REXCVAR_SET(thaw_menu_lang, std::string("es"));
        dirty_ = true;
      }
    }
  }

  void DrawSidebar() {
    ImGui::Spacing();
    struct NavItem {
      const char* label;
      const char* subtitle;
      Page page;
    };
    const NavItem items[] = {
        {Tr("Graphics", "Gráficos"), Tr("Resolution, MSAA, Bloom", "Resolución, MSAA, Bloom"),
         Page::kGraphics},
        {Tr("Display & FPS", "Pantalla y FPS"),
         Tr("Window, V-Sync, Overlay", "Ventana, V-Sync, Overlay"), Page::kDisplay},
        {Tr("Controls", "Controles"), Tr("Keyboard & 360 pad", "Teclado y mando 360"),
         Page::kControls},
        {Tr("Saves", "Guardado"), Tr("Backups & repair", "Copias y reparación"), Page::kSaves},
    };
    for (const auto& item : items) {
      const bool selected = (active_page_ == item.page);
      if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.96f, 0.62f, 0.04f, 0.20f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.96f, 0.62f, 0.04f, 0.28f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.72f, 0.18f, 1.0f));
      } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.16f, 0.20f, 0.28f, 0.8f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.84f, 0.88f, 0.94f, 1.0f));
      }
      ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.06f, 0.5f));
      if (ImGui::Button(item.label, ImVec2(-1.0f, 38.0f))) {
        active_page_ = item.page;
        if (item.page == Page::kSaves) RefreshSaveInfo();
      }
      ImGui::PopStyleVar();
      ImGui::PopStyleColor(3);
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 2.0f);
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 12.0f);
      ImGui::SetWindowFontScale(0.78f);
      ImGui::TextColored(ImVec4(0.54f, 0.60f, 0.69f, 0.78f), "%s", item.subtitle);
      ImGui::SetWindowFontScale(1.0f);
      ImGui::Dummy(ImVec2(0.0f, 4.0f));
    }

    // Bottom status summary inside sidebar.
    const float avail_y = ImGui::GetContentRegionAvail().y;
    if (avail_y > 70.0f) {
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + avail_y - 68.0f);
      ImGui::Separator();
      ImGui::Spacing();
      const float scale = EffectiveResScale();
      ImGui::TextDisabled(Tr("3D Output: %dx%d", "Salida 3D: %dx%d"),
                          int(std::lround(1280.0f * scale)),
                          int(std::lround(720.0f * scale)));
      ImGui::TextDisabled("MSAA %dx · AF %dx",
                          std::clamp(int(REXCVAR_GET(thaw_native_msaa)), 1, 4),
                          std::clamp(int(REXCVAR_GET(thaw_native_aniso)), 1, 16));
    }
  }

  void DrawGraphicsPage() {
    // 0. 1-Click Visual Presets
    SectionHeader(Tr("VISUAL PRESETS (1-CLICK)", "PERFILES VISUALES (1 CLIC)"),
                  Tr("LIVE", "EN VIVO"));
    const float vp_w = (ImGui::GetContentRegionAvail().x - 24.0f) / 3.0f;
    auto apply_visual_preset = [&](int id) {
      // Start from clean baseline for post-effects
      REXCVAR_SET(thaw_native_cel, false);
      REXCVAR_SET(thaw_native_godrays, false);
      REXCVAR_SET(thaw_native_dof, false);
      REXCVAR_SET(thaw_native_fog, false);
      REXCVAR_SET(thaw_native_ssao, false);
      REXCVAR_SET(thaw_native_contact_shadows, false);
      REXCVAR_SET(thaw_native_aces, false);
      REXCVAR_SET(thaw_native_color_temp, 0.0);
      REXCVAR_SET(thaw_native_film_grain, 0.0);
      REXCVAR_SET(thaw_native_chromatic_aberration, 0.0);
      REXCVAR_SET(thaw_native_exposure, defaults::kNativeExposure);
      REXCVAR_SET(thaw_native_contrast, defaults::kNativeContrast);
      REXCVAR_SET(thaw_native_saturation, defaults::kNativeSaturation);
      REXCVAR_SET(thaw_native_vignette, defaults::kNativeVignette);
      REXCVAR_SET(thaw_native_bloom, defaults::kNativeBloom);
      REXCVAR_SET(thaw_native_bloom_threshold, defaults::kNativeBloomThreshold);
      REXCVAR_SET(thaw_native_bloom_intensity, defaults::kNativeBloomIntensity);

      const char* name = "Xbox 360 Vanilla";
      if (id == 1) {
        // California Sunset
        name = Tr("California Sunset", "Atardecer California");
        REXCVAR_SET(thaw_native_aces, true);
        REXCVAR_SET(thaw_native_color_temp, 0.26);
        REXCVAR_SET(thaw_native_bloom, true);
        REXCVAR_SET(thaw_native_bloom_threshold, 0.72);
        REXCVAR_SET(thaw_native_bloom_intensity, 0.55);
        REXCVAR_SET(thaw_native_ssao, true);
        REXCVAR_SET(thaw_native_ssao_intensity, 0.75);
        REXCVAR_SET(thaw_native_ssao_radius, 1.05);
        REXCVAR_SET(thaw_native_contact_shadows, true);
        REXCVAR_SET(thaw_native_contact_shadows_intensity, 0.65);
        REXCVAR_SET(thaw_native_fog, true);
        REXCVAR_SET(thaw_native_fog_preset, 0);
        REXCVAR_SET(thaw_native_fog_density, 0.20);
        REXCVAR_SET(thaw_native_fog_start, 18.0);
        REXCVAR_SET(thaw_native_godrays, true);
        REXCVAR_SET(thaw_native_godrays_intensity, 0.55);
        REXCVAR_SET(thaw_native_dof, true);
        REXCVAR_SET(thaw_native_dof_strength, 0.20);
        REXCVAR_SET(thaw_native_dof_focus, 8.8);
        REXCVAR_SET(thaw_native_dof_range, 15.8);
        REXCVAR_SET(thaw_native_contrast, 1.04);
        REXCVAR_SET(thaw_native_saturation, 0.80);
        REXCVAR_SET(thaw_native_vignette, 0.10);
      } else if (id == 2) {
        // Urban Night
        name = Tr("Urban Night", "Noche Urbana");
        REXCVAR_SET(thaw_native_aces, true);
        REXCVAR_SET(thaw_native_color_temp, -0.28);
        REXCVAR_SET(thaw_native_bloom, true);
        REXCVAR_SET(thaw_native_bloom_threshold, 0.68);
        REXCVAR_SET(thaw_native_bloom_intensity, 0.70);
        REXCVAR_SET(thaw_native_ssao, true);
        REXCVAR_SET(thaw_native_ssao_intensity, 0.85);
        REXCVAR_SET(thaw_native_ssao_radius, 1.10);
        REXCVAR_SET(thaw_native_contact_shadows, true);
        REXCVAR_SET(thaw_native_contact_shadows_intensity, 0.75);
        REXCVAR_SET(thaw_native_film_grain, 0.06);
        REXCVAR_SET(thaw_native_chromatic_aberration, 0.08);
        REXCVAR_SET(thaw_native_exposure, 1.08);
        REXCVAR_SET(thaw_native_contrast, 0.88);
        REXCVAR_SET(thaw_native_saturation, 0.65);
        REXCVAR_SET(thaw_native_vignette, 0.22);
      } else if (id == 3) {
        // 90s Skate Video
        name = Tr("90s Skate Video", "Video Skate 90s");
        REXCVAR_SET(thaw_native_aces, true);
        REXCVAR_SET(thaw_native_color_temp, 0.16);
        REXCVAR_SET(thaw_native_bloom, true);
        REXCVAR_SET(thaw_native_bloom_threshold, 0.74);
        REXCVAR_SET(thaw_native_bloom_intensity, 0.48);
        REXCVAR_SET(thaw_native_ssao, true);
        REXCVAR_SET(thaw_native_ssao_intensity, 0.65);
        REXCVAR_SET(thaw_native_contact_shadows, true);
        REXCVAR_SET(thaw_native_contact_shadows_intensity, 0.55);
        REXCVAR_SET(thaw_native_film_grain, 0.24);
        REXCVAR_SET(thaw_native_chromatic_aberration, 0.38);
        REXCVAR_SET(thaw_native_contrast, 0.90);
        REXCVAR_SET(thaw_native_saturation, 0.82);
        REXCVAR_SET(thaw_native_vignette, 0.32);
      } else if (id == 4) {
        // Jet Set / Comic
        name = Tr("Jet Set / Comic", "Jet Set / Cómic");
        REXCVAR_SET(thaw_native_cel, true);
        REXCVAR_SET(thaw_native_cel_outline, 1.0);
        REXCVAR_SET(thaw_native_cel_thickness, 1.15);
        REXCVAR_SET(thaw_native_cel_bands, 5.0);
        REXCVAR_SET(thaw_native_cel_boost, 0.35);
        REXCVAR_SET(thaw_native_ssao, true);
        REXCVAR_SET(thaw_native_ssao_intensity, 0.60);
        REXCVAR_SET(thaw_native_contact_shadows, true);
        REXCVAR_SET(thaw_native_contact_shadows_intensity, 0.50);
        REXCVAR_SET(thaw_native_bloom, true);
        REXCVAR_SET(thaw_native_bloom_threshold, 0.75);
        REXCVAR_SET(thaw_native_bloom_intensity, 0.45);
        REXCVAR_SET(thaw_native_exposure, 1.18);
        REXCVAR_SET(thaw_native_contrast, 1.05);
        REXCVAR_SET(thaw_native_saturation, 1.12);
      }
      PushVisualSettings();
      dirty_ = true;
      ShowToast(std::string(Tr("Preset applied: ", "Perfil aplicado: ")) + name);
    };

    if (SegmentedButton(Tr("Xbox 360 Vanilla", "Xbox 360 Original"), false, vp_w)) {
      apply_visual_preset(0);
    }
    ImGui::SameLine();
    if (SegmentedButton(Tr("California Sunset", "Atardecer California"), false, vp_w)) {
      apply_visual_preset(1);
    }
    ImGui::SameLine();
    if (SegmentedButton(Tr("Urban Night", "Noche Urbana"), false, vp_w)) {
      apply_visual_preset(2);
    }
    const float vp_w2 = (ImGui::GetContentRegionAvail().x - 12.0f) * 0.5f;
    if (SegmentedButton(Tr("90s Skate Video", "Video Skate 90s"), false, vp_w2)) {
      apply_visual_preset(3);
    }
    ImGui::SameLine();
    if (SegmentedButton(Tr("Jet Set / Comic", "Jet Set / Cómic"), false, vp_w2)) {
      apply_visual_preset(4);
    }

    // 1. Internal Resolution
    SectionHeader(Tr("INTERNAL 3D RESOLUTION", "RESOLUCIÓN INTERNA 3D"), Tr("LIVE", "EN VIVO"));
    const float cur_scale = EffectiveResScale();
    struct ResPreset {
      const char* label;
      float scale;
    };
    const ResPreset presets[] = {
        {"720p (1x)", 1.0f},
        {"1080p (1.5x)", 1.5f},
        {"1440p (2x)", 2.0f},
        {"4K (3x)", 3.0f},
    };
    const float btn_w = (ImGui::GetContentRegionAvail().x - 30.0f) * 0.25f;
    for (int i = 0; i < 4; ++i) {
      if (i > 0) ImGui::SameLine();
      const bool sel = std::abs(cur_scale - presets[i].scale) < 0.15f;
      if (SegmentedButton(presets[i].label, sel, btn_w)) {
        ApplyResolutionPreset(presets[i].scale);
      }
    }
    ImGui::TextDisabled("%s", Tr("Renders the native 3D scene at higher resolution. You can also cycle with F8.",
                                 "Renderiza la escena 3D nativa a mayor resolución. También puedes ciclarla con F8."));

    // 2. Anti-Aliasing & Anisotropic Filtering
    SectionHeader(Tr("SHARPNESS & ANTI-ALIASING", "NITIDEZ Y SUAVIZADO"), Tr("LIVE", "EN VIVO"));
    ImGui::TextUnformatted(Tr("Hardware MSAA Anti-Aliasing", "Anti-Aliasing MSAA por hardware"));
    int cur_msaa = std::clamp(int(REXCVAR_GET(thaw_native_msaa)), 1, 4);
    const int msaa_vals[] = {1, 2, 4};
    const char* msaa_labels[] = {
        Tr("Off (1x)", "Desactivado (1x)"),
        Tr("MSAA 2x (360)", "MSAA 2x (360)"),
        Tr("MSAA 4x (High)", "MSAA 4x (Alto)"),
    };
    const float msaa_w = (ImGui::GetContentRegionAvail().x - 20.0f) / 3.0f;
    for (int i = 0; i < 3; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(msaa_labels[i], cur_msaa == msaa_vals[i], msaa_w)) {
        REXCVAR_SET(thaw_native_msaa, msaa_vals[i]);
        PushVisualSettings();
        dirty_ = true;
        ShowToast(msaa_vals[i] > 1
                      ? "MSAA " + std::to_string(msaa_vals[i]) +
                            Tr("x applied live", "x aplicado en vivo")
                      : Tr("MSAA disabled live", "MSAA desactivado en vivo"));
      }
    }

    ImGui::Spacing();
    ImGui::TextUnformatted(Tr("Anisotropic Texture Filtering (AF)",
                              "Filtrado Anisótropo de texturas (AF)"));
    int cur_aniso = std::clamp(int(REXCVAR_GET(thaw_native_aniso)), 1, 16);
    const int aniso_vals[] = {1, 2, 4, 8, 16};
    const char* aniso_labels[] = {"Off", "2x", "4x", "8x", "16x"};
    const float aniso_w = (ImGui::GetContentRegionAvail().x - 40.0f) / 5.0f;
    for (int i = 0; i < 5; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(aniso_labels[i], cur_aniso == aniso_vals[i], aniso_w)) {
        REXCVAR_SET(thaw_native_aniso, aniso_vals[i]);
        PushVisualSettings();
        dirty_ = true;
        ShowToast("Anisotropic Filtering " + std::to_string(aniso_vals[i]) +
                  Tr("x applied live", "x aplicado en vivo"));
      }
    }

    // 3. Shadows
    SectionHeader(Tr("NATIVE SHADOWS (PASS 0x84)", "SOMBRAS NATIVAS (PASS 0x84)"),
                  Tr("LIVE", "EN VIVO"));
    float cur_shadow = std::clamp(float(REXCVAR_GET(thaw_native_shadow_scale)), 1.0f, 4.0f);
    const float shadow_vals[] = {1.0f, 2.0f, 3.0f, 4.0f};
    const char* shadow_labels[] = {
        Tr("1x (Normal)", "1x (Normal)"),
        Tr("2x (High)", "2x (Alta)"),
        Tr("3x (Ultra)", "3x (Ultra)"),
        Tr("4x (4K)", "4x (4K)"),
    };
    for (int i = 0; i < 4; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(shadow_labels[i], std::abs(cur_shadow - shadow_vals[i]) < 0.25f, btn_w)) {
        REXCVAR_SET(thaw_native_shadow_scale, double(shadow_vals[i]));
        PushVisualSettings();
        dirty_ = true;
        ShowToast(Tr("Shadow quality updated live", "Calidad de sombras actualizada en vivo"));
      }
    }

    // 4. Camera: Live FOV & Ultrawide Hor+
    SectionHeader(Tr("CAMERA: FOV & ULTRAWIDE", "CÁMARA: FOV Y ULTRAWIDE"),
                  Tr("LIVE · HOR+", "EN VIVO · HOR+"));
    float cur_fov = std::clamp(float(REXCVAR_GET(thaw_native_fov)), 45.0f, 110.0f);
    ImGui::SetNextItemWidth(250.0f);
    if (ImGui::SliderFloat(Tr("Field of View (FOV)##fov", "Campo de Visión (FOV)##fov"),
                           &cur_fov, 45.0f, 110.0f, "%.0f°")) {
      REXCVAR_SET(thaw_native_fov, double(cur_fov));
      PushVisualSettings(false, last_window_aspect_);
      dirty_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("60°##resetfov", ImVec2(48.0f, 0.0f))) {
      REXCVAR_SET(thaw_native_fov, 60.0);
      PushVisualSettings(false, last_window_aspect_);
      dirty_ = true;
      ShowToast(Tr("FOV reset to 60° (original)", "FOV restablecido a 60° (original)"));
    }

    const int cur_aspect_mode = std::clamp(int(REXCVAR_GET(thaw_native_aspect_mode)), 0, 4);
    const char* aspect_labels[] = {"16:9", "Auto", "16:10", "21:9", "32:9"};
    const float aw = (ImGui::GetContentRegionAvail().x - 32.0f) / 5.0f;
    for (int i = 0; i < 5; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(aspect_labels[i], cur_aspect_mode == i, aw)) {
        REXCVAR_SET(thaw_native_aspect_mode, i);
        rex::cvar::SetFlagByName("present_letterbox", i == 0 ? "true" : "false");
        PushVisualSettings(false, last_window_aspect_);
        dirty_ = true;
        ShowToast(std::string(Tr("Aspect: ", "Aspecto: ")) + aspect_labels[i]);
      }
    }
    ImGui::TextDisabled("%s", Tr("Auto adapts 3D to the actual window size without stretching (Ultrawide Hor+).",
                                 "Auto adapta el 3D al tamaño real de la ventana sin estirarlo (Ultrawide Hor+)."));

    // 4b. Live Object & NPC Draw Distance (CSuspendComponent + Model LOD)
    SectionHeader(Tr("OBJECT & NPC DRAW DISTANCE", "DISTANCIA DE VISIÓN (NPCS Y OBJETOS)"),
                  Tr("LIVE", "EN VIVO"));
    const float cur_dd =
        std::clamp(float(REXCVAR_GET(thaw_native_draw_distance)), 1.0f, 10.0f);
    const float dd_vals[] = {1.0f, 2.0f, 3.0f, 5.0f, 10.0f};
    const char* dd_labels[] = {"1x (360)", "2x", "3x", "5x", "Max (10x)"};
    const float dd_w = (ImGui::GetContentRegionAvail().x - 32.0f) / 5.0f;
    for (int i = 0; i < 5; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(dd_labels[i], std::abs(cur_dd - dd_vals[i]) < 0.25f, dd_w)) {
        REXCVAR_SET(thaw_native_draw_distance, double(dd_vals[i]));
        PushVisualSettings();
        dirty_ = true;
        ShowToast(std::string(Tr("Draw distance: ", "Distancia de visión: ")) + dd_labels[i]);
      }
    }
    ImGui::TextDisabled(
        "%s",
        Tr("Increases how far NPCs, pedestrians, and physics props stay visible without popping out.",
           "Aumenta qué tan lejos se mantienen visibles NPCs, peatones y objetos empujables sin desaparecer."));

    // 5. Native Compute SSAO (Ambient Occlusion)
    SectionHeader(Tr("CEL-SHADING / COMIC MODE", "MODO CEL-SHADING / CÓMIC"),
                  Tr("LIVE · JET SET / BORDERLANDS", "EN VIVO · JET SET / BORDERLANDS"));
    bool cel_on = REXCVAR_GET(thaw_native_cel);
    if (ImGui::Checkbox(Tr("Enable Cel-Shading & Ink Outlines",
                           "Activar Cel-Shading y Contornos de Tinta"),
                        &cel_on)) {
      REXCVAR_SET(thaw_native_cel, cel_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(cel_on ? Tr("Cel-Shading enabled", "Cel-Shading activado")
                       : Tr("Cel-Shading disabled", "Cel-Shading desactivado"));
    }
    if (cel_on) {
      float outline = std::clamp(float(REXCVAR_GET(thaw_native_cel_outline)), 0.0f, 1.5f);
      float thick = std::clamp(float(REXCVAR_GET(thaw_native_cel_thickness)), 0.5f, 2.5f);
      int bands = std::clamp(int(std::lround(REXCVAR_GET(thaw_native_cel_bands))), 0, 8);
      float boost = std::clamp(float(REXCVAR_GET(thaw_native_cel_boost)), 0.0f, 1.0f);
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Ink Strength##cel", "Intensidad de Tinta##cel"),
                             &outline, 0.0f, 1.5f, "%.2f")) {
        REXCVAR_SET(thaw_native_cel_outline, double(outline));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Outline Thickness##cel", "Grosor de Contorno##cel"),
                             &thick, 0.5f, 2.5f, "%.2f")) {
        REXCVAR_SET(thaw_native_cel_thickness, double(thick));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderInt(Tr("Shading Bands (0=Outlines Only)##cel",
                              "Bandas de Sombra (0=Solo Contornos)##cel"),
                           &bands, 0, 8)) {
        REXCVAR_SET(thaw_native_cel_bands, double(bands));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Comic Color Punch##cel", "Viveza de Color Cómic##cel"),
                             &boost, 0.0f, 1.0f, "%.2f")) {
        REXCVAR_SET(thaw_native_cel_boost, double(boost));
        PushVisualSettings();
        dirty_ = true;
      }
    }

    // Volumetric Sun Shafts (God Rays)
    SectionHeader(Tr("VOLUMETRIC SUN SHAFTS (GOD RAYS)", "RAYOS DE SOL VOLUMÉTRICOS (GOD RAYS)"),
                  Tr("LIVE · DEPTH", "EN VIVO · DEPTH"));
    bool gr_on = REXCVAR_GET(thaw_native_godrays);
    if (ImGui::Checkbox(Tr("Enable Volumetric God Rays", "Activar Rayos de Sol Volumétricos"),
                        &gr_on)) {
      REXCVAR_SET(thaw_native_godrays, gr_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(gr_on ? Tr("God Rays enabled", "God Rays activados")
                      : Tr("God Rays disabled", "God Rays desactivados"));
    }
    if (gr_on) {
      float gr_int = std::clamp(float(REXCVAR_GET(thaw_native_godrays_intensity)), 0.0f, 1.5f);
      float gr_dec = std::clamp(float(REXCVAR_GET(thaw_native_godrays_decay)), 0.85f, 0.99f);
      float gr_sx = std::clamp(float(REXCVAR_GET(thaw_native_godrays_sun_x)), 0.0f, 1.0f);
      float gr_sy = std::clamp(float(REXCVAR_GET(thaw_native_godrays_sun_y)), 0.0f, 0.6f);
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Intensity##gr", "Intensidad##gr"), &gr_int, 0.0f, 1.5f, "%.2f")) {
        REXCVAR_SET(thaw_native_godrays_intensity, double(gr_int));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Beam Length##gr", "Largo de Haces##gr"), &gr_dec, 0.85f, 0.99f,
                             "%.2f")) {
        REXCVAR_SET(thaw_native_godrays_decay, double(gr_dec));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Sun X##gr", "Sol Horizontal##gr"), &gr_sx, 0.0f, 1.0f, "%.2f")) {
        REXCVAR_SET(thaw_native_godrays_sun_x, double(gr_sx));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Sun Y##gr", "Sol Vertical##gr"), &gr_sy, 0.0f, 0.6f, "%.2f")) {
        REXCVAR_SET(thaw_native_godrays_sun_y, double(gr_sy));
        PushVisualSettings();
        dirty_ = true;
      }
    }

    // Cinematic Bokeh Depth of Field (DoF)
    SectionHeader(Tr("CINEMATIC DEPTH OF FIELD (BOKEH)", "PROFUNDIDAD DE CAMPO (BOKEH)"),
                  Tr("LIVE · DEPTH", "EN VIVO · DEPTH"));
    bool dof_on = REXCVAR_GET(thaw_native_dof);
    if (ImGui::Checkbox(Tr("Enable Bokeh Depth of Field", "Activar Profundidad de Campo (Bokeh)"),
                        &dof_on)) {
      REXCVAR_SET(thaw_native_dof, dof_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(dof_on ? Tr("Depth of Field enabled", "Depth of Field activado")
                       : Tr("Depth of Field disabled", "Depth of Field desactivado"));
    }
    if (dof_on) {
      float dof_str = std::clamp(float(REXCVAR_GET(thaw_native_dof_strength)), 0.0f, 2.0f);
      float dof_foc = std::clamp(float(REXCVAR_GET(thaw_native_dof_focus)), 1.5f, 60.0f);
      float dof_rng = std::clamp(float(REXCVAR_GET(thaw_native_dof_range)), 1.0f, 25.0f);
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Bokeh Blur##dof", "Desenfoque Bokeh##dof"), &dof_str, 0.0f, 2.0f,
                             "%.2f")) {
        REXCVAR_SET(thaw_native_dof_strength, double(dof_str));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Focus Distance (m)##dof", "Distancia de Enfoque (m)##dof"),
                             &dof_foc, 1.5f, 60.0f, "%.1f m")) {
        REXCVAR_SET(thaw_native_dof_focus, double(dof_foc));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Sharp Zone (m)##dof", "Zona Nítida (m)##dof"), &dof_rng, 1.0f,
                             25.0f, "%.1f m")) {
        REXCVAR_SET(thaw_native_dof_range, double(dof_rng));
        PushVisualSettings();
        dirty_ = true;
      }
    }

    // Atmospheric Distance Haze / Golden Hour Fog
    SectionHeader(Tr("ATMOSPHERIC HAZE (GOLDEN HOUR)", "NIEBLA ATMOSFÉRICA (GOLDEN HOUR)"),
                  Tr("LIVE · ZERO FPS COST", "EN VIVO · SIN COSTO FPS"));
    bool fog_on = REXCVAR_GET(thaw_native_fog);
    if (ImGui::Checkbox(Tr("Enable Atmospheric Distance Haze",
                           "Activar Niebla Atmosférica de Distancia"),
                        &fog_on)) {
      REXCVAR_SET(thaw_native_fog, fog_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(fog_on ? Tr("Atmospheric Haze enabled", "Niebla Atmosférica activada")
                       : Tr("Atmospheric Haze disabled", "Niebla Atmosférica desactivada"));
    }
    if (fog_on) {
      const int cur_preset = std::clamp(int(REXCVAR_GET(thaw_native_fog_preset)), 0, 2);
      const char* preset_names[3] = {
          Tr("LA Golden Hour", "Atardecer LA"),
          Tr("Coastal Mist", "Brisa Costera"),
          Tr("Sunset Dusk", "Crepúsculo"),
      };
      for (int p = 0; p < 3; ++p) {
        if (p > 0) ImGui::SameLine();
        if (SegmentedButton(preset_names[p], cur_preset == p, 128.0f)) {
          REXCVAR_SET(thaw_native_fog_preset, p);
          PushVisualSettings();
          dirty_ = true;
        }
      }
      float fog_den = std::clamp(float(REXCVAR_GET(thaw_native_fog_density)), 0.0f, 1.5f);
      float fog_st = std::clamp(float(REXCVAR_GET(thaw_native_fog_start)), 5.0f, 80.0f);
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Haze Density##fog", "Densidad##fog"), &fog_den, 0.0f, 1.5f,
                             "%.2f")) {
        REXCVAR_SET(thaw_native_fog_density, double(fog_den));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Start Distance (m)##fog", "Distancia Inicial (m)##fog"),
                             &fog_st, 5.0f, 80.0f, "%.1f m")) {
        REXCVAR_SET(thaw_native_fog_start, double(fog_st));
        PushVisualSettings();
        dirty_ = true;
      }
    }

    // 5. Native Compute GTAO + Screen-Space Contact Shadows
    SectionHeader(Tr("AMBIENT OCCLUSION (GTAO) & CONTACT SHADOWS",
                     "OCLUSIÓN AMBIENTAL (GTAO) Y SOMBRAS DE CONTACTO"),
                  Tr("LIVE · COMPUTE", "EN VIVO · COMPUTE"));
    bool ssao_on = REXCVAR_GET(thaw_native_ssao);
    if (ImGui::Checkbox(Tr("Enable GTAO (corner & depth shading)",
                           "Activar GTAO (profundidad en esquinas y paredes)"),
                        &ssao_on)) {
      REXCVAR_SET(thaw_native_ssao, ssao_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(ssao_on ? Tr("GTAO enabled", "GTAO activado")
                        : Tr("GTAO disabled", "GTAO desactivado"));
    }
    if (ssao_on) {
      float ssao_int =
          std::clamp(float(REXCVAR_GET(thaw_native_ssao_intensity)), 0.0f, 1.5f);
      float ssao_rad =
          std::clamp(float(REXCVAR_GET(thaw_native_ssao_radius)), 0.4f, 2.5f);
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("GTAO Intensity##ssao", "Intensidad GTAO##ssao"), &ssao_int, 0.0f,
                             1.5f, "%.2f")) {
        REXCVAR_SET(thaw_native_ssao_intensity, double(ssao_int));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("GTAO Radius##ssao", "Radio GTAO##ssao"), &ssao_rad, 0.4f, 2.5f,
                             "%.2f")) {
        REXCVAR_SET(thaw_native_ssao_radius, double(ssao_rad));
        PushVisualSettings();
        dirty_ = true;
      }
    }
    bool cs_on = REXCVAR_GET(thaw_native_contact_shadows);
    if (ImGui::Checkbox(Tr("Enable Contact Shadows (skater, wheels & rails)",
                           "Activar Sombras de Contacto (skater, ruedas y barandas)"),
                        &cs_on)) {
      REXCVAR_SET(thaw_native_contact_shadows, cs_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(cs_on ? Tr("Contact Shadows enabled", "Sombras de Contacto activadas")
                      : Tr("Contact Shadows disabled", "Sombras de Contacto desactivadas"));
    }
    if (cs_on) {
      float cs_int =
          std::clamp(float(REXCVAR_GET(thaw_native_contact_shadows_intensity)), 0.0f, 1.0f);
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Contact Shadow Strength##cs", "Fuerza Sombra Contacto##cs"),
                             &cs_int, 0.0f, 1.0f, "%.2f")) {
        REXCVAR_SET(thaw_native_contact_shadows_intensity, double(cs_int));
        PushVisualSettings();
        dirty_ = true;
      }
    }

    // 5. Native Compute Bloom
    SectionHeader(Tr("NATIVE VULKAN BLOOM", "BLOOM NATIVO VULKAN"), Tr("LIVE", "EN VIVO"));
    bool bloom_on = REXCVAR_GET(thaw_native_bloom);
    if (ImGui::Checkbox(Tr("Enable native Bloom (Compute Shader)",
                           "Activar Bloom nativo (Compute Shader)"),
                        &bloom_on)) {
      REXCVAR_SET(thaw_native_bloom, bloom_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(bloom_on ? Tr("Native Bloom enabled", "Bloom nativo activado")
                         : Tr("Native Bloom disabled", "Bloom nativo desactivado"));
    }
    if (bloom_on) {
      float intensity =
          std::clamp(float(REXCVAR_GET(thaw_native_bloom_intensity)), 0.0f, 1.5f);
      float threshold =
          std::clamp(float(REXCVAR_GET(thaw_native_bloom_threshold)), 0.2f, 1.5f);
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Intensity##bloom", "Intensidad##bloom"), &intensity, 0.0f, 1.2f,
                             "%.2f")) {
        REXCVAR_SET(thaw_native_bloom_intensity, double(intensity));
        PushVisualSettings();
        dirty_ = true;
      }
      ImGui::SetNextItemWidth(280.0f);
      if (ImGui::SliderFloat(Tr("Brightness threshold##bloom", "Umbral de brillo##bloom"),
                             &threshold, 0.3f, 1.4f, "%.2f")) {
        REXCVAR_SET(thaw_native_bloom_threshold, double(threshold));
        PushVisualSettings();
        dirty_ = true;
      }
    }

    // 5. Native Color Grading (0 extra GPU cost inside composite compute pass)
    SectionHeader(Tr("COLOR & POST-PROCESSING", "COLOR Y POST-PROCESO"),
                  Tr("LIVE · 0 EXTRA FPS", "EN VIVO · 0 FPS EXTRA"));
    float cur_exp = std::clamp(float(REXCVAR_GET(thaw_native_exposure)), 0.5f, 1.6f);
    float cur_con = std::clamp(float(REXCVAR_GET(thaw_native_contrast)), 0.6f, 1.5f);
    float cur_sat = std::clamp(float(REXCVAR_GET(thaw_native_saturation)), 0.0f, 1.8f);
    float cur_vig = std::clamp(float(REXCVAR_GET(thaw_native_vignette)), 0.0f, 0.8f);

    struct ColorPreset {
      const char* label;
      float exp, con, sat, vig, bloom_int;
    };
    const ColorPreset color_presets[] = {
        {Tr("Original 360", "Original 360"), 1.00f, 1.00f, 1.00f, 0.00f, 0.30f},
        {Tr("Modern / Vibrant", "Moderno / Vibrante"), 1.04f, 1.08f, 1.18f, 0.14f, 0.35f},
        {Tr("Cinematic", "Cinematográfico"), 0.98f, 1.16f, 1.08f, 0.34f, 0.45f},
    };
    const float cp_w = (ImGui::GetContentRegionAvail().x - 20.0f) / 3.0f;
    for (int i = 0; i < 3; ++i) {
      if (i > 0) ImGui::SameLine();
      const auto& p = color_presets[i];
      const bool sel = std::abs(cur_exp - p.exp) < 0.02f && std::abs(cur_con - p.con) < 0.02f &&
                       std::abs(cur_sat - p.sat) < 0.02f && std::abs(cur_vig - p.vig) < 0.02f;
      if (SegmentedButton(p.label, sel, cp_w)) {
        REXCVAR_SET(thaw_native_exposure, double(p.exp));
        REXCVAR_SET(thaw_native_contrast, double(p.con));
        REXCVAR_SET(thaw_native_saturation, double(p.sat));
        REXCVAR_SET(thaw_native_vignette, double(p.vig));
        REXCVAR_SET(thaw_native_bloom, true);
        REXCVAR_SET(thaw_native_bloom_intensity, double(p.bloom_int));
        PushVisualSettings();
        dirty_ = true;
        ShowToast(std::string(Tr("Color profile: ", "Perfil de color: ")) + p.label);
      }
    }
    ImGui::Spacing();
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::SliderFloat(Tr("Exposure / Brightness##cg", "Exposición / Brillo##cg"), &cur_exp,
                           0.60f, 1.50f, "%.2f")) {
      REXCVAR_SET(thaw_native_exposure, double(cur_exp));
      PushVisualSettings();
      dirty_ = true;
    }
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::SliderFloat(Tr("Contrast##cg", "Contraste##cg"), &cur_con, 0.70f, 1.45f, "%.2f")) {
      REXCVAR_SET(thaw_native_contrast, double(cur_con));
      PushVisualSettings();
      dirty_ = true;
    }
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::SliderFloat(Tr("Saturation / Vibrance##cg", "Saturación / Vibrance##cg"), &cur_sat,
                           0.00f, 1.60f, "%.2f")) {
      REXCVAR_SET(thaw_native_saturation, double(cur_sat));
      PushVisualSettings();
      dirty_ = true;
    }
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::SliderFloat(Tr("Vignette##cg", "Viñeta##cg"), &cur_vig, 0.00f, 0.70f, "%.2f")) {
      REXCVAR_SET(thaw_native_vignette, double(cur_vig));
      PushVisualSettings();
      dirty_ = true;
    }

    bool aces_on = REXCVAR_GET(thaw_native_aces);
    if (ImGui::Checkbox(Tr("ACES Filmic Tonemapping (cinematic dynamic range)",
                           "Tonemapping ACES Filmic (rango dinámico cinematográfico)"),
                        &aces_on)) {
      REXCVAR_SET(thaw_native_aces, aces_on);
      PushVisualSettings();
      dirty_ = true;
      ShowToast(aces_on ? Tr("ACES Tonemapping enabled", "ACES Tonemapping activado")
                        : Tr("ACES Tonemapping disabled", "ACES Tonemapping desactivado"));
    }
    float cur_temp = std::clamp(float(REXCVAR_GET(thaw_native_color_temp)), -1.0f, 1.0f);
    float cur_grain = std::clamp(float(REXCVAR_GET(thaw_native_film_grain)), 0.0f, 0.5f);
    float cur_ca = std::clamp(float(REXCVAR_GET(thaw_native_chromatic_aberration)), 0.0f, 1.0f);
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::SliderFloat(Tr("Temperature (Cool <-> Warm)##cg",
                              "Temperatura (Frío <-> Cálido)##cg"),
                           &cur_temp, -1.00f, 1.00f, "%+.2f")) {
      REXCVAR_SET(thaw_native_color_temp, double(cur_temp));
      PushVisualSettings();
      dirty_ = true;
    }
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::SliderFloat(Tr("Film Grain##cg", "Grano de Película (Film Grain)##cg"),
                           &cur_grain, 0.00f, 0.50f, "%.2f")) {
      REXCVAR_SET(thaw_native_film_grain, double(cur_grain));
      PushVisualSettings();
      dirty_ = true;
    }
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::SliderFloat(Tr("Chromatic Aberration##cg", "Aberración Cromática##cg"),
                           &cur_ca, 0.00f, 1.00f, "%.2f")) {
      REXCVAR_SET(thaw_native_chromatic_aberration, double(cur_ca));
      PushVisualSettings();
      dirty_ = true;
    }

    // 6. Presentation Upscaling / Sharpening
    SectionHeader(Tr("PRESENTATION POST-FILTER", "POST-FILTRO DE PRESENTACIÓN"),
                  Tr("LIVE", "EN VIVO"));
    const std::string cur_effect = rex::cvar::GetFlagByName("present_effect");
    const char* eff_vals[] = {"bilinear", "cas", "fsr"};
    const char* eff_labels[] = {
        Tr("Bilinear (Neutral)", "Bilinear (Neutro)"),
        Tr("AMD CAS (Sharpening)", "AMD CAS (Nitidez)"),
        "AMD FSR 1.0",
    };
    int eff_idx = 0;
    if (cur_effect == "cas") eff_idx = 1;
    else if (cur_effect == "fsr") eff_idx = 2;
    const float eff_w = (ImGui::GetContentRegionAvail().x - 20.0f) / 3.0f;
    for (int i = 0; i < 3; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(eff_labels[i], eff_idx == i, eff_w)) {
        rex::cvar::SetFlagByName("present_effect", eff_vals[i]);
        dirty_ = true;
        ShowToast(std::string(Tr("Output filter: ", "Filtro de salida: ")) + eff_labels[i]);
      }
    }
  }

  void DrawDisplayPage() {
    SectionHeader(Tr("WINDOW & DISPLAY", "VENTANA Y PANTALLA"), Tr("LIVE", "EN VIVO"));
    bool fullscreen = window_ ? window_->IsFullscreen() : false;
    if (ImGui::Checkbox(Tr("Fullscreen", "Pantalla completa"), &fullscreen)) {
      if (window_) window_->SetFullscreen(fullscreen);
      rex::cvar::SetFlagByName("fullscreen", fullscreen ? "true" : "false");
      dirty_ = true;
    }
    bool letterbox = rex::cvar::Query<bool>("present_letterbox");
    if (ImGui::Checkbox(Tr("Keep 16:9 aspect ratio (Letterbox)",
                           "Mantener relación de aspecto 16:9 (Letterbox)"),
                        &letterbox)) {
      rex::cvar::SetFlagByName("present_letterbox", letterbox ? "true" : "false");
      dirty_ = true;
    }

    SectionHeader(Tr("SYNC & PERFORMANCE", "SINCRONIZACIÓN Y RENDIMIENTO"));
    int sync_mode = std::clamp(int(REXCVAR_GET(thaw_present_mode)), 0, 2);
    const char* sync_labels[] = {
        "Mailbox / Fast Sync",
        "V-Sync (FIFO)",
        Tr("Immediate (No Sync)", "Inmediato (Sin Sync)"),
    };
    const float sync_w = (ImGui::GetContentRegionAvail().x - 20.0f) / 3.0f;
    for (int i = 0; i < 3; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(sync_labels[i], sync_mode == i, sync_w)) {
        REXCVAR_SET(thaw_present_mode, i);
        ApplyPresentMode(i);
        dirty_ = true;
        ShowToast(std::string(Tr("Sync: ", "Sincronización: ")) + sync_labels[i]);
      }
    }
    ImGui::TextDisabled("%s", Tr("Mailbox offers low latency without tearing; V-Sync locks strictly to your monitor.",
                                 "Mailbox ofrece baja latencia sin desgarro; V-Sync bloquea estrictamente al monitor."));

    SectionHeader(Tr("FPS LIMIT (VBLANK)", "LÍMITE DE FPS (VBLANK)"),
                  Tr("LIVE · 1x PHYSICS", "EN VIVO · FÍSICA 1x"));
    const int cur_target_fps = rex::cvar::Query<int32_t>("gpu_target_fps");
    const int fps_vals[] = {30, 60, 90, 120, 144};
    const char* fps_labels[] = {"30 FPS", "60 FPS", "90 FPS", "120 FPS", "144 FPS"};
    const float fps_w = (ImGui::GetContentRegionAvail().x - 32.0f) / 5.0f;
    for (int i = 0; i < 5; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(fps_labels[i], cur_target_fps == fps_vals[i], fps_w)) {
        rex::cvar::SetFlagByName("gpu_target_fps", std::to_string(fps_vals[i]));
        dirty_ = true;
        ShowToast(std::string(Tr("FPS limit: ", "Límite de FPS: ")) + fps_labels[i]);
      }
    }
    ImGui::TextDisabled("%s", Tr("Automatically locks game physics to 1x at all frame rate caps.",
                                 "Sincroniza la física del juego automáticamente a 1x en todos los límites."));

    SectionHeader(Tr("OVERLAY & COMPILATION", "SUPERPOSICIÓN Y COMPILACIÓN"));
    bool overlay = REXCVAR_GET(thaw_fps_overlay);
    if (ImGui::Checkbox(Tr("Show FPS counter in top-right corner (F2)",
                           "Mostrar contador de FPS en esquina superior derecha (F2)"),
                        &overlay)) {
      REXCVAR_SET(thaw_fps_overlay, overlay);
      dirty_ = true;
    }
    bool async_shaders = rex::cvar::Query<bool>("async_shader_compilation");
    if (ImGui::Checkbox(Tr("Async shader compilation (reduces micro-stutter)",
                           "Compilación asíncrona de shaders (menos micro-tirones)"),
                        &async_shaders)) {
      rex::cvar::SetFlagByName("async_shader_compilation", async_shaders ? "true" : "false");
      dirty_ = true;
    }
    bool submit_primary = rex::cvar::Query<bool>("vulkan_submit_on_primary_buffer_end");
    if (ImGui::Checkbox(Tr("Submit commands at primary buffer end",
                           "Enviar comandos al cerrar el buffer principal"),
                        &submit_primary)) {
      rex::cvar::SetFlagByName("vulkan_submit_on_primary_buffer_end",
                               submit_primary ? "true" : "false");
      dirty_ = true;
    }
    bool skip_intro = rex::cvar::Query<bool>("thaw_skip_intro");
    if (ImGui::Checkbox(Tr("Skip intro movies on startup (go straight to main menu)",
                           "Saltar videos de intro al iniciar (ir directo al menú principal)"),
                        &skip_intro)) {
      rex::cvar::SetFlagByName("thaw_skip_intro", skip_intro ? "true" : "false");
      dirty_ = true;
      ShowToast(skip_intro ? Tr("Skip intros: ON", "Saltar intros: ACTIVADO")
                           : Tr("Skip intros: OFF", "Saltar intros: DESACTIVADO"));
    }

    ImGui::Spacing();
    SectionHeader(Tr("GAME LANGUAGE (EUROPEAN ISO)", "IDIOMA DEL JUEGO (ISO EUROPEA)"));
    const uint32_t cur_lang = rex::cvar::Query<uint32_t>("user_language");
    struct LangOption {
      const char* label;
      uint32_t id;
    };
    const LangOption kLangs[] = {
        {"English", 1},
        {"Español", 5},
        {"Français", 4},
        {"Deutsch", 3},
        {"Italiano", 6},
    };
    for (int i = 0; i < 5; ++i) {
      if (i > 0) ImGui::SameLine();
      if (SegmentedButton(kLangs[i].label, cur_lang == kLangs[i].id, 108.0f)) {
        rex::cvar::SetFlagByName("user_language", std::to_string(kLangs[i].id));
        rex::cvar::SaveConfig(config_path_);
        dirty_ = false;
        ShowToast(std::string(Tr("Language: ", "Idioma: ")) + kLangs[i].label +
                  Tr(" (restart game to apply)", " (reinicia el juego para aplicar)"));
      }
    }
    ImGui::TextDisabled("%s", Tr("Saved to thaw_config.toml. Requires restarting the game to reload texts.",
                                 "Se guarda en thaw_config.toml. Requiere reiniciar el juego para cargar los textos."));
  }

  void HandleKeyCapture() {
    if (capturing_cvar_.empty()) return;
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key) {
      if (!ImGui::IsKeyPressed(static_cast<ImGuiKey>(key), false)) continue;
      if (key == ImGuiKey_Escape) {
        capturing_cvar_.clear();
        return;
      }
      const std::string key_str = KeyNameFromImGui(key);
      if (key_str.empty()) continue;
      rex::cvar::SetFlagByName(capturing_cvar_, key_str);
      capturing_cvar_.clear();
      dirty_ = true;
      ShowToast(std::string(Tr("Key bound: ", "Tecla asignada: ")) + key_str);
      return;
    }
  }

  void DrawControlsPage() {
    SectionHeader(Tr("KEYBOARD MAPPING (XBOX 360 CONTROLLER)",
                     "ASIGNACIÓN DE TECLADO (MANDO XBOX 360)"));
    if (!capturing_cvar_.empty()) {
      ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s",
                         Tr("Waiting for new key... (press Esc to cancel)",
                            "Esperando nueva tecla... (pulsa Esc para cancelar)"));
    } else {
      ImGui::TextDisabled("%s", Tr("Click 'Change' and press the new key.",
                                   "Haz clic en 'Cambiar' y presiona la nueva tecla."));
    }
    ImGui::Spacing();

    const float table_h = std::max(220.0f, ImGui::GetContentRegionAvail().y - 44.0f);
    if (ImGui::BeginChild("##KeybindsScroll", ImVec2(0.0f, table_h), false)) {
      if (ImGui::BeginTable("KeybindsTable", 3,
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn(Tr("Action", "Acción"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(Tr("Key", "Tecla"), ImGuiTableColumnFlags_WidthFixed, 130.0f);
        ImGui::TableSetupColumn("##Edit", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableHeadersRow();
        for (const auto& action : kKeyActions) {
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted(IsEs() ? action.label_es : action.label_en);

          ImGui::TableSetColumnIndex(1);
          std::string cur_key = rex::cvar::GetFlagByName(action.cvar_name);
          if (cur_key.empty()) cur_key = action.default_key;
          if (capturing_cvar_ == action.cvar_name) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "[ ... ]");
          } else {
            ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "[ %s ]", cur_key.c_str());
          }

          ImGui::TableSetColumnIndex(2);
          const std::string btn_id =
              std::string(Tr("Change##", "Cambiar##")) + action.cvar_name;
          if (ImGui::Button(btn_id.c_str(), ImVec2(84.0f, 0.0f))) {
            capturing_cvar_ = action.cvar_name;
          }
        }
        ImGui::EndTable();
      }
    }
    ImGui::EndChild();

    ImGui::Spacing();
    if (ImGui::Button(Tr("Reset default keys", "Restablecer teclas por defecto"),
                      ImVec2(230.0f, 30.0f))) {
      for (const auto& action : kKeyActions) {
        rex::cvar::SetFlagByName(action.cvar_name, action.default_key);
      }
      dirty_ = true;
      ShowToast(Tr("Keyboard controls reset", "Controles de teclado restablecidos"));
    }
  }

  void DrawSavesPage() {
    SectionHeader(Tr("SAVE GAME PROTECTION", "PROTECCIÓN DE PARTIDAS GUARDADAS"));
    ImGui::TextWrapped("%s", Tr(
        "The game keeps verified backups before overwriting save files. If an unexpected crash "
        "occurs while saving, the intact backup is automatically restored.",
        "El juego mantiene copias verificadas antes de sobrescribir partidas. Si ocurre un cierre "
        "inesperado durante un guardado, la copia íntegra se restaura automáticamente."));
    ImGui::Spacing();
    ImGui::Text(Tr("Current status: %s", "Estado actual: %s"), ThawSaveStatus().c_str());
    ImGui::Spacing();

    if (ImGui::Button(Tr("Refresh list", "Actualizar lista"), ImVec2(145.0f, 32.0f))) {
      RefreshSaveInfo();
    }
    ImGui::SameLine();
    if (ImGui::Button(Tr("Repair saves now", "Reparar partidas ahora"), ImVec2(180.0f, 32.0f))) {
      ThawAppStateInstance().pending_save_repair.store(true);
      ShowToast(Tr("Repair scheduled for next frame",
                   "Reparación programada para el próximo fotograma"));
    }

    ImGui::Spacing();
    ImGui::TextDisabled("%s", Tr("Files on disk:", "Archivos en disco:"));
    if (ImGui::BeginChild("##SaveList", ImVec2(0.0f, -8.0f), true)) {
      ImGui::TextUnformatted(save_info_.c_str());
    }
    ImGui::EndChild();
  }

  void DrawFooter() {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.96f, 0.62f, 0.04f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.69f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.06f, 0.08f, 1.0f));
    if (ImGui::Button(Tr("Resume Game (F1)", "Reanudar Juego (F1)"), ImVec2(190.0f, 34.0f))) {
      set_visible(false);
    }
    ImGui::PopStyleColor(3);

    ImGui::SameLine();
    if (ImGui::Button(Tr("Save", "Guardar"), ImVec2(115.0f, 34.0f))) {
      rex::cvar::SaveConfig(config_path_);
      thaw_res::ClearNeedsPersist();
      dirty_ = false;
      ShowToast(std::string(Tr("Settings saved to ", "Configuración guardada en ")) +
                config_path_.filename().string());
    }

    ImGui::SameLine();
    if (ImGui::Button(Tr("Reset", "Restablecer"), ImVec2(125.0f, 34.0f))) {
      ResetDefaults();
    }

    if (toast_timer_ > 0) {
      --toast_timer_;
      ImGui::SameLine();
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10.0f);
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(ImVec4(0.18f, 0.88f, 0.45f, 1.0f), "%s", toast_message_.c_str());
    } else if (autosave_badge_timer_ > 0) {
      ImGui::SameLine();
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10.0f);
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(ImVec4(0.42f, 0.82f, 0.98f, 0.90f), "%s",
                         Tr("Auto-saved", "Guardado automático"));
    }
  }

  void RefreshSaveInfo() { save_info_ = ThawSaveDescribe(); }

  void ResetDefaults() {
    // Graphics (Xbox 360-faithful defaults)
    REXCVAR_SET(thaw_native_res_scale, defaults::kNativeResScale);
    thaw_res::SetScale(defaults::kResolutionScale);
    REXCVAR_SET(thaw_native_msaa, defaults::kNativeMsaa);
    REXCVAR_SET(thaw_native_aniso, defaults::kNativeAniso);
    rex::cvar::SetFlagByName("anisotropic_override", "3");
    REXCVAR_SET(thaw_native_shadow_scale, defaults::kNativeShadowScale);
    REXCVAR_SET(thaw_native_ssao, defaults::kNativeSsao);
    REXCVAR_SET(thaw_native_cel, false);
    REXCVAR_SET(thaw_native_cel_outline, 1.0);
    REXCVAR_SET(thaw_native_cel_thickness, 1.15);
    REXCVAR_SET(thaw_native_cel_bands, 5.0);
    REXCVAR_SET(thaw_native_cel_boost, 0.35);
    REXCVAR_SET(thaw_native_godrays, false);
    REXCVAR_SET(thaw_native_godrays_intensity, 0.65);
    REXCVAR_SET(thaw_native_godrays_decay, 0.94);
    REXCVAR_SET(thaw_native_godrays_sun_x, 0.50);
    REXCVAR_SET(thaw_native_godrays_sun_y, 0.20);
    REXCVAR_SET(thaw_native_dof, false);
    REXCVAR_SET(thaw_native_dof_strength, 0.20);
    REXCVAR_SET(thaw_native_dof_focus, 8.8);
    REXCVAR_SET(thaw_native_dof_range, 15.8);
    REXCVAR_SET(thaw_native_fog, false);
    REXCVAR_SET(thaw_native_fog_density, 0.55);
    REXCVAR_SET(thaw_native_fog_start, 18.0);
    REXCVAR_SET(thaw_native_fog_preset, 0);
    REXCVAR_SET(thaw_native_contact_shadows, false);
    REXCVAR_SET(thaw_native_contact_shadows_intensity, 0.65);
    REXCVAR_SET(thaw_native_aces, false);
    REXCVAR_SET(thaw_native_color_temp, 0.0);
    REXCVAR_SET(thaw_native_film_grain, 0.0);
    REXCVAR_SET(thaw_native_chromatic_aberration, 0.0);
    REXCVAR_SET(thaw_native_draw_distance, 1.0);
    REXCVAR_SET(thaw_native_ssao_intensity, defaults::kNativeSsaoIntensity);
    REXCVAR_SET(thaw_native_ssao_radius, defaults::kNativeSsaoRadius);
    REXCVAR_SET(thaw_native_fov, defaults::kNativeFov);
    REXCVAR_SET(thaw_native_aspect_mode, defaults::kNativeAspectMode);
    REXCVAR_SET(thaw_native_bloom, defaults::kNativeBloom);
    REXCVAR_SET(thaw_native_bloom_threshold, defaults::kNativeBloomThreshold);
    REXCVAR_SET(thaw_native_bloom_intensity, defaults::kNativeBloomIntensity);
    REXCVAR_SET(thaw_native_exposure, defaults::kNativeExposure);
    REXCVAR_SET(thaw_native_contrast, defaults::kNativeContrast);
    REXCVAR_SET(thaw_native_saturation, defaults::kNativeSaturation);
    REXCVAR_SET(thaw_native_vignette, defaults::kNativeVignette);
    rex::cvar::SetFlagByName("present_effect", defaults::kPresentEffect);

    // Display, sync, performance, overlay, intro & language
    if (window_ && window_->IsFullscreen() != defaults::kFullscreen) {
      window_->SetFullscreen(defaults::kFullscreen);
    }
    rex::cvar::SetFlagByName("fullscreen", defaults::kFullscreen ? "true" : "false");
    rex::cvar::SetFlagByName("present_letterbox", defaults::kPresentLetterbox ? "true" : "false");
    REXCVAR_SET(thaw_present_mode, defaults::kPresentMode);
    ApplyPresentMode(defaults::kPresentMode);
    rex::cvar::SetFlagByName("gpu_target_fps", std::to_string(defaults::kTargetFps));
    REXCVAR_SET(thaw_fps_overlay, defaults::kFpsOverlay);
    rex::cvar::SetFlagByName("async_shader_compilation",
                             defaults::kAsyncShaderCompilation ? "true" : "false");
    rex::cvar::SetFlagByName("vulkan_submit_on_primary_buffer_end",
                             defaults::kSubmitOnPrimaryBufferEnd ? "true" : "false");
    rex::cvar::SetFlagByName("thaw_skip_intro", defaults::kSkipIntro ? "true" : "false");
    rex::cvar::SetFlagByName("user_language", std::to_string(defaults::kUserLanguage));
    REXCVAR_SET(thaw_menu_lang, std::string(defaults::kMenuLang));

    // Controls
    for (const auto& action : kKeyActions) {
      rex::cvar::SetFlagByName(action.cvar_name, action.default_key);
    }

    PushVisualSettings(false, last_window_aspect_);
    dirty_ = true;
    ShowToast(Tr("Defaults restored (Xbox 360)", "Valores por defecto restablecidos (Xbox 360)"));
  }

  rex::ui::Window* window_ = nullptr;
  std::filesystem::path config_path_;
  Page active_page_ = Page::kGraphics;
  bool visible_ = false;
  bool dirty_ = false;
  bool renderer_synced_ = false;
  float last_window_aspect_ = 16.0f / 9.0f;
  int autosave_delay_frames_ = 0;
  int autosave_badge_timer_ = 0;
  std::string capturing_cvar_;
  int toast_timer_ = 0;
  std::string toast_message_;
  std::string save_info_ = "Pulsa 'Actualizar lista' para inspeccionar el disco.";
};

struct MenuState {
  rex::ui::ImGuiDrawer* drawer = nullptr;
  rex::ui::Window* window = nullptr;
  rex::ui::WindowedAppContext* context = nullptr;
  std::filesystem::path config_path;
  std::unique_ptr<ThawMenuDialog> dialog;
};

static MenuState g_state;

void Attach(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window,
            rex::ui::WindowedAppContext* context, const std::filesystem::path& config_path) {
  g_state.drawer = drawer;
  g_state.window = window;
  g_state.context = context;
  g_state.config_path = config_path;

  thaw_res::RegisterHooks();
  rex::cvar::RegisterChangeCallback("thaw_present_mode", [](std::string_view, std::string_view v) {
    ApplyPresentMode(std::atoi(std::string(v).c_str()));
  });
  ApplyPresentMode(std::clamp(int(REXCVAR_GET(thaw_present_mode)), 0, 2));

  g_state.dialog = std::make_unique<ThawMenuDialog>(drawer, window, config_path);
  drawer->AddDialog(g_state.dialog.get());

  rex::ui::RegisterBind(kBindMenu, kBindMenuKey, "Abrir menu THAW (F1)", [] { Toggle(); });
  rex::ui::RegisterBind(kBindOverlay, kBindOverlayKey, "Mostrar/ocultar FPS (F2)",
                        [] { REXCVAR_SET(thaw_fps_overlay, !REXCVAR_GET(thaw_fps_overlay)); });
  rex::ui::RegisterBind(kBindScale, kBindScaleKey, "Cambiar resolucion en caliente (F8)", [] {
    if (g_state.dialog) g_state.dialog->CycleNativeResolution();
  });

  if (REXCVAR_GET(thaw_menu_open)) {
    g_state.dialog->set_visible(true);
  }

  REXLOG_INFO("THAW: modern F1 settings menu ready (effective scale {:.1f}x).",
              EffectiveResScale());
}

void Detach() {
  if (g_state.drawer && g_state.dialog) {
    g_state.drawer->RemoveDialog(g_state.dialog.get());
  }
  rex::ui::UnregisterBind(kBindMenu);
  rex::ui::UnregisterBind(kBindOverlay);
  rex::ui::UnregisterBind(kBindScale);
  rex::cvar::UnregisterChangeCallbacks("thaw_present_mode");
  thaw_res::Shutdown();
  g_state.dialog.reset();
  g_state.drawer = nullptr;
  g_state.window = nullptr;
  g_state.context = nullptr;
}

void Toggle() {
  if (!g_state.dialog) return;
  SetVisible(!g_state.dialog->visible());
}

void SetVisible(bool visible) {
  if (!g_state.dialog) return;
  g_state.dialog->set_visible(visible);
}

bool IsVisible() { return g_state.dialog ? g_state.dialog->visible() : false; }

}  // namespace thaw_menu
