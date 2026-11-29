#include "thaw_black_frame_detector.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>
#include <zlib.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/presenter.h>
#include <rex/ui/window.h>

REXCVAR_DEFINE_BOOL(black_frame_detector, false, "detector",
                    "Enable automatic black frame detection and logging after each present (heavy GPU readback).");
REXCVAR_DEFINE_DOUBLE(black_frame_threshold, 0.02, "detector",
                      "Mean luminance threshold below which a frame is flagged as black (0.0 - 1.0).");
REXCVAR_DEFINE_INT32(black_frame_min_frame, 2400, "detector",
                     "Minimum frame number before black frame detection is active.");

extern rex::ui::Window* g_watchdog_window;

struct WindowAccess : public rex::ui::Window {
  using rex::ui::Window::presenter;
  static rex::ui::Presenter* GetPresenter(rex::ui::Window* w) {
    return static_cast<WindowAccess*>(w)->presenter();
  }
};

namespace thaw::detector {

static std::mutex s_detector_mutex;
static std::vector<DrawRecord> s_current_frame_draws;
static std::vector<FrameDrawSummary> s_history; // up to 4 frames
static rex::ui::RawImage s_prev_image;
static bool s_has_prev_image = false;

static std::atomic<uint64_t> s_black_frames_total{0};
static std::chrono::steady_clock::time_point s_start_time = std::chrono::steady_clock::now();

static bool SavePng(const std::string& path, uint32_t width, uint32_t height, size_t stride, const uint8_t* rgba) {
  if (!rgba || width == 0 || height == 0) return false;
  FILE* fp = fopen(path.c_str(), "wb");
  if (!fp) return false;

  auto write_chunk = [fp](const char* type, const uint8_t* data, size_t len) {
    uint32_t len_be = __builtin_bswap32(static_cast<uint32_t>(len));
    fwrite(&len_be, 4, 1, fp);
    fwrite(type, 4, 1, fp);
    if (len > 0) fwrite(data, 1, len, fp);
    uint32_t crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, reinterpret_cast<const Bytef*>(type), 4);
    if (len > 0) crc = crc32(crc, reinterpret_cast<const Bytef*>(data), static_cast<uInt>(len));
    uint32_t crc_be = __builtin_bswap32(crc);
    fwrite(&crc_be, 4, 1, fp);
  };

  const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
  fwrite(sig, 1, 8, fp);

  uint8_t ihdr[13];
  uint32_t w_be = __builtin_bswap32(width);
  uint32_t h_be = __builtin_bswap32(height);
  std::memcpy(ihdr + 0, &w_be, 4);
  std::memcpy(ihdr + 4, &h_be, 4);
  ihdr[8] = 8;  // bit depth
  ihdr[9] = 6;  // RGBA
  ihdr[10] = 0; // compression
  ihdr[11] = 0; // filter
  ihdr[12] = 0; // interlace
  write_chunk("IHDR", ihdr, 13);

  // Raw uncompressed scanlines with filter byte 0
  std::vector<uint8_t> raw((width * 4 + 1) * height);
  for (uint32_t y = 0; y < height; ++y) {
    raw[y * (width * 4 + 1)] = 0; // filter None
    std::memcpy(&raw[y * (width * 4 + 1) + 1], rgba + y * stride, width * 4);
  }

  uLongf comp_len = compressBound(raw.size());
  std::vector<uint8_t> comp(comp_len);
  if (compress(comp.data(), &comp_len, raw.data(), raw.size()) == Z_OK) {
    write_chunk("IDAT", comp.data(), comp_len);
  }

  write_chunk("IEND", nullptr, 0);
  fclose(fp);
  return true;
}

void RecordDraw(int submesh, uint32_t pass_key, uint32_t vb0, uint32_t ib, uint32_t vcnt, uint32_t fcnt) {
  if (!REXCVAR_GET(black_frame_detector)) {
    return;
  }
  std::lock_guard<std::mutex> lock(s_detector_mutex);
  s_current_frame_draws.push_back({ submesh, pass_key, vb0, ib, vcnt, fcnt });
}

void OnPresent(uint64_t frame_idx, uint32_t current_slot_idx) {
  if (!REXCVAR_GET(black_frame_detector)) {
    return;
  }

  if (!g_watchdog_window) {
    return;
  }
  auto* pres = WindowAccess::GetPresenter(g_watchdog_window);
  if (!pres) {
    return;
  }

  rex::ui::RawImage current_image;
  bool ok = pres->CaptureGuestOutput(current_image);
  if (!ok || current_image.width == 0 || current_image.height == 0 || current_image.data.empty()) {
    std::lock_guard<std::mutex> lock(s_detector_mutex);
    s_current_frame_draws.clear();
    return;
  }

  // Sample 32x18 grid across center 80% of screen to avoid HUD borders
  const uint32_t W = current_image.width;
  const uint32_t H = current_image.height;
  const size_t stride = current_image.stride;
  const uint8_t* pixels = current_image.data.data();

  double sum_lum = 0.0;
  int samples = 0;
  for (int gy = 0; gy < 18; ++gy) {
    // Sample Y in range [0.1 * H .. 0.9 * H]
    const uint32_t py = static_cast<uint32_t>(H * (0.10 + 0.80 * (gy + 0.5) / 18.0));
    const uint8_t* row = pixels + py * stride;
    for (int gx = 0; gx < 32; ++gx) {
      // Sample X in range [0.1 * W .. 0.9 * W]
      const uint32_t px = static_cast<uint32_t>(W * (0.10 + 0.80 * (gx + 0.5) / 32.0));
      const uint8_t r = row[px * 4 + 0];
      const uint8_t g = row[px * 4 + 1];
      const uint8_t b = row[px * 4 + 2];
      // ITU-R BT.709 luminance
      const double lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
      sum_lum += lum;
      samples++;
    }
  }
  const double mean_lum = samples > 0 ? (sum_lum / samples) : 0.0;
  const double threshold = REXCVAR_GET(black_frame_threshold);

  std::lock_guard<std::mutex> lock(s_detector_mutex);

  static int s_character_draw_streak = 0;
  static bool s_gameplay_started = false;
  if (!s_gameplay_started) {
    if (!s_current_frame_draws.empty()) {
      s_character_draw_streak++;
    } else {
      s_character_draw_streak = 0;
    }
    if (s_character_draw_streak >= 30 || static_cast<int32_t>(frame_idx) >= REXCVAR_GET(black_frame_min_frame)) {
      s_gameplay_started = true;
      s_black_frames_total.store(0, std::memory_order_relaxed);
      s_start_time = std::chrono::steady_clock::now();
      REXLOG_CAT_WARN(::rex::log::core(), "[BLACK-FRAME] Gameplay confirmed active at frame {:d}. Detector armed.", frame_idx);
    }
  }

  FrameDrawSummary cur_summary;
  cur_summary.frame_idx = frame_idx;
  cur_summary.slot_idx = current_slot_idx;
  cur_summary.luminance = mean_lum;
  cur_summary.draws = s_current_frame_draws;
  s_current_frame_draws.clear();

  static double s_min_lum_seen = 1.0;
  static double s_max_lum_seen = 0.0;
  if (s_gameplay_started) {
    if (mean_lum < s_min_lum_seen) s_min_lum_seen = mean_lum;
    if (mean_lum > s_max_lum_seen) s_max_lum_seen = mean_lum;
  }

  // Flag black frame only during confirmed gameplay
  if (frame_idx % 300 == 0) {
    REXLOG_CAT_WARN(::rex::log::core(),
                    "[DETECTOR-SAMPLE] Frame {:d}: mean_lum={:.6f} (min={:.6f}, max={:.6f}) threshold={:.4f} gameplay_armed={} black_total={:d}",
                    frame_idx, mean_lum, s_min_lum_seen, s_max_lum_seen, threshold, s_gameplay_started, s_black_frames_total.load());
  }

  if (s_gameplay_started && mean_lum < threshold) {
    s_black_frames_total.fetch_add(1, std::memory_order_relaxed);

    auto now = std::chrono::steady_clock::now();
    double elapsed_s = std::chrono::duration_cast<std::chrono::duration<double>>(now - s_start_time).count();
    double rate_per_min = elapsed_s > 0 ? (s_black_frames_total.load(std::memory_order_relaxed) * 60.0 / elapsed_s) : 0.0;

    REXLOG_CAT_WARN(::rex::log::core(),
                    "[BLACK-FRAME] Frame {:d}: luminance={:.6f} < threshold={:.4f} | total={:d} ({:.2f}/min)",
                    frame_idx, mean_lum, threshold, s_black_frames_total.load(), rate_per_min);

    // Save PNG of black frame
    char path_curr[256];
    std::snprintf(path_curr, sizeof(path_curr), ".diagnostics/black_frame_%llu.png", (unsigned long long)frame_idx);
    SavePng(path_curr, W, H, stride, pixels);

    // Save PNG of previous frame
    if (s_has_prev_image) {
      char path_prev[256];
      std::snprintf(path_prev, sizeof(path_prev), ".diagnostics/black_frame_prev_%llu.png", (unsigned long long)frame_idx);
      SavePng(path_prev, s_prev_image.width, s_prev_image.height, s_prev_image.stride, s_prev_image.data.data());
    }

    // Append to .diagnostics/black_frames.jsonl
    FILE* jf = std::fopen(".diagnostics/black_frames.jsonl", "a");
    if (jf) {
      std::fprintf(jf, "{\"frame\":%llu,\"luminance\":%.6f,\"threshold\":%.4f,\"slot_idx\":%u,\"total_black\":%llu,\"rate_per_min\":%.2f,\"current_draws\":[",
                   (unsigned long long)frame_idx, mean_lum, threshold, current_slot_idx,
                   (unsigned long long)s_black_frames_total.load(), rate_per_min);
      for (size_t di = 0; di < cur_summary.draws.size(); ++di) {
        const auto& d = cur_summary.draws[di];
        std::fprintf(jf, "{\"submesh\":%d,\"pass_key\":\"0x%02X\",\"vb0\":\"0x%08X\",\"ib\":\"0x%08X\",\"vcnt\":%u,\"fcnt\":%u}%s",
                     d.submesh, d.pass_key, d.guest_vb0_addr, d.guest_ib_addr, d.vcnt, d.fcnt,
                     (di + 1 == cur_summary.draws.size()) ? "" : ",");
      }
      std::fprintf(jf, "],\"prior_frames\":[");
      for (size_t fi = 0; fi < s_history.size(); ++fi) {
        const auto& h = s_history[fi];
        std::fprintf(jf, "{\"frame\":%llu,\"slot_idx\":%u,\"luminance\":%.6f,\"draw_count\":%zu}%s",
                     (unsigned long long)h.frame_idx, h.slot_idx, h.luminance, h.draws.size(),
                     (fi + 1 == s_history.size()) ? "" : ",");
      }
      std::fprintf(jf, "]}\n");
      std::fclose(jf);
    }
  }

  // Update history ring buffer (keep last 3 frames)
  s_history.push_back(std::move(cur_summary));
  if (s_history.size() > 3) {
    s_history.erase(s_history.begin());
  }

  // Keep a copy of current image as previous frame
  s_prev_image = std::move(current_image);
  s_has_prev_image = true;
}

uint64_t GetTotalBlackFrames() {
  return s_black_frames_total.load(std::memory_order_relaxed);
}

double GetBlackFramesPerMinute() {
  auto now = std::chrono::steady_clock::now();
  double elapsed_s = std::chrono::duration_cast<std::chrono::duration<double>>(now - s_start_time).count();
  return elapsed_s > 0 ? (s_black_frames_total.load(std::memory_order_relaxed) * 60.0 / elapsed_s) : 0.0;
}

void ResetStats() {
  std::lock_guard<std::mutex> lock(s_detector_mutex);
  s_black_frames_total.store(0, std::memory_order_relaxed);
  s_start_time = std::chrono::steady_clock::now();
  s_current_frame_draws.clear();
  s_history.clear();
  s_has_prev_image = false;
}

} // namespace thaw::detector
