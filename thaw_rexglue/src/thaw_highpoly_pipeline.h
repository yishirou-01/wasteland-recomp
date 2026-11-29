#pragma once

#include <array>
#include <cstdint>
#include <cassert>
#include <cfloat>
#include <cstdarg>
#include <cstdio>
#include <vector>
#include <string>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <atomic>
#include <cstring>
#include <chrono>
#include <unordered_map>
#include <sstream>
#include <iomanip>
#if defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#endif
#include <openssl/sha.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include "thaw_paths.h"
#include <rex/logging.h>

// Forward declaration of PPCContext
struct PPCContext;

REXCVAR_DECLARE(bool, highpoly_enable);
REXCVAR_DECLARE(std::string, highpoly_part);
REXCVAR_DECLARE(std::string, highpoly_parts);
REXCVAR_DECLARE(std::string, highpoly_stage);
REXCVAR_DECLARE(bool, highpoly_color_only);
REXCVAR_DECLARE(bool, highpoly_no_table_redirect);
REXCVAR_DECLARE(bool, highpoly_arena_in_guest_range);
REXCVAR_DECLARE(bool, highpoly_reuse_passes);
REXCVAR_DECLARE(bool, highpoly_static_once);
REXCVAR_DECLARE(int32_t, highpoly_slots);
REXCVAR_DECLARE(std::string, highpoly_arena_range);
REXCVAR_DECLARE(bool, highpoly_redirect_table);
REXCVAR_DECLARE(int32_t, highpoly_submesh_mask);
REXCVAR_DECLARE(bool, highpoly_verify);
REXCVAR_DECLARE(int32_t, highpoly_batch_max_tris);
REXCVAR_DECLARE(bool, highpoly_force_shared_statics);
REXCVAR_DECLARE(bool, highpoly_per_slot);

namespace thaw::highpoly {

constexpr uint32_t MAX_BATCHES_PER_SUBMESH = 16;
constexpr uint32_t DEFAULT_ARENA_TOTAL_SIZE = 8 * 1024 * 1024;
constexpr uint32_t SOFT_CAP_ARENA_BYTES = 24 * 1024 * 1024;
constexpr uint32_t MAX_SLOTS = 32;
constexpr uint32_t DESC_HEADER_SIZE = 0x0100; // 256 B: D3D structs, table entry, clone descriptor

#pragma pack(push, 1)
struct BindVertexDiskLegacy {
  float pos[3];
  float norm[3];
  uint8_t bones[4];
  uint16_t weights[4];
  uint32_t raw_normal;
  uint16_t raw_w0;
  uint16_t raw_w1;
};

struct BindVertexDisk {
  float pos[3];
  float norm[3];
  float tan[3];
  uint8_t bones[4];
  uint16_t weights[4];
  uint32_t raw_normal;
  uint32_t raw_tangent;
};
#pragma pack(pop)
static_assert(sizeof(BindVertexDiskLegacy) == 44, "HPM1/HPM2 vertex size must be 44 B");
static_assert(sizeof(BindVertexDisk) == 56, "HPM3 vertex size must be 56 B");

struct alignas(32) BindVertexSimd {
  float pos[4];  // x, y, z, 1.0f (32B aligned with norm for _mm256_load_ps)
  float norm[4]; // nx, ny, nz, 0.0f
  float tan[4];  // tx, ty, tz, 0.0f
  float w[4];    // active weights packed from index 0, pre-scaled by 1/65535
  uint8_t b[4];  // corresponding bone indices (< 64)
  uint8_t num_active{0};
  uint8_t unit_w0{0}; // 1 iff num_active == 1 and weight[0] == 65535
  uint8_t pad[10]{};
};

struct HpBatch {
  uint32_t v_start{0};     // Multiple of 4: window start into submesh vb0/vb1
  uint32_t vert_count{0};  // Window vertex count (<= 65535)
  uint32_t index_count{0}; // Local index count (<= 65535)
  uint32_t tri_count{0};
  uint32_t prim_type{4};
  uint16_t max_local_index{0}; // Immutable max(local_indices) computed at partition time
  std::vector<uint16_t> local_indices; // Base-0 relative to v_start
  uint32_t desc_offset{0}; // 0x100 bytes within dynamic slot (vb0/vb1/ib structs + tbl_entry + clone_desc)
  uint32_t ib_offset{0};   // Within slot (per-slot mode) or arena base (R2.5 shared static mode)
  bool ib_staged_slot[MAX_SLOTS]{};
  bool ib_staged_global{false};
};

struct HpSubmesh {
  float sphere_cx{0.0f};
  float sphere_cy{0.0f};
  float sphere_cz{0.0f};
  float sphere_radius{0.0f};
  uint32_t pad_0c{0x42};
  uint32_t prim_type{6};  // 6 = D3DPT_TRIANGLESTRIP, 4 = D3DPT_TRIANGLELIST
  uint32_t orig_vcnt{0};
  uint32_t orig_fcnt{0};
  uint32_t vert_count{0};
  uint32_t index_count{0};
  uint32_t stride0{20};
  uint32_t stride1{28};

  std::vector<uint16_t> indices;
  std::vector<uint32_t> indices32;  // HPM4 32-bit indices (unlimited vertices/tris)
  bool is_v4{false};
  std::vector<uint8_t> uv_data;
  std::vector<BindVertexDisk> verts;
  std::vector<BindVertexSimd> simd_verts;
  std::vector<HpBatch> batches;

  // Static fingerprints (D4)
  std::string orig_ib_sha;
  std::string orig_uv_sha;

  // Cached chunk pointer & per-submesh staging state (isolated per part+submesh; zero cross-part collision)
  uint32_t orig_chunk_ptr{0};
  uint64_t last_skinned_frame[MAX_SLOTS]{};
  uint32_t reuse_pal_addr[MAX_SLOTS]{};
  uint32_t staged_batch_count[MAX_SLOTS]{};
  uint32_t staged_clone_desc[MAX_SLOTS][MAX_BATCHES_PER_SUBMESH]{};
  bool uv_staged_slot[MAX_SLOTS]{};
  bool uv_staged_global{false};
  uint32_t last_logged_r9_mod32{0xFFFFFFFFu};
  uint64_t last_logged_align_epoch{0};
  uint64_t last_pass_frame{UINT64_MAX};
  uint32_t draws_in_pass_frame{0};

  // Dynamically computed layout within slot / arena (D3, R2.2/R2.3, R3.2)
  uint32_t slot_offset{0}; // Offset within dynamic slot
  uint32_t vb0_offset{0};  // Offset within dynamic slot
  uint32_t vb1_offset{0};  // Offset within dynamic slot OR arena base (R2.5 shared statics)
  uint32_t submesh_total_bytes{0}; // Dynamic bytes consumed inside slot

  // Phase 1 native 64-bit Vulkan GPU skinning state (0 B guest RAM when active)
  uint64_t native_mesh_handle{0};
  bool native_registration_attempted{false};
  uint64_t native_token_frame{UINT64_MAX};
  uint32_t native_cached_token{0};
};

struct HpModel {
  std::string name;
  std::string stage;
  std::string source_path;
  std::vector<HpSubmesh> submeshes;
  uint32_t total_slot_bytes{0};
  bool loaded{false};
};

// Global Pipeline Configuration & Multi-Part Registry (D4, R3.2)
inline std::atomic<bool> g_pipeline_initialized{false};
inline uint32_t g_staging_arena_guest{0};
inline uint32_t g_staging_arena_bytes{0};
inline uint32_t g_shared_static_bytes{0};
inline uint32_t g_per_slot_bytes{0};
inline bool g_shared_statics_mode{false};
inline std::unordered_map<std::string, HpModel> g_part_models;
inline std::vector<std::string> g_active_parts;
inline std::string g_current_part_name = "shirt";
inline std::string g_current_parts_spec = "";
inline std::string g_current_stage = "2a";
inline bool g_highpoly_active = false;
inline std::atomic<bool> g_pipeline_needs_reload{false};
inline std::atomic<uint64_t> g_cache_epoch{1};
inline std::atomic<uint64_t> g_replacement_draw_count{0};
inline std::atomic<uint32_t> g_last_staged_slot{0};
uint32_t GetLastStagedSlot();

inline uint32_t GetNumSlots() {
  int32_t s = REXCVAR_GET(highpoly_slots);
  if (s < 1) s = 4;
  if (s > static_cast<int32_t>(MAX_SLOTS)) s = MAX_SLOTS;
  return static_cast<uint32_t>(s);
}

inline uint32_t GetArenaTotalBytes() {
  return g_staging_arena_bytes ? g_staging_arena_bytes : DEFAULT_ARENA_TOTAL_SIZE;
}

inline uint32_t GetSlotSize() {
  if (g_per_slot_bytes) return g_per_slot_bytes;
  return GetArenaTotalBytes() / GetNumSlots();
}

inline uint32_t GetDynamicSlotBase(uint32_t slot) {
  return g_staging_arena_guest + g_shared_static_bytes + slot * GetSlotSize();
}

inline uint32_t GetSubmeshVb1Guest(uint32_t slot_base, const HpSubmesh& sm) {
  return (g_shared_statics_mode ? g_staging_arena_guest : slot_base) + sm.vb1_offset;
}

inline uint32_t GetBatchIbGuest(uint32_t slot_base, const HpBatch& b) {
  return (g_shared_statics_mode ? g_staging_arena_guest : slot_base) + b.ib_offset;
}

// Profiling Metrics (D6)
struct SkinningStats {
  std::atomic<uint64_t> total_skinning_calls{0};
  std::atomic<uint64_t> total_vertices_skinned{0};
  std::atomic<uint64_t> total_skin_time_ns{0};
  std::atomic<uint64_t> total_stage_time_ns{0};
  std::atomic<uint64_t> redundant_draws_skipped{0};
};
inline SkinningStats g_skinning_stats;

inline uint32_t Align(uint32_t val, uint32_t alignment) {
  return (val + alignment - 1) & ~(alignment - 1);
}

inline std::string ComputeSHA256Hex(const uint8_t* data, size_t len) {
  if (!data || !len) return "";
  unsigned char hash[SHA256_DIGEST_LENGTH];
  SHA256(data, len, hash);
  std::stringstream ss;
  for (int i = 0; i < SHA256_DIGEST_LENGTH; ++i) {
    ss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(hash[i]);
  }
  return ss.str();
}

// Guest memory read/write helpers (Big-Endian storage)
inline uint32_t ReadU32BE(const uint8_t* base, uint32_t addr) {
  uint32_t val;
  std::memcpy(&val, base + addr, 4);
  return __builtin_bswap32(val);
}

inline void WriteU8(uint8_t* base, uint32_t addr, uint8_t val) {
  *(base + addr) = val;
}

inline void WriteU16(uint8_t* base, uint32_t addr, uint16_t val) {
  uint16_t be = __builtin_bswap16(val);
  std::memcpy(base + addr, &be, 2);
}

inline void WriteU32(uint8_t* base, uint32_t addr, uint32_t val) {
  uint32_t be = __builtin_bswap32(val);
  std::memcpy(base + addr, &be, 4);
}

inline void WriteF32(uint8_t* base, uint32_t addr, float val) {
  uint32_t u;
  std::memcpy(&u, &val, 4);
  WriteU32(base, addr, u);
}

inline uint32_t PackDEC3N(float x, float y, float z) {
  auto q10 = [](float v) -> uint32_t {
    float c = std::max(-1.0f, std::min(1.0f, v));
    int iv = static_cast<int>(std::round(c * 511.0f));
    iv = std::max(-511, std::min(511, iv));
    return static_cast<uint32_t>(iv & 0x3FF);
  };
  return q10(x) | (q10(y) << 10) | (q10(z) << 20);
}

inline void UnpackDEC3N(uint32_t u, float& x, float& y, float& z) {
  auto sx10 = [](uint32_t v) -> float {
    int sv = static_cast<int>(v & 0x3FFu);
    if (sv >= 512) sv -= 1024;
    return static_cast<float>(sv) / 511.0f;
  };
  x = sx10(u);
  y = sx10(u >> 10);
  z = sx10(u >> 20);
}

inline float ReadF32BE(const uint8_t* base, uint32_t addr) {
  uint32_t u = ReadU32BE(base, addr);
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}

// Emit noisy warning to both REXLOG_CAT_WARN (visible under --log_level=warn) and stderr.
inline void WarnBoth(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  REXLOG_CAT_WARN(::rex::log::core(), "{}", buf);
  std::fprintf(stderr, "%s\n", buf);
  std::fflush(stderr);
}

inline void ClearSubmeshStagingCache(HpSubmesh& sm) {
  sm.orig_chunk_ptr = 0;
  std::memset(sm.last_skinned_frame, 0, sizeof(sm.last_skinned_frame));
  std::memset(sm.reuse_pal_addr, 0, sizeof(sm.reuse_pal_addr));
  std::memset(sm.staged_batch_count, 0, sizeof(sm.staged_batch_count));
  std::memset(sm.staged_clone_desc, 0, sizeof(sm.staged_clone_desc));
  std::memset(sm.uv_staged_slot, 0, sizeof(sm.uv_staged_slot));
  sm.uv_staged_global = false;
  sm.last_logged_r9_mod32 = 0xFFFFFFFFu;
  sm.last_logged_align_epoch = 0;
  sm.last_pass_frame = UINT64_MAX;
  sm.draws_in_pass_frame = 0;
  for (auto& b : sm.batches) {
    std::memset(b.ib_staged_slot, 0, sizeof(b.ib_staged_slot));
    b.ib_staged_global = false;
  }
}

// Invalidate all runtime staging caches, chunk pointers, and optionally all loaded models (D4, R3.2.4)
inline void InvalidateChunkCache(bool clear_models = true) {
  for (auto& [_, model] : g_part_models) {
    for (auto& sm : model.submeshes) {
      ClearSubmeshStagingCache(sm);
    }
  }
  g_cache_epoch.fetch_add(1, std::memory_order_relaxed);
  if (clear_models) {
    g_part_models.clear();
    g_active_parts.clear();
    g_shared_statics_mode = false;
    g_shared_static_bytes = 0;
    g_per_slot_bytes = 0;
    g_pipeline_needs_reload.store(true, std::memory_order_release);
  }
}

inline void FinalizeSubmeshSimdAndBatchBounds(HpSubmesh& sm) {
  for (auto& b : sm.batches) {
    uint16_t max_idx = 0;
    for (uint32_t ii = 0; ii < b.index_count; ++ii) {
      if (b.local_indices[ii] > max_idx) max_idx = b.local_indices[ii];
    }
    b.max_local_index = max_idx;
  }

  sm.simd_verts.resize(sm.verts.size());
  for (size_t vi = 0; vi < sm.verts.size(); ++vi) {
    const auto& src = sm.verts[vi];
    auto& dst = sm.simd_verts[vi];
    dst.pos[0] = src.pos[0]; dst.pos[1] = src.pos[1]; dst.pos[2] = src.pos[2]; dst.pos[3] = 1.0f;

    // R4.3.1: Pre-normalize bind normal/tangent with orthogonal/axis fallback so bind_nt is always unit & finite.
    const float nlen2 = src.norm[0] * src.norm[0] + src.norm[1] * src.norm[1] + src.norm[2] * src.norm[2];
    if (nlen2 > 1e-12f && std::isfinite(nlen2)) {
      const float inv_n = 1.0f / std::sqrt(nlen2);
      dst.norm[0] = src.norm[0] * inv_n; dst.norm[1] = src.norm[1] * inv_n; dst.norm[2] = src.norm[2] * inv_n;
    } else {
      dst.norm[0] = 0.0f; dst.norm[1] = 1.0f; dst.norm[2] = 0.0f;
    }
    dst.norm[3] = 0.0f;

    const float tlen2 = src.tan[0] * src.tan[0] + src.tan[1] * src.tan[1] + src.tan[2] * src.tan[2];
    if (tlen2 > 1e-12f && std::isfinite(tlen2)) {
      const float inv_t = 1.0f / std::sqrt(tlen2);
      dst.tan[0] = src.tan[0] * inv_t; dst.tan[1] = src.tan[1] * inv_t; dst.tan[2] = src.tan[2] * inv_t;
    } else {
      dst.tan[0] = 1.0f; dst.tan[1] = 0.0f; dst.tan[2] = 0.0f;
    }
    dst.tan[3] = 0.0f;

    uint8_t n = 0;
    for (int k = 0; k < 4; ++k) {
      if (src.weights[k] != 0 && src.bones[k] < 64u) {
        dst.w[n] = static_cast<float>(src.weights[k]) / 65535.0f;
        dst.b[n] = src.bones[k];
        ++n;
      }
    }
    for (int k = n; k < 4; ++k) {
      dst.w[k] = 0.0f;
      dst.b[k] = 0;
    }
    dst.num_active = n;
    dst.unit_w0 = (n == 1 && src.weights[0] == 65535u) ? 1 : 0;
  }
}

// R2.2 Sliding-Window Batch Partitioning:
// Single skinned Stream 0/1 buffer per submesh; partitions triangles > max_tris_per_batch into
// spatially ordered <= 21k-tri batches whose vertices form contiguous [v_start..v_end) windows
// with base-0 local uint16 indices and shared boundary vertices (zero cracks, zero copies).
inline bool PartitionSubmeshIntoBatches(HpSubmesh& sm, uint32_t max_tris_per_batch) {
  sm.batches.clear();
  sm.simd_verts.clear();
  if (sm.vert_count == 0 || sm.index_count == 0) {
    return true;
  }
  if (max_tris_per_batch == 0 || max_tris_per_batch > 21845u) {
    max_tris_per_batch = 21000u;
  }

  // Decode strip to triangle list if needed when exceeding 16-bit index limit
  std::vector<std::array<uint16_t, 3>> tris;
  if (sm.prim_type == 6) {
    if (sm.index_count <= 65535u) {
      HpBatch b;
      b.v_start = 0;
      b.vert_count = sm.vert_count;
      b.index_count = sm.index_count;
      b.tri_count = (sm.index_count >= 2) ? (sm.index_count - 2) : 0;
      b.prim_type = 6;
      b.local_indices = sm.indices;
      sm.batches.push_back(std::move(b));
      FinalizeSubmeshSimdAndBatchBounds(sm);
      return true;
    }
    for (size_t k = 0; k + 2 < sm.indices.size(); ++k) {
      uint16_t i0 = sm.indices[k], i1 = sm.indices[k + 1], i2 = sm.indices[k + 2];
      if (i0 == i1 || i1 == i2 || i0 == i2) continue;
      tris.push_back((k % 2 == 0) ? std::array<uint16_t, 3>{i0, i1, i2} : std::array<uint16_t, 3>{i0, i2, i1});
    }
  } else {
    const uint32_t tri_cnt = sm.index_count / 3;
    if (tri_cnt <= max_tris_per_batch && sm.index_count <= 65535u && sm.vert_count <= 65535u) {
      HpBatch b;
      b.v_start = 0;
      b.vert_count = sm.vert_count;
      b.index_count = sm.index_count;
      b.tri_count = tri_cnt;
      b.prim_type = sm.prim_type;
      b.local_indices = sm.indices;
      sm.batches.push_back(std::move(b));
      FinalizeSubmeshSimdAndBatchBounds(sm);
      return true;
    }
    tris.reserve(tri_cnt);
    for (uint32_t t = 0; t < tri_cnt; ++t) {
      tris.push_back({sm.indices[t * 3 + 0], sm.indices[t * 3 + 1], sm.indices[t * 3 + 2]});
    }
  }

  const uint32_t total_tris = static_cast<uint32_t>(tris.size());
  if (total_tris == 0) return true;

  const uint32_t num_batches = (total_tris + max_tris_per_batch - 1) / max_tris_per_batch;
  if (num_batches > MAX_BATCHES_PER_SUBMESH) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] [HIGHPOLY-R2] Submesh requires %u batches (> MAX_BATCHES_PER_SUBMESH=%u)! Rejecting.",
             num_batches, MAX_BATCHES_PER_SUBMESH);
    return false;
  }

  // Pick longest bounding-box axis for spatial triangle & vertex sorting
  float min_p[3] = {sm.verts[0].pos[0], sm.verts[0].pos[1], sm.verts[0].pos[2]};
  float max_p[3] = {min_p[0], min_p[1], min_p[2]};
  for (const auto& v : sm.verts) {
    for (int c = 0; c < 3; ++c) {
      min_p[c] = std::min(min_p[c], v.pos[c]);
      max_p[c] = std::max(max_p[c], v.pos[c]);
    }
  }
  int axis = 0;
  float span0 = max_p[0] - min_p[0], span1 = max_p[1] - min_p[1], span2 = max_p[2] - min_p[2];
  if (span1 > span0 && span1 >= span2) axis = 1;
  else if (span2 > span0 && span2 > span1) axis = 2;
  const int axis2 = (axis + 1) % 3;

  struct TriKey {
    float c0;
    float c1;
    uint32_t idx;
  };
  std::vector<TriKey> tri_order(total_tris);
  for (uint32_t t = 0; t < total_tris; ++t) {
    const auto& tr = tris[t];
    tri_order[t].c0 = (sm.verts[tr[0]].pos[axis] + sm.verts[tr[1]].pos[axis] + sm.verts[tr[2]].pos[axis]) / 3.0f;
    tri_order[t].c1 = (sm.verts[tr[0]].pos[axis2] + sm.verts[tr[1]].pos[axis2] + sm.verts[tr[2]].pos[axis2]) / 3.0f;
    tri_order[t].idx = t;
  }
  std::sort(tri_order.begin(), tri_order.end(), [](const TriKey& a, const TriKey& b) {
    if (a.c0 != b.c0) return a.c0 < b.c0;
    return a.c1 < b.c1;
  });

  // Compute [min_batch, max_batch] touched per vertex to form contiguous sliding windows
  std::vector<uint32_t> vmin_b(sm.vert_count, num_batches);
  std::vector<uint32_t> vmax_b(sm.vert_count, 0);
  for (uint32_t b = 0; b < num_batches; ++b) {
    const uint32_t t_beg = b * max_tris_per_batch;
    const uint32_t t_end = std::min(total_tris, t_beg + max_tris_per_batch);
    for (uint32_t t = t_beg; t < t_end; ++t) {
      const auto& tr = tris[tri_order[t].idx];
      for (int k = 0; k < 3; ++k) {
        const uint16_t vi = tr[k];
        if (b < vmin_b[vi]) vmin_b[vi] = b;
        if (b > vmax_b[vi]) vmax_b[vi] = b;
      }
    }
  }

  std::vector<uint32_t> v_order(sm.vert_count);
  for (uint32_t vi = 0; vi < sm.vert_count; ++vi) v_order[vi] = vi;
  std::sort(v_order.begin(), v_order.end(), [&](uint32_t a, uint32_t b) {
    if (vmin_b[a] != vmin_b[b]) return vmin_b[a] < vmin_b[b];
    if (vmax_b[a] != vmax_b[b]) return vmax_b[a] < vmax_b[b];
    if (sm.verts[a].pos[axis] != sm.verts[b].pos[axis]) return sm.verts[a].pos[axis] < sm.verts[b].pos[axis];
    return a < b;
  });

  std::vector<uint32_t> old_to_new(sm.vert_count);
  std::vector<BindVertexDisk> new_verts(sm.vert_count);
  std::vector<uint8_t> new_uv(sm.vert_count * sm.stride1);
  for (uint32_t nv = 0; nv < sm.vert_count; ++nv) {
    const uint32_t ov = v_order[nv];
    old_to_new[ov] = nv;
    new_verts[nv] = sm.verts[ov];
    std::memcpy(new_uv.data() + nv * sm.stride1, sm.uv_data.data() + ov * sm.stride1, sm.stride1);
  }
  sm.verts = std::move(new_verts);
  sm.uv_data = std::move(new_uv);
  sm.prim_type = 4;

  // Rebuild sm.indices in spatial triangle order + build each HpBatch window
  sm.indices.clear();
  sm.indices.reserve(total_tris * 3);

  for (uint32_t b = 0; b < num_batches; ++b) {
    const uint32_t t_beg = b * max_tris_per_batch;
    const uint32_t t_end = std::min(total_tris, t_beg + max_tris_per_batch);
    const uint32_t b_tris = t_end - t_beg;
    const uint32_t b_fcnt = b_tris * 3;

    uint32_t min_nv = sm.vert_count;
    uint32_t max_nv = 0;
    for (uint32_t t = t_beg; t < t_end; ++t) {
      const auto& tr = tris[tri_order[t].idx];
      for (int k = 0; k < 3; ++k) {
        const uint32_t nv = old_to_new[tr[k]];
        min_nv = std::min(min_nv, nv);
        max_nv = std::max(max_nv, nv);
      }
    }

    // Multiple-of-4 window start guarantees 16B alignment for vb0 (20B) & vb1 (12/28/36B).
    const uint32_t v_start = min_nv & ~3u;
    const uint32_t b_vcnt = (max_nv - v_start) + 1;
    if (b_vcnt > 65535u || b_fcnt > 65535u) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Batch %u exceeds 16-bit bounds (vcnt=%u, fcnt=%u)! Rejecting.",
               b, b_vcnt, b_fcnt);
      return false;
    }

    HpBatch batch;
    batch.v_start = v_start;
    batch.vert_count = b_vcnt;
    batch.index_count = b_fcnt;
    batch.tri_count = b_tris;
    batch.prim_type = 4;
    batch.local_indices.reserve(b_fcnt);

    for (uint32_t t = t_beg; t < t_end; ++t) {
      const auto& tr = tris[tri_order[t].idx];
      for (int k = 0; k < 3; ++k) {
        const uint32_t nv = old_to_new[tr[k]];
        sm.indices.push_back(static_cast<uint16_t>(nv));
        const uint32_t local_idx = nv - v_start;
        assert(local_idx < b_vcnt);
        batch.local_indices.push_back(static_cast<uint16_t>(local_idx));
      }
    }
    sm.batches.push_back(std::move(batch));
  }
  sm.index_count = static_cast<uint32_t>(sm.indices.size());
  FinalizeSubmeshSimdAndBatchBounds(sm);
  return true;
}

// Load and dynamically size .hpmesh model (D3, D4)
inline bool LoadHpMesh(const std::string& path, HpModel& model) {
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) {
    REXLOG_CAT_WARN(::rex::log::core(), "[HIGHPOLY] Failed to open hpmesh file: {}", path);
    return false;
  }

  char magic[4];
  f.read(magic, 4);
  const bool is_v4 = (std::memcmp(magic, "HPM4", 4) == 0);
  const bool is_v3 = (std::memcmp(magic, "HPM3", 4) == 0) || is_v4;
  const bool is_v2 = (std::memcmp(magic, "HPM2", 4) == 0) || is_v3;
  if (!is_v2 && std::memcmp(magic, "HPM1", 4) != 0) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] Invalid magic in hpmesh file: %s", path.c_str());
    return false;
  }

  uint32_t num_meshes = 0;
  f.read(reinterpret_cast<char*>(&num_meshes), sizeof(num_meshes));

  // D3 Validation Guard: HPM1-3 max 16 submeshes; HPM4 native 64-bit allows up to 64.
  const uint32_t max_submeshes = is_v4 ? 64u : 16u;
  if (num_meshes > max_submeshes) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] Model %s has %u submeshes (exceeds max %u limit)! Rejecting.",
             path.c_str(), num_meshes, max_submeshes);
    return false;
  }

  model.submeshes.resize(num_meshes);
  uint32_t current_slot_offset = 0;

  for (uint32_t mi = 0; mi < num_meshes; ++mi) {
    auto& sm = model.submeshes[mi];
    sm.is_v4 = is_v4;
    f.read(reinterpret_cast<char*>(&sm.sphere_cx), sizeof(float));
    f.read(reinterpret_cast<char*>(&sm.sphere_cy), sizeof(float));
    f.read(reinterpret_cast<char*>(&sm.sphere_cz), sizeof(float));
    f.read(reinterpret_cast<char*>(&sm.sphere_radius), sizeof(float));
    f.read(reinterpret_cast<char*>(&sm.pad_0c), sizeof(uint32_t));

    f.read(reinterpret_cast<char*>(&sm.prim_type), sizeof(uint32_t));
    if (is_v2) {
      f.read(reinterpret_cast<char*>(&sm.orig_vcnt), sizeof(uint32_t));
      f.read(reinterpret_cast<char*>(&sm.orig_fcnt), sizeof(uint32_t));
    }
    f.read(reinterpret_cast<char*>(&sm.vert_count), sizeof(uint32_t));
    f.read(reinterpret_cast<char*>(&sm.index_count), sizeof(uint32_t));
    f.read(reinterpret_cast<char*>(&sm.stride0), sizeof(uint32_t));
    f.read(reinterpret_cast<char*>(&sm.stride1), sizeof(uint32_t));

    if (!is_v2) {
      sm.orig_vcnt = sm.vert_count;
      sm.orig_fcnt = sm.index_count;
    }

    // D3/R2 Validation Guards: HPM1-3 limited to uint16 verts; HPM4 uses uint32 indices (up to 4M verts).
    const uint32_t max_verts = is_v4 ? 4000000u : 65535u;
    if (sm.vert_count > max_verts) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Submesh %u vert_count %u exceeds %u limit! Rejecting.",
               mi, sm.vert_count, max_verts);
      return false;
    }
    if (sm.stride1 > 64) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Submesh %u stride1 %u exceeds max 64 B! Rejecting.", mi, sm.stride1);
      return false;
    }

    if (is_v4) {
      sm.indices32.resize(sm.index_count);
      f.read(reinterpret_cast<char*>(sm.indices32.data()), sm.index_count * sizeof(uint32_t));
    } else {
      sm.indices.resize(sm.index_count);
      f.read(reinterpret_cast<char*>(sm.indices.data()), sm.index_count * sizeof(uint16_t));
    }

    const size_t uv_bytes = sm.vert_count * sm.stride1;
    sm.uv_data.resize(uv_bytes);
    f.read(reinterpret_cast<char*>(sm.uv_data.data()), uv_bytes);

    sm.verts.resize(sm.vert_count);
    if (is_v3) {
      f.read(reinterpret_cast<char*>(sm.verts.data()), sm.vert_count * sizeof(BindVertexDisk));
    } else {
      std::vector<BindVertexDiskLegacy> leg(sm.vert_count);
      f.read(reinterpret_cast<char*>(leg.data()), sm.vert_count * sizeof(BindVertexDiskLegacy));
      for (uint32_t vi = 0; vi < sm.vert_count; ++vi) {
        auto& dst = sm.verts[vi];
        const auto& src = leg[vi];
        std::memcpy(dst.pos, src.pos, sizeof(dst.pos));
        std::memcpy(dst.norm, src.norm, sizeof(dst.norm));
        // Legacy fallback: construct orthogonal tangent (never copy norm).
        float ax = (std::fabs(src.norm[0]) < 0.9f) ? 1.0f : 0.0f;
        float ay = (std::fabs(src.norm[0]) < 0.9f) ? 0.0f : 1.0f;
        float cx = src.norm[1] * 0.0f - src.norm[2] * ay;
        float cy = src.norm[2] * ax - src.norm[0] * 0.0f;
        float cz = src.norm[0] * ay - src.norm[1] * ax;
        float cl = std::sqrt(cx * cx + cy * cy + cz * cz);
        if (cl > 1e-6f) { cx /= cl; cy /= cl; cz /= cl; }
        dst.tan[0] = cx; dst.tan[1] = cy; dst.tan[2] = cz;
        std::memcpy(dst.bones, src.bones, 4);
        std::memcpy(dst.weights, src.weights, 8);
        dst.raw_normal = src.raw_normal;
        dst.raw_tangent = PackDEC3N(cx, cy, cz);
      }
    }

    // Compute static fingerprints (D4)
    if (uv_bytes > 0) {
      sm.orig_uv_sha = ComputeSHA256Hex(sm.uv_data.data(), uv_bytes);
    }
    if (!is_v4) {
      if (sm.index_count > 0) {
        std::vector<uint8_t> be_ib(sm.index_count * 2);
        for (size_t k = 0; k < sm.index_count; ++k) {
          uint16_t be = __builtin_bswap16(sm.indices[k]);
          std::memcpy(be_ib.data() + k * 2, &be, 2);
        }
        sm.orig_ib_sha = ComputeSHA256Hex(be_ib.data(), be_ib.size());
      }

      // R2.2 Partition into <= 21k-tri batches sharing single skinned Stream 0/1 buffer
      const uint32_t max_tris_per_batch = static_cast<uint32_t>(std::max(1, std::min(21845, REXCVAR_GET(highpoly_batch_max_tris))));
      if (!PartitionSubmeshIntoBatches(sm, max_tris_per_batch)) {
        return false;
      }
    }

    model.total_slot_bytes = 0; // Computed globally across all registered parts in LayoutAndAllocateMultiPartArena
  }
  model.loaded = true;
  return true;
}

inline std::vector<std::pair<std::string, std::string>> ParsePartsList(
    const std::string& parts_csv,
    const std::string& single_part,
    const std::string& default_stage) {
  std::vector<std::pair<std::string, std::string>> out;
  auto trim = [](std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
  };
  auto push_token = [&](const std::string& tok) {
    std::string t = trim(tok);
    if (t.empty()) return;
    std::string p = t;
    std::string st = default_stage;
    size_t colon = t.find(':');
    if (colon != std::string::npos) {
      p = trim(t.substr(0, colon));
      std::string st_part = trim(t.substr(colon + 1));
      if (!st_part.empty()) st = st_part;
    }
    if (p.empty()) return;
    for (const auto& existing : out) {
      if (existing.first == p) return;
    }
    out.emplace_back(p, st);
  };

  std::string src = trim(parts_csv);
  if (src.empty()) {
    push_token(single_part);
    return out;
  }
  size_t pos = 0;
  while (pos < src.size()) {
    size_t comma = src.find(',', pos);
    if (comma == std::string::npos) comma = src.size();
    push_token(src.substr(pos, comma - pos));
    pos = comma + 1;
  }
  if (out.empty()) push_token(single_part);
  return out;
}

inline bool LayoutAndAllocateMultiPartArena() {
  auto* mem = rex::system::kernel_memory();
  if (!mem) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] kernel_memory() returned null! Cannot allocate staging arena.");
    return false;
  }
  const std::string arena_range = REXCVAR_GET(highpoly_arena_range);
  const bool in_guest_range = REXCVAR_GET(highpoly_arena_in_guest_range) || (arena_range == "vanilla");
  if (!in_guest_range) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] Non-guest SystemHeap arena is retired (M0: causes DMA/coherency flicker). Disabling pipeline.");
    return false;
  }

  const uint32_t num_slots = GetNumSlots();

  // Pass 1: Compute full per-slot footprint across ALL loaded parts (Mode A).
  uint32_t full_slot_off = 0;
  uint32_t total_verts = 0, total_tris = 0, total_batches = 0;
  uint32_t total_s0_bytes = 0, total_s1_bytes = 0, total_ib_bytes = 0;

  for (const auto& part_name : g_active_parts) {
    auto it = g_part_models.find(part_name);
    if (it == g_part_models.end() || !it->second.loaded) continue;
    auto& model = it->second;
    uint32_t model_start = Align(full_slot_off, 256);
    for (auto& sm : model.submeshes) {
      if (sm.vert_count == 0 || sm.index_count == 0) {
        sm.slot_offset = 0;
        sm.vb0_offset = 0;
        sm.vb1_offset = 0;
        sm.submesh_total_bytes = 0;
        continue;
      }
      full_slot_off = Align(full_slot_off, 256);
      sm.slot_offset = full_slot_off;
      for (auto& b : sm.batches) {
        b.desc_offset = full_slot_off;
        full_slot_off += DESC_HEADER_SIZE;
      }
      sm.vb0_offset = Align(full_slot_off, 16);
      const uint32_t vb0_b = Align(sm.vert_count * 20u, 16);
      full_slot_off = sm.vb0_offset + vb0_b;
      sm.vb1_offset = Align(full_slot_off, 16);
      const uint32_t vb1_b = Align(sm.vert_count * sm.stride1, 16);
      full_slot_off = sm.vb1_offset + vb1_b;
      for (auto& b : sm.batches) {
        b.ib_offset = Align(full_slot_off, 16);
        const uint32_t ib_b = Align(b.index_count * 2u, 16);
        full_slot_off = b.ib_offset + ib_b;
        total_ib_bytes += ib_b;
      }
      full_slot_off = Align(full_slot_off, 256);
      sm.submesh_total_bytes = full_slot_off - sm.slot_offset;

      total_verts += sm.vert_count;
      total_tris += (sm.prim_type == 6) ? (sm.index_count >= 2 ? sm.index_count - 2 : 0) : (sm.index_count / 3);
      total_batches += static_cast<uint32_t>(sm.batches.size());
      total_s0_bytes += vb0_b;
      total_s1_bytes += vb1_b;
    }
    model.total_slot_bytes = full_slot_off - model_start;
  }

  const uint32_t full_slot_bytes = Align(full_slot_off, 256);
  const uint32_t full_arena_needed = Align(std::max(DEFAULT_ARENA_TOTAL_SIZE, full_slot_bytes * num_slots), 64 * 1024);

  // R4.1.1: R2.5 (SHARED_STATIC) is the default for multi-part (or >24 MB soft cap);
  // PER_SLOT remains available as diagnostic override (--highpoly_per_slot=true).
  const bool diag_per_slot = REXCVAR_GET(highpoly_per_slot);
  const bool force_shared = REXCVAR_GET(highpoly_force_shared_statics);
  const bool multi_part_default = (g_active_parts.size() > 1);
  const bool use_shared_statics =
      !diag_per_slot && (multi_part_default || (full_arena_needed > SOFT_CAP_ARENA_BYTES) || force_shared);

  uint32_t shared_static_bytes = 0;
  uint32_t per_slot_bytes = full_slot_bytes;
  uint32_t needed_bytes = full_arena_needed;

  if (use_shared_statics) {
    uint32_t shared_off = 0;
    uint32_t dyn_slot_off = 0;
    for (const auto& part_name : g_active_parts) {
      auto it = g_part_models.find(part_name);
      if (it == g_part_models.end() || !it->second.loaded) continue;
      auto& model = it->second;
      const uint32_t model_dyn_start = Align(dyn_slot_off, 256);
      for (auto& sm : model.submeshes) {
        if (sm.vert_count == 0 || sm.index_count == 0) continue;
        shared_off = Align(shared_off, 16);
        sm.vb1_offset = shared_off; // Relative to g_staging_arena_guest
        shared_off += Align(sm.vert_count * sm.stride1, 16);
        for (auto& b : sm.batches) {
          b.ib_offset = Align(shared_off, 16); // Relative to g_staging_arena_guest
          shared_off = b.ib_offset + Align(b.index_count * 2u, 16);
        }

        dyn_slot_off = Align(dyn_slot_off, 256);
        sm.slot_offset = dyn_slot_off;
        for (auto& b : sm.batches) {
          b.desc_offset = dyn_slot_off;
          dyn_slot_off += DESC_HEADER_SIZE;
        }
        sm.vb0_offset = Align(dyn_slot_off, 16);
        dyn_slot_off = sm.vb0_offset + Align(sm.vert_count * 20u, 16);
        dyn_slot_off = Align(dyn_slot_off, 256);
        sm.submesh_total_bytes = dyn_slot_off - sm.slot_offset;
      }
      model.total_slot_bytes = dyn_slot_off - model_dyn_start;
    }
    shared_static_bytes = Align(shared_off, 256);
    per_slot_bytes = Align(dyn_slot_off, 256);
    needed_bytes = Align(std::max(DEFAULT_ARENA_TOTAL_SIZE, shared_static_bytes + per_slot_bytes * num_slots), 64 * 1024);
  }

  g_shared_statics_mode = use_shared_statics;
  g_shared_static_bytes = shared_static_bytes;
  g_per_slot_bytes = per_slot_bytes;

  if (!g_staging_arena_guest || needed_bytes > g_staging_arena_bytes) {
    auto* pheap = mem->LookupHeapByType(true, 64 * 1024);
    uint32_t phys_addr = 0;
    if (!pheap || !pheap->Alloc(needed_bytes, 0x10000,
                                rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                                rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite,
                                false, &phys_addr)) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Failed to allocate %.2f MB staging arena (shared=%u B + %u x %u B)! Disabling pipeline.",
               needed_bytes / (1024.0 * 1024.0), shared_static_bytes, num_slots, per_slot_bytes);
      return false;
    }
    const uint32_t prev_bytes = g_staging_arena_bytes;
    g_staging_arena_guest = phys_addr;
    g_staging_arena_bytes = needed_bytes;
    WarnBoth("[HIGHPOLY-ARENA] %s physical arena at 0x%08x: total=%.2f MB (%u B), mode=%s, shared_static=%.1f KB (%u B), slots=%u x %.1f KB (%u B)",
             prev_bytes ? "Expanded" : "Allocated",
             g_staging_arena_guest, g_staging_arena_bytes / (1024.0 * 1024.0), g_staging_arena_bytes,
             use_shared_statics ? "R2.5_SHARED_STATIC" : "PER_SLOT",
             shared_static_bytes / 1024.0, shared_static_bytes,
             num_slots, per_slot_bytes / 1024.0, per_slot_bytes);
  } else {
    WarnBoth("[HIGHPOLY-ARENA] Reusing physical arena at 0x%08x (%.2f MB): needed=%.2f MB (%u B), mode=%s, shared_static=%.1f KB (%u B), slots=%u x %.1f KB (%u B)",
             g_staging_arena_guest, g_staging_arena_bytes / (1024.0 * 1024.0),
             needed_bytes / (1024.0 * 1024.0), needed_bytes,
             use_shared_statics ? "R2.5_SHARED_STATIC" : "PER_SLOT",
             shared_static_bytes / 1024.0, shared_static_bytes,
             num_slots, per_slot_bytes / 1024.0, per_slot_bytes);
  }

  InvalidateChunkCache(false);
  auto* vbase = mem->virtual_membase();
  if (vbase && g_staging_arena_guest) {
    std::memset(vbase + g_staging_arena_guest, 0, g_staging_arena_bytes);
  }

  if (use_shared_statics) {
    const char* r25_reason = force_shared
        ? "Forced via highpoly_force_shared_statics"
        : (multi_part_default ? "Multi-part default (R4.1)" : "Exceeded 24.00 MB soft cap");
    WarnBoth("[HIGHPOLY-ARENA] [R2.5] %s: full_per_slot=%.2f MB -> shared_static=%.1f KB + %u x %.1f KB = %.2f MB (global S1/IB cache active)",
             r25_reason,
             full_arena_needed / (1024.0 * 1024.0),
             shared_static_bytes / 1024.0, num_slots, per_slot_bytes / 1024.0,
             needed_bytes / (1024.0 * 1024.0));
  } else if (diag_per_slot && (multi_part_default || full_arena_needed > SOFT_CAP_ARENA_BYTES)) {
    WarnBoth("[HIGHPOLY-ARENA] [DIAG] Forced PER_SLOT via --highpoly_per_slot=true: arena=%.2f MB (%u x %.1f KB)",
             needed_bytes / (1024.0 * 1024.0), num_slots, per_slot_bytes / 1024.0);
  }

  WarnBoth("[HIGHPOLY-ARENA] parts=%zu total_verts=%u total_tris=%u total_batches=%u | S0=%.1f KB S1=%.1f KB IB=%.1f KB | slot_used=%.1f KB / slot_cap=%.1f KB | arena=%.2f MB",
           g_active_parts.size(), total_verts, total_tris, total_batches,
           total_s0_bytes / 1024.0, total_s1_bytes / 1024.0, total_ib_bytes / 1024.0,
           per_slot_bytes / 1024.0, GetSlotSize() / 1024.0,
           GetArenaTotalBytes() / (1024.0 * 1024.0));

  for (const auto& part_name : g_active_parts) {
    auto it = g_part_models.find(part_name);
    if (it == g_part_models.end() || !it->second.loaded) continue;
    const auto& model = it->second;
    uint32_t p_verts = 0, p_tris = 0, p_batches = 0;
    for (const auto& sm : model.submeshes) {
      p_verts += sm.vert_count;
      p_tris += (sm.prim_type == 6) ? (sm.index_count >= 2 ? sm.index_count - 2 : 0) : (sm.index_count / 3);
      p_batches += static_cast<uint32_t>(sm.batches.size());
    }
    WarnBoth("[HIGHPOLY-PART] part='%s' stage='%s' | submeshes=%zu verts=%u tris=%u batches=%u slot_dyn=%.1f KB",
             model.name.c_str(), model.stage.c_str(), model.submeshes.size(),
             p_verts, p_tris, p_batches, model.total_slot_bytes / 1024.0);
    for (size_t mi = 0; mi < model.submeshes.size(); ++mi) {
      const auto& sm = model.submeshes[mi];
      for (size_t bi = 0; bi < sm.batches.size(); ++bi) {
        const auto& b = sm.batches[bi];
        WarnBoth("[HIGHPOLY-BATCH] part='%s' sm=%zu batch=%zu/%zu tris=%u fcnt=%u window=[%u..%u) (vcnt=%u) | vb0_B=%u vb1_B=%u ib_B=%u",
                 model.name.c_str(), mi, bi, sm.batches.size(), b.tri_count, b.index_count,
                 b.v_start, b.v_start + b.vert_count, b.vert_count,
                 b.vert_count * 20u, b.vert_count * sm.stride1, b.index_count * 2u);
      }
    }
  }
  return true;
}

// Model Registry Loader (D4, R2.3, R3.2)
inline bool LoadModelForPart(const std::string& part, const std::string& stage) {
  std::string filename;
  if (stage == "2a") {
    filename = "vanilla_" + part + ".hpmesh";
  } else if (stage == "2b") {
    filename = "subdiv4x_" + part + ".hpmesh";
  } else if (stage == "2c") {
    filename = "authored_" + part + ".hpmesh";
  } else if (stage == "30k" || stage == "r2") {
    filename = part + "_30k.hpmesh";
  } else {
    filename = stage + "_" + part + ".hpmesh";
  }

  std::vector<std::string> candidate_paths = {
    thaw_paths::Path("mods/player/" + part + ".hpmesh"),
    thaw_paths::Path("mods/player/" + filename),
    thaw_paths::Path(".diagnostics/" + filename),
    ".diagnostics/" + filename,
    "../../.diagnostics/" + filename
  };

  HpModel model;
  model.name = part;
  model.stage = stage;

  for (const auto& p : candidate_paths) {
    if (LoadHpMesh(p, model)) {
      model.source_path = p;
      REXLOG_CAT_WARN(::rex::log::core(), "[HIGHPOLY] Loaded model '{}' (stage {}) from {}", part, stage, p);
      g_part_models[part] = std::move(model);
      WarnBoth("[HIGHPOLY] Model '%s' (stage %s) registered in registry with %zu submeshes.",
               part.c_str(), stage.c_str(), g_part_models[part].submeshes.size());
      return true;
    }
  }

  WarnBoth("[HIGHPOLY-GUARD-WARN] FAILED to load model '%s' (stage %s, file '%s') from any candidate path!",
           part.c_str(), stage.c_str(), filename.c_str());
  return false;
}

inline void PrintHighpolyConfig() {
  static std::atomic<bool> s_printed{false};
  if (s_printed.exchange(true)) return;

  bool enable = REXCVAR_GET(highpoly_enable);
  std::string part = REXCVAR_GET(highpoly_part);
  std::string parts = REXCVAR_GET(highpoly_parts);
  std::string stage = REXCVAR_GET(highpoly_stage);
  bool color_only = REXCVAR_GET(highpoly_color_only);
  bool no_table_redirect = REXCVAR_GET(highpoly_no_table_redirect);
  bool arena_in_guest_range = REXCVAR_GET(highpoly_arena_in_guest_range);
  bool reuse_passes = REXCVAR_GET(highpoly_reuse_passes);
  bool static_once = REXCVAR_GET(highpoly_static_once);
  int32_t slots = REXCVAR_GET(highpoly_slots);
  bool diag_per_slot = REXCVAR_GET(highpoly_per_slot);

  REXLOG_CAT_WARN(::rex::log::core(),
    "[HIGHPOLY-CFG] enable={} part={} parts={} stage={} color_only={} no_table_redirect={} arena_in_guest_range={} reuse_passes={} static_once={} slots={} per_slot={} endian=k8in32",
    enable ? "true" : "false",
    part,
    parts.empty() ? part : parts,
    stage,
    color_only ? "true" : "false",
    no_table_redirect ? "true" : "false",
    arena_in_guest_range ? "true" : "false",
    reuse_passes ? "true" : "false",
    static_once ? "true" : "false",
    slots,
    diag_per_slot ? "true" : "false");

  fprintf(stderr,
    "[HIGHPOLY-CFG] enable=%s part=%s parts=%s stage=%s color_only=%s no_table_redirect=%s arena_in_guest_range=%s reuse_passes=%s static_once=%s slots=%d per_slot=%s endian=k8in32\n",
    enable ? "true" : "false",
    part.c_str(),
    (parts.empty() ? part : parts).c_str(),
    stage.c_str(),
    color_only ? "true" : "false",
    no_table_redirect ? "true" : "false",
    arena_in_guest_range ? "true" : "false",
    reuse_passes ? "true" : "false",
    static_once ? "true" : "false",
    slots,
    diag_per_slot ? "true" : "false");
  fflush(stderr);
}

// Initialize Multi-Part Pipeline and Dynamically Size Physical Guest Arena (D3, R2.3, R3.2)
inline void InitPipeline(bool enable, const std::string& part, const std::string& parts, const std::string& stage) {
  PrintHighpolyConfig();
  g_highpoly_active = enable;
  g_current_part_name = part;
  g_current_parts_spec = parts;
  g_current_stage = stage;
  g_pipeline_needs_reload.store(false, std::memory_order_release);

  if (!enable) {
    REXLOG_CAT_INFO(::rex::log::core(), "[HIGHPOLY] Pipeline DISABLED by flag. Zero overhead vanilla path active.");
    return;
  }

  if (REXCVAR_GET(highpoly_no_table_redirect)) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] highpoly_no_table_redirect=true is RETIRED (corrupts engine dynamic VB ring). Disabling pipeline.");
    g_highpoly_active = false;
    return;
  }

  g_part_models.clear();
  g_active_parts.clear();

  const auto parsed = ParsePartsList(parts, part, stage);
  bool any_loaded = false;
  for (const auto& [p_name, p_stage] : parsed) {
    if (LoadModelForPart(p_name, p_stage)) {
      g_active_parts.push_back(p_name);
      any_loaded = true;
    } else {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Skipping unloaded part '%s' (stage '%s'); continuing with remaining active parts.",
               p_name.c_str(), p_stage.c_str());
    }
  }

  if (!any_loaded || !LayoutAndAllocateMultiPartArena()) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] No active parts staged (parts='%s' part='%s' stage='%s'); falling back to vanilla.",
             parts.c_str(), part.c_str(), stage.c_str());
    g_highpoly_active = false;
    return;
  }

  g_pipeline_initialized.store(true, std::memory_order_release);
}

struct SubmeshMatch {
  std::string part_name;
  int submesh_idx{-1};
  bool valid() const { return submesh_idx >= 0 && !part_name.empty(); }
};

// Match chunk descriptor across ALL loaded parts via static fingerprint + stride1 + sphere proximity guard (D4, R3.1.4, R3.2, R4)
inline SubmeshMatch FindMatchingSubmesh(uint32_t chunk_ptr, uint16_t fcnt, uint16_t vcnt, const uint8_t* base) {
  SubmeshMatch result;
  if (g_part_models.empty()) return result;

  const uint8_t live_s1 = *(base + chunk_ptr + 110);
  const float lx = ReadF32BE(base, chunk_ptr + 0);
  const float ly = ReadF32BE(base, chunk_ptr + 4);
  const float lz = ReadF32BE(base, chunk_ptr + 8);

  struct Cand {
    std::string part_name;
    int submesh_idx{-1};
  };
  std::vector<Cand> cands;
  std::string matched_names;

  for (const auto& p_name : g_active_parts) {
    auto kv = g_part_models.find(p_name);
    if (kv == g_part_models.end() || !kv->second.loaded) continue;
    auto& model = kv->second;
    for (size_t mi = 0; mi < model.submeshes.size(); ++mi) {
      auto& sm = model.submeshes[mi];
      if (sm.orig_vcnt == 0 || sm.orig_fcnt == 0) continue;
      if (sm.orig_vcnt != vcnt || sm.orig_fcnt != fcnt) continue;
      if (live_s1 != 0 && live_s1 != sm.stride1) continue;
      // Reject cross-garment coincidental (vcnt,fcnt) collisions from unrelated body regions (e.g. chest blazer vs eyes specs)
      const float dx = lx - sm.sphere_cx;
      const float dy = ly - sm.sphere_cy;
      const float dz = lz - sm.sphere_cz;
      if ((dx * dx + dy * dy + dz * dz) > 64.0f) continue;

      if (!matched_names.empty()) matched_names += ", ";
      matched_names += p_name + ":sm" + std::to_string(mi);
      cands.push_back(Cand{p_name, static_cast<int>(mi)});
    }
  }

  if (cands.size() > 1) {
    // R3.1.4: NEVER guess across distinct parts; only tie-break symmetric left/right submeshes
    // within the SAME part using live bounding-sphere center separation.
    bool all_same_part = true;
    for (size_t i = 1; i < cands.size(); ++i) {
      if (cands[i].part_name != cands[0].part_name) {
        all_same_part = false;
        break;
      }
    }
    bool resolved = false;
    if (all_same_part) {
      float best_d2 = 1e30f;
      float second_d2 = 1e30f;
      size_t best_idx = 0;
      const auto& model = g_part_models[cands[0].part_name];
      for (size_t i = 0; i < cands.size(); ++i) {
        const auto& sm = model.submeshes[cands[i].submesh_idx];
        const float dx = lx - sm.sphere_cx;
        const float dy = ly - sm.sphere_cy;
        const float dz = lz - sm.sphere_cz;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < best_d2) {
          second_d2 = best_d2;
          best_d2 = d2;
          best_idx = i;
        } else if (d2 < second_d2) {
          second_d2 = d2;
        }
      }
      if (best_d2 < 4.0f && second_d2 > best_d2 * 9.0f && second_d2 > 9.0f) {
        result.part_name = cands[best_idx].part_name;
        result.submesh_idx = cands[best_idx].submesh_idx;
        resolved = true;
      }
    }
    if (!resolved) {
      static uint64_t s_last_ambig_key = 0;
      const uint64_t key = (static_cast<uint64_t>(vcnt) << 16) | fcnt;
      if (s_last_ambig_key != key) {
        s_last_ambig_key = key;
        WarnBoth("[HIGHPOLY-GUARD-WARN] [R3.1] Ambiguous static fingerprint (vcnt=%u fcnt=%u) matched %zu submeshes/parts (%s)! Skipping rather than guessing.",
                 vcnt, fcnt, cands.size(), matched_names.c_str());
      }
      return SubmeshMatch{};
    }
  } else if (cands.size() == 1) {
    result.part_name = cands[0].part_name;
    result.submesh_idx = cands[0].submesh_idx;
  }

  if (result.valid()) {
    return result;
  }
  return SubmeshMatch{};
}

// Bind a verified Player 0 chunk pointer to a matched high-poly submesh and handle CAS/chunk rebinds cleanly.
// Must run ONLY after confirming Player 0 ownership so non-player entities never pollute Player 0's orig_chunk_ptr or cache.
inline void BindPlayerSubmeshChunk(const SubmeshMatch& match, uint32_t chunk_ptr, const uint8_t* base) {
  if (!match.valid()) return;
  auto& sm = g_part_models[match.part_name].submeshes[match.submesh_idx];
  if (sm.orig_chunk_ptr != 0 && sm.orig_chunk_ptr == chunk_ptr) {
    const uint16_t live_vcnt = __builtin_bswap16(*reinterpret_cast<const uint16_t*>(base + chunk_ptr + 34));
    if (live_vcnt != sm.orig_vcnt) {
      ClearSubmeshStagingCache(sm);
    }
  } else if (sm.orig_chunk_ptr != 0 && sm.orig_chunk_ptr != chunk_ptr) {
    // CAS swap or new instance chunk allocation for same garment: invalidate reuse cache and log transition.
    WarnBoth("[HIGHPOLY-R3.2] CAS/chunk rebind for '%s':sm%d (orig_chunk 0x%08x -> 0x%08x): invalidating submesh reuse cache",
             match.part_name.c_str(), match.submesh_idx, sm.orig_chunk_ptr, chunk_ptr);
    std::memset(sm.last_skinned_frame, 0, sizeof(sm.last_skinned_frame));
    std::memset(sm.reuse_pal_addr, 0, sizeof(sm.reuse_pal_addr));
    std::memset(sm.staged_batch_count, 0, sizeof(sm.staged_batch_count));
    std::memset(sm.staged_clone_desc, 0, sizeof(sm.staged_clone_desc));
  }
  sm.orig_chunk_ptr = chunk_ptr;
}

// Shared SIMD/scalar vertex skinning helper (reused by Player 0 and Multi-NPC pipeline).
inline void SkinSubmeshVertices(const HpSubmesh& sm,
                                uint64_t frame_index,
                                uint32_t pal_addr,
                                uint32_t pal_num_bones,
                                uint8_t* base,
                                uint32_t vb0_guest,
                                float& live_cx,
                                float& live_cy,
                                float& live_cz,
                                float& live_radius) {
  const uint32_t vcnt = sm.vert_count;

  // D6 Optimization 2: Read bone matrix palette ONCE per (epoch, frame, pal_addr)
  static uint64_t s_last_pal_epoch = 0;
  static uint64_t s_last_pal_frame = UINT64_MAX;
  static uint32_t s_last_pal_addr = 0;
  static uint32_t s_last_pal_bones = 0;
#if defined(__AVX2__) && defined(__FMA__)
  struct alignas(32) BoneRows256 {
    __m256 r0; // [row0, row0]
    __m256 r1; // [row1, row1]
    __m256 r2; // [row2, row2]
    __m256 r3; // [row3,    0]
  };
  alignas(32) static BoneRows256 s_cached_bones[64];
#else
  static float s_cached_palette[64 * 16];
#endif
  const uint64_t cur_epoch = g_cache_epoch.load(std::memory_order_relaxed);
  const uint32_t active_bones = std::min<uint32_t>(64u, pal_num_bones);

  if (s_last_pal_epoch != cur_epoch || s_last_pal_frame != frame_index ||
      s_last_pal_addr != pal_addr || s_last_pal_bones != active_bones) {
#if defined(__AVX2__) && defined(__FMA__)
    std::memset(s_cached_bones, 0, sizeof(s_cached_bones));
    for (uint32_t bi = 0; bi < active_bones; ++bi) {
      const uint32_t m_addr = pal_addr + bi * 64;
      float mf[16];
      for (int e = 0; e < 16; ++e) {
        uint32_t raw_u;
        std::memcpy(&raw_u, base + m_addr + e * 4, 4);
        raw_u = __builtin_bswap32(raw_u);
        std::memcpy(&mf[e], &raw_u, 4);
      }
      const __m128 r0 = _mm_set_ps(0.0f, mf[2], mf[1], mf[0]);
      const __m128 r1 = _mm_set_ps(0.0f, mf[6], mf[5], mf[4]);
      const __m128 r2 = _mm_set_ps(0.0f, mf[10], mf[9], mf[8]);
      const __m128 r3 = _mm_set_ps(0.0f, mf[14], mf[13], mf[12]);
      s_cached_bones[bi].r0 = _mm256_set_m128(r0, r0);
      s_cached_bones[bi].r1 = _mm256_set_m128(r1, r1);
      s_cached_bones[bi].r2 = _mm256_set_m128(r2, r2);
      s_cached_bones[bi].r3 = _mm256_set_m128(_mm_setzero_ps(), r3);
    }
#else
    std::memset(s_cached_palette, 0, sizeof(s_cached_palette));
    for (uint32_t bi = 0; bi < active_bones; ++bi) {
      const uint32_t m_addr = pal_addr + bi * 64;
      for (int e = 0; e < 16; ++e) {
        uint32_t raw_u;
        std::memcpy(&raw_u, base + m_addr + e * 4, 4);
        raw_u = __builtin_bswap32(raw_u);
        std::memcpy(&s_cached_palette[bi * 16 + e], &raw_u, 4);
      }
    }
#endif
    s_last_pal_epoch = cur_epoch;
    s_last_pal_frame = frame_index;
    s_last_pal_addr = pal_addr;
    s_last_pal_bones = active_bones;
  }

  // D6 Dedicated Timer around single full-submesh vertex skinning loop (shared across all batches)
  auto t_skin_start = std::chrono::high_resolution_clock::now();

  // R4.3.2: Track true live skinned bounding box to compute real culling sphere center & radius.
  live_cx = sm.sphere_cx;
  live_cy = sm.sphere_cy;
  live_cz = sm.sphere_cz;
  live_radius = std::max(0.5f, sm.sphere_radius);

#if defined(__AVX2__) && defined(__FMA__)
  if (sm.simd_verts.size() == vcnt) {
    const __m128i bswap32 = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    const __m256 c511 = _mm256_set1_ps(511.0f);
    const __m256 cmin = _mm256_set1_ps(-511.0f);
    const __m256 ceps = _mm256_set1_ps(1e-12f);
    const __m256 cmax_l2 = _mm256_set1_ps(1e20f);
    const __m256 chalf = _mm256_set1_ps(0.5f);
    const __m256 cone_half = _mm256_set1_ps(1.5f);
    __m128 min_p = _mm_set1_ps(FLT_MAX);
    __m128 max_p = _mm_set1_ps(-FLT_MAX);
    const BindVertexSimd* __restrict sverts = sm.simd_verts.data();
    uint8_t* __restrict vb0_ptr = base + vb0_guest;

    for (uint32_t vi = 0; vi < vcnt; ++vi) {
      const auto& v = sverts[vi];
      const __m256 pn = _mm256_load_ps(v.pos); // [pos(0..3), norm(4..7)] contiguous 32B aligned
      const __m128 tv = _mm_load_ps(v.tan);

      const __m256 pnx = _mm256_permute_ps(pn, 0x00);
      const __m256 pny = _mm256_permute_ps(pn, 0x55);
      const __m256 pnz = _mm256_permute_ps(pn, 0xAA);
      const __m128 tx = _mm_permute_ps(tv, 0x00);
      const __m128 ty = _mm_permute_ps(tv, 0x55);
      const __m128 tz = _mm_permute_ps(tv, 0xAA);

      const BoneRows256* b0 = &s_cached_bones[v.b[0]];
      __m256 acc_pn = _mm256_fmadd_ps(pnx, b0->r0, _mm256_fmadd_ps(pny, b0->r1, _mm256_fmadd_ps(pnz, b0->r2, b0->r3)));
      __m128 acc_t = _mm_fmadd_ps(tx, _mm256_castps256_ps128(b0->r0),
                     _mm_fmadd_ps(ty, _mm256_castps256_ps128(b0->r1),
                                  _mm_mul_ps(tz, _mm256_castps256_ps128(b0->r2))));

      if (!v.unit_w0) {
        if (v.num_active == 0) {
          acc_pn = _mm256_setzero_ps();
          acc_t = _mm_setzero_ps();
        } else {
          acc_pn = _mm256_mul_ps(acc_pn, _mm256_set1_ps(v.w[0]));
          acc_t = _mm_mul_ps(acc_t, _mm_set1_ps(v.w[0]));
          for (uint8_t i = 1; i < v.num_active; ++i) {
            const BoneRows256* bi = &s_cached_bones[v.b[i]];
            const __m256 w256 = _mm256_set1_ps(v.w[i]);
            const __m128 w128 = _mm256_castps256_ps128(w256);
            const __m256 tpn = _mm256_fmadd_ps(pnx, bi->r0, _mm256_fmadd_ps(pny, bi->r1, _mm256_fmadd_ps(pnz, bi->r2, bi->r3)));
            const __m128 tt = _mm_fmadd_ps(tx, _mm256_castps256_ps128(bi->r0),
                              _mm_fmadd_ps(ty, _mm256_castps256_ps128(bi->r1),
                                           _mm_mul_ps(tz, _mm256_castps256_ps128(bi->r2))));
            acc_pn = _mm256_fmadd_ps(tpn, w256, acc_pn);
            acc_t = _mm_fmadd_ps(tt, w128, acc_t);
          }
        }
      }

      const __m128 pos_out = _mm256_castps256_ps128(acc_pn);
      min_p = _mm_min_ps(min_p, pos_out);
      max_p = _mm_max_ps(max_p, pos_out);

      // R4.3.1: Guarded rsqrt + NR1 on [norm_out (lo), tan_out (hi)]:
      // if length^2 <= 1e-12f or non-finite (>= 1e20f / NaN), fall back cleanly to pre-normalized bind_nt.
      const __m256 nt = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm256_extractf128_ps(acc_pn, 1)), acc_t, 1);
      const __m256 bind_nt = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm256_extractf128_ps(pn, 1)), tv, 1);
      const __m256 sq = _mm256_mul_ps(nt, nt);
      const __m256 t1 = _mm256_add_ps(sq, _mm256_permute_ps(sq, 0xB1));
      const __m256 l2 = _mm256_add_ps(_mm256_permute_ps(t1, 0x00), _mm256_permute_ps(sq, 0xAA));
      const __m256 valid_l2 = _mm256_and_ps(_mm256_cmp_ps(l2, ceps, _CMP_GT_OQ),
                                            _mm256_cmp_ps(l2, cmax_l2, _CMP_LT_OQ));
      const __m256 safe_l2 = _mm256_max_ps(l2, ceps);
      __m256 r = _mm256_rsqrt_ps(safe_l2);
      r = _mm256_mul_ps(r, _mm256_fnmadd_ps(_mm256_mul_ps(safe_l2, chalf), _mm256_mul_ps(r, r), cone_half));
      const __m256 nt_norm = _mm256_blendv_ps(bind_nt, _mm256_mul_ps(nt, r), valid_l2);
      const __m256i q256 = _mm256_cvtps_epi32(_mm256_min_ps(c511, _mm256_max_ps(cmin, _mm256_mul_ps(nt_norm, c511))));

      alignas(32) int32_t q[8];
      _mm256_store_si256(reinterpret_cast<__m256i*>(q), q256);
      const uint32_t nd = (static_cast<uint32_t>(q[0]) & 0x3FFu) |
                          ((static_cast<uint32_t>(q[1]) & 0x3FFu) << 10) |
                          ((static_cast<uint32_t>(q[2]) & 0x3FFu) << 20);
      const uint32_t td = (static_cast<uint32_t>(q[4]) & 0x3FFu) |
                          ((static_cast<uint32_t>(q[5]) & 0x3FFu) << 10) |
                          ((static_cast<uint32_t>(q[6]) & 0x3FFu) << 20);

      const __m128i pbe = _mm_shuffle_epi8(_mm_insert_epi32(_mm_castps_si128(pos_out), static_cast<int>(nd), 3), bswap32);
      uint8_t* dst = vb0_ptr + vi * 20;
      _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), pbe);
      const uint32_t td_be = __builtin_bswap32(td);
      std::memcpy(dst + 16, &td_be, 4);
    }

    alignas(16) float bmin[4], bmax[4];
    _mm_store_ps(bmin, min_p);
    _mm_store_ps(bmax, max_p);
    if (std::isfinite(bmin[0]) && std::isfinite(bmax[0]) &&
        std::isfinite(bmin[1]) && std::isfinite(bmax[1]) &&
        std::isfinite(bmin[2]) && std::isfinite(bmax[2])) {
      live_cx = 0.5f * (bmin[0] + bmax[0]);
      live_cy = 0.5f * (bmin[1] + bmax[1]);
      live_cz = 0.5f * (bmin[2] + bmax[2]);
      const float dx = bmax[0] - bmin[0], dy = bmax[1] - bmin[1], dz = bmax[2] - bmin[2];
      live_radius = std::max(0.5f, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz) + 0.5f);
    }
  } else
#endif
  {
    float min_x = FLT_MAX, min_y = FLT_MAX, min_z = FLT_MAX;
    float max_x = -FLT_MAX, max_y = -FLT_MAX, max_z = -FLT_MAX;
    for (uint32_t vi = 0; vi < vcnt; ++vi) {
#if defined(__AVX2__) && defined(__FMA__)
      const float* m_dummy = nullptr;
      (void)m_dummy;
#endif
      const auto& v = sm.verts[vi];
      float px = 0.0f, py = 0.0f, pz = 0.0f;
      float nx = 0.0f, ny = 0.0f, nz = 0.0f;
      float tx_v = 0.0f, ty_v = 0.0f, tz_v = 0.0f;

      for (int i = 0; i < 4; ++i) {
        const uint16_t w_int = v.weights[i];
        if (w_int == 0) continue;
        const float w = static_cast<float>(w_int) / 65535.0f;
        const uint8_t bi = v.bones[i];
        if (bi >= active_bones) continue;

#if defined(__AVX2__) && defined(__FMA__)
        alignas(32) float br0[8], br1[8], br2[8], br3[8];
        _mm256_store_ps(br0, s_cached_bones[bi].r0);
        _mm256_store_ps(br1, s_cached_bones[bi].r1);
        _mm256_store_ps(br2, s_cached_bones[bi].r2);
        _mm256_store_ps(br3, s_cached_bones[bi].r3);
        const float tx = v.pos[0] * br0[0] + v.pos[1] * br1[0] + v.pos[2] * br2[0] + br3[0];
        const float ty = v.pos[0] * br0[1] + v.pos[1] * br1[1] + v.pos[2] * br2[1] + br3[1];
        const float tz = v.pos[0] * br0[2] + v.pos[1] * br1[2] + v.pos[2] * br2[2] + br3[2];
        px += w * tx; py += w * ty; pz += w * tz;
        const float tnx = v.norm[0] * br0[0] + v.norm[1] * br1[0] + v.norm[2] * br2[0];
        const float tny = v.norm[0] * br0[1] + v.norm[1] * br1[1] + v.norm[2] * br2[1];
        const float tnz = v.norm[0] * br0[2] + v.norm[1] * br1[2] + v.norm[2] * br2[2];
        nx += w * tnx; ny += w * tny; nz += w * tnz;
        const float ttx = v.tan[0] * br0[0] + v.tan[1] * br1[0] + v.tan[2] * br2[0];
        const float tty = v.tan[0] * br0[1] + v.tan[1] * br1[1] + v.tan[2] * br2[1];
        const float ttz = v.tan[0] * br0[2] + v.tan[1] * br1[2] + v.tan[2] * br2[2];
        tx_v += w * ttx; ty_v += w * tty; tz_v += w * ttz;
#else
        const float* m = &s_cached_palette[bi * 16];
        const float tx = v.pos[0] * m[0] + v.pos[1] * m[4] + v.pos[2] * m[8]  + m[12];
        const float ty = v.pos[0] * m[1] + v.pos[1] * m[5] + v.pos[2] * m[9]  + m[13];
        const float tz = v.pos[0] * m[2] + v.pos[1] * m[6] + v.pos[2] * m[10] + m[14];
        px += w * tx;
        py += w * ty;
        pz += w * tz;

        const float tnx = v.norm[0] * m[0] + v.norm[1] * m[4] + v.norm[2] * m[8];
        const float tny = v.norm[0] * m[1] + v.norm[1] * m[5] + v.norm[2] * m[9];
        const float tnz = v.norm[0] * m[2] + v.norm[1] * m[6] + v.norm[2] * m[10];
        nx += w * tnx;
        ny += w * tny;
        nz += w * tnz;

        const float ttx = v.tan[0] * m[0] + v.tan[1] * m[4] + v.tan[2] * m[8];
        const float tty = v.tan[0] * m[1] + v.tan[1] * m[5] + v.tan[2] * m[9];
        const float ttz = v.tan[0] * m[2] + v.tan[1] * m[6] + v.tan[2] * m[10];
        tx_v += w * ttx;
        ty_v += w * tty;
        tz_v += w * ttz;
#endif
      }

      min_x = std::min(min_x, px); min_y = std::min(min_y, py); min_z = std::min(min_z, pz);
      max_x = std::max(max_x, px); max_y = std::max(max_y, py); max_z = std::max(max_z, pz);

      const float nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
      if (nlen > 1e-6f && std::isfinite(nlen)) {
        nx /= nlen; ny /= nlen; nz /= nlen;
      } else {
        const float bn = std::sqrt(v.norm[0] * v.norm[0] + v.norm[1] * v.norm[1] + v.norm[2] * v.norm[2]);
        if (bn > 1e-6f && std::isfinite(bn)) { nx = v.norm[0] / bn; ny = v.norm[1] / bn; nz = v.norm[2] / bn; }
        else { nx = 0.0f; ny = 1.0f; nz = 0.0f; }
      }
      const uint32_t norm_dec3n = PackDEC3N(nx, ny, nz);

      const float tlen = std::sqrt(tx_v * tx_v + ty_v * ty_v + tz_v * tz_v);
      if (tlen > 1e-6f && std::isfinite(tlen)) {
        tx_v /= tlen; ty_v /= tlen; tz_v /= tlen;
      } else {
        const float bt = std::sqrt(v.tan[0] * v.tan[0] + v.tan[1] * v.tan[1] + v.tan[2] * v.tan[2]);
        if (bt > 1e-6f && std::isfinite(bt)) { tx_v = v.tan[0] / bt; ty_v = v.tan[1] / bt; tz_v = v.tan[2] / bt; }
        else { tx_v = 1.0f; ty_v = 0.0f; tz_v = 0.0f; }
      }
      const uint32_t tan_dec3n = PackDEC3N(tx_v, ty_v, tz_v);

      const uint32_t v_dest = vb0_guest + vi * 20;
      WriteF32(base, v_dest + 0, px);
      WriteF32(base, v_dest + 4, py);
      WriteF32(base, v_dest + 8, pz);
      WriteU32(base, v_dest + 12, norm_dec3n);
      WriteU32(base, v_dest + 16, tan_dec3n);
    }

    if (std::isfinite(min_x) && std::isfinite(max_x) &&
        std::isfinite(min_y) && std::isfinite(max_y) &&
        std::isfinite(min_z) && std::isfinite(max_z)) {
      live_cx = 0.5f * (min_x + max_x);
      live_cy = 0.5f * (min_y + max_y);
      live_cz = 0.5f * (min_z + max_z);
      const float dx = max_x - min_x, dy = max_y - min_y, dz = max_z - min_z;
      live_radius = std::max(0.5f, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz) + 0.5f);
    }
  }

  auto t_skin_end = std::chrono::high_resolution_clock::now();
  uint64_t skin_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t_skin_end - t_skin_start).count();
  g_skinning_stats.total_skin_time_ns.fetch_add(skin_ns, std::memory_order_relaxed);
  g_skinning_stats.total_vertices_skinned.fetch_add(vcnt, std::memory_order_relaxed);
  g_skinning_stats.total_skinning_calls.fetch_add(1, std::memory_order_relaxed);
}

// Scalar Host CPU Skinning (once per submesh) and Per-Batch Descriptor Staging (D3, D5, D6, R2.2, R3.2)
// Returns number of draw descriptors written to out_descs (0 = cancelled submesh).
inline uint32_t SkinAndStageMeshBatches(const std::string& part_name,
                                        int submesh_idx,
                                        uint32_t orig_chunk_ptr,
                                        uint64_t frame_index,
                                        uint32_t pal_addr,
                                        uint8_t* base,
                                        uint32_t* out_descs,
                                        uint32_t max_out_descs,
                                        uint32_t pal_num_bones = 52) {
  auto fallback_vanilla = [&]() -> uint32_t {
    out_descs[0] = orig_chunk_ptr;
    return 1;
  };

  auto it = g_part_models.find(part_name);
  if (it == g_part_models.end() || !it->second.loaded) {
    static std::atomic<uint64_t> s_warn_cnt{0};
    if ((s_warn_cnt.fetch_add(1, std::memory_order_relaxed) % 300) == 0) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Active part '%s' missing or unloaded in SkinAndStageMeshBatches! Fallback vanilla.",
               part_name.c_str());
    }
    return fallback_vanilla();
  }
  auto& model = it->second;

  if (submesh_idx < 0 || submesh_idx >= static_cast<int>(model.submeshes.size())) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] Invalid submesh_idx=%d (part='%s' count=%zu)! Fallback vanilla.",
             submesh_idx, part_name.c_str(), model.submeshes.size());
    return fallback_vanilla();
  }
  auto& sm = model.submeshes[submesh_idx];

  // Draw cancellation for merged submeshes (Submesh 1, 2 in authored mode)
  if (sm.vert_count == 0 || sm.index_count == 0) {
    return 0;
  }
  if (sm.batches.empty()) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] Non-empty submesh %s:sm%d has 0 batches! Fallback vanilla.",
             part_name.c_str(), submesh_idx);
    return fallback_vanilla();
  }
  if (!g_staging_arena_guest || !pal_addr || sm.batches.size() > max_out_descs) {
    static std::atomic<uint64_t> s_pre_warn_cnt{0};
    if ((s_pre_warn_cnt.fetch_add(1, std::memory_order_relaxed) % 300) == 0) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Staging precondition failed for %s:sm%d: arena=0x%08x pal=0x%08x batches=%zu max=%u! Fallback vanilla.",
               part_name.c_str(), submesh_idx, g_staging_arena_guest, pal_addr, sm.batches.size(), max_out_descs);
    }
    return fallback_vanilla();
  }

  const uint32_t num_slots = GetNumSlots();
  const uint32_t slot_size = GetSlotSize();
  const uint32_t slot = static_cast<uint32_t>(frame_index % num_slots);
  const uint32_t slot_base = GetDynamicSlotBase(slot);

  g_last_staged_slot.store(slot, std::memory_order_relaxed);

  const uint32_t vb0_guest = slot_base + sm.vb0_offset;
  const uint32_t vb1_guest = GetSubmeshVb1Guest(slot_base, sm);

  const uint32_t vcnt = sm.vert_count;
  const uint32_t uv_bytes = vcnt * sm.stride1;
  const uint32_t num_batches = static_cast<uint32_t>(sm.batches.size());

  // D3/R2.2/R3.2 Hard Bounds Guards: Validate dynamic slot and (optionally global shared static) bounds
  if (sm.slot_offset + sm.submesh_total_bytes > slot_size ||
      vb0_guest + vcnt * 20u > slot_base + sm.slot_offset + sm.submesh_total_bytes ||
      (!g_shared_statics_mode && (vb0_guest + vcnt * 20u > vb1_guest ||
                                  vb1_guest + uv_bytes > slot_base + sm.slot_offset + sm.submesh_total_bytes)) ||
      (g_shared_statics_mode && (vb1_guest < g_staging_arena_guest ||
                                 vb1_guest + uv_bytes > g_staging_arena_guest + g_shared_static_bytes))) {
    WarnBoth("[HIGHPOLY-GUARD-WARN] Dynamic arena guard tripped for %s:sm%d! vb0_end=0x%x vb1_start=0x%x slot_end=%u/%u shared=%u. Fallback vanilla.",
             part_name.c_str(), submesh_idx, vb0_guest + vcnt * 20u, vb1_guest,
             sm.slot_offset + sm.submesh_total_bytes, slot_size, g_shared_static_bytes);
    return fallback_vanilla();
  }
  for (uint32_t bi = 0; bi < num_batches; ++bi) {
    const auto& b = sm.batches[bi];
    if (b.vert_count == 0 || b.vert_count > 65535u || b.index_count == 0 || b.index_count > 65535u ||
        b.v_start + b.vert_count > vcnt) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] %s:sm%d batch %u count/window guard tripped (v_start=%u vcnt=%u fcnt=%u total_v=%u). Fallback vanilla.",
               part_name.c_str(), submesh_idx, bi, b.v_start, b.vert_count, b.index_count, vcnt);
      return fallback_vanilla();
    }
    const uint32_t ib_guest_b = GetBatchIbGuest(slot_base, b);
    const bool ib_oob = g_shared_statics_mode
        ? (ib_guest_b < g_staging_arena_guest || ib_guest_b + b.index_count * 2u > g_staging_arena_guest + g_shared_static_bytes)
        : (ib_guest_b + b.index_count * 2u > slot_base + sm.slot_offset + sm.submesh_total_bytes);
    if (ib_oob) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] %s:sm%d batch %u IB overflow guard tripped. Fallback vanilla.",
               part_name.c_str(), submesh_idx, bi);
      return fallback_vanilla();
    }
    if (b.max_local_index >= b.vert_count) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] [G4] %s:sm%d batch %u: max_local_index %u >= batch_vcnt %u! Fallback vanilla.",
               part_name.c_str(), submesh_idx, bi, b.max_local_index, b.vert_count);
      return fallback_vanilla();
    }
  }

  // D6 Optimization 4 + R3.2 per-submesh cache (no cross-part collisions when sharing pal_addr):
  const uint32_t live_word_0c = ReadU32BE(base, orig_chunk_ptr + 12);
  if (REXCVAR_GET(highpoly_reuse_passes) &&
      sm.last_skinned_frame[slot] == frame_index &&
      sm.reuse_pal_addr[slot] == pal_addr &&
      sm.staged_batch_count[slot] == num_batches) {
    bool all_ok = true;
    for (uint32_t bi = 0; bi < num_batches; ++bi) {
      const uint32_t cached_desc = sm.staged_clone_desc[slot][bi];
      if (!cached_desc) { all_ok = false; break; }
      // R1.0.1: NEVER cache descriptor +0x0C across passes/draws; always copy live *(orig_chunk_ptr + 12).
      WriteU32(base, cached_desc + 12, live_word_0c);
      out_descs[bi] = cached_desc;
    }
    if (all_ok) {
      g_skinning_stats.redundant_draws_skipped.fetch_add(1, std::memory_order_relaxed);
      g_replacement_draw_count.fetch_add(num_batches, std::memory_order_relaxed);
      return num_batches;
    }
  }

  float live_cx = sm.sphere_cx, live_cy = sm.sphere_cy, live_cz = sm.sphere_cz;
  float live_radius = std::max(0.5f, sm.sphere_radius);
  SkinSubmeshVertices(sm, frame_index, pal_addr, pal_num_bones, base, vb0_guest,
                      live_cx, live_cy, live_cz, live_radius);

  // Staging phase
  auto t_stage_start = std::chrono::high_resolution_clock::now();

  // Single shared Stream 1 UV buffer (global once across all slots in R2.5 mode, else once per slot)
  bool& uv_staged_flag = g_shared_statics_mode ? sm.uv_staged_global : sm.uv_staged_slot[slot];
  if (!REXCVAR_GET(highpoly_static_once) || !uv_staged_flag) {
    std::memcpy(base + vb1_guest, sm.uv_data.data(), uv_bytes);
    uv_staged_flag = true;
  }

  uint32_t r9;
  std::memcpy(&r9, base + 0x825D41FC, 4);
  r9 = __builtin_bswap32(r9);

  for (uint32_t bi = 0; bi < num_batches; ++bi) {
    auto& b = sm.batches[bi];
    const uint32_t desc_offset = slot_base + b.desc_offset;
    const uint32_t ib_guest_b  = GetBatchIbGuest(slot_base, b);
    const uint32_t vb0_guest_b = vb0_guest + b.v_start * 20;
    const uint32_t vb1_guest_b = vb1_guest + b.v_start * sm.stride1;
    const uint32_t uv_bytes_b  = b.vert_count * sm.stride1;

    bool& ib_staged_flag = g_shared_statics_mode ? b.ib_staged_global : b.ib_staged_slot[slot];
    if (!REXCVAR_GET(highpoly_static_once) || !ib_staged_flag) {
      for (uint32_t ii = 0; ii < b.index_count; ++ii) {
        WriteU16(base, ib_guest_b + ii * 2, b.local_indices[ii]);
      }
      ib_staged_flag = true;
    }

    const uint32_t vb0_struct = desc_offset + 0x00;
    const uint32_t vb1_struct = desc_offset + 0x14;
    const uint32_t ib_struct  = desc_offset + 0x28;
    // Dynamically align tbl_entry to match r9 modulo 32 (r9 heap alloc can be 16B-aligned: % 32 == 16).
    const uint32_t tbl_base   = desc_offset + 0x40;
    const uint32_t tbl_entry  = (r9 != 0) ? (tbl_base + ((r9 - tbl_base) & 31u)) : tbl_base; // +0x40..+0x7F
    const uint32_t clone_desc = desc_offset + 0x80; // 128-byte chunk descriptor (+0x80..+0x100)

    // R3.0.2 + R3.2: Log tbl_entry alignment against r9 (mod 32) ONCE per (epoch, submesh, r9%32) without spamming stderr.
    const uint64_t cur_epoch = g_cache_epoch.load(std::memory_order_relaxed);
    const uint32_t r9_mod32 = (r9 != 0) ? (r9 % 32u) : 0u;
    if (bi == 0 && (sm.last_logged_align_epoch != cur_epoch || sm.last_logged_r9_mod32 != r9_mod32)) {
      sm.last_logged_align_epoch = cur_epoch;
      sm.last_logged_r9_mod32 = r9_mod32;
      const uint32_t offset_applied = tbl_entry - tbl_base;
      WarnBoth("[HIGHPOLY-ALIGN] part='%s' sm=%d batch=%u r9=0x%08x (r9%%32=%u) tbl_base=0x%08x offset_applied=%u tbl_entry=0x%08x (delta%%32=%u)",
               part_name.c_str(), submesh_idx, bi, r9, r9_mod32, tbl_base, offset_applied, tbl_entry,
               (r9 != 0) ? ((tbl_entry - r9) % 32u) : 0u);
    }

    WriteU32(base, vb0_struct + 0, 0x40010001);
    WriteU32(base, vb0_struct + 4, 0);
    WriteU32(base, vb0_struct + 8, 0xFFFF0000);
    WriteU32(base, vb0_struct + 12, vb0_guest_b | 0x3);
    WriteU32(base, vb0_struct + 16, (b.vert_count * 20) | 0x2);

    WriteU32(base, vb1_struct + 0, 0x40010001);
    WriteU32(base, vb1_struct + 4, 0);
    WriteU32(base, vb1_struct + 8, 0xFFFF0000);
    WriteU32(base, vb1_struct + 12, vb1_guest_b | 0x3);
    WriteU32(base, vb1_struct + 16, uv_bytes_b | 0x2);

    WriteU32(base, ib_struct + 0, 0x40020001);
    WriteU32(base, ib_struct + 4, 1);
    WriteU32(base, ib_struct + 8, 0xFFFF0000);
    WriteU32(base, ib_struct + 12, ib_guest_b);
    WriteU32(base, ib_struct + 16, b.index_count * 2);

    // R0.2 + R2.2 Permanent Fetch Guards per batch
    const uint32_t vb0_w1 = ReadU32BE(base, vb0_struct + 4);
    const uint32_t vb0_w4 = ReadU32BE(base, vb0_struct + 16);
    const uint32_t vb1_w1 = ReadU32BE(base, vb1_struct + 4);
    const uint32_t vb1_w4 = ReadU32BE(base, vb1_struct + 16);
    const bool fetch_guard_ok =
        (vb0_w1 == 0u) && (vb1_w1 == 0u) &&
        ((vb0_w4 & 0x3u) == 0x2u) && ((vb1_w4 & 0x3u) == 0x2u) &&
        ((vb0_w4 & ~0x3u) == (b.vert_count * 20u)) && ((vb1_w4 & ~0x3u) == uv_bytes_b);
    if (!fetch_guard_ok) {
      WarnBoth("[HIGHPOLY-GUARD-WARN] Fetch struct invariant violated for sm=%d batch=%u! Fallback vanilla.",
               submesh_idx, bi);
      assert(false && "Highpoly VB0/VB1 fetch struct invariant violated");
      return fallback_vanilla();
    }

    std::memset(base + tbl_entry, 0, 32);
    WriteU32(base, tbl_entry + 0, vb0_struct);
    WriteU32(base, tbl_entry + 4, vb0_struct);
    WriteU32(base, tbl_entry + 8, vb0_struct);
    WriteU32(base, tbl_entry + 12, vb0_struct);
    WriteU8(base, tbl_entry + 28, 0);
    WriteU8(base, tbl_entry + 29, 4);
    WriteU8(base, tbl_entry + 30, 20);

    std::memcpy(base + clone_desc, base + orig_chunk_ptr, 128);
    WriteF32(base, clone_desc + 0, live_cx);
    WriteF32(base, clone_desc + 4, live_cy);
    WriteF32(base, clone_desc + 8, live_cz);
    WriteU32(base, clone_desc + 12, live_word_0c);
    WriteF32(base, clone_desc + 16, live_radius);

    WriteU16(base, clone_desc + 32, static_cast<uint16_t>(b.index_count));
    WriteU16(base, clone_desc + 34, static_cast<uint16_t>(b.vert_count));
    WriteU32(base, clone_desc + 40, b.prim_type);

    WriteU32(base, clone_desc + 80, vb1_struct);
    WriteU32(base, clone_desc + 92, uv_bytes_b);
    WriteU8(base, clone_desc + 108, 0);
    WriteU8(base, clone_desc + 110, static_cast<uint8_t>(sm.stride1));
    WriteU32(base, clone_desc + 112, ib_struct);

    if (r9 != 0) {
      if (!REXCVAR_GET(highpoly_redirect_table) || REXCVAR_GET(highpoly_no_table_redirect)) {
        WarnBoth("[HIGHPOLY-GUARD-WARN] Engine table in-place write is blocked! Fallback vanilla.");
        assert(false && "Engine dynamic table in-place modification is prohibited");
        return fallback_vanilla();
      }
      if ((tbl_entry - r9) % 32 != 0) {
        WarnBoth("[HIGHPOLY-GUARD-WARN] Table entry alignment violation for batch %u: (tbl_entry 0x%x - r9 0x%x) %% 32 != 0! Fallback vanilla.",
                 bi, tbl_entry, r9);
        return fallback_vanilla();
      }
      WriteU32(base, clone_desc + 120, (tbl_entry - r9) >> 5);
    } else {
      WriteU32(base, clone_desc + 80, vb0_struct);
      WriteU32(base, clone_desc + 92, b.vert_count * 20);
      WriteU8(base, clone_desc + 108, 0);
      WriteU8(base, clone_desc + 110, 20);
      WriteU32(base, clone_desc + 120, 0);
    }

    sm.staged_clone_desc[slot][bi] = clone_desc;
    out_descs[bi] = clone_desc;
  }

  auto t_stage_end = std::chrono::high_resolution_clock::now();
  uint64_t stage_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t_stage_end - t_stage_start).count();
  g_skinning_stats.total_stage_time_ns.fetch_add(stage_ns, std::memory_order_relaxed);

  sm.last_skinned_frame[slot] = frame_index;
  sm.reuse_pal_addr[slot] = pal_addr;
  sm.staged_batch_count[slot] = num_batches;

  g_replacement_draw_count.fetch_add(num_batches, std::memory_order_relaxed);
  return num_batches;
}

// R1.4 + R2.4 Opt-In Single-Pass Numerical + Hex Verification Harness (per submesh & per batch, never logs every frame).
struct R2VerifyBatchReport {
  uint32_t batch_idx{0};
  uint32_t tri_count{0};
  uint32_t fcnt{0};
  uint32_t v_start{0};
  uint32_t batch_vcnt{0};
  uint32_t shared_with_next_verts{0};
  uint32_t max_local_index{0};
  uint32_t seam_boundary_mismatches{0};
  uint32_t orig_word_0c{0};
  uint32_t staged_word_0c{0};
  double max_pos_err{0.0};
  uint32_t dw3_exact{0};
  uint32_t dw3_within_1lsb{0};
  double dw3_mean_ang_deg{0.0};
  double dw3_max_ang_deg{0.0};
  uint32_t dw4_exact{0};
  uint32_t dw4_within_1lsb{0};
  double dw4_mean_ang_deg{0.0};
  double dw4_max_ang_deg{0.0};
  uint32_t s1_exact_bytes{0};
  uint32_t s1_total_bytes{0};
  uint32_t vb0_w1{0};
  uint32_t vb0_w4{0};
  uint32_t vb1_w1{0};
  uint32_t vb1_w4{0};
  std::vector<std::string> hex_live_s0;
  std::vector<std::string> hex_staged_s0;
  std::vector<std::string> hex_live_s1;
  std::vector<std::string> hex_staged_s1;
};

struct R2VerifySubmeshReport {
  bool captured{false};
  std::string verify_mode;
  uint32_t submesh_idx{0};
  uint64_t frame{0};
  uint32_t orig_vcnt{0};
  uint32_t staged_vcnt{0};
  uint32_t total_tris{0};
  uint32_t stride1{0};
  uint32_t slot_used_bytes{0};
  uint32_t slot_cap_bytes{0};
  uint32_t arena_bytes{0};
  int max_weight_sum_diff{0};
  std::vector<int> bones_used;
  std::vector<R2VerifyBatchReport> batches;
};

inline std::string HexBytes(const uint8_t* ptr, uint32_t len) {
  std::ostringstream ss;
  for (uint32_t i = 0; i < len; ++i) {
    if (i > 0) ss << ' ';
    ss << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(ptr[i]);
  }
  return ss.str();
}

inline void RecordSinglePassR2Verify(const std::string& part_name,
                                     int submesh_idx,
                                     uint32_t orig_chunk_ptr,
                                     const uint32_t* staged_descs,
                                     uint32_t num_staged_descs,
                                     uint64_t frame_index,
                                     uint32_t pal_addr,
                                     const uint8_t* base,
                                     uint32_t pal_num_bones = 52) {
  struct PartVerifyState {
    bool written{false};
    std::string stage;
    std::vector<R2VerifySubmeshReport> reports;
  };
  static uint64_t s_verify_epoch = 0;
  static std::unordered_map<std::string, PartVerifyState> s_state_by_part;

  const uint64_t cur_epoch = g_cache_epoch.load(std::memory_order_relaxed);
  if (s_verify_epoch != cur_epoch) {
    s_verify_epoch = cur_epoch;
    s_state_by_part.clear();
  }

  if (!pal_addr || num_staged_descs == 0) return;
  auto it = g_part_models.find(part_name);
  if (it == g_part_models.end() || !it->second.loaded) return;
  const auto& model = it->second;

  auto& pstate = s_state_by_part[part_name];
  if (pstate.stage != model.stage || pstate.reports.size() != model.submeshes.size()) {
    pstate.written = false;
    pstate.stage = model.stage;
    pstate.reports.assign(model.submeshes.size(), R2VerifySubmeshReport{});
  }
  if (pstate.written) return;
  if (submesh_idx < 0 || submesh_idx >= static_cast<int>(pstate.reports.size())) return;
  if (pstate.reports[submesh_idx].captured) return;

  const auto& sm = model.submeshes[submesh_idx];
  const uint32_t slot = g_last_staged_slot.load(std::memory_order_relaxed);
  const uint32_t slot_base = GetDynamicSlotBase(slot);
  const uint32_t staged_vb0 = slot_base + sm.vb0_offset;
  const uint32_t staged_vb1 = GetSubmeshVb1Guest(slot_base, sm);

  // Locate live vanilla Stream 0 and Stream 1 from orig_chunk_ptr
  const uint32_t r9 = ReadU32BE(base, 0x825D41FC);
  const uint32_t r120 = ReadU32BE(base, orig_chunk_ptr + 120);
  const uint32_t entry = (r9 != 0) ? (r9 + (r120 << 5)) : 0;
  uint32_t orig_vb0_struct = 0;
  if (entry != 0) {
    const uint8_t sidx = *(base + entry + 28);
    if (sidx < 4) orig_vb0_struct = ReadU32BE(base, entry + (sidx << 2));
  }
  if (!orig_vb0_struct) {
    const uint8_t b108 = *(base + orig_chunk_ptr + 108);
    orig_vb0_struct = ReadU32BE(base, orig_chunk_ptr + ((b108 + 20) << 2));
  }
  const uint32_t orig_vb0 = orig_vb0_struct ? (ReadU32BE(base, orig_vb0_struct + 12) & ~0x3u) : 0;
  const uint32_t orig_vb1_struct = ReadU32BE(base, orig_chunk_ptr + 80);
  const uint32_t orig_vb1 = orig_vb1_struct ? (ReadU32BE(base, orig_vb1_struct + 12) & ~0x3u) : 0;

  const bool vs_vanilla = (sm.vert_count == sm.orig_vcnt && sm.batches.size() == 1 && orig_vb0 != 0 && orig_vb1 != 0);

  // Read live palette for independent reference skinning verification
  float ref_pal[64 * 16] = {};
  const uint32_t active_bones = std::min<uint32_t>(64u, pal_num_bones);
  for (uint32_t bi = 0; bi < active_bones; ++bi) {
    const uint32_t m_addr = pal_addr + bi * 64;
    for (int e = 0; e < 16; ++e) ref_pal[bi * 16 + e] = ReadF32BE(base, m_addr + e * 4);
  }

  R2VerifySubmeshReport rep;
  rep.captured = true;
  rep.verify_mode = vs_vanilla ? "vs_vanilla_live" : "vs_reference_bind_and_seams";
  rep.submesh_idx = static_cast<uint32_t>(submesh_idx);
  rep.frame = frame_index;
  rep.orig_vcnt = sm.orig_vcnt;
  rep.staged_vcnt = sm.vert_count;
  rep.stride1 = sm.stride1;
  rep.slot_used_bytes = model.total_slot_bytes;
  rep.slot_cap_bytes = GetSlotSize();
  rep.arena_bytes = GetArenaTotalBytes();
  for (const auto& b : sm.batches) rep.total_tris += b.tri_count;

  bool bone_seen[64] = {false};
  for (uint32_t vi = 0; vi < sm.vert_count; ++vi) {
    const auto& v = sm.verts[vi];
    int wsum = 0;
    for (int i = 0; i < 4; ++i) {
      wsum += v.weights[i];
      if (v.weights[i] > 0 && v.bones[i] < active_bones) bone_seen[v.bones[i]] = true;
    }
    int diff = std::abs(wsum - 65535);
    if (diff > rep.max_weight_sum_diff) rep.max_weight_sum_diff = diff;
  }
  for (uint32_t b = 0; b < active_bones; ++b) {
    if (bone_seen[b]) rep.bones_used.push_back(static_cast<int>(b));
  }

  auto dec3n_angle_deg = [](uint32_t a, uint32_t b, int& max_lsb_diff) -> double {
    float ax, ay, az, bx, by, bz;
    UnpackDEC3N(a, ax, ay, az);
    UnpackDEC3N(b, bx, by, bz);
    auto sx = [](uint32_t u, int shift) -> int {
      int v = static_cast<int>((u >> shift) & 0x3FFu);
      return (v >= 512) ? (v - 1024) : v;
    };
    max_lsb_diff = std::max({std::abs(sx(a, 0) - sx(b, 0)),
                             std::abs(sx(a, 10) - sx(b, 10)),
                             std::abs(sx(a, 20) - sx(b, 20))});
    const double la = std::sqrt(ax * ax + ay * ay + az * az);
    const double lb = std::sqrt(bx * bx + by * by + bz * bz);
    if (la < 1e-6 || lb < 1e-6) return 180.0;
    double d = (ax * bx + ay * by + az * bz) / (la * lb);
    d = std::max(-1.0, std::min(1.0, d));
    return std::acos(d) * (180.0 / 3.14159265358979323846);
  };

  const uint32_t orig_word_0c = ReadU32BE(base, orig_chunk_ptr + 12);

  for (uint32_t bi = 0; bi < sm.batches.size() && bi < num_staged_descs; ++bi) {
    const auto& b = sm.batches[bi];
    const uint32_t desc_off = slot_base + b.desc_offset;
    const uint32_t vb0_struct = desc_off + 0x00;
    const uint32_t vb1_struct = desc_off + 0x14;
    const uint32_t ib_guest_b = GetBatchIbGuest(slot_base, b);
    const uint32_t staged_vb0_b = ReadU32BE(base, vb0_struct + 12) & ~0x3u;
    const uint32_t staged_vb1_b = ReadU32BE(base, vb1_struct + 12) & ~0x3u;

    R2VerifyBatchReport br;
    br.batch_idx = bi;
    br.tri_count = b.tri_count;
    br.fcnt = b.index_count;
    br.v_start = b.v_start;
    br.batch_vcnt = b.vert_count;
    br.orig_word_0c = orig_word_0c;
    br.staged_word_0c = ReadU32BE(base, staged_descs[bi] + 12);
    br.vb0_w1 = ReadU32BE(base, vb0_struct + 4);
    br.vb0_w4 = ReadU32BE(base, vb0_struct + 16);
    br.vb1_w1 = ReadU32BE(base, vb1_struct + 4);
    br.vb1_w4 = ReadU32BE(base, vb1_struct + 16);

    if (bi + 1 < sm.batches.size()) {
      const uint32_t b_end = b.v_start + b.vert_count;
      const uint32_t next_start = sm.batches[bi + 1].v_start;
      if (b_end > next_start) {
        br.shared_with_next_verts = b_end - next_start;
        // Verify shared boundary vertices point into identical guest addresses -> 0 seam delta
        for (uint32_t gvi = next_start; gvi < b_end; ++gvi) {
          const uint32_t off_a = staged_vb0_b + (gvi - b.v_start) * 20;
          const uint32_t off_b = staged_vb0 + gvi * 20;
          if (std::memcmp(base + off_a, base + off_b, 20) != 0) br.seam_boundary_mismatches++;
        }
      }
    }

    for (uint32_t ii = 0; ii < b.index_count; ++ii) {
      uint16_t raw_i;
      std::memcpy(&raw_i, base + ib_guest_b + ii * 2, 2);
      const uint16_t idx = __builtin_bswap16(raw_i);
      if (idx > br.max_local_index) br.max_local_index = idx;
    }

    const uint32_t hex_n = std::min<uint32_t>(4u, b.vert_count);
    for (uint32_t vi = 0; vi < hex_n; ++vi) {
      br.hex_staged_s0.push_back(HexBytes(base + staged_vb0_b + vi * 20, 20));
      br.hex_staged_s1.push_back(HexBytes(base + staged_vb1_b + vi * sm.stride1, sm.stride1));
      if (vs_vanilla && vi < sm.orig_vcnt) {
        br.hex_live_s0.push_back(HexBytes(base + orig_vb0 + vi * 20, 20));
        br.hex_live_s1.push_back(HexBytes(base + orig_vb1 + vi * sm.stride1, sm.stride1));
      }
    }

    double dw3_sum = 0.0, dw4_sum = 0.0;
    for (uint32_t vi = 0; vi < b.vert_count; ++vi) {
      const uint32_t gvi = b.v_start + vi;
      float rx = 0.0f, ry = 0.0f, rz = 0.0f;
      uint32_t r_dw3 = 0, r_dw4 = 0;

      if (vs_vanilla) {
        rx = ReadF32BE(base, orig_vb0 + gvi * 20 + 0);
        ry = ReadF32BE(base, orig_vb0 + gvi * 20 + 4);
        rz = ReadF32BE(base, orig_vb0 + gvi * 20 + 8);
        r_dw3 = ReadU32BE(base, orig_vb0 + gvi * 20 + 12);
        r_dw4 = ReadU32BE(base, orig_vb0 + gvi * 20 + 16);
      } else {
        const auto& v = sm.verts[gvi];
        float nx = 0.0f, ny = 0.0f, nz = 0.0f, tx_v = 0.0f, ty_v = 0.0f, tz_v = 0.0f;
        for (int i = 0; i < 4; ++i) {
          if (v.weights[i] == 0) continue;
          const float w = static_cast<float>(v.weights[i]) / 65535.0f;
          const uint8_t b_id = v.bones[i];
          if (b_id >= active_bones) continue;
          const float* m = &ref_pal[b_id * 16];
          rx += w * (v.pos[0] * m[0] + v.pos[1] * m[4] + v.pos[2] * m[8] + m[12]);
          ry += w * (v.pos[0] * m[1] + v.pos[1] * m[5] + v.pos[2] * m[9] + m[13]);
          rz += w * (v.pos[0] * m[2] + v.pos[1] * m[6] + v.pos[2] * m[10] + m[14]);
          nx += w * (v.norm[0] * m[0] + v.norm[1] * m[4] + v.norm[2] * m[8]);
          ny += w * (v.norm[0] * m[1] + v.norm[1] * m[5] + v.norm[2] * m[9]);
          nz += w * (v.norm[0] * m[2] + v.norm[1] * m[6] + v.norm[2] * m[10]);
          tx_v += w * (v.tan[0] * m[0] + v.tan[1] * m[4] + v.tan[2] * m[8]);
          ty_v += w * (v.tan[0] * m[1] + v.tan[1] * m[5] + v.tan[2] * m[9]);
          tz_v += w * (v.tan[0] * m[2] + v.tan[1] * m[6] + v.tan[2] * m[10]);
        }
        float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nl > 1e-6f) { nx /= nl; ny /= nl; nz /= nl; }
        float tl = std::sqrt(tx_v * tx_v + ty_v * ty_v + tz_v * tz_v);
        if (tl > 1e-6f) { tx_v /= tl; ty_v /= tl; tz_v /= tl; }
        r_dw3 = PackDEC3N(nx, ny, nz);
        r_dw4 = PackDEC3N(tx_v, ty_v, tz_v);
      }

      const float sx = ReadF32BE(base, staged_vb0_b + vi * 20 + 0);
      const float sy = ReadF32BE(base, staged_vb0_b + vi * 20 + 4);
      const float sz = ReadF32BE(base, staged_vb0_b + vi * 20 + 8);
      const double perr = std::sqrt((rx - sx) * (rx - sx) + (ry - sy) * (ry - sy) + (rz - sz) * (rz - sz));
      if (perr > br.max_pos_err) br.max_pos_err = perr;

      const uint32_t s_dw3 = ReadU32BE(base, staged_vb0_b + vi * 20 + 12);
      int lsb3 = 0;
      const double a3 = dec3n_angle_deg(r_dw3, s_dw3, lsb3);
      if (r_dw3 == s_dw3) br.dw3_exact++;
      if (lsb3 <= 1) br.dw3_within_1lsb++;
      dw3_sum += a3;
      if (a3 > br.dw3_max_ang_deg) br.dw3_max_ang_deg = a3;

      const uint32_t s_dw4 = ReadU32BE(base, staged_vb0_b + vi * 20 + 16);
      int lsb4 = 0;
      const double a4 = dec3n_angle_deg(r_dw4, s_dw4, lsb4);
      if (r_dw4 == s_dw4) br.dw4_exact++;
      if (lsb4 <= 1) br.dw4_within_1lsb++;
      dw4_sum += a4;
      if (a4 > br.dw4_max_ang_deg) br.dw4_max_ang_deg = a4;
    }
    br.dw3_mean_ang_deg = dw3_sum / b.vert_count;
    br.dw4_mean_ang_deg = dw4_sum / b.vert_count;

    const uint32_t s1_bytes_b = b.vert_count * sm.stride1;
    br.s1_total_bytes = s1_bytes_b;
    const uint8_t* s1_ref = vs_vanilla ? (base + orig_vb1) : (sm.uv_data.data() + b.v_start * sm.stride1);
    for (uint32_t i = 0; i < s1_bytes_b; ++i) {
      if (s1_ref[i] == base[staged_vb1_b + i]) br.s1_exact_bytes++;
    }

    rep.batches.push_back(std::move(br));
  }

  pstate.reports[submesh_idx] = std::move(rep);

  bool all_done = true;
  for (size_t mi = 0; mi < model.submeshes.size(); ++mi) {
    if (model.submeshes[mi].vert_count > 0 && !pstate.reports[mi].captured) {
      all_done = false;
      break;
    }
  }
  if (!all_done) return;
  pstate.written = true;

  std::string out_path = thaw_paths::Path(".diagnostics/r2_verify_" + part_name + "_" + model.stage + ".json");
  std::ofstream jf(out_path, std::ios::trunc);
  if (jf.is_open()) {
    jf << "{\n  \"part\": \"" << part_name << "\",\n  \"stage\": \"" << model.stage << "\",\n  \"submeshes\": [\n";
    bool first_sm = true;
    for (const auto& r : pstate.reports) {
      if (!r.captured) continue;
      if (!first_sm) jf << ",\n";
      first_sm = false;
      jf << "    {\n"
         << "      \"submesh_idx\": " << r.submesh_idx << ",\n"
         << "      \"verify_mode\": \"" << r.verify_mode << "\",\n"
         << "      \"frame\": " << r.frame << ",\n"
         << "      \"orig_vcnt\": " << r.orig_vcnt << ",\n"
         << "      \"staged_vcnt\": " << r.staged_vcnt << ",\n"
         << "      \"total_tris\": " << r.total_tris << ",\n"
         << "      \"stride1\": " << r.stride1 << ",\n"
         << "      \"slot_used_bytes\": " << r.slot_used_bytes << ",\n"
         << "      \"slot_cap_bytes\": " << r.slot_cap_bytes << ",\n"
         << "      \"arena_bytes\": " << r.arena_bytes << ",\n"
         << "      \"max_weight_sum_diff\": " << r.max_weight_sum_diff << ",\n"
         << "      \"bones_used\": [";
      for (size_t i = 0; i < r.bones_used.size(); ++i) jf << (i ? ", " : "") << r.bones_used[i];
      jf << "],\n      \"batches\": [\n";
      for (size_t bi = 0; bi < r.batches.size(); ++bi) {
        const auto& br = r.batches[bi];
        jf << "        {\n"
           << "          \"batch_idx\": " << br.batch_idx << ",\n"
           << "          \"tri_count\": " << br.tri_count << ",\n"
           << "          \"fcnt\": " << br.fcnt << ",\n"
           << "          \"v_start\": " << br.v_start << ",\n"
           << "          \"batch_vcnt\": " << br.batch_vcnt << ",\n"
           << "          \"shared_with_next_verts\": " << br.shared_with_next_verts << ",\n"
           << "          \"max_local_index\": " << br.max_local_index << ",\n"
           << "          \"seam_boundary_mismatches\": " << br.seam_boundary_mismatches << ",\n"
           << "          \"orig_word_0c\": \"" << std::hex << "0x" << br.orig_word_0c << std::dec << "\",\n"
           << "          \"staged_word_0c\": \"" << std::hex << "0x" << br.staged_word_0c << std::dec << "\",\n"
           << "          \"vb0_struct\": {\"w1\": " << br.vb0_w1 << ", \"w4\": \"" << std::hex << "0x" << br.vb0_w4 << std::dec << "\"},\n"
           << "          \"vb1_struct\": {\"w1\": " << br.vb1_w1 << ", \"w4\": \"" << std::hex << "0x" << br.vb1_w4 << std::dec << "\"},\n";
        if (r.verify_mode == "vs_vanilla_live") {
          jf << "          \"max_pos_err\": " << br.max_pos_err << ",\n";
        } else {
          jf << "          \"max_pos_err\": \"NO APLICA\",\n"
             << "          \"pos_err_note\": \"Sin equivalente vanilla 1:1 (topologia distinta); max_ref_self_pos_err mide unicamente auto-consistencia vs referencia C++.\",\n"
             << "          \"max_ref_self_pos_err\": " << br.max_pos_err << ",\n";
        }
        jf << "          \"dw3_exact\": " << br.dw3_exact << ",\n"
           << "          \"dw3_within_1lsb\": " << br.dw3_within_1lsb << ",\n"
           << "          \"dw3_mean_ang_deg\": " << br.dw3_mean_ang_deg << ",\n"
           << "          \"dw3_max_ang_deg\": " << br.dw3_max_ang_deg << ",\n"
           << "          \"dw4_exact\": " << br.dw4_exact << ",\n"
           << "          \"dw4_within_1lsb\": " << br.dw4_within_1lsb << ",\n"
           << "          \"dw4_mean_ang_deg\": " << br.dw4_mean_ang_deg << ",\n"
           << "          \"dw4_max_ang_deg\": " << br.dw4_max_ang_deg << ",\n"
           << "          \"s1_exact_bytes\": " << br.s1_exact_bytes << ",\n"
           << "          \"s1_total_bytes\": " << br.s1_total_bytes << ",\n"
           << "          \"hex_staged_s0\": [";
        for (size_t i = 0; i < br.hex_staged_s0.size(); ++i) jf << (i ? ", " : "") << "\"" << br.hex_staged_s0[i] << "\"";
        jf << "],\n          \"hex_staged_s1\": [";
        for (size_t i = 0; i < br.hex_staged_s1.size(); ++i) jf << (i ? ", " : "") << "\"" << br.hex_staged_s1[i] << "\"";
        if (!br.hex_live_s0.empty()) {
          jf << "],\n          \"hex_live_s0\": [";
          for (size_t i = 0; i < br.hex_live_s0.size(); ++i) jf << (i ? ", " : "") << "\"" << br.hex_live_s0[i] << "\"";
          jf << "],\n          \"hex_live_s1\": [";
          for (size_t i = 0; i < br.hex_live_s1.size(); ++i) jf << (i ? ", " : "") << "\"" << br.hex_live_s1[i] << "\"";
        }
        jf << "]\n        }" << (bi + 1 < r.batches.size() ? "," : "") << "\n";
      }
      jf << "      ]\n    }";
    }
    jf << "\n  ]\n}\n";
  }

  for (const auto& r : pstate.reports) {
    if (!r.captured) continue;
    const bool is_vanilla = (r.verify_mode == "vs_vanilla_live");
    for (const auto& br : r.batches) {
      if (is_vanilla) {
        WarnBoth("[HIGHPOLY-VERIFY] part='%s' sm=%u batch=%u/%zu mode=%s tris=%u v_win=[%u..%u) word0c=(0x%x==0x%x) pos_err=%.5f dw3=%u/%u (1lsb=%u) dw4=%u/%u (1lsb=%u) s1=%u/%uB seam_err=%u",
                 part_name.c_str(), r.submesh_idx, br.batch_idx, r.batches.size(), r.verify_mode.c_str(), br.tri_count,
                 br.v_start, br.v_start + br.batch_vcnt,
                 br.orig_word_0c, br.staged_word_0c, br.max_pos_err,
                 br.dw3_exact, br.batch_vcnt, br.dw3_within_1lsb,
                 br.dw4_exact, br.batch_vcnt, br.dw4_within_1lsb,
                 br.s1_exact_bytes, br.s1_total_bytes, br.seam_boundary_mismatches);
      } else {
        WarnBoth("[HIGHPOLY-VERIFY] part='%s' sm=%u batch=%u/%zu mode=%s tris=%u v_win=[%u..%u) word0c=(0x%x==0x%x) pos_err=NO_APLICA(ref_self=%.5f) dw3=%u/%u (1lsb=%u) dw4=%u/%u (1lsb=%u) s1=%u/%uB seam_err=%u",
                 part_name.c_str(), r.submesh_idx, br.batch_idx, r.batches.size(), r.verify_mode.c_str(), br.tri_count,
                 br.v_start, br.v_start + br.batch_vcnt,
                 br.orig_word_0c, br.staged_word_0c, br.max_pos_err,
                 br.dw3_exact, br.batch_vcnt, br.dw3_within_1lsb,
                 br.dw4_exact, br.batch_vcnt, br.dw4_within_1lsb,
                 br.s1_exact_bytes, br.s1_total_bytes, br.seam_boundary_mismatches);
      }
    }
  }
  WarnBoth("[HIGHPOLY-VERIFY] Wrote R2 single-pass batch verification JSON for part '%s' to %s", part_name.c_str(), out_path.c_str());
}

} // namespace thaw::highpoly
