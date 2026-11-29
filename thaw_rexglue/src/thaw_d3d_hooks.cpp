// THAW D3D9 API tracer.
//
// The Xbox 360 XDK D3D9 implementation is statically linked into THAW, so its
// public entry points are ordinary guest functions (sub_XXXXXXXX). The
// recompiled definitions are weak aliases; defining the same symbol here with
// strong linkage replaces every direct call in the recompiled code while
// __imp__sub_XXXXXXXX stays available as the original implementation.
//
// This file is deliberately observation-only: it never changes arguments or
// return values. It exists to build docs/d3d_api_table.md from measurements.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <rex/memory.h>
#include <cmath>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <rex/memory.h>
#include <cstring>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/graphics/native_renderer.h>
#include <rex/memory/utils.h>
#include <rex/runtime.h>
#include <rex/logging.h>
#include <rex/ppc.h>

extern thread_local int g_thaw_e2d8_depth;

extern "C" {
void __imp__sub_822E0828(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E08B0(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E0AF0(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E7A78(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E7BF8(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E7F20(PPCContext& ctx, uint8_t* base);
void __imp__sub_822EA190(PPCContext& ctx, uint8_t* base);
void __imp__sub_822EEAE0(PPCContext& ctx, uint8_t* base);
void __imp__sub_822EEBE0(PPCContext& ctx, uint8_t* base);
void __imp__sub_822EF090(PPCContext& ctx, uint8_t* base);
void __imp__sub_822EF428(PPCContext& ctx, uint8_t* base);
void __imp__sub_822F4110(PPCContext& ctx, uint8_t* base);
void __imp__sub_820C1350(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E4868(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E82C8(PPCContext& ctx, uint8_t* base);
void __imp__sub_822EB218(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E2E98(PPCContext& ctx, uint8_t* base);
void __imp__sub_822E4150(PPCContext& ctx, uint8_t* base);
}

std::atomic<uint32_t> g_active_rt0{0};
std::atomic<uint32_t> g_active_depth_surface{0};
std::atomic<uint32_t> g_active_decl{0};
std::atomic<uint32_t> g_active_vs_obj{0};
std::atomic<uint32_t> g_active_ps_obj{0};

REXCVAR_DEFINE_BOOL(thaw_d3d_hooks, false, "THAW",
                    "Trace D3D9 API calls (draws, textures, stream sources, tiling)");
REXCVAR_DEFINE_BOOL(thaw_skip_intro, false, "THAW",
                    "Skip the publisher/logo intro movies (fast menu testing)");
REXCVAR_DEFINE_BOOL(thaw_projected_triangles, false, "THAW",
                    "Build projected triangles bridge (experimental native 3D)");

namespace {

std::atomic<rex::graphics::INativeRenderer*> g_native_renderer{nullptr};
std::atomic<uint32_t> g_current_texture{0};
const bool g_native_3d = std::getenv("THAW_NATIVE_3D") != nullptr;

inline bool Enabled() { return FLAGS_thaw_d3d_hooks_storage_(); }

inline uint32_t LoadU32(uint8_t* base, uint32_t addr) {
  return __builtin_bswap32(*reinterpret_cast<volatile uint32_t*>(base + addr));
}

template <typename... Args>
inline void Log(const char* fmt, Args&&... args) {
  REXLOG_CAT_INFO(::rex::log::core(), "{}",
                  fmt::format(fmt::runtime(fmt), std::forward<Args>(args)...));
}

// Per-site counters. Sampling keeps the log small enough to read while still
// proving that a function is on the draw path.
struct Site {
  const char* name;
  uint32_t guest;
  std::atomic<uint32_t> count{0};
};

Site g_dpup{"DrawPrimitiveUP", 0x822E0828};
Site g_dv{"DrawVertices", 0x822E08B0};
Site g_dip{"DrawIndexedPrimitive", 0x822E0AF0};
Site g_clear{"Clear", 0x822E7A78};
Site g_bt{"BeginTiling", 0x822E7BF8};
Site g_et{"EndTiling", 0x822E7F20};
Site g_rt{"SetRenderTarget", 0x822EF090};
Site g_tex{"SetTexture", 0x822EA190};
Site g_decl{"SetVertexDeclaration", 0x822E4868};
Site g_resolve{"Resolve", 0x822E82C8};
Site g_stream{"SetStreamSource", 0x822EEAE0};
Site g_indices{"SetIndices", 0x822EEBE0};
Site g_depth{"SetDepthStencilSurface", 0x822EF428};
Site g_dev{"CreateDevice", 0x822F4110};

inline bool ShouldLog(uint32_t n, uint32_t first, uint32_t every) {
  return n <= first || (every && (n % every) == 0);
}

// Per-API wall-clock accounting. The guest thread spends most of a heavy frame
// inside the statically linked D3D9 entry points; these counters split that
// time by function so the bottleneck is measured, not guessed.
struct ApiTimer {
  std::atomic<uint64_t> ns{0};
  std::atomic<uint64_t> e2d8_ns{0};
  std::atomic<uint32_t> calls{0};
};

ApiTimer g_t_stream, g_t_dip, g_t_dpup, g_t_indices, g_t_tex, g_t_rt, g_t_decl, g_t_ring,
    g_t_resolve;

const bool g_api_timing = std::getenv("THAW_API_TIMING") != nullptr;

struct ScopedApiTimer {
  ApiTimer* timer;
  std::chrono::steady_clock::time_point start;
  explicit ScopedApiTimer(ApiTimer& t)
      : timer(g_api_timing ? &t : nullptr),
        start(g_api_timing ? std::chrono::steady_clock::now()
                           : std::chrono::steady_clock::time_point{}) {}
  ~ScopedApiTimer() {
    if (!timer) return;
    const uint64_t dt = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count());
    timer->ns.fetch_add(dt, std::memory_order_relaxed);
    timer->calls.fetch_add(1, std::memory_order_relaxed);
    if (g_thaw_e2d8_depth > 0) {
      timer->e2d8_ns.fetch_add(dt, std::memory_order_relaxed);
    }
  }
};

}  // namespace

inline uint32_t ReadU32(const uint8_t* base, uint32_t addr) {
  uint32_t v;
  std::memcpy(&v, base + addr, sizeof(v));
  return __builtin_bswap32(v);
}

inline float ReadF32(const uint8_t* base, uint32_t addr) {
  const uint32_t v = ReadU32(base, addr);
  float f;
  std::memcpy(&f, &v, sizeof(f));
  return f;
}

// The guest arena is sparse; validate a host-visible guest range before
// dereferencing it from an API hook.
bool GuestRangeReadable(uint32_t address, uint32_t size) {
  if (!size) return false;
  auto* runtime = rex::Runtime::instance();
  auto* memory = runtime ? runtime->memory() : nullptr;
  if (!memory) return false;
  if (address + size < address) return false;
  auto* heap = memory->LookupHeap(address);
  if (!heap) return false;
  auto access = heap->QueryRangeAccess(address, address + size - 1);
  return access != rex::memory::PageAccess::kNoAccess;
}

// Where does the per-draw world matrix live? The guest D3D9 runtime writes the
// vertex shader float constants straight into the command stream; a full scan
// of the 20608-byte device found no 4x4 matrix at all. The host-side copy of
// those constants only exists in the command processor's register file
// (0x4000..0x41FF = c0..c255), so read them back through the plugin interface
// and report which registers hold transforms. THAW_D3D9_VSCONST_LOG=1
void LogVSFloatConstants(uint8_t* base, uint32_t dev, uint32_t draw_index) {
  auto* native = g_native_renderer.load(std::memory_order_acquire);
  if (!native) return;
  static std::vector<float> previous;
  float constants[256 * 4];
  const uint32_t count = native->GetVSFloatConstants(constants, 256);
  if (count < 4) return;

  auto rigid_basis = [](const float* m, float* scale_out) -> bool {
    // D3D9 row-vector convention: rows 0..2 are the basis, row 3 is
    // (translation, 1). Rigid = unit length, mutually orthogonal rows.
    const float* r0 = m + 0;
    const float* r1 = m + 4;
    const float* r2 = m + 8;
    const float* r3 = m + 12;
    if (!(std::isfinite(m[0]) && std::isfinite(m[5]) && std::isfinite(m[10]))) return false;
    if (std::fabs(r3[3] - 1.0f) > 1e-3f) return false;
    const float l0 = std::sqrt(r0[0] * r0[0] + r0[1] * r0[1] + r0[2] * r0[2]);
    const float l1 = std::sqrt(r1[0] * r1[0] + r1[1] * r1[1] + r1[2] * r1[2]);
    const float l2 = std::sqrt(r2[0] * r2[0] + r2[1] * r2[1] + r2[2] * r2[2]);
    if (l0 < 1e-4f || l1 < 1e-4f || l2 < 1e-4f) return false;
    if (std::fabs(l0 - l1) > 1e-3f || std::fabs(l0 - l2) > 1e-3f) return false;
    const float d01 = r0[0] * r1[0] + r0[1] * r1[1] + r0[2] * r1[2];
    const float d02 = r0[0] * r2[0] + r0[1] * r2[1] + r0[2] * r2[2];
    const float d12 = r1[0] * r2[0] + r1[1] * r2[1] + r1[2] * r2[2];
    if (std::fabs(d01) > 1e-3f || std::fabs(d02) > 1e-3f || std::fabs(d12) > 1e-3f) return false;
    *scale_out = l0;
    return true;
  };

  std::string rigid;
  uint32_t rigid_count = 0;
  std::string changed;
  uint32_t changed_count = 0;
  const bool have_previous = previous.size() == size_t(count) * 4;
  for (uint32_t r = 0; r + 3 < count; r += 4) {
    const float* m = constants + r * 4;
    float scale = 0.0f;
    if (rigid_basis(m, &scale)) {
      ++rigid_count;
      if (rigid.size() < 400) {
        rigid += fmt::format(" c{}(s={:.3f} t=({:.1f},{:.1f},{:.1f}))", r, scale, m[12], m[13],
                             m[14]);
      }
    }
    if (have_previous && std::memcmp(previous.data() + r * 4, m, 16 * sizeof(float)) != 0) {
      ++changed_count;
      if (changed.size() < 300) changed += fmt::format(" c{}", r);
    }
  }
  // Does the matrix the old bridge trusted (dev+1920) appear verbatim anywhere
  // in the constants? That would prove both sources describe the same
  // transform.
  uint32_t match_index = 0xFFFFFFFFu;
  if (dev && GuestRangeReadable(dev + 1920, 64)) {
    float vp[16];
    for (int i = 0; i < 16; ++i) vp[i] = ReadF32(base, dev + 1920 + i * 4);
    for (uint32_t r = 0; r + 3 < count; ++r) {
      const float* m = constants + r * 4;
      bool same = true;
      for (int i = 0; i < 16 && same; ++i) {
        const float scale = std::max(1.0f, std::fabs(vp[i]));
        if (std::fabs(m[i] - vp[i]) > 1e-4f * scale) same = false;
      }
      if (same) {
        match_index = r;
        break;
      }
    }
  }
  Log("[VSCONST] draw#{} rigid={} [{} ] changed={} [{} ] dev1920_in_constants={} constant_count={}",
      draw_index, rigid_count, rigid, changed_count, changed,
      match_index == 0xFFFFFFFFu ? std::string("no") : fmt::format("c{}", match_index), count);
  // Full listing of the nonzero registers, for offline inspection of the
  // matrix layout (THAW_D3D9_VSCONST_DUMP=1, first draws only).
  if (std::getenv("THAW_D3D9_VSCONST_DUMP") && draw_index < 400) {
    for (uint32_t r = 0; r + 3 < count; r += 4) {
      const float* m = constants + r * 4;
      if (m[0] == 0.0f && m[1] == 0.0f && m[2] == 0.0f && m[3] == 0.0f && m[4] == 0.0f &&
          m[5] == 0.0f && m[6] == 0.0f && m[7] == 0.0f) {
        continue;
      }
      Log("[VSCONSTDUMP] draw#{} c{}: ({:.4f},{:.4f},{:.4f},{:.4f}) ({:.4f},{:.4f},{:.4f},{:.4f}) "
          "({:.4f},{:.4f},{:.4f},{:.4f}) ({:.4f},{:.4f},{:.4f},{:.4f})",
          draw_index, r, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11],
          m[12], m[13], m[14], m[15]);
    }
  }
  previous.assign(constants, constants + size_t(count) * 4);
}

// Experimental 3D bridge: project indexed world vertices with the matrix that
// the engine writes at dev+1920 and submit a triangle list to the native HUD
// drawer. No depth test or lighting yet; gated by THAW_NATIVE_3D.
bool BuildProjectedTriangles(const uint8_t* base, uint32_t dev, uint32_t prim_type,
                             uint32_t base_vertex, uint32_t start_index, uint32_t index_count,
                             std::vector<rex::graphics::NativeVertex>& out,
                             std::vector<float>* depths_out = nullptr,
                             bool cull_back_faces = true) {
  if (!dev || !index_count || index_count > 100000) return false;
  if (prim_type != 4 && prim_type != 5 && prim_type != 6) return false;
  if (!GuestRangeReadable(dev, 20608) || !GuestRangeReadable(dev + 1920, 64)) return false;
  float m[16];
  for (int i = 0; i < 16; ++i) m[i] = ReadF32(base, dev + 1920 + i * 4);
  if (std::getenv("THAW_D3D9_MATRIX_LOG")) {
    static std::atomic<uint32_t> matrix_logs{0};
    const uint32_t n = matrix_logs.fetch_add(1, std::memory_order_relaxed);
    if (n < 4 || (n % 2000) == 0) {
      Log("[D3D9MATRIX] #{} m=({:.3f},{:.3f},{:.3f},{:.3f} | {:.3f},{:.3f},{:.3f},{:.3f} | "
          "{:.3f},{:.3f},{:.3f},{:.3f} | {:.3f},{:.3f},{:.3f},{:.3f})",
          n, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12],
          m[13], m[14], m[15]);
    }
  }
  if (std::fabs(m[0]) + std::fabs(m[5]) + std::fabs(m[15]) < 1e-6f) return false;

  const uint32_t vb = ReadU32(base, dev + 12560);
  const uint32_t vb_offset = ReadU32(base, dev + 12556);
  const uint32_t stride = uint32_t(*(base + dev + 12688)) << 2;
  if (!vb || stride < 12 || stride > 128 || !GuestRangeReadable(vb, 20)) return false;
  const uint32_t raw_vb_addr = ReadU32(base, vb + 12);
  const uint32_t vb_base = (raw_vb_addr && (raw_vb_addr & ~0xFu) != 0)
                               ? (raw_vb_addr & ~0x3u)
                               : (vb + 20);
  const uint32_t vb_data = vb_base + vb_offset;
  const uint32_t ib = ReadU32(base, dev + 12532);
  if (!ib || !GuestRangeReadable(ib, 20)) return false;
  const uint32_t ib_data = ReadU32(base, ib + 12) & ~0x3u;
  const uint32_t ib_flags = ReadU32(base, ib);
  if (prim_type != 4 && prim_type != 5 && prim_type != 6) {
    return false;
  }

  const bool is_32bit = (ib_flags & 0x80000000u) != 0;
  const uint32_t index_size = is_32bit ? 4 : 2;
  if (!ib_data || !GuestRangeReadable(ib_data + start_index * index_size,
                                      index_count * index_size)) {
    return false;
  }

  // Segment index strips by restart sentinel
  std::vector<std::vector<uint32_t>> strips;
  strips.emplace_back();
  uint32_t max_index = 0;
  uint32_t restart_count = 0;
  for (uint32_t i = 0; i < index_count; ++i) {
    uint32_t index;
    if (is_32bit) {
      index = ReadU32(base, ib_data + (start_index + i) * 4);
      if (index == 0xFFFFFFFFu) {
        restart_count++;
        if (!strips.back().empty()) strips.emplace_back();
        continue;
      }
    } else {
      uint16_t idx16;
      std::memcpy(&idx16, base + ib_data + (start_index + i) * 2, sizeof(idx16));
      index = idx16;
      if (index == 0xFFFFu) {
        restart_count++;
        if (!strips.back().empty()) strips.emplace_back();
        continue;
      }
    }
    strips.back().push_back(index);
    max_index = std::max(max_index, index);
  }
  if (strips.back().empty()) strips.pop_back();

  static std::atomic<uint32_t> s_bpt_count{0};
  const uint32_t bpt_n = s_bpt_count.fetch_add(1, std::memory_order_relaxed);
  if (bpt_n < 50 || (bpt_n % 500) == 0) {
    Log("[A3-BPT] #{} dev=0x{:08X} prim={} baseVtx={} startIdx={} count={} vb_obj=0x{:08X} raw_vb=0x{:08X} vb_data=0x{:08X} stride={} ib_obj=0x{:08X} ib_data=0x{:08X} 32bit={} restarts={}",
        bpt_n, dev, prim_type, base_vertex, start_index, index_count, vb, raw_vb_addr, vb_data, stride, ib, ib_data, is_32bit ? 1 : 0, restart_count);
  }
  if (strips.empty()) return false;
  const uint64_t span = uint64_t(base_vertex) + max_index + 1;
  if (span > 0x2000000u || !GuestRangeReadable(vb_data, uint32_t(span * stride))) return false;

  auto transform = [&](uint32_t index, rex::graphics::NativeVertex& nv, float& depth_out) -> bool {
    const uint32_t vtx = vb_data + (base_vertex + index) * stride;
    const float vx = ReadF32(base, vtx + 0);
    const float vy = ReadF32(base, vtx + 4);
    const float vz = ReadF32(base, vtx + 8);
    const float clip_x = vx * m[0] + vy * m[4] + vz * m[8] + m[12];
    const float clip_y = vx * m[1] + vy * m[5] + vz * m[9] + m[13];
    const float clip_w = vx * m[3] + vy * m[7] + vz * m[11] + m[15];
    if (clip_w < 1.0f) return false;
    const float ndc_x = clip_x / clip_w;
    const float ndc_y = clip_y / clip_w;
    if (std::fabs(ndc_x) > 4.0f || std::fabs(ndc_y) > 4.0f) return false;
    nv.x = (ndc_x + 1.0f) * 0.5f * 1280.0f;
    nv.y = (1.0f - ndc_y) * 0.5f * 720.0f;
    nv.u = ReadF32(base, vtx + stride - 8);
    nv.v = ReadF32(base, vtx + stride - 4);
    nv.color = 0xFFFFFFFFu;
    depth_out = clip_w;
    return true;
  };

  struct Triangle {
    rex::graphics::NativeVertex v[3];
    float depth;
  };
  std::vector<Triangle> triangles;
  triangles.reserve(index_count);
  std::vector<std::array<float, 3>> triangle_depths;
  triangle_depths.reserve(index_count);

  auto add_triangle = [&](uint32_t a, uint32_t b, uint32_t c) {
    if (a == b || b == c || a == c) return;
    rex::graphics::NativeVertex va, vb_, vc;
    float wa, wb, wc;
    if (!transform(a, va, wa) || !transform(b, vb_, wb) || !transform(c, vc, wc)) return;
    const float area = (vb_.x - va.x) * (vc.y - va.y) - (vb_.y - va.y) * (vc.x - va.x);
    if (cull_back_faces && area >= 0.0f) return;
    triangles.push_back({{va, vb_, vc}, (wa + wb + wc) / 3.0f});
    triangle_depths.push_back({wa, wb, wc});
  };

  out.clear();
  for (const auto& segment : strips) {
    if (segment.size() < 3) continue;
    if (prim_type == 4) { // D3DPT_TRIANGLELIST
      for (size_t i = 0; i + 2 < segment.size(); i += 3) add_triangle(segment[i], segment[i + 1], segment[i + 2]);
    } else if (prim_type == 5) { // D3DPT_TRIANGLESTRIP
      for (size_t i = 0; i + 2 < segment.size(); ++i) {
        if ((i & 1) == 0) add_triangle(segment[i], segment[i + 1], segment[i + 2]);
        else add_triangle(segment[i + 1], segment[i], segment[i + 2]);
      }
    } else if (prim_type == 6) { // D3DPT_TRIANGLEFAN
      for (size_t i = 1; i + 1 < segment.size(); ++i) add_triangle(segment[0], segment[i], segment[i + 1]);
    }
  }
  // The immediate drawer has no depth buffer; painter's algorithm is the best
  // approximation for the experimental 3D background.
  {
    std::vector<size_t> order(triangles.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return triangles[a].depth > triangles[b].depth; });
    std::vector<Triangle> sorted;
    sorted.reserve(triangles.size());
    std::vector<std::array<float, 3>> sorted_depths;
    sorted_depths.reserve(triangles.size());
    for (size_t index : order) {
      sorted.push_back(triangles[index]);
      sorted_depths.push_back(triangle_depths[index]);
    }
    triangles.swap(sorted);
    triangle_depths.swap(sorted_depths);
  }
  for (size_t i = 0; i < triangles.size(); ++i) {
    out.push_back(triangles[i].v[0]);
    out.push_back(triangles[i].v[1]);
    out.push_back(triangles[i].v[2]);
    if (depths_out) {
      depths_out->push_back(triangle_depths[i][0]);
      depths_out->push_back(triangle_depths[i][1]);
      depths_out->push_back(triangle_depths[i][2]);
    }
  }
  return out.size() >= 3;
}

namespace {

bool IsScreenSpaceUiVertexShader(const uint8_t* base, uint32_t vs_obj) {
  if (!vs_obj || !GuestRangeReadable(vs_obj, 620)) {
    return false;
  }
  if (ReadU32(base, vs_obj + 612) != 0xE0u) {
    return false;
  }
  const uint32_t ucode = ReadU32(base, vs_obj + 40);
  if (!ucode || !GuestRangeReadable(ucode, 16)) {
    return false;
  }
  const uint32_t u2 = ReadU32(base, ucode + 8);
  const uint32_t u3 = ReadU32(base, ucode + 12);
  return u2 == 0xC2000000u && (u3 == 0x00006005u || u3 == 0x00006006u);
}

rex::graphics::NativeUiShaderMode ClassifyUiPixelShader(const uint8_t* base,
                                                          uint32_t ps_obj,
                                                          uint32_t stride) {
  using Mode = rex::graphics::NativeUiShaderMode;
  const uint32_t ps_ucode =
      (ps_obj && GuestRangeReadable(ps_obj, 16)) ? ReadU32(base, ps_obj + 12) : 0u;
  if (ps_ucode && GuestRangeReadable(ps_ucode, 60)) {
    uint32_t u[15];
    for (int k = 0; k < 15; ++k) {
      u[k] = ReadU32(base, ps_ucode + static_cast<uint32_t>(k) * 4u);
    }
    if (u[0] == 0u && u[1] == 0x1001C400u && u[2] == 0x22000000u &&
        u[3] == 0xC80F8000u && u[5] == 0xC2000000u) {
      return Mode::kColorOnly;
    }
    if (u[9] == 0xC80F0101u && u[10] == 0x00555500u && u[11] == 0xC0010100u &&
        u[12] == 0xC80F8000u && u[13] == 0x00FF0000u && u[14] == 0xC1010000u) {
      return Mode::kModulate2x;
    }
    if (u[9] == 0xC80F8000u && u[10] == 0u &&
        (u[11] == 0xC2000000u || u[11] == 0xC2010100u)) {
      return Mode::kTexelOnly;
    }
    if (u[9] == 0xC80F8000u && u[10] == 0u && u[11] == 0xC1000100u) {
      return Mode::kModulate1x;
    }
    if (u[9] == 0xC8088000u && u[10] == 0x001B1B00u && u[11] == 0xC1000100u &&
        u[12] == 0xC8078000u && u[13] == 0x00C0C000u && u[14] == 0xC2000000u) {
      return Mode::kTexelRgbVertexAlpha;
    }

    static std::atomic<bool> s_warn_lock{false};
    static uint32_t s_seen_unknown[16] = {};
    static uint32_t s_seen_count = 0;
    while (s_warn_lock.exchange(true, std::memory_order_acquire)) {
    }
    bool seen = false;
    for (uint32_t i = 0; i < s_seen_count; ++i) {
      if (s_seen_unknown[i] == ps_obj) {
        seen = true;
        break;
      }
    }
    if (!seen && s_seen_count < 16) {
      s_seen_unknown[s_seen_count++] = ps_obj;
      Log("[D3D2D] unknown UI PS 0x{:08X} (ucode=0x{:08X}, stride={}) "
          "u={:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X},{:08X}",
          ps_obj, ps_ucode, stride, u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7],
          u[8], u[9], u[10], u[11], u[12], u[13], u[14]);
    }
    s_warn_lock.store(false, std::memory_order_release);
  }
  if (stride == 20) return Mode::kColorOnly;
  if (stride == 24) return Mode::kTexelOnly;
  return Mode::kModulate2x;
}

}  // namespace

// DrawPrimitiveUP(dev, primType, primCount, pData, stride)
extern "C" void sub_822E0828(PPCContext& ctx, uint8_t* base) {
  ScopedApiTimer api_timer(g_t_dpup);
  const uint32_t n = ++g_dpup.count;
  static const bool disable_native_hud = std::getenv("THAW_DISABLE_NATIVE_HUD") != nullptr;
  if (disable_native_hud) {
    return;
  }
  if (auto* native = g_native_renderer.load(std::memory_order_acquire)) {
    native->SetCurrentGuestTexture(g_current_texture.load(std::memory_order_relaxed));
  }
  static const bool dump_logo_tex = std::getenv("THAW_DUMP_LOGO_TEX") != nullptr;
  if (dump_logo_tex &&
      g_current_texture.load(std::memory_order_relaxed) == 0xB5E34020) {
    static std::atomic<uint32_t> dumped_logo{0};
    if (dumped_logo.fetch_add(1, std::memory_order_relaxed) == 0) {
      auto* memory = rex::Runtime::instance() ? rex::Runtime::instance()->memory() : nullptr;
      if (memory) {
        const uint32_t tex = 0xB5E34020;
        const uint32_t dw0 = ReadU32(base, tex + 16);
        const uint32_t dw1 = ReadU32(base, tex + 20);
        const uint32_t dw2 = ReadU32(base, tex + 24);
        const uint32_t format = dw1 & 0x3F;
        const uint32_t tiled = dw0 & 0x80000000u;
        const uint32_t tex_base = dw1 & ~0xFFFu;
        const uint32_t width = (dw2 & 0x1FFFu) + 1;
        const uint32_t height = ((dw2 >> 13) & 0x1FFFu) + 1;
        uint64_t size = uint64_t(width) * height * 4;
        if (format == 18 || format == 51) size = uint64_t((width + 3) / 4) * ((height + 3) / 4) * 8;
        if (format == 20 || format == 53) size = uint64_t((width + 3) / 4) * ((height + 3) / 4) * 16;
        if (size > (64ull << 20)) size = 64ull << 20;
        const uint8_t* src = memory->virtual_membase() + tex_base;
        if (FILE* file = std::fopen(
                ".diagnostics/logo_tex.bin", "wb")) {
          std::fwrite(src, 1, size_t(size), file);
          std::fclose(file);
        }
        if (FILE* info = std::fopen(
                ".diagnostics/logo_tex.txt", "w")) {
          std::fprintf(info, "dw0=0x%08X dw1=0x%08X dw2=0x%08X format=%u tiled=%u base=0x%08X w=%u h=%u size=%llu\n",
                       dw0, dw1, dw2, format, tiled ? 1u : 0u, tex_base, width, height,
                       (unsigned long long)size);
          std::fclose(info);
        }
        Log("[D3D2D] dumped logo texture format={} tiled={} {}x{} base=0x{:08X}", format,
            tiled ? 1 : 0, width, height, tex_base);
      }
    }
  }
  static const bool dump_texture_ptr = std::getenv("THAW_DUMP_TEXTURE_PTR") != nullptr;
  if (dump_texture_ptr) {
    static std::atomic<uint32_t> dumped_ptr{0};
    static const uint32_t wanted = uint32_t(std::strtoul(std::getenv("THAW_DUMP_TEXTURE_PTR"), nullptr, 0));
    if (wanted && g_current_texture.load(std::memory_order_relaxed) == wanted &&
        dumped_ptr.fetch_add(1, std::memory_order_relaxed) == 0) {
      auto* memory = rex::Runtime::instance() ? rex::Runtime::instance()->memory() : nullptr;
      if (memory) {
        const uint32_t dw0 = ReadU32(base, wanted + 16);
        const uint32_t dw1 = ReadU32(base, wanted + 20);
        const uint32_t dw2 = ReadU32(base, wanted + 24);
        const uint32_t format = dw1 & 0x3F;
        const uint32_t tiled = dw0 & 0x80000000u;
        const uint32_t tex_base = dw1 & ~0xFFFu;
        const uint32_t width = (dw2 & 0x1FFFu) + 1;
        const uint32_t height = ((dw2 >> 13) & 0x1FFFu) + 1;
        uint64_t size = uint64_t(width) * height * 4;
        if (format == 18 || format == 51) size = uint64_t((width + 3) / 4) * ((height + 3) / 4) * 8;
        if (format == 20 || format == 53) size = uint64_t((width + 3) / 4) * ((height + 3) / 4) * 16;
        const uint8_t* src = memory->virtual_membase() + tex_base;
        char path[256];
        std::snprintf(path, sizeof(path),
                      ".diagnostics/tex_ptr_%X.bin", wanted);
        if (FILE* file = std::fopen(path, "wb")) {
          std::fwrite(src, 1, size_t(size), file);
          std::fclose(file);
        }
        char info_path[256];
        std::snprintf(info_path, sizeof(info_path),
                      ".diagnostics/tex_ptr_%X.txt", wanted);
        if (FILE* info = std::fopen(info_path, "w")) {
          std::fprintf(info, "dw0=0x%08X dw1=0x%08X dw2=0x%08X format=%u tiled=%u base=0x%08X w=%u h=%u size=%llu\n",
                       dw0, dw1, dw2, format, tiled ? 1u : 0u, tex_base, width, height,
                       (unsigned long long)size);
          std::fclose(info);
        }
        Log("[D3D2D] dumped texture ptr 0x{:08X} fmt={} {}x{} base=0x{:08X}", wanted, format,
            width, height, tex_base);
      }
    }
  }
  static const bool dump_2d_batch = std::getenv("THAW_DUMP_2D_BATCH") != nullptr;
  if (dump_2d_batch) {
    static std::atomic<uint32_t> dumped_2d{0};
    const uint32_t pdata = ctx.r6.u32;
    const uint32_t stride = ctx.r7.u32;
    const uint32_t count = ctx.r5.u32;
    if (count >= 500 && stride == 28 && pdata && GuestRangeReadable(pdata, count * stride) &&
        dumped_2d.fetch_add(1, std::memory_order_relaxed) == 0) {
      if (FILE* file = std::fopen(
              ".diagnostics/2d_batch_552.bin", "wb")) {
        std::fwrite(base + pdata, 1, count * stride, file);
        std::fclose(file);
      }
      if (FILE* info = std::fopen(
              ".diagnostics/2d_batch_552.txt", "w")) {
        std::fprintf(info, "prim=%u count=%u stride=%u pdata=0x%08X texture=0x%08X\n",
                     ctx.r4.u32, count, stride, pdata,
                     g_current_texture.load(std::memory_order_relaxed));
        std::fclose(info);
      }
      Log("[D3D2D] dumped batch count={} stride={} tex=0x{:08X}", count, stride,
          g_current_texture.load(std::memory_order_relaxed));
    }
  }
  static const bool draw_2d_trace = std::getenv("THAW_DRAW_2D_TRACE") != nullptr;
  if (draw_2d_trace) {
    static const auto d2d_t0 = std::chrono::steady_clock::now();
    static std::atomic<uint32_t> traced2d{0};
    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::steady_clock::now() - d2d_t0)
                             .count();
    const uint32_t pdata = ctx.r6.u32;
    const uint32_t stride = ctx.r7.u32;
    const uint32_t count = ctx.r5.u32;
    if (elapsed >= 20 && traced2d.fetch_add(1, std::memory_order_relaxed) < 200 &&
        pdata && count && stride >= 12 && stride <= 128 &&
        GuestRangeReadable(pdata, count * stride)) {
      float min_x = 0, max_x = 0, min_y = 0, max_y = 0;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t vtx = pdata + i * stride;
        const float x = ReadF32(base, vtx + 0);
        const float y = ReadF32(base, vtx + 4);
        min_x = i ? std::min(min_x, x) : x;
        max_x = i ? std::max(max_x, x) : x;
        min_y = i ? std::min(min_y, y) : y;
        max_y = i ? std::max(max_y, y) : y;
      }
      float min_u = 0, max_u = 0, min_v = 0, max_v = 0;
      if (stride >= 28) {
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t vtx = pdata + i * stride;
          const float u = ReadF32(base, vtx + 20);
          const float v = ReadF32(base, vtx + 24);
          min_u = i ? std::min(min_u, u) : u;
          max_u = i ? std::max(max_u, u) : u;
          min_v = i ? std::min(min_v, v) : v;
          max_v = i ? std::max(max_v, v) : v;
        }
      }
      Log("[D3D2D] #{} prim={} n={} stride={} tex=0x{:08X} bounds=({:.0f},{:.0f})-({:.0f},{:.0f}) uv=({:.2f},{:.2f})-({:.2f},{:.2f})",
          traced2d.load(std::memory_order_relaxed), ctx.r4.u32, count, stride,
          g_current_texture.load(std::memory_order_relaxed), min_x, min_y, max_x, max_y,
          min_u, min_v, max_u, max_v);
    }
  }
  if (disable_native_hud) {
    return;
  }
  if (auto* native = g_native_renderer.load(std::memory_order_acquire)) {
    const uint32_t dev = ctx.r3.u32;
    const uint32_t prim_type = ctx.r4.u32;
    const uint32_t vertex_count = ctx.r5.u32;
    const uint32_t pdata = ctx.r6.u32;
    const uint32_t stride = ctx.r7.u32;
    // Screen-space (0..1280, 0..720) 2D HUD / UI draws share the c180 VS family:
    //   stride 20: {x, y, z, w, D3DCOLOR}
    //   stride 24: {x, y, z, w, u, v}
    //   stride 28: {x, y, z, w, D3DCOLOR, u, v}
    if (dev && GuestRangeReadable(dev, 20608) &&
        (stride == 20 || stride == 24 || stride == 28) && pdata && vertex_count &&
        vertex_count <= 200000 && GuestRangeReadable(pdata, vertex_count * stride)) {
      const uint32_t vs_obj = ReadU32(base, dev + 20440);
      if (IsScreenSpaceUiVertexShader(base, vs_obj)) {
        const uint32_t ps_obj = ReadU32(base, dev + 12944);
        const uint32_t dev_tex0 = ReadU32(base, dev + 12704);
        const uint32_t hook_tex0 = g_current_texture.load(std::memory_order_relaxed);
        const uint32_t texture = dev_tex0 ? dev_tex0 : hook_tex0;
        const uint32_t blend_flags = ReadU32(base, dev + 11452);
        const uint32_t rb_color_mask = ReadU32(base, dev + 11548);
        const uint32_t rb_depthctrl = ReadU32(base, dev + 11636);
        const uint32_t rb_blend0 = ReadU32(base, dev + 11640);
        const uint32_t rb_colorctrl = ReadU32(base, dev + 11644);
        const uint32_t alpha_ref_u = ReadU32(base, dev + 11588);
        // Skip invisible color-write-disabled draws and tiny solid-white
        // far-plane sun occlusion probe quads (z > 0.5, <= 32x32 px) so
        // NativeHudDrawer never paints them over the 3D scene while keeping
        // wide stride=20 HUD elements (like the loading progress bar) intact.
        const float first_z = ReadF32(base, pdata + 8);
        bool is_sun_probe = false;
        if (stride == 20 && vertex_count == 4 && first_z > 0.5f &&
            ReadU32(base, pdata + 16) == 0xFFFFFFFFu) {
          float min_x = ReadF32(base, pdata + 0), max_x = min_x;
          float min_y = ReadF32(base, pdata + 4), max_y = min_y;
          for (uint32_t vi = 1; vi < 4; ++vi) {
            const float vx = ReadF32(base, pdata + vi * 20 + 0);
            const float vy = ReadF32(base, pdata + vi * 20 + 4);
            if (vx < min_x) min_x = vx;
            if (vx > max_x) max_x = vx;
            if (vy < min_y) min_y = vy;
            if (vy > max_y) max_y = vy;
          }
          if ((max_x - min_x) <= 40.0f && (max_y - min_y) <= 40.0f) {
            is_sun_probe = true;
          }
        }
        if ((rb_color_mask & 0xFu) == 0u || is_sun_probe) {
          return;
        }
        float alpha_ref = 0.0f;
        std::memcpy(&alpha_ref, &alpha_ref_u, sizeof(alpha_ref));

        thread_local std::vector<rex::graphics::NativeVertex> vertices;
        vertices.resize(vertex_count);
        for (uint32_t i = 0; i < vertex_count; ++i) {
          const uint32_t vtx = pdata + i * stride;
          auto& out = vertices[i];
          out.x = ReadF32(base, vtx + 0);
          out.y = ReadF32(base, vtx + 4);
          if (stride == 24) {
            out.u = ReadF32(base, vtx + 16);
            out.v = ReadF32(base, vtx + 20);
            out.color = 0xFFFFFFFFu;
          } else {
            out.u = stride == 28 ? ReadF32(base, vtx + 20) : 0.0f;
            out.v = stride == 28 ? ReadF32(base, vtx + 24) : 0.0f;
            uint32_t color = ReadU32(base, vtx + 16);
            // D3DCOLOR is 0xAARRGGBB; the immediate drawer expects 0xAABBGGRR.
            color = (color & 0xFF00FF00u) | ((color & 0x000000FFu) << 16) |
                    ((color >> 16) & 0x000000FFu);
            out.color = color;
          }
        }

        const auto shader_mode = ClassifyUiPixelShader(base, ps_obj, stride);
        rex::graphics::NativeDraw2DDesc desc;
        desc.prim_type = prim_type;
        desc.vertices = vertices.data();
        desc.vertex_count = vertex_count;
        desc.texture = (shader_mode == rex::graphics::NativeUiShaderMode::kColorOnly) ? 0u : texture;
        desc.shader_mode = shader_mode;
        desc.blend_enable = ((blend_flags >> 31) & 1u) != 0;
        desc.separate_alpha_blend = ((blend_flags >> 30) & 1u) != 0;
        desc.rb_blend0 = rb_blend0;
        desc.alpha_test_enable = (rb_colorctrl & 8u) != 0;
        desc.alpha_test_func = static_cast<uint8_t>(rb_colorctrl & 7u);
        desc.alpha_test_ref = alpha_ref;

        static std::atomic<uint32_t> submitted{0};
        const uint32_t n_submitted = ++submitted;
        if (n_submitted <= 8 || (n_submitted % 5000) == 0) {
          Log("[D3D] native HUD draw #{} prim={} n={} stride={} tex=0x{:08X} "
              "mode={} blend={} rb_blend=0x{:08X} at={}",
              n_submitted, prim_type, vertex_count, stride, desc.texture,
              static_cast<uint32_t>(shader_mode), desc.blend_enable ? 1 : 0, rb_blend0,
              desc.alpha_test_enable ? 1 : 0);
        }
        native->SubmitNative2D(desc);
      }
    }
  }
  const uint32_t wide_pdata = ctx.r6.u32;
  const uint32_t wide_stride = ctx.r7.u32;
  const uint32_t wide_count = ctx.r5.u32;
  static const bool skip_wide_2d = std::getenv("THAW_SKIP_WIDE_2D") != nullptr;
  if (skip_wide_2d && wide_stride == 28 && wide_count &&
      GuestRangeReadable(wide_pdata, wide_count * wide_stride)) {
    float wide_min_x = 0, wide_max_x = 0;
    for (uint32_t i = 0; i < wide_count; ++i) {
      const float x = ReadF32(base, wide_pdata + i * wide_stride);
      wide_min_x = i ? std::min(wide_min_x, x) : x;
      wide_max_x = i ? std::max(wide_max_x, x) : x;
    }
    if ((wide_max_x - wide_min_x) > 1800.0f || wide_min_x < -300.0f ||
        wide_max_x > 1600.0f) {
      static std::atomic<uint32_t> skipped_wide{0};
      const uint32_t skipped = ++skipped_wide;
      if (skipped <= 5) {
        Log("[D3D2D] skipped wide 2D draw bounds=({:.0f})-({:.0f}) n={}", wide_min_x,
            wide_max_x, wide_count);
      }
      return;
    }
  }
  __imp__sub_822E0828(ctx, base);
}

// DrawVertices(dev, primType, startVertex, primCount)
extern "C" void sub_822E08B0(PPCContext& ctx, uint8_t* base) {
  const uint32_t n = ++g_dv.count;
  if (Enabled() && ShouldLog(n, 10, 500)) {
    Log("[D3D] {} #{} dev=0x{:08X} primType={} startVertex={} primCount={} lr=0x{:08X}",
        g_dv.name, n, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.lr);
  }
  __imp__sub_822E08B0(ctx, base);
}

extern void HighpolyProbe_OnDIP(PPCContext& ctx, uint8_t* base);

// DrawIndexedPrimitive(dev, primType, baseVertex, minVertexIndex, numVertices,
//                      startIndex, primitiveCount)
extern "C" void sub_822E0AF0(PPCContext& ctx, uint8_t* base) {
  HighpolyProbe_OnDIP(ctx, base);
  ScopedApiTimer api_timer(g_t_dip);
  const uint32_t n = ++g_dip.count;
  // Which parts of the D3D9 device change from draw to draw? Every 64-byte block
  // of the device is compared against a snapshot taken at the first sample; the
  // blocks that differ are where the per-draw state (world matrix, constants)
  // lives. THAW_D3D9_SCAN_DEV=1
  static const bool scan_dev = std::getenv("THAW_D3D9_SCAN_DEV") != nullptr;
  if (scan_dev && GuestRangeReadable(ctx.r3.u32, 20608) &&
      (n == 400 || n == 1200 || n == 4000)) {
    constexpr uint32_t kSize = 20608;
    constexpr uint32_t kChunk = 64;
    static std::vector<uint8_t> snapshot;
    static uint32_t snapshot_index = 0;
    if (snapshot.empty()) {
      snapshot.assign(base + ctx.r3.u32, base + ctx.r3.u32 + kSize);
    }
    if (n != 400) {
      std::string changed;
      uint32_t changed_count = 0;
      for (uint32_t offset = 0; offset + kChunk <= kSize; offset += kChunk) {
        if (std::memcmp(snapshot.data() + offset, base + ctx.r3.u32 + offset, kChunk) != 0) {
          ++changed_count;
          if (changed.size() < 700) {
            changed += fmt::format("0x{:X} ", offset);
          }
        }
      }
      Log("[D3D9SCAN] #{} changed {}/{} blocks: {}", n, changed_count, kSize / kChunk, changed);
      // Dump the 16 floats of each changed block once, to tell a 4x4 matrix (last
      // row 0,0,0,1) from constants.
      if (n == 1200) {
        for (uint32_t offset = 0; offset + kChunk <= kSize; offset += kChunk) {
          if (std::memcmp(snapshot.data() + offset, base + ctx.r3.u32 + offset, kChunk) != 0) {
            float f[16];
            std::memcpy(f, base + ctx.r3.u32 + offset, sizeof(f));
            Log("[D3D9SCAN] block 0x{:X}: ({:.3f},{:.3f},{:.3f},{:.3f}) "
                "({:.3f},{:.3f},{:.3f},{:.3f}) ({:.3f},{:.3f},{:.3f},{:.3f}) "
                "({:.3f},{:.3f},{:.3f},{:.3f})",
                offset, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11],
                f[12], f[13], f[14], f[15]);
          }
        }
      }
    }
    (void)snapshot_index;
  }
  // THAW_D3D9_VSCONST_LOG: which float-constant registers hold the per-draw
  // transforms (see LogVSFloatConstants).
  static const bool vsconst_log = std::getenv("THAW_D3D9_VSCONST_LOG") != nullptr;
  if (vsconst_log) {
    static std::atomic<uint32_t> vs_constant_draws{0};
    const uint32_t vs_index = vs_constant_draws.fetch_add(1, std::memory_order_relaxed);
    if (vs_index < 60 || (vs_index % 300) == 0) {
      LogVSFloatConstants(base, ctx.r3.u32, vs_index);
    }
  }
  // D3D9-side state for the native renderer: the vertex buffer object holds the
  // data address, the stride is a DWORD count at dev+12688 and the index buffer
  // object at dev+12532 holds its data address. Logged next to the command
  // processor's decoded vfetch window so the two sources can be compared.
  static const bool state_log = std::getenv("THAW_D3D9_STATE_LOG") != nullptr;
  if (state_log && n <= 2000 && (n % 500) == 0) {
    const uint32_t dev = ctx.r3.u32;
    const uint32_t vb_obj = ReadU32(base, dev + 12560);
    const uint32_t ib_obj = ReadU32(base, dev + 12532);
    const uint32_t vb_data = vb_obj && GuestRangeReadable(vb_obj, 20) ? (ReadU32(base, vb_obj + 12) & ~0x3u) : 0;
    const uint32_t ib_data = ib_obj && GuestRangeReadable(ib_obj, 20) ? (ReadU32(base, ib_obj + 12) & ~0x3u) : 0;
    const uint32_t stride_dwords = uint32_t(*(base + dev + 12688));
    Log("[D3D9STATE] #{} vb_obj=0x{:08X} vb_data=0x{:08X} vb_off=0x{:08X} stride={} "
        "ib_obj=0x{:08X} ib_data=0x{:08X} baseVertex={} startIndex={} indexCount={}",
        n, vb_obj, vb_data, ReadU32(base, dev + 12556), stride_dwords << 2, ib_obj, ib_data,
        ctx.r5.u32, ctx.r6.u32, ctx.r7.u32);
  }
  if (Enabled() && ShouldLog(n, 10, 500)) {
    Log("[D3D] {} #{} dev=0x{:08X} primType={} baseVertex={} startIndex={} indexCount={} r8={} r9={} lr=0x{:08X}",
        g_dip.name, n, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32,
        ctx.r9.u32, ctx.lr);
  }
  const bool native_3d_active = g_native_3d || FLAGS_thaw_projected_triangles_storage_();
  if (native_3d_active) {
    if (auto* native = g_native_renderer.load(std::memory_order_acquire)) {
      // Native 3D draw described entirely from D3D9 state (no PM4): the vertices
      // are projected from the device's own vertex/index buffers, and each one
      // carries its depth so the plugin can rasterize with a depth buffer.
      std::vector<rex::graphics::NativeVertex> native_vertices;
      std::vector<float> native_depths;
      if (BuildProjectedTriangles(base, ctx.r3.u32, 4, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32,
                                  native_vertices, &native_depths, false)) {
        rex::graphics::NativeDrawDesc desc;
        desc.prim_type = 4;
        desc.vertices = native_vertices.data();
        desc.vertex_count = uint32_t(native_vertices.size());
        desc.depths = native_depths.size() == native_vertices.size() ? native_depths.data()
                                                                    : nullptr;
        desc.texture = g_current_texture.load(std::memory_order_relaxed);
        desc.viewport[0] = 0.0f;
        desc.viewport[1] = 0.0f;
        desc.viewport[2] = 1280.0f;
        desc.viewport[3] = 720.0f;
        desc.scissor[0] = 0.0f;
        desc.scissor[1] = 0.0f;
        desc.scissor[2] = 1280.0f;
        desc.scissor[3] = 720.0f;
        desc.target_identity = uint64_t(ReadU32(base, ctx.r3.u32 + 12560)) |
                               (uint64_t(ReadU32(base, ctx.r3.u32 + 12532)) << 32);
        native->SubmitNative3D(desc);
        static std::atomic<uint32_t> submitted{0};
        if (submitted.fetch_add(1, std::memory_order_relaxed) < 5) {
          Log("[D3D] SubmitNative3D prim=4 verts={} depth={} tex=0x{:08X}",
              uint32_t(native_vertices.size()), desc.depths ? 1 : 0, desc.texture);
        }
      }
    }
    static const bool disable_native_hud = std::getenv("THAW_DISABLE_NATIVE_HUD") != nullptr;
    if (disable_native_hud) {
      return;
    }
    if (auto* native = g_native_renderer.load(std::memory_order_acquire)) {
      thread_local std::vector<rex::graphics::NativeVertex> vertices;
      vertices.clear();
      if (BuildProjectedTriangles(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32,
                                  vertices)) {
        static std::atomic<uint32_t> logged_3d{0};
        if (logged_3d.fetch_add(1, std::memory_order_relaxed) < 5) {
          Log("[D3D] native 3D draw prim={} n={} tex=0x{:08X}", ctx.r4.u32,
              static_cast<uint32_t>(vertices.size()),
              g_current_texture.load(std::memory_order_relaxed));
        }
        native->DrawPrimitiveUP(4, vertices.data(), static_cast<uint32_t>(vertices.size()),
                                g_current_texture.load(std::memory_order_relaxed), true);
      }
    }
  }
  __imp__sub_822E0AF0(ctx, base);
}

namespace thaw::highpoly { void PrintHighpolyConfig(); }

extern "C" void ThawSetNativeRenderer(rex::graphics::INativeRenderer* renderer) {
  g_native_renderer.store(renderer, std::memory_order_release);
  thaw::highpoly::PrintHighpolyConfig();
}

extern "C" rex::graphics::INativeRenderer* ThawGetNativeRenderer() {
  return g_native_renderer.load(std::memory_order_acquire);
}

extern "C" void ThawEndNative2DFrame() {
  if (auto* native = g_native_renderer.load(std::memory_order_acquire)) {
    native->EndNative2DFrame();
  }
}

// Clear(dev, rectCount, pRects, flags, color, z, stencil)
extern "C" void sub_822E7A78(PPCContext& ctx, uint8_t* base) {
  const uint32_t n = ++g_clear.count;
  if (auto* native = g_native_renderer.load(std::memory_order_acquire);
      native && (ctx.r6.u32 & 1)) {
    native->SetClearColor(ctx.r7.u32);
  }
  if (Enabled() && ShouldLog(n, 20, 200)) {
    Log("[D3D] {} #{} dev=0x{:08X} rectCount={} pRects=0x{:08X} flags=0x{:08X} color=0x{:08X} z={:.6f} stencil={} lr=0x{:08X}",
        g_clear.name, n, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.f1.f64,
        ctx.r9.u32, ctx.lr);
  }
  __imp__sub_822E7A78(ctx, base);
}

// BeginTiling(dev, flags, rectCount, pRects, ...)
extern "C" void sub_822E7BF8(PPCContext& ctx, uint8_t* base) {
  const uint32_t n = ++g_bt.count;
  if (Enabled() && ShouldLog(n, 20, 200)) {
    Log("[D3D] {} #{} dev=0x{:08X} flags=0x{:08X} rectCount={} pRects=0x{:08X} r7=0x{:08X} r9=0x{:08X} lr=0x{:08X}",
        g_bt.name, n, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r9.u32,
        ctx.lr);
  }
  __imp__sub_822E7BF8(ctx, base);
}

// EndTiling(dev, flags, ...)
extern "C" void sub_822E7F20(PPCContext& ctx, uint8_t* base) {
  const uint32_t n = ++g_et.count;
  if (Enabled() && ShouldLog(n, 20, 200)) {
    Log("[D3D] {} #{} dev=0x{:08X} r4=0x{:08X} r5=0x{:08X} r6=0x{:08X} r7=0x{:08X} r9=0x{:08X} r10=0x{:08X} lr=0x{:08X}",
        g_et.name, n, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r9.u32,
        ctx.r10.u32, ctx.lr);
  }
  __imp__sub_822E7F20(ctx, base);
}

extern "C" uint32_t Thaw_ResolveHdTextureOverride(uint32_t d3d_tex, const uint8_t* base);

// SetTexture(dev, stage, texture)
extern "C" void sub_822EA190(PPCContext& ctx, uint8_t* base) {
  ScopedApiTimer api_timer(g_t_tex);
  const uint32_t n = ++g_tex.count;
  if (ctx.r5.u32) {
    ctx.r5.u32 = Thaw_ResolveHdTextureOverride(ctx.r5.u32, base);
  }
  if (ctx.r4.u32 == 0) {
    const uint32_t tex = ctx.r5.u32;
    g_current_texture.store(tex, std::memory_order_relaxed);
  }
  if (Enabled() && ShouldLog(n, 20, 1000)) {
    Log("[D3D] {} #{} dev=0x{:08X} stage={} tex=0x{:08X} lr=0x{:08X}", g_tex.name, n, ctx.r3.u32,
        ctx.r4.u32, ctx.r5.u32, ctx.lr);
  }
  __imp__sub_822EA190(ctx, base);
}

// SetRenderTarget(dev, index, surface)
extern "C" void sub_822EF090(PPCContext& ctx, uint8_t* base) {
  ScopedApiTimer api_timer(g_t_rt);
  const uint32_t n = ++g_rt.count;
  if (ctx.r4.u32 == 0) {
    g_active_rt0.store(ctx.r5.u32, std::memory_order_relaxed);
  }
  if (Enabled() && ShouldLog(n, 20, 1000)) {
    Log("[D3D] {} #{} dev=0x{:08X} index={} surface=0x{:08X} lr=0x{:08X}", g_rt.name, n,
        ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.lr);
  }
  __imp__sub_822EF090(ctx, base);
}

// SetVertexShader(dev, vs)
extern "C" void sub_822E2E98(PPCContext& ctx, uint8_t* base) {
  g_active_vs_obj.store(ctx.r4.u32, std::memory_order_relaxed);
  __imp__sub_822E2E98(ctx, base);
}

// SetPixelShader(dev, ps)
extern "C" void sub_822E4150(PPCContext& ctx, uint8_t* base) {
  g_active_ps_obj.store(ctx.r4.u32, std::memory_order_relaxed);
  __imp__sub_822E4150(ctx, base);
}

// SetVertexDeclaration(dev, declaration)
extern "C" void sub_822E4868(PPCContext& ctx, uint8_t* base) {
  g_active_decl.store(ctx.r4.u32, std::memory_order_relaxed);
  ScopedApiTimer api_timer(g_t_decl);
  const uint32_t n = ++g_decl.count;
  if (Enabled() && ShouldLog(n, 20, 1000)) {
    Log("[D3D] {} #{} dev=0x{:08X} declaration=0x{:08X} lr=0x{:08X}", g_decl.name, n,
        ctx.r3.u32, ctx.r4.u32, ctx.lr);
  }
  // The vertex declaration is a D3DVERTEXELEMENT9 list: 8 bytes per element
  // (stream u16, offset u16, type u8, method u8, usage u8, usage index u8),
  // terminated by a type of 0xFF. This is the real vertex format, needed to read
  // positions and colours instead of assuming uv at the end of the stride.
  static const bool decl_log = std::getenv("THAW_D3D9_DECL_LOG") != nullptr;
  if (decl_log && ctx.r4.u32 && GuestRangeReadable(ctx.r4.u32, 16)) {
    static std::atomic<uint32_t> decl_logs{0};
    const uint32_t log_index = decl_logs.fetch_add(1, std::memory_order_relaxed);
    if (log_index < 3 || (log_index % 4000) == 0) {
      std::string elements;
      for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t offset = ctx.r4.u32 + i * 8;
        if (!GuestRangeReadable(offset, 8)) break;
        const uint32_t word0 = ReadU32(base, offset);
        const uint32_t word1 = ReadU32(base, offset + 4);
        const uint32_t type = (word1 >> 8) & 0xFF;
        if (type == 0xFF) break;
        const uint32_t stream = word0 & 0xFFFF;
        const uint32_t element_offset = (word0 >> 16) & 0xFFFF;
        const uint32_t method = (word1 >> 16) & 0xFF;
        const uint32_t usage = (word1 >> 24) & 0xFF;
        const uint32_t usage_index = (word1 >> 16) & 0xF;
        elements += fmt::format("[s{} off={} type={} m={} u={}.{}]", stream, element_offset, type,
                                method, usage, usage_index);
      }
      Log("[D3D9DECL] #{} declaration=0x{:08X} elements={}", log_index, ctx.r4.u32, elements);
    }
  }
  __imp__sub_822E4868(ctx, base);
}

// Resolve candidate (surface, destination, format) - signature pending.
extern "C" void sub_822E82C8(PPCContext& ctx, uint8_t* base) {
  ScopedApiTimer api_timer(g_t_resolve);
  const uint32_t n = ++g_resolve.count;
  if (Enabled() && ShouldLog(n, 20, 500)) {
    Log("[D3D] {} #{} r3=0x{:08X} r4=0x{:08X} r5=0x{:08X} lr=0x{:08X}", g_resolve.name, n,
        ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.lr);
  }
  __imp__sub_822E82C8(ctx, base);
}

// SetStreamSource(dev, stream, buffer, offset, stride)
extern "C" void sub_822EEAE0(PPCContext& ctx, uint8_t* base) {
  ScopedApiTimer api_timer(g_t_stream);
  const uint32_t n = ++g_stream.count;
  if (Enabled() && ShouldLog(n, 20, 1000)) {
    Log("[D3D] {} #{} dev=0x{:08X} stream={} buffer=0x{:08X} offset={} stride={} lr=0x{:08X}",
        g_stream.name, n, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.lr);
  }
  __imp__sub_822EEAE0(ctx, base);
}

// SetIndices(dev, indexBuffer)
extern "C" void sub_822EEBE0(PPCContext& ctx, uint8_t* base) {
  ScopedApiTimer api_timer(g_t_indices);
  const uint32_t n = ++g_indices.count;
  if (Enabled() && ShouldLog(n, 20, 1000)) {
    Log("[D3D] {} #{} dev=0x{:08X} buffer=0x{:08X} lr=0x{:08X}", g_indices.name, n, ctx.r3.u32,
        ctx.r4.u32, ctx.lr);
  }
  __imp__sub_822EEBE0(ctx, base);
}

// SetDepthStencilSurface(dev, depthStencil)
extern "C" void sub_822EF428(PPCContext& ctx, uint8_t* base) {
  g_active_depth_surface.store(ctx.r4.u32, std::memory_order_relaxed);
  const uint32_t n = ++g_depth.count;
  if (Enabled() && ShouldLog(n, 20, 500)) {
    Log("[D3D] {} #{} dev=0x{:08X} surface=0x{:08X} lr=0x{:08X}", g_depth.name, n, ctx.r3.u32,
        ctx.r4.u32, ctx.lr);
  }
  __imp__sub_822EF428(ctx, base);
}

// Direct3D_CreateDevice(adapter, deviceType, focusWindow, behaviorFlags,
//                       presentationParameters, ppDevice)
extern "C" void sub_822F4110(PPCContext& ctx, uint8_t* base) {
  const uint32_t ppDev = ctx.r8.u32;
  __imp__sub_822F4110(ctx, base);
  const uint32_t n = ++g_dev.count;
  if (Enabled()) {
    Log("[D3D] {} #{} ret=0x{:08X} dev=0x{:08X} ppDev=0x{:08X} lr=0x{:08X}", g_dev.name, n,
        ctx.r3.u32, ppDev ? LoadU32(base, ppDev) : 0, ppDev, ctx.lr);
  }
}

// PlayMovie(name): the title plays publisher/logo Bink movies before the menu.
// For measurement runs, skip those by name; everything else passes through.
extern "C" void sub_820C1350(PPCContext& ctx, uint8_t* base) {
  if (FLAGS_thaw_skip_intro_storage_() && ctx.r3.u32 != 0) {
    const char* name = reinterpret_cast<const char*>(base + ctx.r3.u32);
    if (name) {
      std::string low(name);
      for (char& ch : low) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
      }
      if (low.find("atvi") != std::string::npos || low.find("intro") != std::string::npos ||
          low.find("logo") != std::string::npos || low.find("demo_1") != std::string::npos) {
        if (Enabled()) {
          Log("[Movie] skipping intro '{}'", name);
        }
        ctx.r3.u64 = 0;
        return;
      }
    }
  }
  struct BinkGuard {
    rex::graphics::INativeRenderer* native;
    explicit BinkGuard(rex::graphics::INativeRenderer* n) : native(n) {
      if (native) native->SetBinkMovieActive(true);
    }
    ~BinkGuard() {
      if (native) native->SetBinkMovieActive(false);
    }
  } guard(g_native_renderer.load(std::memory_order_acquire));
  __imp__sub_820C1350(ctx, base);
}

// Ring-buffer write (the PM4 packet builder's hot store path).
extern "C" void sub_822EB218(PPCContext& ctx, uint8_t* base) {
  ScopedApiTimer api_timer(g_t_ring);
  __imp__sub_822EB218(ctx, base);
}

// Per-API time/call snapshot for the FPS log. Order:
// stream, dip, dpup, indices, tex, rt, decl, ring.
extern "C" void ThawGetApiTimes(uint64_t* ns, uint32_t* calls) {
  ApiTimer* timers[8] = {&g_t_stream, &g_t_dip,  &g_t_dpup, &g_t_indices,
                         &g_t_tex,    &g_t_rt,   &g_t_decl, &g_t_ring};
  for (int i = 0; i < 8; ++i) {
    if (ns) ns[i] = timers[i]->ns.exchange(0, std::memory_order_relaxed);
    if (calls) calls[i] = timers[i]->calls.exchange(0, std::memory_order_relaxed);
  }
}

extern "C" bool ThawApiTimingEnabled() {
  return g_api_timing;
}

extern "C" void ThawGetE2d8ApiTimes(uint64_t* ns /* 9 */) {
  ApiTimer* timers[9] = {&g_t_stream, &g_t_dip,  &g_t_dpup, &g_t_indices, &g_t_tex,
                         &g_t_rt,     &g_t_decl, &g_t_ring, &g_t_resolve};
  for (int i = 0; i < 9; ++i) {
    if (ns) ns[i] = timers[i]->e2d8_ns.exchange(0, std::memory_order_relaxed);
  }
}

extern "C" void ThawGetDrawStats(uint32_t* dpup, uint32_t* dv, uint32_t* dip, uint32_t* tex, uint32_t* stream) {
  if (dpup) *dpup = g_dpup.count.exchange(0, std::memory_order_relaxed);
  if (dv) *dv = g_dv.count.exchange(0, std::memory_order_relaxed);
  if (dip) *dip = g_dip.count.exchange(0, std::memory_order_relaxed);
  if (tex) *tex = g_tex.count.exchange(0, std::memory_order_relaxed);
  if (stream) *stream = g_stream.count.exchange(0, std::memory_order_relaxed);
}
