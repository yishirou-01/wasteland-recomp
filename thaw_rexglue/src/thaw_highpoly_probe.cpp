#include "thaw_highpoly_probe.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include "thaw_highpoly_pipeline.h"
#define STB_IMAGE_IMPLEMENTATION
#include "thaw_custom_skaters.h"
#include "thaw_npc_registry.h"
#include "thaw_black_frame_detector.h"

REXCVAR_DEFINE_BOOL(highpoly_log_draws, false, "HIGHPOLY", "Log character draw replacement stats to console");
REXCVAR_DEFINE_BOOL(highpoly_enable, false, "HIGHPOLY", "Enable highpoly character replacement");
REXCVAR_DEFINE_STRING(highpoly_part, "shirt", "HIGHPOLY", "Target character part (shirt, socks, shorts)");
REXCVAR_DEFINE_STRING(highpoly_parts, "", "HIGHPOLY", "Comma-separated list of target character parts (e.g. shirt,shorts or shirt:2c,shorts:30k)");
REXCVAR_DEFINE_STRING(highpoly_stage, "2a", "HIGHPOLY", "Pipeline stage: 2a (vanilla clone), 2b (subdivided), 2c (authored)");
REXCVAR_DEFINE_BOOL(highpoly_color_only, false, "HIGHPOLY", "Only replace mesh in color pass, keep vanilla in shadow pass");
REXCVAR_DEFINE_BOOL(highpoly_no_table_redirect, false, "HIGHPOLY", "RETIRED (L2 destructive): triggers fatal abort if set");
REXCVAR_DEFINE_BOOL(highpoly_arena_in_guest_range, true, "HIGHPOLY", "Relocate staging arena to guest physical range 0xA0000000..0xBFFFFFFF (M0 default)");
REXCVAR_DEFINE_BOOL(highpoly_reuse_passes, true, "HIGHPOLY", "Reuse staged descriptor across color and shadow passes in same frame");
REXCVAR_DEFINE_BOOL(highpoly_static_once, true, "HIGHPOLY", "Only write static buffers (UV/IB) once per slot (or globally in R2.5 mode)");
REXCVAR_DEFINE_INT32(highpoly_slots, 4, "HIGHPOLY", "Number of slots in dynamic ring buffer (e.g. 4 or 16)");
REXCVAR_DEFINE_STRING(highpoly_arena_range, "vanilla", "HIGHPOLY", "Arena memory range: 'vanilla' (0xA0000000 physical range, M0 default)");
REXCVAR_DEFINE_BOOL(highpoly_redirect_table, true, "HIGHPOLY", "Redirect guest dynamic skinning table entry (r120)");
REXCVAR_DEFINE_INT32(highpoly_submesh_mask, -1, "HIGHPOLY", "Bitmask of submeshes to replace (-1=all, or e.g. 7 for sm0..sm2)");
REXCVAR_DEFINE_BOOL(highpoly_verify, false, "HIGHPOLY", "Single-pass opt-in R1/R2 Stream 0/1 numerical & hex verification JSON dump");
REXCVAR_DEFINE_INT32(highpoly_batch_max_tris, 21000, "HIGHPOLY", "Max triangles per draw batch (<= 21845 for 16-bit IB)");
REXCVAR_DEFINE_BOOL(highpoly_force_shared_statics, false, "HIGHPOLY", "Force R2.5 shared Stream1+IB layout across ring slots (even single-part under 24 MB)");
REXCVAR_DEFINE_BOOL(highpoly_per_slot, false, "HIGHPOLY", "Diagnostic: force PER_SLOT Stream1+IB duplication instead of R2.5 multi-part default");
REXCVAR_DEFINE_BOOL(npc_probe, false, "HIGHPOLY", "Step 1 diagnostic: log live NPC model/scene checksums, submeshes, bones, and material textures");
REXCVAR_DEFINE_BOOL(npc_enable, true, "HIGHPOLY", "Enable multi-NPC high-poly model and texture replacement from mods/npcs/manifest.json");
REXCVAR_DEFINE_BOOL(tex_override_enable, true, "HIGHPOLY", "Enable vanilla texture replacement by checksum from mods/textures/*.hptex");
REXCVAR_DEFINE_STRING(npc_tex_test, "", "HIGHPOLY", "Step 2 diagnostic: override non-player NPC stage-0 texture with .hptex file");

namespace thaw::highpoly {
uint32_t GetLastStagedSlot() {
  return g_last_staged_slot.load(std::memory_order_relaxed);
}
}  // namespace thaw::highpoly

namespace {

std::atomic<uint64_t> g_global_frame_index{0};
std::atomic<uint32_t> g_current_character_pass{0};

// R3.1 Per-character state keyed by CModelInstance* (never a global last palette).
struct CharacterInstanceState {
  uint32_t cmodel{0};
  uint32_t skel{0};
  uint32_t pal_addr{0};
  uint32_t num_bones{0};
};

std::mutex g_char_state_mutex;
std::unordered_map<uint32_t, CharacterInstanceState> g_inst_state_map;
thread_local uint32_t g_tls_current_model_inst = 0;

inline uint16_t ReadU16(const uint8_t* base, uint32_t addr) {
  uint16_t val;
  std::memcpy(&val, base + addr, sizeof(val));
  return __builtin_bswap16(val);
}

inline uint32_t ReadU32(const uint8_t* base, uint32_t addr) {
  uint32_t val;
  std::memcpy(&val, base + addr, sizeof(val));
  return __builtin_bswap32(val);
}

inline float ReadF32(const uint8_t* base, uint32_t addr) {
  uint32_t u = ReadU32(base, addr);
  float f;
  std::memcpy(&f, &u, sizeof(f));
  return f;
}

inline bool GuestRangeReadable(uint32_t address, uint32_t size) {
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

// R3.1 Exact Player 0 Identity & Ownership Resolution (verified in sub_8213B8C0, sub_820B5078, sub_82191388)
inline uint32_t LookupComponentByCrc(const uint8_t* base, uint32_t obj, uint32_t target_crc) {
  if (!obj || !GuestRangeReadable(obj, 312)) return 0;
  const uint32_t tbl = ReadU32(base, obj + 96);
  if (tbl != 0) {
    const uint32_t count = ReadU32(base, obj + 100);
    if (count == 0 || count > 512 || !GuestRangeReadable(tbl, count * 8)) return 0;
    uint32_t lo = 0;
    uint32_t hi = count;
    while (lo < hi) {
      const uint32_t mid = (hi + lo) >> 1;
      const uint32_t key = ReadU32(base, tbl + mid * 8);
      if (target_crc < key) {
        if (hi == mid) break;
        hi = mid;
      } else if (target_crc > key) {
        if (lo == mid) break;
        lo = mid;
      } else {
        return ReadU32(base, tbl + mid * 8 + 4);
      }
    }
    return 0;
  }
  uint32_t cur = ReadU32(base, obj + 304);
  for (int guard = 0; guard < 128 && cur && GuestRangeReadable(cur, 20); ++guard) {
    if (ReadU32(base, cur + 4) == target_crc) return cur;
    cur = ReadU32(base, cur + 16);
  }
  return 0;
}

inline bool ResolvePlayer0Ownership(const uint8_t* base,
                                    uint32_t& out_skater0,
                                    uint32_t& out_cmodel,
                                    uint32_t& out_skel) {
  out_skater0 = 0;
  out_cmodel = 0;
  out_skel = 0;
  constexpr uint32_t kSkaterManagerGlobal = 0x825613B4u; // sub_8213B8C0 singleton (-2108293120 + 5044)
  constexpr uint32_t kModelComponentCrc   = 0x286A8D26u; // CRC32("model")
  if (!GuestRangeReadable(kSkaterManagerGlobal, 4)) return false;
  const uint32_t mgr = ReadU32(base, kSkaterManagerGlobal);
  if (!mgr || !GuestRangeReadable(mgr + 516, 4)) return false;
  const uint32_t head = ReadU32(base, mgr + 516);
  if (!head || !GuestRangeReadable(head, 16)) return false;
  const uint32_t skater0 = ReadU32(base, head + 4);
  if (!skater0 || skater0 == 0xFFFFFFFFu) return false;
  out_skater0 = skater0;
  const uint32_t model_comp = LookupComponentByCrc(base, skater0, kModelComponentCrc);
  if (!model_comp || !GuestRangeReadable(model_comp + 528, 4)) return false;
  out_cmodel = ReadU32(base, model_comp + 528);
  if (!out_cmodel || !GuestRangeReadable(out_cmodel + 64, 4)) return false;
  out_skel = ReadU32(base, out_cmodel + 64);
  return true;
}

// Engine skinning (sub_821B09F8, sub_821B2468, sub_82191E60) stores pal_addr at *(CModelInstance* + 80)
// and bone_count at *(CModelInstance* + 84).
inline uint32_t ReadPaletteFromModelInstance(const uint8_t* base,
                                             uint32_t inst,
                                             uint32_t& out_num_bones) {
  out_num_bones = 0;
  if (!inst || !GuestRangeReadable(inst, 100)) return 0;
  const uint32_t pal = ReadU32(base, inst + 80);
  const uint32_t num_bones = ReadU32(base, inst + 84);
  if (!pal || num_bones == 0 || num_bones > 64) return 0;
  if (!GuestRangeReadable(pal, num_bones * 64u)) return 0;
  out_num_bones = num_bones;
  return pal;
}

inline void RecordInstancePaletteState(const uint8_t* base, uint32_t inst) {
  uint32_t num_bones = 0;
  const uint32_t pal = ReadPaletteFromModelInstance(base, inst, num_bones);
  if (!pal) return;
  const uint32_t cmodel = ReadU32(base, inst + 96);
  const uint32_t sscene = ReadU32(base, inst + 100);
  const uint32_t skel = (cmodel && GuestRangeReadable(cmodel + 64, 4)) ? ReadU32(base, cmodel + 64) : 0;
  thaw::npc::Registry().RecordLiveSSceneState(sscene, cmodel, pal, num_bones);
  std::lock_guard<std::mutex> lk(g_char_state_mutex);
  g_inst_state_map[inst] = CharacterInstanceState{cmodel, skel, pal, num_bones};
}

inline uint32_t ResolveInstancePalette(const uint8_t* base,
                                       uint32_t inst,
                                       uint32_t inst_cmodel,
                                       uint32_t inst_skel,
                                       uint32_t& out_num_bones) {
  const uint32_t live_pal = ReadPaletteFromModelInstance(base, inst, out_num_bones);
  if (live_pal) {
    std::lock_guard<std::mutex> lk(g_char_state_mutex);
    g_inst_state_map[inst] = CharacterInstanceState{inst_cmodel, inst_skel, live_pal, out_num_bones};
    return live_pal;
  }
  std::lock_guard<std::mutex> lk(g_char_state_mutex);
  auto it = g_inst_state_map.find(inst);
  if (it != g_inst_state_map.end() &&
      it->second.cmodel == inst_cmodel &&
      it->second.skel == inst_skel &&
      it->second.pal_addr &&
      it->second.num_bones > 0 &&
      it->second.num_bones <= 64 &&
      GuestRangeReadable(it->second.pal_addr, it->second.num_bones * 64u)) {
    out_num_bones = it->second.num_bones;
    return it->second.pal_addr;
  }
  out_num_bones = 0;
  return 0;
}

}  // namespace

thread_local bool g_in_character_mesh = false;

extern "C" {
void __imp__sub_821B50F0(PPCContext& ctx, uint8_t* base);
void __imp__sub_821B5488(PPCContext& ctx, uint8_t* base);
void __imp__sub_8215A230(PPCContext& ctx, uint8_t* base);
void __imp__sub_821B3030(PPCContext& ctx, uint8_t* base);
void __imp__sub_821B1FB8(PPCContext& ctx, uint8_t* base);
void __imp__sub_821B2468(PPCContext& ctx, uint8_t* base);
void __imp__sub_8216B6B8(PPCContext& ctx, uint8_t* base);
void __imp__sub_821B4480(PPCContext& ctx, uint8_t* base);
void __imp__sub_821B39F8(PPCContext& ctx, uint8_t* base);
void __imp__sub_82245BA8(PPCContext& ctx, uint8_t* base);
void __imp__sub_822337D8(PPCContext& ctx, uint8_t* base);
void __imp__sub_822245F8(PPCContext& ctx, uint8_t* base);
void sub_822EA190(PPCContext& ctx, uint8_t* base);
void sub_822EEAE0(PPCContext& ctx, uint8_t* base);
void sub_822E2428(PPCContext& ctx, uint8_t* base);
}

namespace {

struct NpcProbeSkinInfo {
  std::string filename;
  uint32_t cscene{0};
  uint32_t key16{0};
  uint32_t key20{0};
  uint32_t tex_dict{0};
  uint32_t sscene{0};
};

std::mutex g_npc_probe_mutex;
std::unordered_map<uint32_t, NpcProbeSkinInfo> g_npc_probe_sscene_map;
std::unordered_set<uint64_t> g_npc_probe_insts;
std::unordered_set<uint64_t> g_npc_probe_chunks;
std::unordered_set<uint64_t> g_npc_probe_mats;

inline std::string ReadGuestCStr(const uint8_t* base, uint32_t addr, size_t max_len = 160) {
  if (!addr || !GuestRangeReadable(addr, 1)) return "";
  std::string out;
  out.reserve(64);
  for (size_t i = 0; i < max_len; ++i) {
    if (!GuestRangeReadable(addr + static_cast<uint32_t>(i), 1)) break;
    const char c = static_cast<char>(base[addr + i]);
    if (c == '\0') break;
    out.push_back((c >= 32 && c < 127) ? c : '?');
  }
  return out;
}

inline NpcProbeSkinInfo LookupProbeSkinBySScene(uint32_t sscene) {
  std::lock_guard<std::mutex> lk(g_npc_probe_mutex);
  auto it = g_npc_probe_sscene_map.find(sscene);
  if (it != g_npc_probe_sscene_map.end()) return it->second;
  return {};
}

}  // namespace

// Step 1/2/3 universal CScene::Load tracker across Peds, Skaters, Cutscenes
extern "C" void sub_8216B6B8(PPCContext& ctx, uint8_t* base) {
  const std::string& tex_test_path = REXCVAR_GET(npc_tex_test);
  const bool track_skins = REXCVAR_GET(npc_enable) || REXCVAR_GET(npc_probe) || !tex_test_path.empty();
  if (!track_skins) {
    __imp__sub_8216B6B8(ctx, base);
    return;
  }
  const uint32_t cscene = ctx.r3.u32;
  const std::string filename = ReadGuestCStr(base, ctx.r4.u32);
  __imp__sub_8216B6B8(ctx, base);
  if (!cscene || !GuestRangeReadable(cscene, 168)) return;
  const uint32_t key16 = ReadU32(base, cscene + 16);
  const uint32_t key20 = ReadU32(base, cscene + 20);
  const uint32_t tex_dict = ReadU32(base, cscene + 24);
  const uint32_t sscene = ReadU32(base, cscene + 160);
  if (sscene) {
    thaw::npc::Registry().RegisterLoadedSkin(base, filename, key16, cscene, tex_dict, sscene);
    thaw::custom_skaters::Manager().RegisterSkinInfo(sscene, filename, key16);
    if (REXCVAR_GET(npc_probe)) {
      std::lock_guard<std::mutex> lk(g_npc_probe_mutex);
      if (g_npc_probe_sscene_map.size() < 2048) {
        const bool inserted = g_npc_probe_sscene_map.emplace(
            sscene, NpcProbeSkinInfo{filename, cscene, key16, key20, tex_dict, sscene}).second;
        if (inserted && g_npc_probe_sscene_map.size() <= 400) {
          thaw::highpoly::WarnBoth(
              "[NPC-PROBE-SKIN] file='%s' key16=0x%08x key20=0x%08x cscene=0x%08x texdict=0x%08x sscene=0x%08x",
              filename.c_str(), key16, key20, cscene, tex_dict, sscene);
        }
      }
    }
  }
}

// Hook CPlayerProfileManager::GetSkaterProfile(this [r3], uint32_t name_crc [r4])
// Passthrough: live sync is now read directly from CPlayerProfileManager::mp_current_profile[0].
extern "C" void sub_822245F8(PPCContext& ctx, uint8_t* base) {
  __imp__sub_822245F8(ctx, base);
}

// Hook CPlayerProfile::SetProfile(CPlayerProfile* this [r3], CStruct* pMasterSkaterStruct [r4])
// Called every time ANY skater is selected in Select Skater or loaded into a level.
extern "C" void sub_822337D8(PPCContext& ctx, uint8_t* base) {
  const uint32_t p_struct = ctx.r4.u32;
  if (p_struct && GuestRangeReadable(p_struct, 8)) {
    uint32_t comp = ReadU32(base, p_struct + 4u);
    for (int guard = 0; guard < 64 && comp && GuestRangeReadable(comp, 16); ++guard) {
      const uint32_t key = ReadU32(base, comp + 4u);
      const uint32_t val = ReadU32(base, comp + 8u);
      if (key == 0xA1DC81F9u && val != 0u) {
        thaw::custom_skaters::Manager().OnGameSelectSkater(val);
        break;
      }
      comp = ReadU32(base, comp + 12u);
    }
  }
  __imp__sub_822337D8(ctx, base);
}

// Hook ScriptSelectCurrentSkater(CStruct* pParams, CScript* pScript)
// Pure read-only CStruct walk (zero guest calls / zero stack mutation) to sync
// native Select Skater portrait bar selections with independent reTHAWed custom skaters.
extern "C" void sub_82245BA8(PPCContext& ctx, uint8_t* base) {
  const uint32_t p_params = ctx.r3.u32;
  static std::atomic<uint32_t> s_sel_logs{0};
  if (p_params && GuestRangeReadable(p_params, 8)) {
    uint32_t comp = ReadU32(base, p_params + 4u);
    for (int guard = 0; guard < 64 && comp && GuestRangeReadable(comp, 16); ++guard) {
      const uint8_t type = (*(base + comp + 1u)) & 0x7Fu;
      const uint32_t key = ReadU32(base, comp + 4u);
      const uint32_t val = ReadU32(base, comp + 8u);
      if (s_sel_logs.load(std::memory_order_relaxed) < 40u) {
        s_sel_logs.fetch_add(1u, std::memory_order_relaxed);
        REXLOG_CAT_WARN(::rex::log::core(),
                        "[CUSTOM-SKATER-PARAM] sub_82245BA8 comp#{} type={} key={:#010x} val={:#010x}",
                        guard, type, key, val);
      }
      if (key == 0xA1DC81F9u && val != 0u) {
        thaw::custom_skaters::Manager().OnGameSelectSkater(val);
        break;
      }
      comp = ReadU32(base, comp + 12u);
    }
  }
  __imp__sub_82245BA8(ctx, base);
}

// Universal sMaterial::GetTexture(smat, pass_idx, tex_dict) -> sTexture*
// Called by BOTH legacy (sub_821B4480) and Xbox 360 Xenon HD (sub_821B3BB8) material binders!
extern "C" void sub_821B39F8(PPCContext& ctx, uint8_t* base) {
  const bool has_tex_overrides =
      REXCVAR_GET(tex_override_enable) && thaw::npc::TexOverrides().HasOverrides();
  if (!has_tex_overrides) {
    __imp__sub_821B39F8(ctx, base);
    return;
  }
  const uint32_t smat = ctx.r3.u32;
  const uint32_t pass_idx = ctx.r4.u32;
  __imp__sub_821B39F8(ctx, base);

  const uint32_t orig_stex = ctx.r3.u32;
  if (!orig_stex || !smat || pass_idx >= 6) return;

  // Check candidate checksum locations:
  //   1. smat + 88 + pass_idx * 4 (m_texture_checksums[0..5] in sMaterial)
  //   2. orig_stex + 0 and orig_stex + 4 (sTexture checksum header)
  uint32_t matched_csum = 0;
  uint32_t custom_d3d_tex = 0;
  if (GuestRangeReadable(smat + 88u + pass_idx * 4u, 4)) {
    const uint32_t c = ReadU32(base, smat + 88u + pass_idx * 4u);
    custom_d3d_tex = thaw::npc::TexOverrides().LookupGuestTex(c);
    if (custom_d3d_tex) matched_csum = c;
  }
  if (!custom_d3d_tex && GuestRangeReadable(orig_stex, 24)) {
    const uint32_t c0 = ReadU32(base, orig_stex + 0u);
    custom_d3d_tex = thaw::npc::TexOverrides().LookupGuestTex(c0);
    if (custom_d3d_tex) {
      matched_csum = c0;
    } else {
      const uint32_t c4 = ReadU32(base, orig_stex + 4u);
      custom_d3d_tex = thaw::npc::TexOverrides().LookupGuestTex(c4);
      if (custom_d3d_tex) {
        matched_csum = c4;
      } else {
        // Per-board HD override tag ("HDBD" + board_csum):
        // Check both D3DTexture dw[11..12] and unused macro-tile padding @ payload+0x80 for 64x128 boards
        const uint32_t orig_d3d = ReadU32(base, orig_stex + 20u);
        if (orig_d3d && GuestRangeReadable(orig_d3d + 20u, 32u)) {
          uint32_t bcsum = 0;
          if (ReadU32(base, orig_d3d + 44u) == 0x48444244u) {
            bcsum = ReadU32(base, orig_d3d + 48u);
          } else {
            const uint32_t dw1 = ReadU32(base, orig_d3d + 20u);
            const uint32_t dw2 = ReadU32(base, orig_d3d + 24u);
            const uint32_t tw = (dw2 & 0x1FFFu) + 1u;
            const uint32_t th = ((dw2 >> 13) & 0x1FFFu) + 1u;
            const uint32_t tex_base = dw1 & ~0xFFFu;
            if (tw == 64u && th == 128u && tex_base &&
                GuestRangeReadable(tex_base + 0x80u, 8u) &&
                ReadU32(base, tex_base + 0x80u) == 0x48444244u) {
              bcsum = ReadU32(base, tex_base + 0x84u);
            }
          }
          if (bcsum) {
            custom_d3d_tex = thaw::npc::TexOverrides().LookupGuestTex(bcsum);
            if (custom_d3d_tex) matched_csum = bcsum;
          }
        }
      }
    }
  }
  if (!custom_d3d_tex) return;

  // Use a non-destructive 64-byte proxy sTexture located at custom_d3d_tex + 256
  // (inside the zeroed 4 KiB header page allocated by UploadHptexToGuest).
  // Original sTexture is untouched so level unload / D3D Release stays 100% safe.
  const uint32_t proxy_stex = custom_d3d_tex + 256u;
  if (GuestRangeReadable(orig_stex, 64)) {
    std::memcpy(base + proxy_stex, base + orig_stex, 64);
  }
  thaw::highpoly::WriteU32(base, proxy_stex + 20u, custom_d3d_tex);
  ctx.r3.u32 = proxy_stex;

  static std::mutex s_log_mtx;
  static std::unordered_set<uint32_t> s_logged_csums;
  {
    std::lock_guard<std::mutex> lk(s_log_mtx);
    if (s_logged_csums.insert(matched_csum).second) {
      thaw::highpoly::WarnBoth(
          "[TEX-OVERRIDE] Active on pass=%u csum=0x%08x (orig_sTex=0x%08x -> proxy=0x%08x, d3d=0x%08x)",
          pass_idx, matched_csum, orig_stex, proxy_stex, custom_d3d_tex);
    }
  }
}

// Called from D3DDevice_SetTexture hook (sub_822EA190 in thaw_d3d_hooks.cpp):
// Upgrades any 2D HUD sprite or board texture tagged with ("HDBD", csum) in dw[11..12]
// to its full HD .hptex in mods/textures/0x<csum>.hptex at runtime (preserving exact 2D layout!).
extern "C" uint32_t Thaw_ResolveHdTextureOverride(uint32_t d3d_tex, const uint8_t* base) {
  if (d3d_tex && base && REXCVAR_GET(tex_override_enable) && thaw::npc::TexOverrides().HasOverrides() &&
      GuestRangeReadable(d3d_tex + 44u, 8u) &&
      ReadU32(base, d3d_tex + 44u) == 0x48444244u) {
    const uint32_t hd_csum = ReadU32(base, d3d_tex + 48u);
    if (hd_csum) {
      const uint32_t hd_d3d = thaw::npc::TexOverrides().LookupGuestTex(hd_csum);
      if (hd_d3d) {
        static std::mutex s_hud_log_mtx;
        static std::unordered_set<uint32_t> s_hud_logged;
        std::lock_guard<std::mutex> lk(s_hud_log_mtx);
        if (s_hud_logged.insert(hd_csum).second) {
          thaw::highpoly::WarnBoth(
              "[HUD-HD-OVERRIDE] Upgraded 2D/HUD texture 0x%08x -> HD d3d=0x%08x",
              hd_csum, hd_d3d);
        }
        return hd_d3d;
      }
    }
  }
  return d3d_tex;
}

// Step 1/2 Material + Texture bind before sub_821B50F0
extern "C" void sub_821B4480(PPCContext& ctx, uint8_t* base) {
  const std::string& tex_test_path = REXCVAR_GET(npc_tex_test);
  const bool probe = REXCVAR_GET(npc_probe);
  if (!probe && tex_test_path.empty()) {
    __imp__sub_821B4480(ctx, base);
    return;
  }
  const uint32_t smat = ctx.r3.u32;
  const uint32_t pass_flags = ctx.r4.u32;
  const uint32_t cur_inst = g_tls_current_model_inst;
  __imp__sub_821B4480(ctx, base);
  if (!cur_inst || !smat || !GuestRangeReadable(smat, 256)) return;
  uint32_t pal_bones = 0;
  ReadPaletteFromModelInstance(base, cur_inst, pal_bones);
  if (pal_bones == 0) return;

  const uint32_t inst_cmodel = GuestRangeReadable(cur_inst + 100, 4) ? ReadU32(base, cur_inst + 96) : 0;
  const uint32_t inst_sscene = GuestRangeReadable(cur_inst + 104, 4) ? ReadU32(base, cur_inst + 100) : 0;
  uint32_t p0 = 0, p_cm = 0, p_sk = 0;
  const bool is_p0 = ResolvePlayer0Ownership(base, p0, p_cm, p_sk) && p_cm && (inst_cmodel == p_cm);

  // Step 2: custom texture injection on non-player animated NPCs (non-shadow pass)
  if (!tex_test_path.empty() && !is_p0 && g_current_character_pass.load(std::memory_order_relaxed) != 2) {
    const uint32_t shadow_byte = GuestRangeReadable(0x825D7388, 4) ? (ReadU32(base, 0x825D7388) & 1u) : 0u;
    if (shadow_byte == 0u) {
      const uint32_t custom_tex = thaw::npc::Registry().EnsureStep2TestTex(tex_test_path);
      const uint32_t d3d_dev = GuestRangeReadable(0x825D5D20, 4) ? ReadU32(base, 0x825D5D20) : 0u;
      if (custom_tex && d3d_dev) {
        const uint64_t saved_r3 = ctx.r3.u64, saved_r4 = ctx.r4.u64, saved_r5 = ctx.r5.u64, saved_lr = ctx.lr;
        ctx.r3.u64 = d3d_dev;
        ctx.r4.u64 = 0;
        ctx.r5.u64 = custom_tex;
        sub_822EA190(ctx, base);
        ctx.r3.u64 = saved_r3;
        ctx.r4.u64 = saved_r4;
        ctx.r5.u64 = saved_r5;
        ctx.lr = saved_lr;
        thaw::highpoly::WriteU32(base, 0x825D732Cu, custom_tex);
        static std::atomic<bool> s_logged_tex_bind{false};
        if (!s_logged_tex_bind.exchange(true)) {
          thaw::highpoly::WarnBoth("[NPC-TEX-STEP2] Applied custom D3DBaseTexture=0x%08x onto NPC sscene=0x%08x smat=0x%08x",
                                   custom_tex, inst_sscene, smat);
        }
      }
    }
  }

  if (!probe) return;
  const auto skin = LookupProbeSkinBySScene(inst_sscene);

  const uint32_t slot0_tex = GuestRangeReadable(0x825D732C, 4) ? ReadU32(base, 0x825D732C) : 0;
  const uint32_t slot1_tex = GuestRangeReadable(0x825DA708, 4) ? ReadU32(base, 0x825DA708) : 0;
  const uint32_t slot2_tex = GuestRangeReadable(0x825DA718, 4) ? ReadU32(base, 0x825DA718) : 0;
  const uint64_t mkey = (static_cast<uint64_t>(smat) << 32) | slot0_tex;
  std::lock_guard<std::mutex> lk(g_npc_probe_mutex);
  if (g_npc_probe_mats.insert(mkey).second && g_npc_probe_mats.size() <= 200) {
    const uint32_t m0 = ReadU32(base, smat + 0);
    const uint32_t m8 = ReadU32(base, smat + 8);
    const uint32_t m56 = ReadU32(base, smat + 56);
    const uint32_t m64 = ReadU32(base, smat + 64);
    const uint32_t m88 = ReadU32(base, smat + 88);
    const uint32_t m92 = ReadU32(base, smat + 92);
    const uint32_t m96 = ReadU32(base, smat + 96);
    uint32_t w[13] = {};
    if (slot0_tex && GuestRangeReadable(slot0_tex, 52)) {
      for (int i = 0; i < 13; ++i) w[i] = ReadU32(base, slot0_tex + i * 4);
    }
    thaw::highpoly::WarnBoth(
        "[NPC-PROBE-MAT] p0=%d file='%s' key16=0x%08x smat=0x%08x pf=0x%x csum=0x%08x passes=%u texdict=0x%08x flags=0x%08x tex_csum=[0x%08x,0x%08x,0x%08x] | d3d_tex0=0x%08x (w0..12=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x) aux=(0x%08x,0x%08x)",
        is_p0 ? 1 : 0, skin.filename.c_str(), skin.key16, smat, pass_flags, m0, m8, m56, m64, m88, m92, m96,
        slot0_tex, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], slot1_tex, slot2_tex);
  }
}

// Direct hook on sub_821B1FB8 (Pass 1 CModelInstance traversal & bone update)
extern "C" void sub_821B1FB8(PPCContext& ctx, uint8_t* base) {
  const uint32_t inst = ctx.r3.u32;
  const uint32_t prev_inst = g_tls_current_model_inst;
  g_tls_current_model_inst = inst;
  __imp__sub_821B1FB8(ctx, base);
  RecordInstancePaletteState(base, inst);
  g_tls_current_model_inst = prev_inst;
}

// Direct hook on sub_821B2468 (Pass 1 Color & Pass 2 Shadow CModelInstance draw)
extern "C" void sub_821B2468(PPCContext& ctx, uint8_t* base) {
  const uint32_t inst = ctx.r3.u32;
  const uint32_t prev_inst = g_tls_current_model_inst;
  g_tls_current_model_inst = inst;
  if (REXCVAR_GET(npc_probe) && inst && GuestRangeReadable(inst, 120)) {
    const uint32_t inst_cmodel = ReadU32(base, inst + 96);
    const uint32_t inst_sscene = ReadU32(base, inst + 100);
    uint32_t pal_bones = 0;
    const uint32_t pal = ReadPaletteFromModelInstance(base, inst, pal_bones);
    if (pal_bones > 0 && inst_sscene && GuestRangeReadable(inst_sscene, 120)) {
      uint32_t p0 = 0, p_cm = 0, p_sk = 0;
      const bool p_ok = ResolvePlayer0Ownership(base, p0, p_cm, p_sk);
      const bool is_p0 = p_ok && p_cm && (inst_cmodel == p_cm);
      const uint32_t num_meshes = ReadU32(base, inst_sscene + 32);
      const uint32_t opaq = ReadU32(base, inst_sscene + 44);
      const uint32_t cm_192 = (inst_cmodel && GuestRangeReadable(inst_cmodel + 220, 4)) ? ReadU32(base, inst_cmodel + 192) : 0;
      const uint32_t cm_212 = (inst_cmodel && GuestRangeReadable(inst_cmodel + 220, 4)) ? ReadU32(base, inst_cmodel + 212) : 0;
      const auto skin = LookupProbeSkinBySScene(inst_sscene);
      const uint64_t ikey = (static_cast<uint64_t>(inst) << 32) | inst_sscene;
      std::lock_guard<std::mutex> lk(g_npc_probe_mutex);
      if (g_npc_probe_insts.insert(ikey).second && g_npc_probe_insts.size() <= 300) {
        thaw::highpoly::WarnBoth(
            "[NPC-PROBE-INST] p0=%d (p_ok=%d p_cm=0x%08x) pass=%u inst=0x%08x cmodel=0x%08x (cm192=0x%08x cm212=0x%08x) sscene=0x%08x key16=0x%08x key20=0x%08x file='%s' num_meshes=%u opaq=%u pal=0x%08x bones=%u",
            is_p0 ? 1 : 0, p_ok ? 1 : 0, p_cm,
            g_current_character_pass.load(std::memory_order_relaxed),
            inst, inst_cmodel, cm_192, cm_212, inst_sscene, skin.key16, skin.key20, skin.filename.c_str(),
            num_meshes, opaq, pal, pal_bones);
      }
    }
  }
  RecordInstancePaletteState(base, inst);
  __imp__sub_821B2468(ctx, base);
  g_tls_current_model_inst = prev_inst;
}

// Direct hook on sub_8215A230 (Skeleton Transform Update): captures per-character palette pointer when active under CModelInstance.
extern "C" void sub_8215A230(PPCContext& ctx, uint8_t* base) {
  const uint32_t inst = g_tls_current_model_inst;
  __imp__sub_8215A230(ctx, base);
  if (inst) {
    RecordInstancePaletteState(base, inst);
  }
}

// Hook sub_821B3030 (Character render pass controller: r3=1 Color, r3=2 Shadow)
extern "C" void sub_821B3030(PPCContext& ctx, uint8_t* base) {
  uint32_t prev_pass = g_current_character_pass.exchange(ctx.r3.u32, std::memory_order_relaxed);
  __imp__sub_821B3030(ctx, base);
  g_current_character_pass.store(prev_pass, std::memory_order_relaxed);
}

namespace {

void WriteGuestVSConstant4(PPCContext& ctx,
                           uint8_t* base,
                           uint32_t d3d_dev,
                           uint32_t reg,
                           uint32_t w0,
                           uint32_t w1,
                           uint32_t w2,
                           uint32_t w3) {
  if (!d3d_dev || !ctx.r1.u32) return;
  const uint64_t saved_r1 = ctx.r1.u64;
  const uint64_t saved_r3 = ctx.r3.u64;
  const uint64_t saved_r4 = ctx.r4.u64;
  const uint64_t saved_r5 = ctx.r5.u64;
  const uint64_t saved_r6 = ctx.r6.u64;
  const uint64_t saved_r7 = ctx.r7.u64;
  const uint64_t saved_r8 = ctx.r8.u64;
  const uint64_t saved_lr = ctx.lr;

  const uint32_t scratch_sp = (ctx.r1.u32 - 64u) & ~15u;
  const uint32_t out1_addr = scratch_sp + 48u;
  const uint32_t out2_addr = scratch_sp + 52u;
  if (!GuestRangeReadable(out1_addr, 8)) return;

  thaw::highpoly::WriteU32(base, out1_addr, 0u);
  thaw::highpoly::WriteU32(base, out2_addr, 0u);

  ctx.r1.u64 = scratch_sp;
  ctx.r3.u64 = d3d_dev;
  ctx.r4.u64 = 0u;  // VS float constants (0x4000)
  ctx.r5.u64 = reg;
  ctx.r6.u64 = out1_addr;
  ctx.r7.u64 = out2_addr;
  ctx.r8.u64 = 1u;  // 1 float4 vector (16 bytes)
  sub_822E2428(ctx, base);

  const uint32_t p1 = ReadU32(base, out1_addr);
  const uint32_t p2 = ReadU32(base, out2_addr);
  if (p1 && GuestRangeReadable(p1, 16)) {
    thaw::highpoly::WriteU32(base, p1 + 0, w0);
    thaw::highpoly::WriteU32(base, p1 + 4, w1);
    thaw::highpoly::WriteU32(base, p1 + 8, w2);
    thaw::highpoly::WriteU32(base, p1 + 12, w3);
  }
  if (p2 && GuestRangeReadable(p2, 16)) {
    thaw::highpoly::WriteU32(base, p2 + 0, w0);
    thaw::highpoly::WriteU32(base, p2 + 4, w1);
    thaw::highpoly::WriteU32(base, p2 + 8, w2);
    thaw::highpoly::WriteU32(base, p2 + 12, w3);
  }

  ctx.r1.u64 = saved_r1;
  ctx.r3.u64 = saved_r3;
  ctx.r4.u64 = saved_r4;
  ctx.r5.u64 = saved_r5;
  ctx.r6.u64 = saved_r6;
  ctx.r7.u64 = saved_r7;
  ctx.r8.u64 = saved_r8;
  ctx.lr = saved_lr;
}

bool TryDispatchCustomSkaterDraw(PPCContext& ctx,
                                 uint8_t* base,
                                 uint32_t chunk_ptr,
                                 uint32_t inst_sscene,
                                 uint32_t pal_addr,
                                 uint32_t pal_bones,
                                 uint64_t current_frame,
                                 bool is_world_pass) {
  uint32_t native_token = 0;
  if (!thaw::custom_skaters::Manager().TryPreparePlayer0Draw(
          chunk_ptr, inst_sscene, pal_addr, pal_bones, current_frame, base, native_token)) {
    return false;
  }
  if (native_token != 0u) {
    const uint32_t d3d_dev =
        GuestRangeReadable(0x825D5D20, 4) ? ReadU32(base, 0x825D5D20) : 0u;
    if (d3d_dev != 0u) {
      const uint64_t saved_lr = ctx.lr;
      WriteGuestVSConstant4(ctx, base, d3d_dev,
                            rex::graphics::kNativeSkinnedDrawConstantReg,
                            rex::graphics::kNativeSkinnedDrawMagic,
                            native_token, 0u, 0u);
      ctx.r3.u64 = chunk_ptr;
      ctx.lr = saved_lr;
      if (is_world_pass) {
        __imp__sub_821B5488(ctx, base);
      } else {
        __imp__sub_821B50F0(ctx, base);
      }
      WriteGuestVSConstant4(ctx, base, d3d_dev,
                            rex::graphics::kNativeSkinnedDrawConstantReg,
                            0u, 0u, 0u, 0u);
      ctx.r3.u64 = chunk_ptr;
      ctx.lr = saved_lr;
    }
  }
  return true;
}

bool DispatchNpcDrawGroups(PPCContext& ctx,
                           uint8_t* base,
                           uint32_t chunk_ptr,
                           uint32_t inst_sscene,
                           uint32_t inst_cmodel,
                           uint32_t pal_addr,
                           uint32_t pal_bones,
                           uint64_t current_frame,
                           bool is_world_pass) {
  // Phase 1: Try native 64-bit Vulkan GPU skinning channel first.
  uint32_t native_token = 0;
  if (thaw::npc::Registry().PrepareNativeNpcDraw(
          chunk_ptr, inst_cmodel, inst_sscene, pal_addr, pal_bones,
          current_frame, base, native_token)) {
    if (native_token != 0u) {
      const uint32_t d3d_dev =
          GuestRangeReadable(0x825D5D20, 4) ? ReadU32(base, 0x825D5D20) : 0u;
      if (d3d_dev != 0u) {
        const uint64_t saved_lr = ctx.lr;
        WriteGuestVSConstant4(ctx, base, d3d_dev,
                              rex::graphics::kNativeSkinnedDrawConstantReg,
                              rex::graphics::kNativeSkinnedDrawMagic,
                              native_token, 0u, 0u);
        ctx.r3.u64 = chunk_ptr;
        ctx.lr = saved_lr;
        if (is_world_pass) {
          __imp__sub_821B5488(ctx, base);
        } else {
          __imp__sub_821B50F0(ctx, base);
        }
        WriteGuestVSConstant4(ctx, base, d3d_dev,
                              rex::graphics::kNativeSkinnedDrawConstantReg,
                              0u, 0u, 0u, 0u);
        ctx.r3.u64 = chunk_ptr;
        ctx.lr = saved_lr;
      }
    }
    return true;
  }

  std::vector<thaw::npc::NpcSubmeshDraw> npc_groups;
  if (!thaw::npc::Registry().PrepareNpcDraw(chunk_ptr, inst_cmodel, inst_sscene,
                                            pal_addr, pal_bones, current_frame, base, npc_groups)) {
    return false;
  }
  const uint64_t saved_lr = ctx.lr;
  const uint32_t d7388 = GuestRangeReadable(0x825D7388, 4) ? ReadU32(base, 0x825D7388) : 0u;
  // 0x825D7388 & 1 is the exact bit sub_821B4480/sub_821B3BB8 checks to skip texture binds in shadow/depth pass.
  const bool is_color_pass = ((d7388 & 1u) == 0u);
  const uint32_t d3d_dev = GuestRangeReadable(0x825D5D20, 4) ? ReadU32(base, 0x825D5D20) : 0u;
  const uint32_t r9 = GuestRangeReadable(0x825D41FC, 4) ? ReadU32(base, 0x825D41FC) : 0u;

  for (const auto& grp : npc_groups) {
    if (is_color_pass && grp.tex_obj != 0 && d3d_dev != 0) {
      const uint32_t cur_tex = GuestRangeReadable(0x825D732C, 4) ? ReadU32(base, 0x825D732C) : 0u;
      if (cur_tex != grp.tex_obj) {
        ctx.r3.u64 = d3d_dev;
        ctx.r4.u64 = 0;
        ctx.r5.u64 = grp.tex_obj;
        sub_822EA190(ctx, base);
        thaw::highpoly::WriteU32(base, 0x825D732Cu, grp.tex_obj);
      }
    }
    for (size_t bi = 0; bi < grp.batch_descs.size(); ++bi) {
      if (r9 == 0 && d3d_dev != 0 && bi < grp.vb1_structs.size() && grp.vb1_structs[bi] != 0) {
        ctx.r3.u64 = d3d_dev;
        ctx.r4.u64 = 1;
        ctx.r5.u64 = grp.vb1_structs[bi];
        ctx.r6.u64 = 0;
        ctx.r7.u64 = grp.s1;
        sub_822EEAE0(ctx, base);
      }
      ctx.r3.u64 = grp.batch_descs[bi];
      ctx.lr = saved_lr;
      if (is_world_pass) {
        __imp__sub_821B5488(ctx, base);
      } else {
        __imp__sub_821B50F0(ctx, base);
      }
    }
  }
  ctx.r3.u64 = chunk_ptr;
  ctx.lr = saved_lr;
  return true;
}

// Phase 1: Native 64-bit Vulkan GPU skinning for Player 0 high-poly parts.
// Activates automatically for HPM4 parts, parts with sidecar PNG/DDS textures,
// or whenever THAW_PLAYER_NATIVE_GPU=1 is set.
bool TryDispatchPlayerNativeGpuDraw(PPCContext& ctx,
                                    uint8_t* base,
                                    thaw::highpoly::HpModel& model,
                                    int sm_idx,
                                    uint32_t chunk_ptr,
                                    uint32_t pal_addr,
                                    uint32_t pal_bones,
                                    uint64_t current_frame) {
  if (!thaw::npc::ShouldUseNativeGpuSkinning()) return false;
  if (const char* env = std::getenv("THAW_PLAYER_NATIVE_GPU")) {
    if (std::strcmp(env, "0") == 0 || std::strcmp(env, "false") == 0) return false;
  }
  auto* native = ThawGetNativeRenderer();
  if (!native || !native->SupportsNativeSkinnedMesh()) return false;
  if (sm_idx < 0 || sm_idx >= static_cast<int>(model.submeshes.size())) return false;

  auto& sm = model.submeshes[sm_idx];
  if (!sm.native_registration_attempted) {
    sm.native_registration_attempted = true;
    const bool force_native = []() {
      const char* e = std::getenv("THAW_PLAYER_NATIVE_GPU");
      return e && *e && std::strcmp(e, "0") != 0 && std::strcmp(e, "false") != 0;
    }();
    std::filesystem::path src_p(model.source_path);
    const std::filesystem::path dir = src_p.parent_path();
    const std::string stem = src_p.stem().string();
    auto find_tex = [&](const std::vector<std::string>& names) -> std::string {
      for (const auto& n : names) {
        std::filesystem::path cand = dir / n;
        if (std::filesystem::is_regular_file(cand)) return cand.string();
      }
      return "";
    };
    const std::string diff_path = find_tex({
        stem + "_mat" + std::to_string(sm_idx) + ".png",
        stem + ".png",
        model.name + ".png",
        stem + "_mat" + std::to_string(sm_idx) + ".dds",
        stem + ".dds",
    });
    if (!sm.is_v4 && diff_path.empty() && !force_native) {
      return false;  // Legacy HPM3 without sidecar texture: keep vanilla Xenos texture path.
    }
    const std::string norm_path = find_tex({
        stem + "_mat" + std::to_string(sm_idx) + "_normal.png",
        stem + "_normal.png",
        model.name + "_normal.png",
    });
    const std::string orm_path = find_tex({
        stem + "_mat" + std::to_string(sm_idx) + "_orm.png",
        stem + "_orm.png",
        model.name + "_orm.png",
    });

    auto upload_sidecar = [&](const std::string& p) -> uint64_t {
      if (p.empty()) return 0;
      thaw::npc::HptexAsset tmp;
      const std::string ext = thaw::npc::LowercaseExt(p);
      bool ok = (ext == ".dds") ? thaw::npc::UploadDdsToNative(p, tmp, native)
                                : thaw::npc::UploadImageFileToNative(p, tmp, native);
      return ok ? tmp.native_tex_handle : 0;
    };
    const uint64_t diff_h = upload_sidecar(diff_path);
    const uint64_t norm_h = upload_sidecar(norm_path);
    const uint64_t orm_h = upload_sidecar(orm_path);

    if (sm.vert_count == 0 || sm.verts.size() < sm.vert_count) return false;
    std::vector<rex::graphics::NativeSkinnedVertex> verts(sm.vert_count);
    const uint32_t s1 = sm.stride1;
    for (uint32_t vi = 0; vi < sm.vert_count; ++vi) {
      const auto& sv = sm.verts[vi];
      auto& dv = verts[vi];
      std::memcpy(dv.pos, sv.pos, sizeof(dv.pos));
      std::memcpy(dv.norm, sv.norm, sizeof(dv.norm));
      std::memcpy(dv.tan, sv.tan, sizeof(dv.tan));
      dv.u = 0.0f;
      dv.v = 0.0f;
      dv.color = 0xFFFFFFFFu;
      if (s1 >= 12u && (vi + 1u) * s1 <= sm.uv_data.size()) {
        const uint8_t* src = sm.uv_data.data() + vi * s1;
        std::memcpy(&dv.color, src, 4);
        uint32_t u_be = 0, v_be = 0;
        std::memcpy(&u_be, src + 4, 4);
        std::memcpy(&v_be, src + 8, 4);
        u_be = __builtin_bswap32(u_be);
        v_be = __builtin_bswap32(v_be);
        std::memcpy(&dv.u, &u_be, 4);
        std::memcpy(&dv.v, &v_be, 4);
      }
      uint32_t wsum = 0;
      for (int k = 0; k < 4; ++k) {
        dv.bones[k] = sv.bones[k] < 64 ? sv.bones[k] : 0;
        dv.weights[k] = sv.weights[k];
        wsum += sv.weights[k];
      }
      if (wsum == 0) dv.weights[0] = 65535u;
      dv.pad = 0;
    }

    std::vector<uint32_t> indices;
    const size_t src_icnt = !sm.indices32.empty() ? sm.indices32.size() : sm.indices.size();
    auto get_idx = [&](size_t k) -> uint32_t {
      return !sm.indices32.empty() ? sm.indices32[k] : static_cast<uint32_t>(sm.indices[k]);
    };
    if (sm.prim_type == 6u) {
      indices.reserve(src_icnt * 3u);
      for (size_t k = 0; k + 2 < src_icnt; ++k) {
        uint32_t i0 = get_idx(k), i1 = get_idx(k + 1), i2 = get_idx(k + 2);
        if (i0 == i1 || i1 == i2 || i0 == i2) continue;
        if (k & 1u) std::swap(i1, i2);
        indices.push_back(i0);
        indices.push_back(i1);
        indices.push_back(i2);
      }
    } else {
      indices.resize(src_icnt);
      for (size_t k = 0; k < src_icnt; ++k) indices[k] = get_idx(k);
    }
    if (indices.size() < 3) return false;

    rex::graphics::NativeMeshSubmeshDesc sd{};
    sd.vertices = verts.data();
    sd.vertex_count = static_cast<uint32_t>(verts.size());
    sd.indices = indices.data();
    sd.index_count = static_cast<uint32_t>(indices.size());
    sd.diffuse_texture = diff_h;
    sd.normal_texture = norm_h;
    sd.orm_texture = orm_h;
    sd.metallic_factor = orm_h ? 1.0f : 0.0f;
    sd.roughness_factor = 1.0f;
    rex::graphics::NativeMeshDesc md{};
    md.submeshes = &sd;
    md.submesh_count = 1;
    sm.native_mesh_handle = native->RegisterNativeSkinnedMesh(md);
    if (sm.native_mesh_handle) {
      thaw::highpoly::WarnBoth(
          "[PLAYER-NATIVE] Registered 64-bit GPU mesh part='%s' sm=%d handle=%llu (verts=%u tris=%u diff=%llu norm=%llu orm=%llu)",
          model.name.c_str(), sm_idx, static_cast<unsigned long long>(sm.native_mesh_handle),
          sd.vertex_count, sd.index_count / 3,
          static_cast<unsigned long long>(diff_h), static_cast<unsigned long long>(norm_h),
          static_cast<unsigned long long>(orm_h));
    }
  }

  if (!sm.native_mesh_handle || !pal_addr || pal_bones == 0) return false;
  uint32_t token = 0;
  if (sm.native_token_frame == current_frame && sm.native_cached_token != 0) {
    token = sm.native_cached_token;
  } else {
    const uint32_t bone_count = std::min(pal_bones, 64u);
    if (!GuestRangeReadable(pal_addr, bone_count * 64u)) return false;
    float bones[64 * 16];
    const uint32_t* src_u32 = reinterpret_cast<const uint32_t*>(base + pal_addr);
    uint32_t* dst_u32 = reinterpret_cast<uint32_t*>(bones);
    for (uint32_t i = 0; i < bone_count * 16u; ++i) {
      dst_u32[i] = __builtin_bswap32(src_u32[i]);
    }
    rex::graphics::NativeSkinnedInstanceDesc inst_desc{};
    inst_desc.mesh_handle = sm.native_mesh_handle;
    inst_desc.bone_matrices = bones;
    inst_desc.bone_count = bone_count;
    inst_desc.submesh_mask = 0xFFFFFFFFu;
    token = native->StageNativeSkinnedDraw(inst_desc);
    if (!token) return false;
    sm.native_token_frame = current_frame;
    sm.native_cached_token = token;
  }

  const uint32_t d3d_dev =
      GuestRangeReadable(0x825D5D20, 4) ? ReadU32(base, 0x825D5D20) : 0u;
  if (!d3d_dev) return false;

  const uint64_t saved_lr = ctx.lr;
  WriteGuestVSConstant4(ctx, base, d3d_dev,
                        rex::graphics::kNativeSkinnedDrawConstantReg,
                        rex::graphics::kNativeSkinnedDrawMagic, token, 0u, 0u);
  ctx.r3.u64 = chunk_ptr;
  ctx.lr = saved_lr;
  __imp__sub_821B50F0(ctx, base);
  WriteGuestVSConstant4(ctx, base, d3d_dev,
                        rex::graphics::kNativeSkinnedDrawConstantReg, 0u, 0u, 0u, 0u);
  ctx.r3.u64 = chunk_ptr;
  ctx.lr = saved_lr;
  return true;
}

}  // namespace

bool HighpolyProbe_TryHandleWorldChunk(PPCContext& ctx, uint8_t* base) {
  const uint64_t current_frame = g_global_frame_index.load(std::memory_order_relaxed);
  static thread_local uint64_t s_last_sync_frame = UINT64_MAX;
  if (s_last_sync_frame != current_frame) {
    s_last_sync_frame = current_frame;
    thaw::custom_skaters::Manager().SyncFromLiveProfile(base);
    if (REXCVAR_GET(npc_enable)) {
      thaw::npc::Registry().EnsureInitialized();
    }
  }
  const bool skater_active = thaw::custom_skaters::Manager().IsActive();
  const bool npc_active = REXCVAR_GET(npc_enable) && thaw::npc::Registry().HasActiveNpcs();
  if (!skater_active && !npc_active) return false;

  const uint32_t chunk_ptr = ctx.r3.u32;
  if (!chunk_ptr || !GuestRangeReadable(chunk_ptr, 128)) return false;
  uint32_t inst_sscene = 0, inst_cmodel = 0, pal_addr = 0, pal_bones = 0;
  if (!thaw::npc::Registry().LookupChunkLiveContext(base, chunk_ptr, inst_sscene, inst_cmodel, pal_addr, pal_bones)) {
    return npc_active && thaw::npc::Registry().IsChunkHiddenWithoutPalette(chunk_ptr);
  }
  if (skater_active) {
    uint32_t p0 = 0, p_cm = 0, p_sk = 0;
    const bool is_p0 = ResolvePlayer0Ownership(base, p0, p_cm, p_sk) && p_cm && (inst_cmodel == p_cm);
    if (is_p0 && TryDispatchCustomSkaterDraw(ctx, base, chunk_ptr, inst_sscene,
                                             pal_addr, pal_bones, current_frame, /*is_world_pass=*/true)) {
      return true;
    }
  }
  if (!npc_active) return false;
  return DispatchNpcDrawGroups(ctx, base, chunk_ptr, inst_sscene, inst_cmodel,
                               pal_addr, pal_bones, current_frame, /*is_world_pass=*/true);
}

// Hook sub_821B50F0 (Draws dynamic character chunk)
extern "C" void sub_821B50F0(PPCContext& ctx, uint8_t* base) {
  const uint32_t chunk_ptr = ctx.r3.u32;
  const uint64_t current_frame = g_global_frame_index.load(std::memory_order_relaxed);

  // Fast path: avoid 3 heap std::string copies per character draw when legacy highpoly is off.
  const bool enable = REXCVAR_GET(highpoly_enable);
  static bool s_first_init = true;
  if (s_first_init || enable || thaw::highpoly::g_highpoly_active ||
      thaw::highpoly::g_pipeline_needs_reload.load(std::memory_order_relaxed)) {
    const std::string part = REXCVAR_GET(highpoly_part);
    const std::string parts = REXCVAR_GET(highpoly_parts);
    const std::string stage = REXCVAR_GET(highpoly_stage);
    if (s_first_init) {
      s_first_init = false;
      thaw::highpoly::InitPipeline(enable, part, parts, stage);
    } else if (enable != thaw::highpoly::g_highpoly_active ||
               part != thaw::highpoly::g_current_part_name ||
               parts != thaw::highpoly::g_current_parts_spec ||
               stage != thaw::highpoly::g_current_stage ||
               thaw::highpoly::g_pipeline_needs_reload.load(std::memory_order_acquire)) {
      REXLOG_CAT_INFO(::rex::log::core(),
                      "[HIGHPOLY-CVAR] Pipeline reload/hot-switch: enable={}->{} part='{}'->'{}' parts='{}'->'{}' stage='{}'->'{}'",
                      thaw::highpoly::g_highpoly_active, enable,
                      thaw::highpoly::g_current_part_name, part,
                      thaw::highpoly::g_current_parts_spec, parts,
                      thaw::highpoly::g_current_stage, stage);
      thaw::highpoly::InvalidateChunkCache(true);
      {
        std::lock_guard<std::mutex> lk(g_char_state_mutex);
        g_inst_state_map.clear();
      }
      thaw::highpoly::InitPipeline(enable, part, parts, stage);
    }
  }

  uint32_t batch_descs[thaw::highpoly::MAX_BATCHES_PER_SUBMESH];
  uint32_t num_descs = 1;
  batch_descs[0] = chunk_ptr;

  if (REXCVAR_GET(npc_probe) && chunk_ptr && GuestRangeReadable(chunk_ptr, 128)) {
    const uint32_t cur_inst = g_tls_current_model_inst;
    uint32_t pal_bones = 0;
    if (cur_inst) ReadPaletteFromModelInstance(base, cur_inst, pal_bones);
    if (pal_bones > 0) {
      const uint32_t inst_cmodel = GuestRangeReadable(cur_inst + 100, 4) ? ReadU32(base, cur_inst + 96) : 0;
      const uint32_t inst_sscene = GuestRangeReadable(cur_inst + 104, 4) ? ReadU32(base, cur_inst + 100) : 0;
      uint32_t p0 = 0, p_cm = 0, p_sk = 0;
      const bool is_p0 = ResolvePlayer0Ownership(base, p0, p_cm, p_sk) && p_cm && (inst_cmodel == p_cm);
      const auto skin = LookupProbeSkinBySScene(inst_sscene);
      const uint16_t fcnt = ReadU16(base, chunk_ptr + 32);
      const uint16_t vcnt = ReadU16(base, chunk_ptr + 34);
      const uint32_t prim = ReadU32(base, chunk_ptr + 40);
      const uint32_t smat = ReadU32(base, chunk_ptr + 20);
      const uint32_t vs_ptr = ReadU32(base, chunk_ptr + 64);
      const uint32_t ps_key = ReadU32(base, chunk_ptr + 104);
      const uint8_t s1 = *(base + chunk_ptr + 110);
      const uint32_t w0c = ReadU32(base, chunk_ptr + 12);
      const uint32_t opaq = (inst_sscene && GuestRangeReadable(inst_sscene + 48, 4)) ? ReadU32(base, inst_sscene + 44) : 0;
      const uint64_t ckey = (static_cast<uint64_t>(inst_sscene) << 32) | chunk_ptr;
      std::lock_guard<std::mutex> lk(g_npc_probe_mutex);
      if (g_npc_probe_chunks.insert(ckey).second && g_npc_probe_chunks.size() <= 800) {
        thaw::highpoly::WarnBoth(
            "[NPC-PROBE-CHUNK] p0=%d file='%s' key16=0x%08x inst=0x%08x cm=0x%08x sscene=0x%08x opaq=%u chunk=0x%08x v=%u f=%u prim=%u s1=%u w0c=0x%08x smat=0x%08x vs=0x%08x ps=0x%08x",
            is_p0 ? 1 : 0, skin.filename.c_str(), skin.key16, cur_inst, inst_cmodel, inst_sscene, opaq, chunk_ptr, vcnt, fcnt, prim, s1, w0c, smat, vs_ptr, ps_key);
      }
    } else if (!cur_inst) {
      static std::atomic<uint32_t> s_noinst_logs{0};
      if (s_noinst_logs.fetch_add(1, std::memory_order_relaxed) < 20) {
        thaw::highpoly::WarnBoth("[NPC-PROBE-NOINST] sub_821B50F0 called with cur_inst=0 chunk=0x%08x", chunk_ptr);
      }
    }
  }

  static thread_local uint64_t s_last_char_sync_frame = UINT64_MAX;
  if (s_last_char_sync_frame != current_frame) {
    s_last_char_sync_frame = current_frame;
    thaw::custom_skaters::Manager().SyncFromLiveProfile(base);
    if (REXCVAR_GET(npc_enable)) {
      thaw::npc::Registry().EnsureInitialized();
    }
  }
  if (thaw::custom_skaters::Manager().IsActive() && chunk_ptr && GuestRangeReadable(chunk_ptr, 128)) {
    const uint32_t cur_inst = g_tls_current_model_inst;
    if (cur_inst && GuestRangeReadable(cur_inst + 104, 4)) {
      const uint32_t inst_cmodel = ReadU32(base, cur_inst + 96);
      const uint32_t inst_sscene = ReadU32(base, cur_inst + 100);
      uint32_t p0 = 0, p_cm = 0, p_sk = 0;
      const bool is_p0 = ResolvePlayer0Ownership(base, p0, p_cm, p_sk) && p_cm && (inst_cmodel == p_cm);
      if (is_p0 && inst_sscene) {
        const uint32_t inst_skel = (inst_cmodel && GuestRangeReadable(inst_cmodel + 68, 4)) ? ReadU32(base, inst_cmodel + 64) : 0;
        uint32_t pal_bones = 0;
        const uint32_t pal_addr = ResolveInstancePalette(base, cur_inst, inst_cmodel, inst_skel, pal_bones);
        if (TryDispatchCustomSkaterDraw(ctx, base, chunk_ptr, inst_sscene,
                                        pal_addr, pal_bones, current_frame, /*is_world_pass=*/false)) {
          return;
        }
      }
    }
  }

  if (REXCVAR_GET(npc_enable) && thaw::npc::Registry().HasActiveNpcs() && chunk_ptr && GuestRangeReadable(chunk_ptr, 128)) {
    const uint32_t cur_inst = g_tls_current_model_inst;
    if (cur_inst && GuestRangeReadable(cur_inst + 104, 4)) {
      const uint32_t inst_cmodel = ReadU32(base, cur_inst + 96);
      const uint32_t inst_sscene = ReadU32(base, cur_inst + 100);
      if (inst_sscene) {
        const uint32_t inst_skel = (inst_cmodel && GuestRangeReadable(inst_cmodel + 68, 4)) ? ReadU32(base, inst_cmodel + 64) : 0;
        uint32_t pal_bones = 0;
        const uint32_t pal_addr = ResolveInstancePalette(base, cur_inst, inst_cmodel, inst_skel, pal_bones);
        if (DispatchNpcDrawGroups(ctx, base, chunk_ptr, inst_sscene, inst_cmodel,
                                  pal_addr, pal_bones, current_frame, /*is_world_pass=*/false)) {
          return;
        }
      }
    }
  }

  if (thaw::highpoly::g_highpoly_active && chunk_ptr && GuestRangeReadable(chunk_ptr, 128)) {
    const uint16_t fcnt = ReadU16(base, chunk_ptr + 32);
    const uint16_t vcnt = ReadU16(base, chunk_ptr + 34);
    const auto match = thaw::highpoly::FindMatchingSubmesh(chunk_ptr, fcnt, vcnt, base);
    if (match.valid()) {
      const int sm_idx = match.submesh_idx;
      const uint32_t cur_inst = g_tls_current_model_inst;
      const uint32_t inst_cmodel = (cur_inst && GuestRangeReadable(cur_inst + 96, 4)) ? ReadU32(base, cur_inst + 96) : 0;
      const uint32_t inst_skel = (inst_cmodel && GuestRangeReadable(inst_cmodel + 64, 4)) ? ReadU32(base, inst_cmodel + 64) : 0;

      uint32_t player_skater0 = 0, player_cmodel = 0, player_skel = 0;
      const bool player_ok = ResolvePlayer0Ownership(base, player_skater0, player_cmodel, player_skel);

      if (!cur_inst || !player_ok || !player_cmodel || inst_cmodel != player_cmodel) {
        static std::unordered_set<uint64_t> s_logged_non_player;
        const uint64_t np_key = (static_cast<uint64_t>(inst_cmodel) << 32) | chunk_ptr;
        if (s_logged_non_player.insert(np_key).second) {
          thaw::highpoly::WarnBoth(
              "[HIGHPOLY-R3.1] Skipping matching %s:sm%d (vcnt=%u fcnt=%u) for non-player entity: inst=0x%08x cmodel=0x%08x (player0=0x%08x player_cmodel=0x%08x)",
              match.part_name.c_str(), sm_idx, vcnt, fcnt, cur_inst, inst_cmodel, player_skater0, player_cmodel);
        }
      } else {
        uint32_t pal_num_bones = 0;
        const uint32_t pal_addr = ResolveInstancePalette(base, cur_inst, inst_cmodel, inst_skel, pal_num_bones);

        static uint64_t s_bound_epoch = 0;
        static uint32_t s_bound_cmodel = 0;
        static uint32_t s_bound_pal = 0;
        const uint64_t cur_epoch = thaw::highpoly::g_cache_epoch.load(std::memory_order_relaxed);
        if (s_bound_epoch != cur_epoch || s_bound_cmodel != player_cmodel || s_bound_pal != pal_addr) {
          s_bound_epoch = cur_epoch;
          s_bound_cmodel = player_cmodel;
          s_bound_pal = pal_addr;
          thaw::highpoly::WarnBoth(
              "[HIGHPOLY-R3.1] Bound Player 0: skater0=0x%08x cmodel=0x%08x skel=0x%08x inst=0x%08x pal=0x%08x bones=%u",
              player_skater0, player_cmodel, player_skel, cur_inst, pal_addr, pal_num_bones);
        }

        auto& active_model = thaw::highpoly::g_part_models[match.part_name];
        thaw::highpoly::BindPlayerSubmeshChunk(match, chunk_ptr, base);
        auto& active_sm = active_model.submeshes[sm_idx];
        if (active_sm.last_pass_frame != current_frame) {
          active_sm.last_pass_frame = current_frame;
          active_sm.draws_in_pass_frame = 0;
        }
        active_sm.draws_in_pass_frame++;
        const bool is_color_pass = (active_sm.draws_in_pass_frame == 1u);
        const uint32_t pass_id = is_color_pass ? 0x0Du : 0x84u;

        const int32_t submesh_mask = REXCVAR_GET(highpoly_submesh_mask);
        const bool submesh_allowed = (submesh_mask == -1) || (sm_idx < 31 && (((1 << sm_idx) & submesh_mask) != 0));

        if (pal_addr && submesh_allowed) {
          if (TryDispatchPlayerNativeGpuDraw(ctx, base, active_model, sm_idx, chunk_ptr,
                                             pal_addr, pal_num_bones, current_frame)) {
            return;
          }
          if (REXCVAR_GET(highpoly_color_only) && !is_color_pass) {
            batch_descs[0] = chunk_ptr;
            num_descs = 1;
          } else {
            num_descs = thaw::highpoly::SkinAndStageMeshBatches(
                match.part_name, sm_idx, chunk_ptr, current_frame, pal_addr, base,
                batch_descs, thaw::highpoly::MAX_BATCHES_PER_SUBMESH, pal_num_bones);
            if (num_descs == 0) {
              return;
            }
            if (REXCVAR_GET(highpoly_verify)) {
              thaw::highpoly::RecordSinglePassR2Verify(
                  match.part_name, sm_idx, chunk_ptr, batch_descs, num_descs, current_frame, pal_addr, base, pal_num_bones);
            }

            // R2.4.4 / R3.2 Log batches & draws per pass ONCE per (epoch, part, submesh, pass)
            static uint64_t s_pass_log_epoch = 0;
            static std::unordered_set<std::string> s_logged_pass_keys;
            if (s_pass_log_epoch != cur_epoch) {
              s_pass_log_epoch = cur_epoch;
              s_logged_pass_keys.clear();
            }
            const std::string pass_key = match.part_name + ":" + active_model.stage + ":sm" +
                                         std::to_string(sm_idx) + ":" + (is_color_pass ? "C" : "S");
            if (s_logged_pass_keys.insert(pass_key).second) {
              uint32_t pass_tris = 0;
              for (uint32_t bi = 0; bi < num_descs; ++bi) {
                const uint16_t b_fcnt = ReadU16(base, batch_descs[bi] + 32);
                const uint32_t b_prim = ReadU32(base, batch_descs[bi] + 40);
                pass_tris += (b_prim == 6) ? (b_fcnt >= 2 ? b_fcnt - 2 : 0) : (b_fcnt / 3);
              }
              thaw::highpoly::WarnBoth(
                  "[HIGHPOLY-PASS] part='%s' stage='%s' pass=%s (0x%02x) | sm=%d batches=%u draws_in_pass=%u tris_drawn=%u",
                  match.part_name.c_str(), active_model.stage.c_str(),
                  is_color_pass ? "COLOR" : "SHADOW", pass_id, sm_idx, num_descs, num_descs, pass_tris);
            }
          }
        } else if (!pal_addr) {
          static std::atomic<uint64_t> s_pal_warn_cnt{0};
          if ((s_pal_warn_cnt.fetch_add(1, std::memory_order_relaxed) % 300) == 0) {
            thaw::highpoly::WarnBoth("[HIGHPOLY-GUARD-WARN] Matched %s:sm%d (vcnt=%u fcnt=%u) but pal_addr=0! Fallback vanilla.",
                                     match.part_name.c_str(), sm_idx, vcnt, fcnt);
          }
        } else if (!submesh_allowed) {
          static std::unordered_set<std::string> s_mask_warned;
          const std::string mkey = match.part_name + ":" + std::to_string(sm_idx);
          if (s_mask_warned.insert(mkey).second) {
            thaw::highpoly::WarnBoth("[HIGHPOLY-GUARD-WARN] Matched %s:sm%d masked out by highpoly_submesh_mask=%d. Fallback vanilla.",
                                     match.part_name.c_str(), sm_idx, submesh_mask);
          }
        }

        if (REXCVAR_GET(highpoly_log_draws)) {
          static std::atomic<uint64_t> s_total_replaced_draws{0};
          uint64_t rep_count = s_total_replaced_draws.fetch_add(num_descs, std::memory_order_relaxed) + num_descs;
          if (rep_count <= num_descs || (rep_count % 300) < num_descs) {
            REXLOG_CAT_WARN(::rex::log::core(),
                            "[HIGHPOLY-STATS] Replaced draw #{:d} at frame {:d}: part='{}' sm={:d} batches={:d} first_chunk={:#x} pass={:#04x}",
                            rep_count, current_frame, match.part_name, sm_idx, num_descs, batch_descs[0], pass_id);
          }
        }

        for (uint32_t bi = 0; bi < num_descs; ++bi) {
          const uint32_t desc_ptr = batch_descs[bi];
          if (desc_ptr && GuestRangeReadable(desc_ptr, 128)) {
            const uint16_t fcnt_draw = ReadU16(base, desc_ptr + 32);
            const uint16_t vcnt_draw = ReadU16(base, desc_ptr + 34);
            const uint32_t r9 = ReadU32(base, 0x825D41FC);
            const uint32_t r120 = ReadU32(base, desc_ptr + 120);
            const uint32_t entry = (r9 != 0) ? (r9 + (r120 << 5)) : 0;
            const uint8_t slot_idx = (entry != 0 && GuestRangeReadable(entry, 32)) ? *(base + entry + 28) : 0xFF;
            uint32_t vb0_struct = 0;
            if (slot_idx != 0xFF) {
              vb0_struct = ReadU32(base, entry + (slot_idx << 2));
            } else {
              const uint8_t b108 = *(base + desc_ptr + 108);
              vb0_struct = ReadU32(base, desc_ptr + ((b108 + 20) << 2));
            }
            const uint32_t raw_vb0 = (vb0_struct && GuestRangeReadable(vb0_struct, 20)) ? ReadU32(base, vb0_struct + 12) : 0;
            const uint32_t vb0_live = raw_vb0 & ~0x3u;
            const uint32_t ib_struct = ReadU32(base, desc_ptr + 112);
            const uint32_t ib_live = (ib_struct && GuestRangeReadable(ib_struct, 20)) ? ReadU32(base, ib_struct + 12) : 0;
            thaw::detector::RecordDraw(sm_idx, pass_id, vb0_live, ib_live, vcnt_draw, fcnt_draw);
          }
        }
      }
    }
  }

  const uint64_t saved_lr = ctx.lr;
  for (uint32_t bi = 0; bi < num_descs; ++bi) {
    ctx.r3.u64 = batch_descs[bi];
    ctx.lr = saved_lr;
    __imp__sub_821B50F0(ctx, base);
  }
  ctx.r3.u64 = chunk_ptr;
  ctx.lr = saved_lr;
}

void HighpolyProbe_OnDIP([[maybe_unused]] PPCContext& ctx, [[maybe_unused]] uint8_t* base) {
  // Diagnostic DIP census retired in Fase 3 R0; hook point retained for thaw_d3d_hooks.cpp ABI.
}

void HighpolyProbe_OnFrame([[maybe_unused]] PPCContext& ctx, uint8_t* base) {
  thaw::highpoly::PrintHighpolyConfig();
  const uint64_t frame_index = g_global_frame_index.fetch_add(1, std::memory_order_relaxed) + 1;
  const uint64_t rep_draws = thaw::highpoly::g_replacement_draw_count.exchange(0, std::memory_order_relaxed);

  // R3.2.4: Detect level transitions, skater rebuilds, or dynamic VB table (r9) resets -> InvalidateChunkCache(true)
  if (thaw::highpoly::g_highpoly_active && base) {
    static bool s_was_player_ok = false;
    static uint32_t s_last_cmodel = 0;
    static uint32_t s_last_skel = 0;
    static uint32_t s_last_r9 = 0;
    uint32_t p0 = 0, cm = 0, sk = 0;
    const bool p_ok = ResolvePlayer0Ownership(base, p0, cm, sk);
    const uint32_t cur_r9 = GuestRangeReadable(0x825D41FC, 4) ? ReadU32(base, 0x825D41FC) : 0;

    bool need_invalidate = false;
    const char* reason = nullptr;
    if (s_was_player_ok && !p_ok) {
      need_invalidate = true;
      reason = "player_unloaded";
    } else if (p_ok && s_last_cmodel && cm && cm != s_last_cmodel) {
      need_invalidate = true;
      reason = "player_cmodel_changed";
    } else if (p_ok && s_last_skel && sk && sk != s_last_skel) {
      need_invalidate = true;
      reason = "player_skel_changed";
    } else if (s_last_r9 && cur_r9 && cur_r9 != s_last_r9) {
      need_invalidate = true;
      reason = "engine_r9_reallocated";
    }
    if (need_invalidate) {
      thaw::highpoly::WarnBoth("[HIGHPOLY-R3.2] Scene/character state transition (%s) -> InvalidateChunkCache(true)", reason);
      thaw::highpoly::InvalidateChunkCache(true);
      thaw::npc::Registry().ClearRuntimeSceneCaches();
      thaw::custom_skaters::Manager().ClearRuntimeCaches();
      std::lock_guard<std::mutex> lk(g_char_state_mutex);
      g_inst_state_map.clear();
    }
    s_was_player_ok = p_ok;
    if (p_ok) {
      s_last_cmodel = cm;
      s_last_skel = sk;
    } else {
      s_last_cmodel = 0;
      s_last_skel = 0;
    }
    if (cur_r9) s_last_r9 = cur_r9;
  }

  // Real frame-time sampling (ms) over 300-frame windows for R3.3/R3.4 p50/p99/max reporting
  static auto s_prev_frame_tp = std::chrono::steady_clock::now();
  static std::vector<double> s_frame_ms_window;
  const auto now_tp = std::chrono::steady_clock::now();
  const double dt_ms = std::chrono::duration<double, std::milli>(now_tp - s_prev_frame_tp).count();
  s_prev_frame_tp = now_tp;
  if (frame_index > 1) s_frame_ms_window.push_back(dt_ms);

  if (REXCVAR_GET(highpoly_log_draws) && rep_draws > 0 && (frame_index % 60 == 0 || rep_draws < 10)) {
    REXLOG_CAT_INFO(::rex::log::core(),
                    "[HIGHPOLY-LIVE] Frame {:d}: replaced {:d} submesh draws across {:d} active part(s) (stage {})",
                    frame_index, rep_draws, thaw::highpoly::g_active_parts.size(), thaw::highpoly::g_current_stage);
  }

  if (frame_index % 300 == 0) {
    uint64_t total_calls = thaw::highpoly::g_skinning_stats.total_skinning_calls.load();
    uint64_t total_verts = thaw::highpoly::g_skinning_stats.total_vertices_skinned.load();
    uint64_t total_skin_ns = thaw::highpoly::g_skinning_stats.total_skin_time_ns.load();
    uint64_t total_stage_ns = thaw::highpoly::g_skinning_stats.total_stage_time_ns.load();
    uint64_t total_skipped = thaw::highpoly::g_skinning_stats.redundant_draws_skipped.load();

    double us_per_vert = (total_verts > 0) ? ((double)total_skin_ns / (total_verts * 1000.0)) : 0.0;
    double avg_skin_us = (total_calls > 0) ? ((double)total_skin_ns / (total_calls * 1000.0)) : 0.0;
    double avg_stage_us = (total_calls > 0) ? ((double)total_stage_ns / (total_calls * 1000.0)) : 0.0;

    double p50_ms = 0.0, p99_ms = 0.0, max_ms = 0.0;
    if (!s_frame_ms_window.empty()) {
      std::sort(s_frame_ms_window.begin(), s_frame_ms_window.end());
      const size_t n = s_frame_ms_window.size();
      p50_ms = s_frame_ms_window[n / 2];
      p99_ms = s_frame_ms_window[std::min(n - 1, (n * 99) / 100)];
      max_ms = s_frame_ms_window.back();
      s_frame_ms_window.clear();
    }

    REXLOG_CAT_WARN(::rex::log::core(),
                    "[HIGHPOLY-PERF] Frame {:d}: parts={:d} skin_calls={:d} ({:7.2f} us/call, {:6.4f} us/vert) stage={:7.2f} us/call | skipped_shadow={:d} | frame_ms p50={:.2f} p99={:.2f} max={:.2f}",
                    frame_index, thaw::highpoly::g_active_parts.size(), total_calls, avg_skin_us, us_per_vert,
                    avg_stage_us, total_skipped, p50_ms, p99_ms, max_ms);
  }
}

void HighpolyProbe_GetSkinStats(uint64_t* total_skin_ns, uint64_t* total_calls) {
  if (total_skin_ns) {
    *total_skin_ns = thaw::highpoly::g_skinning_stats.total_skin_time_ns.load(std::memory_order_relaxed);
  }
  if (total_calls) {
    *total_calls = thaw::highpoly::g_skinning_stats.total_skinning_calls.load(std::memory_order_relaxed);
  }
}
