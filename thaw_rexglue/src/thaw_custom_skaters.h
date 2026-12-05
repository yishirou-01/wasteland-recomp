#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/graphics/native_renderer.h>
#include <rex/logging.h>
#include "thaw_app_state.h"
#include "thaw_paths.h"

extern "C" rex::graphics::INativeRenderer* ThawGetNativeRenderer();

namespace thaw::custom_skaters {

struct CustomSkaterEntry {
  std::string id;
  std::string name_key;
  uint32_t name_crc = 0;
  std::string display_name;
  std::string author;
  std::string description;
  std::filesystem::path dir;
  std::filesystem::path skin_path;
  std::filesystem::path tex_path;
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  float scale_z = 1.0f;

  bool load_attempted = false;
  bool load_ok = false;
  std::string load_error;
  uint64_t native_mesh_handle = 0;
  std::vector<uint64_t> native_tex_handles;
  uint32_t vert_count = 0;
  uint32_t tri_count = 0;
  uint32_t submesh_count = 0;
};

struct CustomSkaterInfo {
  int index = -1;
  std::string display_name;
  std::string author;
  std::string description;
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  float scale_z = 1.0f;
  bool loaded = false;
  bool failed = false;
  std::string error;
  uint32_t vert_count = 0;
  uint32_t tri_count = 0;
};

namespace detail {

inline uint16_t ReadU16LE(const uint8_t* p, size_t off) {
  uint16_t v = 0;
  std::memcpy(&v, p + off, 2);
  return v;
}

inline uint32_t ReadU32LE(const uint8_t* p, size_t off) {
  uint32_t v = 0;
  std::memcpy(&v, p + off, 4);
  return v;
}

inline float ReadF32LE(const uint8_t* p, size_t off) {
  float v = 0.0f;
  std::memcpy(&v, p + off, 4);
  return v;
}

inline std::string Trim(std::string s) {
  auto not_ws = [](unsigned char c) { return !std::isspace(c); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_ws));
  s.erase(std::find_if(s.rbegin(), s.rend(), not_ws).base(), s.end());
  return s;
}

inline std::string ToLower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

inline uint32_t QbCrc(const std::string& s) {
  uint32_t crc = 0xFFFFFFFFu;
  for (unsigned char c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + 32);
    crc ^= c;
    for (int i = 0; i < 8; ++i) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc;
}

inline std::string MakeSlug(const std::string& display_name, const std::string& skin_stem) {
  std::string raw = ToLower(display_name + "_" + skin_stem);
  std::string slug;
  bool prev_us = true;
  for (unsigned char c : raw) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      slug.push_back(static_cast<char>(c));
      prev_us = false;
    } else if (!prev_us) {
      slug.push_back('_');
      prev_us = true;
    }
  }
  while (!slug.empty() && slug.back() == '_') slug.pop_back();
  if (slug.size() > 40) slug.resize(40);
  return slug.empty() ? "skater" : slug;
}

inline bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f.is_open()) return false;
  const auto sz = f.tellg();
  if (sz <= 0) return false;
  out.resize(static_cast<size_t>(sz));
  f.seekg(0, std::ios::beg);
  return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

inline void UnpackDec3nSigned(uint32_t val, float& nx, float& ny, float& nz) {
  int32_t x = static_cast<int32_t>(val & 0x7FFu);
  if (x >= 1024) x -= 2048;
  int32_t y = static_cast<int32_t>((val >> 11) & 0x7FFu);
  if (y >= 1024) y -= 2048;
  int32_t z = static_cast<int32_t>((val >> 22) & 0x3FFu);
  if (z >= 512) z -= 1024;
  nx = static_cast<float>(x) / 1023.0f;
  ny = static_cast<float>(y) / 1023.0f;
  nz = static_cast<float>(z) / 511.0f;
  const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
  if (len > 1e-6f) {
    nx /= len;
    ny /= len;
    nz /= len;
  } else {
    nx = 0.0f;
    ny = 1.0f;
    nz = 0.0f;
  }
}

inline void UnpackWeights11_11_10(uint32_t pw, float& w0, float& w1, float& w2) {
  w0 = static_cast<float>(pw & 0x7FFu) / 1023.0f;
  w1 = static_cast<float>((pw >> 11) & 0x7FFu) / 1023.0f;
  w2 = static_cast<float>((pw >> 22) & 0x3FFu) / 511.0f;
  const float s = w0 + w1 + w2;
  if (s > 1e-6f) {
    w0 /= s;
    w1 /= s;
    w2 /= s;
  } else {
    w0 = 1.0f;
    w1 = 0.0f;
    w2 = 0.0f;
  }
}

inline void DecodeRgb565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
  r = static_cast<uint8_t>(((c >> 11) & 0x1Fu) * 255u / 31u);
  g = static_cast<uint8_t>(((c >> 5) & 0x3Fu) * 255u / 63u);
  b = static_cast<uint8_t>((c & 0x1Fu) * 255u / 31u);
}

inline void DecodeDxt3ToRgba8(const uint8_t* src, size_t src_len,
                              uint32_t w, uint32_t h,
                              std::vector<uint8_t>& out_rgba) {
  out_rgba.assign(static_cast<size_t>(w) * h * 4u, 255u);
  const uint32_t bw = std::max(1u, (w + 3u) / 4u);
  const uint32_t bh = std::max(1u, (h + 3u) / 4u);
  size_t off = 0;
  for (uint32_t by = 0; by < bh; ++by) {
    for (uint32_t bx = 0; bx < bw; ++bx) {
      if (off + 16u > src_len) return;
      const uint8_t* blk = src + off;
      off += 16u;
      const uint16_t c0 = ReadU16LE(blk, 8);
      const uint16_t c1 = ReadU16LE(blk, 10);
      uint8_t pal[4][3];
      DecodeRgb565(c0, pal[0][0], pal[0][1], pal[0][2]);
      DecodeRgb565(c1, pal[1][0], pal[1][1], pal[1][2]);
      for (int ch = 0; ch < 3; ++ch) {
        pal[2][ch] = static_cast<uint8_t>((2u * pal[0][ch] + pal[1][ch]) / 3u);
        pal[3][ch] = static_cast<uint8_t>((pal[0][ch] + 2u * pal[1][ch]) / 3u);
      }
      const uint32_t idx_bits = ReadU32LE(blk, 12);
      for (uint32_t py = 0; py < 4; ++py) {
        const uint16_t arow = ReadU16LE(blk, py * 2u);
        for (uint32_t px = 0; px < 4; ++px) {
          const uint32_t x = bx * 4u + px;
          const uint32_t y = by * 4u + py;
          if (x >= w || y >= h) continue;
          const uint32_t ci = (idx_bits >> ((py * 4u + px) * 2u)) & 0x3u;
          const uint8_t a4 = static_cast<uint8_t>((arow >> (px * 4u)) & 0xFu);
          uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
          dst[0] = pal[ci][0];
          dst[1] = pal[ci][1];
          dst[2] = pal[ci][2];
          dst[3] = static_cast<uint8_t>(a4 * 17u);
        }
      }
    }
  }
}

inline bool UploadTexWpcToNative(const std::filesystem::path& tex_path,
                                 rex::graphics::INativeRenderer* native,
                                 std::unordered_map<uint32_t, uint64_t>& out_crc_to_handle,
                                 std::vector<uint64_t>& out_handles,
                                 std::unordered_set<uint32_t>* out_black_tex_crcs = nullptr) {
  std::vector<uint8_t> data;
  if (!ReadWholeFile(tex_path, data) || data.size() < 8u) return false;
  const uint32_t magic = ReadU32LE(data.data(), 0);
  const uint16_t count = ReadU16LE(data.data(), 6);
  if (magic != 0xABADD00Du) return false;

  size_t off = 8;
  for (uint16_t ti = 0; ti < count; ++ti) {
    if (off + 24u > data.size()) break;
    uint32_t e_magic = ReadU32LE(data.data(), off);
    if (e_magic != 0xABADD00Du) {
      bool found = false;
      for (size_t s = off; s + 24u <= data.size(); ++s) {
        if (ReadU32LE(data.data(), s) == 0xABADD00Du) {
          off = s;
          found = true;
          break;
        }
      }
      if (!found) break;
    }
    const uint32_t crc = ReadU32LE(data.data(), off + 8);
    const uint16_t w = ReadU16LE(data.data(), off + 12);
    const uint16_t h = ReadU16LE(data.data(), off + 14);
    const uint8_t mips = std::max<uint8_t>(1u, data[off + 20]);
    const uint8_t bpp = data[off + 21];
    const uint8_t dxt = data[off + 22];
    const uint8_t pal_sz = data[off + 23];
    off += 24u;
    if (pal_sz > 0) off += static_cast<size_t>(pal_sz) * 4u;

    struct RawMip {
      const uint8_t* ptr = nullptr;
      uint32_t sz = 0;
      uint32_t mw = 0;
      uint32_t mh = 0;
    };
    std::vector<RawMip> raw_mips;
    for (uint8_t m = 0; m < mips; ++m) {
      const uint32_t mw = std::max(1u, static_cast<uint32_t>(w) >> m);
      const uint32_t mh = std::max(1u, static_cast<uint32_t>(h) >> m);
      if (dxt == 1 || dxt == 2 || dxt == 3 || dxt == 5) {
        if (off + 4u > data.size()) break;
        const uint32_t msz = ReadU32LE(data.data(), off);
        off += 4u;
        if (off + msz > data.size()) break;
        raw_mips.push_back({data.data() + off, msz, mw, mh});
        off += msz;
      } else {
        const uint32_t msz = mw * mh * std::max<uint32_t>(1u, bpp / 8u);
        if (off + msz > data.size()) break;
        raw_mips.push_back({data.data() + off, msz, mw, mh});
        off += msz;
      }
    }
    if (raw_mips.empty() || w == 0 || h == 0) continue;

    rex::graphics::NativeTextureDesc desc{};
    desc.width = w;
    desc.height = h;
    std::vector<rex::graphics::NativeTextureMipDesc> mip_descs;
    std::vector<std::vector<uint8_t>> converted_mips;

    if (dxt == 1 || dxt == 5) {
      desc.format = (dxt == 5) ? rex::graphics::NativeTextureFormat::kBC3Unorm
                               : rex::graphics::NativeTextureFormat::kBC1Unorm;
      for (const auto& rm : raw_mips) {
        if (rm.sz == 0) break;
        mip_descs.push_back({rm.ptr, rm.sz, rm.mw, rm.mh});
      }
    } else if (dxt == 2 || dxt == 3) {
      desc.format = rex::graphics::NativeTextureFormat::kRGBA8Unorm;
      converted_mips.reserve(raw_mips.size());
      for (const auto& rm : raw_mips) {
        std::vector<uint8_t> rgba;
        DecodeDxt3ToRgba8(rm.ptr, rm.sz, rm.mw, rm.mh, rgba);
        mip_descs.push_back({rgba.data(), static_cast<uint32_t>(rgba.size()), rm.mw, rm.mh});
        converted_mips.push_back(std::move(rgba));
      }
      for (size_t i = 0; i < mip_descs.size(); ++i) {
        mip_descs[i].data = converted_mips[i].data();
      }
    } else if (bpp == 32 || bpp == 24) {
      desc.format = rex::graphics::NativeTextureFormat::kRGBA8Unorm;
      converted_mips.reserve(raw_mips.size());
      for (const auto& rm : raw_mips) {
        const size_t px_cnt = static_cast<size_t>(rm.mw) * rm.mh;
        std::vector<uint8_t> rgba(px_cnt * 4u, 255u);
        if (bpp == 32 && rm.sz >= px_cnt * 4u) {
          for (size_t p = 0; p < px_cnt; ++p) {
            rgba[p * 4u + 0] = rm.ptr[p * 4u + 2];
            rgba[p * 4u + 1] = rm.ptr[p * 4u + 1];
            rgba[p * 4u + 2] = rm.ptr[p * 4u + 0];
            rgba[p * 4u + 3] = rm.ptr[p * 4u + 3];
          }
        } else if (bpp == 24 && rm.sz >= px_cnt * 3u) {
          for (size_t p = 0; p < px_cnt; ++p) {
            rgba[p * 4u + 0] = rm.ptr[p * 3u + 2];
            rgba[p * 4u + 1] = rm.ptr[p * 3u + 1];
            rgba[p * 4u + 2] = rm.ptr[p * 3u + 0];
            rgba[p * 4u + 3] = 255u;
          }
        }
        converted_mips.push_back(std::move(rgba));
      }
      for (size_t i = 0; i < raw_mips.size(); ++i) {
        mip_descs.push_back({converted_mips[i].data(),
                             static_cast<uint32_t>(converted_mips[i].size()),
                             raw_mips[i].mw, raw_mips[i].mh});
      }
    } else {
      continue;
    }

    if (out_black_tex_crcs && !raw_mips.empty()) {
      bool is_solid_black = false;
      const auto& m0 = raw_mips[0];
      if ((dxt == 1 || dxt == 5) && m0.ptr && m0.sz >= (dxt == 1 ? 8u : 16u)) {
        const size_t blk_sz = (dxt == 1) ? 8u : 16u;
        const size_t c_off = (dxt == 1) ? 0u : 8u;
        const size_t n_blks = std::min<size_t>(m0.sz / blk_sz, 64u);
        is_solid_black = (n_blks > 0);
        for (size_t b = 0; b < n_blks; ++b) {
          const uint16_t c0 = ReadU16LE(m0.ptr, b * blk_sz + c_off);
          const uint16_t c1 = ReadU16LE(m0.ptr, b * blk_sz + c_off + 2u);
          uint8_t r0, g0, b0, r1, g1, b1;
          DecodeRgb565(c0, r0, g0, b0);
          DecodeRgb565(c1, r1, g1, b1);
          if (r0 > 24 || g0 > 24 || b0 > 24 || r1 > 24 || g1 > 24 || b1 > 24) {
            is_solid_black = false;
            break;
          }
        }
      } else if (!converted_mips.empty() && converted_mips[0].size() >= 4u) {
        const auto& rgba = converted_mips[0];
        const size_t px = std::min<size_t>(rgba.size() / 4u, 256u);
        is_solid_black = (px > 0);
        for (size_t p = 0; p < px; ++p) {
          if (rgba[p * 4u + 0] > 24 || rgba[p * 4u + 1] > 24 || rgba[p * 4u + 2] > 24) {
            is_solid_black = false;
            break;
          }
        }
      }
      if (is_solid_black) {
        out_black_tex_crcs->insert(crc);
      }
    }

    if (mip_descs.empty()) continue;
    desc.mips = mip_descs.data();
    desc.mip_count = static_cast<uint32_t>(mip_descs.size());
    const uint64_t handle = native->RegisterNativeTexture(desc);
    if (handle != 0) {
      out_crc_to_handle[crc] = handle;
      out_handles.push_back(handle);
    }
  }
  return !out_handles.empty();
}

inline bool LoadSkinWpcToNative(const std::filesystem::path& skin_path,
                                const std::unordered_map<uint32_t, uint64_t>& crc_to_tex,
                                const std::unordered_set<uint32_t>& black_tex_crcs,
                                uint64_t fallback_tex,
                                rex::graphics::INativeRenderer* native,
                                CustomSkaterEntry& entry) {
  std::vector<uint8_t> data;
  if (!ReadWholeFile(skin_path, data) || data.size() < 0x40u) {
    entry.load_error = "Failed to read .skin.wpc";
    return false;
  }

  const uint32_t mat_sec_size = ReadU32LE(data.data(), 0x24);
  size_t scene_magic_off = 0x20u + mat_sec_size;
  if (scene_magic_off + 4u > data.size() || ReadU32LE(data.data(), scene_magic_off) != 0xBABEFACEu) {
    bool found = false;
    for (size_t s = 0x20u; s + 4u <= data.size(); ++s) {
      if (ReadU32LE(data.data(), s) == 0xBABEFACEu) {
        scene_magic_off = s;
        found = true;
        break;
      }
    }
    if (!found) {
      entry.load_error = "Missing 0xBABEFACE scene header";
      return false;
    }
  }

  const uint16_t num_mats = ReadU16LE(data.data(), 0x22);
  const size_t mat_start = 0x20u + ReadU32LE(data.data(), 0x28);
  std::unordered_map<uint32_t, uint32_t> mat_to_tex;
  std::unordered_map<uint32_t, uint32_t> mat_to_flags;
  if (num_mats > 0 && mat_start < scene_magic_off) {
    // THAW PC .skin.wpc material records have a fixed stride (0x120 bytes) even when pass_count > 1.
    size_t mat_stride = (scene_magic_off - mat_start) / num_mats;
    if (mat_stride < 0x48u) mat_stride = 0x120u;
    for (uint16_t i = 0; i < num_mats; ++i) {
      const size_t moff = mat_start + static_cast<size_t>(i) * mat_stride;
      if (moff + 0x48u > scene_magic_off) break;
      const uint32_t mat_crc = ReadU32LE(data.data(), moff);
      const uint32_t mat_flags = ReadU32LE(data.data(), moff + 0x0C);
      const uint32_t tex_crc = ReadU32LE(data.data(), moff + 0x40);
      mat_to_tex[mat_crc] = tex_crc;
      mat_to_flags[mat_crc] = mat_flags;
    }
  }

  const size_t scene_base = scene_magic_off + 4u;
  if (scene_base + 0xA4u > data.size()) {
    entry.load_error = "Truncated CScene header";
    return false;
  }
  const uint32_t num_cobj = ReadU32LE(data.data(), scene_base + 0x8C);
  const size_t smesh_base = scene_base + ReadU32LE(data.data(), scene_base + 0xA0);

  // Count all contiguous 0xE0-byte SMesh headers starting at smesh_base up to the first
  // VB/IB header (scene_base + 0x8C is CObject/sector count, which can be < total SMeshes
  // when a single sector has multiple material submeshes, e.g. Daredevil's head & Tawna's 3rd mesh).
  uint32_t num_meshes = 0;
  {
    size_t mo = smesh_base;
    size_t first_buf = data.size();
    while (mo + 0xE0u <= first_buf) {
      const uint8_t st = data[mo + 0x24];
      const uint32_t pt = ReadU32LE(data.data(), mo + 0x64);
      const uint32_t ibr = ReadU32LE(data.data(), mo + 0x68);
      const uint32_t vbr = ReadU32LE(data.data(), mo + 0x88);
      if (st >= 12u && st <= 96u && (pt == 4u || pt == 5u) && ibr > 0u && vbr > 0u) {
        const size_t ib_abs = scene_base + ibr;
        const size_t vb_abs = scene_base + vbr;
        if (ib_abs < first_buf) first_buf = ib_abs;
        if (vb_abs < first_buf) first_buf = vb_abs;
        ++num_meshes;
        mo += 0xE0u;
      } else {
        break;
      }
    }
    if (num_meshes == 0) num_meshes = num_cobj;
  }

  std::vector<std::vector<rex::graphics::NativeSkinnedVertex>> sub_verts;
  std::vector<std::vector<uint32_t>> sub_indices;
  std::vector<rex::graphics::NativeMeshSubmeshDesc> sub_descs;

  uint32_t total_verts = 0;
  uint32_t total_tris = 0;

  for (uint32_t mi = 0; mi < num_meshes; ++mi) {
    const size_t moff = smesh_base + static_cast<size_t>(mi) * 0xE0u;
    if (moff + 0xE0u > data.size()) break;
    const uint32_t mat_crc = ReadU32LE(data.data(), moff + 0x20);
    const uint8_t stride = data[moff + 0x24];
    const uint32_t flags = ReadU32LE(data.data(), moff + 0x28);
    const uint16_t vcnt = ReadU16LE(data.data(), moff + 0x32);
    const uint32_t icnt = ReadU32LE(data.data(), moff + 0x34);
    const uint32_t prim_type = ReadU32LE(data.data(), moff + 0x64);
    const uint32_t ib_rel = ReadU32LE(data.data(), moff + 0x68);
    const uint32_t vb_rel = ReadU32LE(data.data(), moff + 0x88);
    if (vcnt == 0 || icnt < 3 || stride < 12) continue;

    const size_t vb_hdr = scene_base + vb_rel;
    const uint32_t expected_vb = static_cast<uint32_t>(vcnt) * stride;
    size_t vb_data_off = 0;
    bool found_vb = false;
    for (size_t probe = 0; probe < 64u; probe += 4u) {
      if (vb_hdr + probe + 4u <= data.size() && ReadU32LE(data.data(), vb_hdr + probe) == expected_vb) {
        vb_data_off = vb_hdr + probe + 4u;
        found_vb = true;
        break;
      }
    }
    if (!found_vb || vb_data_off + expected_vb > data.size()) continue;

    const size_t ib_hdr = scene_base + ib_rel;
    const uint32_t expected_ib = icnt * 2u;
    size_t ib_data_off = 0;
    bool found_ib = false;
    for (size_t probe = 0; probe < 64u; probe += 4u) {
      if (ib_hdr + probe + 4u <= data.size() && ReadU32LE(data.data(), ib_hdr + probe) == expected_ib) {
        ib_data_off = ib_hdr + probe + 4u;
        found_ib = true;
        break;
      }
    }
    if (!found_ib || ib_data_off + expected_ib > data.size()) continue;

    std::vector<uint32_t> tri_indices;
    if (prim_type == 5u) {
      tri_indices.reserve(icnt * 3u);
      for (uint32_t k = 0; k + 2u < icnt; ++k) {
        uint32_t a = ReadU16LE(data.data(), ib_data_off + k * 2u);
        uint32_t b = ReadU16LE(data.data(), ib_data_off + (k + 1u) * 2u);
        uint32_t c = ReadU16LE(data.data(), ib_data_off + (k + 2u) * 2u);
        if (a == b || b == c || a == c) continue;
        if (a >= vcnt || b >= vcnt || c >= vcnt) continue;
        if (k & 1u) std::swap(b, c);
        tri_indices.push_back(a);
        tri_indices.push_back(b);
        tri_indices.push_back(c);
      }
    } else {
      const uint32_t usable = (icnt / 3u) * 3u;
      tri_indices.reserve(usable);
      for (uint32_t k = 0; k < usable; ++k) {
        const uint32_t idx = ReadU16LE(data.data(), ib_data_off + k * 2u);
        tri_indices.push_back(idx < vcnt ? idx : 0u);
      }
    }
    if (tri_indices.size() < 3u) continue;

    const bool has_weights = (flags & 0x10u) != 0u;
    std::vector<rex::graphics::NativeSkinnedVertex> verts(vcnt);
    for (uint16_t vi = 0; vi < vcnt; ++vi) {
      const size_t vo = vb_data_off + static_cast<size_t>(vi) * stride;
      auto& dv = verts[vi];
      dv.pos[0] = ReadF32LE(data.data(), vo + 0);
      dv.pos[1] = ReadF32LE(data.data(), vo + 4);
      dv.pos[2] = ReadF32LE(data.data(), vo + 8);
      dv.tan[0] = 1.0f;
      dv.tan[1] = 0.0f;
      dv.tan[2] = 0.0f;
      dv.pad = 0;

      size_t cur = vo + 12u;
      if (has_weights && stride >= 24u) {
        const uint32_t pw = ReadU32LE(data.data(), cur);
        const uint16_t raw_b[4] = {
            ReadU16LE(data.data(), cur + 4),
            ReadU16LE(data.data(), cur + 6),
            ReadU16LE(data.data(), cur + 8),
            ReadU16LE(data.data(), cur + 10),
        };
        float wf[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        UnpackWeights11_11_10(pw, wf[0], wf[1], wf[2]);
        wf[3] = std::max(0.0f, 1.0f - (wf[0] + wf[1] + wf[2]));

        uint32_t wsum = 0;
        for (int k = 0; k < 4; ++k) {
          const uint32_t bi = std::min<uint32_t>(51u, raw_b[k] / 3u);
          dv.bones[k] = static_cast<uint8_t>(bi);
          const uint32_t w16 = static_cast<uint32_t>(std::lround(std::clamp(wf[k], 0.0f, 1.0f) * 65535.0f));
          dv.weights[k] = static_cast<uint16_t>(std::min<uint32_t>(65535u, w16));
          wsum += dv.weights[k];
        }
        if (wsum == 0) {
          dv.bones[0] = 1;
          dv.weights[0] = 65535u;
        }
        cur += 12u;
      } else {
        dv.bones[0] = 1;
        dv.bones[1] = dv.bones[2] = dv.bones[3] = 0;
        dv.weights[0] = 65535u;
        dv.weights[1] = dv.weights[2] = dv.weights[3] = 0;
      }

      if (cur + 4u <= vo + stride - 8u) {
        UnpackDec3nSigned(ReadU32LE(data.data(), cur), dv.norm[0], dv.norm[1], dv.norm[2]);
        // Soft sky-hemisphere bias (+Y) so vertical faces/chests receive balanced outdoor
        // fill from our native skinning shader's overhead sun (0.45, 0.80, 0.39), matching
        // THAW PC/reTHAWed's softer character light group without blowing out highlights.
        dv.norm[1] += 0.35f;
        const float nlen = std::sqrt(dv.norm[0] * dv.norm[0] + dv.norm[1] * dv.norm[1] + dv.norm[2] * dv.norm[2]);
        if (nlen > 1e-6f) {
          dv.norm[0] /= nlen;
          dv.norm[1] /= nlen;
          dv.norm[2] /= nlen;
        }
        cur += 4u;
      } else {
        dv.norm[0] = 0.0f;
        dv.norm[1] = 1.0f;
        dv.norm[2] = 0.0f;
      }

      if (cur + 4u <= vo + stride - 8u) {
        const uint8_t cb = data[cur + 0];
        const uint8_t cg = data[cur + 1];
        const uint8_t cr = data[cur + 2];
        const uint8_t ca = data[cur + 3];
        const uint8_t r8 = static_cast<uint8_t>(std::min(255, int(cr) * 2));
        const uint8_t g8 = static_cast<uint8_t>(std::min(255, int(cg) * 2));
        const uint8_t b8 = static_cast<uint8_t>(std::min(255, int(cb) * 2));
        const uint8_t a8 = (ca <= 128) ? static_cast<uint8_t>(std::min(255, int(ca) * 2)) : 255u;
        dv.color = static_cast<uint32_t>(r8) |
                   (static_cast<uint32_t>(g8) << 8) |
                   (static_cast<uint32_t>(b8) << 16) |
                   (static_cast<uint32_t>(a8) << 24);
        cur += 4u;
      } else {
        dv.color = 0xFFFFFFFFu;
      }

      if (cur + 8u <= vo + stride) {
        dv.u = ReadF32LE(data.data(), cur);
        dv.v = ReadF32LE(data.data(), cur + 4u);
      } else {
        dv.u = 0.0f;
        dv.v = 0.0f;
      }
    }

    // Convert THAW PC (Direct3D) triangle winding to match our Vulkan native skinning
    // pipeline's front-face orientation consistently across all submeshes (without per-submesh
    // auto-flipping, so inverted-hull cel-shaded outlines like Bart Simpson stay back-facing
    // and get properly backface-culled when MATFLAG_DOUBLE_SIDED is 0).
    for (size_t ti = 0; ti + 2u < tri_indices.size(); ti += 3u) {
      std::swap(tri_indices[ti + 1u], tri_indices[ti + 2u]);
    }

    uint64_t diff_tex = fallback_tex;
    uint32_t tex_crc = 0u;
    if (auto it_mt = mat_to_tex.find(mat_crc); it_mt != mat_to_tex.end()) {
      tex_crc = it_mt->second;
      if (auto it_th = crc_to_tex.find(tex_crc); it_th != crc_to_tex.end()) {
        diff_tex = it_th->second;
      }
    }

    uint32_t mat_flags = 0u;
    if (auto it_mf = mat_to_flags.find(mat_crc); it_mf != mat_to_flags.end()) {
      mat_flags = it_mf->second;
    }

    // Detect single-sided solid-black inverted-hull cel-shading outline meshes (e.g. Bart Simpson):
    // Since our native skinning pipeline renders double-sided, an inward-facing solid-black shell
    // would otherwise cover the character in solid black. Skip it so the bright character shows cleanly!
    if (num_meshes > 1u && (mat_flags & 0x100u) == 0u && black_tex_crcs.count(tex_crc) != 0u && !verts.empty()) {
      double cx = 0.0, cy = 0.0, cz = 0.0;
      for (const auto& v : verts) {
        cx += v.pos[0];
        cy += v.pos[1];
        cz += v.pos[2];
      }
      cx /= static_cast<double>(verts.size());
      cy /= static_cast<double>(verts.size());
      cz /= static_cast<double>(verts.size());
      double outward_dot = 0.0;
      for (size_t ti = 0; ti + 2u < tri_indices.size(); ti += 3u) {
        // Note: tri_indices was already swapped above, so undo the swap sign when checking WPC orientation
        const auto& p0 = verts[tri_indices[ti + 0u]].pos;
        const auto& p1 = verts[tri_indices[ti + 2u]].pos;
        const auto& p2 = verts[tri_indices[ti + 1u]].pos;
        const double e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
        const double e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
        const double fnx = e1y * e2z - e1z * e2y;
        const double fny = e1z * e2x - e1x * e2z;
        const double fnz = e1x * e2y - e1y * e2x;
        outward_dot += fnx * (p0[0] - cx) + fny * (p0[1] - cy) + fnz * (p0[2] - cz);
      }
      if (outward_dot < -1000.0) {
        continue;
      }
    }

    total_verts += static_cast<uint32_t>(verts.size());
    total_tris += static_cast<uint32_t>(tri_indices.size() / 3u);
    sub_verts.push_back(std::move(verts));
    sub_indices.push_back(std::move(tri_indices));

    rex::graphics::NativeMeshSubmeshDesc smd{};
    smd.diffuse_texture = diff_tex;
    smd.metallic_factor = 0.0f;
    smd.roughness_factor = 0.90f;
    smd.flags = (mat_flags & 0x100u) ? 1u : 0u;
    sub_descs.push_back(smd);
  }

  if (sub_descs.empty()) {
    entry.load_error = "No valid skinned submeshes in .skin.wpc";
    return false;
  }

  for (size_t i = 0; i < sub_descs.size(); ++i) {
    sub_descs[i].vertices = sub_verts[i].data();
    sub_descs[i].vertex_count = static_cast<uint32_t>(sub_verts[i].size());
    sub_descs[i].indices = sub_indices[i].data();
    sub_descs[i].index_count = static_cast<uint32_t>(sub_indices[i].size());
  }

  rex::graphics::NativeMeshDesc mdesc{};
  mdesc.submeshes = sub_descs.data();
  mdesc.submesh_count = static_cast<uint32_t>(sub_descs.size());
  const uint64_t handle = native->RegisterNativeSkinnedMesh(mdesc);
  if (handle == 0) {
    entry.load_error = "Vulkan RegisterNativeSkinnedMesh failed";
    return false;
  }

  entry.native_mesh_handle = handle;
  entry.vert_count = total_verts;
  entry.tri_count = total_tris;
  entry.submesh_count = static_cast<uint32_t>(sub_descs.size());
  return true;
}

inline bool ParseSkaterIni(const std::filesystem::path& ini_path, CustomSkaterEntry& out) {
  std::ifstream f(ini_path);
  if (!f.is_open()) return false;

  std::string section;
  std::string mod_name, skater_name, skin_name, author, desc, mesh_val;
  float sx = 1.0f, sy = 1.0f, sz = 1.0f;

  std::string line;
  while (std::getline(f, line)) {
    line = Trim(line);
    if (line.empty() || line[0] == ';' || line[0] == '#') continue;
    if (line.front() == '[' && line.back() == ']') {
      section = ToLower(Trim(line.substr(1, line.size() - 2)));
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = ToLower(Trim(line.substr(0, eq)));
    const std::string val = Trim(line.substr(eq + 1));

    if (section == "modinfo") {
      if (key == "name") mod_name = val;
      else if (key == "author") author = val;
      else if (key == "description") desc = val;
    } else if (section == "skaterinfo") {
      if (key == "name") skater_name = val;
      else if (key == "skinname") skin_name = val;
      else if (key == "mesh") mesh_val = val;
      else if (key == "scalex") { try { sx = std::stof(val); } catch (...) {} }
      else if (key == "scaley") { try { sy = std::stof(val); } catch (...) {} }
      else if (key == "scalez") { try { sz = std::stof(val); } catch (...) {} }
    }
  }

  const auto dir = ini_path.parent_path();
  std::filesystem::path skin_path;
  if (!mesh_val.empty()) {
    std::string mfile = mesh_val;
    if (ToLower(mfile).size() < 4 || ToLower(mfile).substr(mfile.size() - 4) != ".wpc") {
      mfile += ".wpc";
    }
    if (std::filesystem::exists(dir / mfile)) {
      skin_path = dir / mfile;
    }
  }
  if (skin_path.empty()) {
    for (const auto& de : std::filesystem::directory_iterator(dir)) {
      if (!de.is_regular_file()) continue;
      const std::string fn = ToLower(de.path().filename().string());
      if (fn.size() > 9 && fn.substr(fn.size() - 9) == ".skin.wpc") {
        skin_path = de.path();
        break;
      }
    }
  }
  if (skin_path.empty()) return false;

  std::filesystem::path tex_path = skin_path;
  {
    const std::string s = skin_path.filename().string();
    if (s.size() > 9 && ToLower(s.substr(s.size() - 9)) == ".skin.wpc") {
      const auto cand = dir / (s.substr(0, s.size() - 9) + ".tex.wpc");
      if (std::filesystem::exists(cand)) tex_path = cand;
    }
  }
  if (!std::filesystem::exists(tex_path) || tex_path == skin_path) {
    tex_path.clear();
    for (const auto& de : std::filesystem::directory_iterator(dir)) {
      if (!de.is_regular_file()) continue;
      const std::string fn = ToLower(de.path().filename().string());
      if (fn.size() > 8 && fn.substr(fn.size() - 8) == ".tex.wpc") {
        tex_path = de.path();
        break;
      }
    }
  }

  std::string disp = !skater_name.empty() ? skater_name : (!mod_name.empty() ? mod_name : dir.filename().string());
  if (!skin_name.empty() && ToLower(disp).find(ToLower(skin_name)) == std::string::npos) {
    disp += " (" + skin_name + ")";
  }

  out.dir = dir;
  out.skin_path = skin_path;
  out.tex_path = tex_path;
  out.display_name = disp;
  out.author = author;
  out.description = desc;
  out.scale_x = std::clamp(sx, 0.2f, 3.0f);
  out.scale_y = std::clamp(sy, 0.2f, 3.0f);
  out.scale_z = std::clamp(sz, 0.2f, 3.0f);
  out.id = skin_path.string();
  std::string sfn = skin_path.filename().string();
  std::string stem = (sfn.size() > 9 && ToLower(sfn.substr(sfn.size() - 9)) == ".skin.wpc")
                         ? sfn.substr(0, sfn.size() - 9)
                         : skin_path.stem().string();
  out.name_key = "custom_skater_" + MakeSlug(disp, stem);
  out.name_crc = QbCrc(out.name_key);
  return true;
}

inline bool IsSkateboardSkinName(const std::string& filename_lower) {
  if (filename_lower.empty()) return false;
  return filename_lower.find("board_default") != std::string::npos ||
         filename_lower.find("ped_skateboard") != std::string::npos ||
         filename_lower.find("skateboard") != std::string::npos;
}

}  // namespace detail

class CustomSkaterManager {
 public:
  void EnsureScanned() {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!scanned_) {
      ScanLocked();
    }
  }

  void Rescan() {
    std::lock_guard<std::mutex> lk(mutex_);
    std::string prev_id;
    const int cur = active_index_.load(std::memory_order_relaxed);
    if (cur >= 0 && cur < static_cast<int>(entries_.size())) {
      prev_id = entries_[cur].id;
    }
    ScanLocked();
    int restored = -1;
    if (!prev_id.empty()) {
      for (size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].id == prev_id) {
          restored = static_cast<int>(i);
          break;
        }
      }
    }
    active_index_.store(restored, std::memory_order_release);
  }

  std::vector<CustomSkaterInfo> ListSkaters() {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!scanned_) ScanLocked();
    std::vector<CustomSkaterInfo> out;
    out.reserve(entries_.size());
    for (size_t i = 0; i < entries_.size(); ++i) {
      const auto& e = entries_[i];
      out.push_back({static_cast<int>(i), e.display_name, e.author, e.description,
                     e.scale_x, e.scale_y, e.scale_z,
                     e.load_ok, e.load_attempted && !e.load_ok, e.load_error,
                     e.vert_count, e.tri_count});
    }
    return out;
  }

  int GetActiveIndex() const { return active_index_.load(std::memory_order_acquire); }

  bool IsActive() const { return active_index_.load(std::memory_order_acquire) >= 0; }

  void RegisterSkinInfo(uint32_t sscene, const std::string& filename, uint32_t key16) {
    if (!sscene) return;
    const bool is_board =
        (key16 == 0xf3eb3f5du) || detail::IsSkateboardSkinName(detail::ToLower(filename));
    std::lock_guard<std::mutex> lk(skin_mutex_);
    if (is_board) {
      board_sscenes_.insert(sscene);
    } else {
      board_sscenes_.erase(sscene);
    }
  }

  void ClearRuntimeCaches() {
    {
      std::lock_guard<std::mutex> lk(skin_mutex_);
      board_sscenes_.clear();
    }
    std::lock_guard<std::mutex> lk(mutex_);
    frame_anchor_chunk_ = 0;
    frame_token_ = 0;
    frame_number_ = UINT64_MAX;
  }

  void SetActiveIndex(int idx) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!scanned_) ScanLocked();
    if (idx < 0 || idx >= static_cast<int>(entries_.size())) {
      active_index_.store(-1, std::memory_order_release);
      return;
    }
    active_index_.store(idx, std::memory_order_release);
    frame_anchor_chunk_ = 0;
    frame_token_ = 0;
    frame_number_ = UINT64_MAX;
  }

  // Called by CPlayerProfileManager::GetSkaterProfile (sub_822245F8) when scrolling in Select Skater.
  // Only updates active state when name_crc matches a custom skater OR a known vanilla skater profile.
  void OnGameSelectSkaterIfKnown(uint32_t name_crc) {
    if (name_crc == 0u) return;
    static const std::unordered_set<uint32_t> kVanillaSkaters = {
        0x4b49b79fu,  // SKATER CLASICO (custom classic)
        0xd7a403aeu,  // Skater (custom story)
        0xd32209f9u,  // Tony Hawk
        0x5f3c0d7fu,  // Tony Alva
        0x4af584c1u,  // Bob Burnquist
        0x0719ee3fu,  // Bam Margera
        0x49d88425u,  // Rodney Mullen
        0x4d1c1b28u,  // Andrew Reynolds
        0x3fc801d4u,  // Paul Rodriguez
        0x8d9beaa7u,  // Ryan Sheckler
        0xcc12115eu,  // Daewon Song
        0x855aa592u,  // Rick Thorne
        0x52fb5fcfu,  // Tony Trujillo
        0xad3c2f60u,  // Mike Vallely
        0x17f6c8b6u,  // Stevie Williams
        0x684307ceu,  // Skaters secretos (Ped_skater)
    };
    if (kVanillaSkaters.count(name_crc) != 0) {
      OnGameSelectSkater(name_crc);
      return;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    if (!scanned_) ScanLocked();
    for (size_t i = 0; i < entries_.size(); ++i) {
      if (entries_[i].name_crc == name_crc) {
        const int prev = active_index_.exchange(static_cast<int>(i), std::memory_order_acq_rel);
        if (prev != static_cast<int>(i)) {
          frame_anchor_chunk_ = 0;
          frame_token_ = 0;
          frame_number_ = UINT64_MAX;
          REXLOG_CAT_WARN(::rex::log::core(),
                          "[CUSTOM-SKATER] Select Skater focused '{}' (crc={:#010x})",
                          entries_[i].display_name, name_crc);
        }
        return;
      }
    }
  }

  // Called by ScriptSelectCurrentSkater (sub_82245BA8) whenever the game selects a skater
  // in the native Select Skater portrait bar or loads a skater profile.
  void OnGameSelectSkater(uint32_t name_crc) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!scanned_) ScanLocked();
    int found = -1;
    for (size_t i = 0; i < entries_.size(); ++i) {
      if (entries_[i].name_crc == name_crc) {
        found = static_cast<int>(i);
        break;
      }
    }
    const int prev = active_index_.exchange(found, std::memory_order_acq_rel);
    if (found != prev) {
      frame_anchor_chunk_ = 0;
      frame_token_ = 0;
      frame_number_ = UINT64_MAX;
      if (found >= 0) {
        REXLOG_CAT_WARN(::rex::log::core(),
                        "[CUSTOM-SKATER] Native Select Skater activated '{}' (crc={:#010x})",
                        entries_[found].display_name, name_crc);
      } else {
        REXLOG_CAT_WARN(::rex::log::core(),
                        "[CUSTOM-SKATER] Native Select Skater switched to vanilla (crc={:#010x})",
                        name_crc);
      }
    }
  }

  // Reads THAW's live CPlayerProfileManager::mp_current_profile[0] (0x82771DE0 -> +24 -> +112 CStruct)
  // directly from guest memory so Select Skater previews and gameplay are ALWAYS 100% in sync.
  void SyncFromLiveProfile(const uint8_t* base) {
    if (!base) return;
    auto read_be32 = [base](uint32_t addr) -> uint32_t {
      uint32_t v = 0;
      std::memcpy(&v, base + addr, sizeof(v));
      return __builtin_bswap32(v);
    };
    auto valid_ptr = [](uint32_t addr) -> bool {
      return addr >= 0x00010000u && addr < 0xF0000000u && (addr & 3u) == 0u;
    };
    const uint32_t p_mgr = read_be32(0x82751DE0u);
    if (!valid_ptr(p_mgr)) return;
    // Verified from CPlayerProfileManager::GetCurrentProfile (sub_82224328):
    //   mp_current_profile[0] is at p_mgr + 20 (offset (0 + 5) * 4), NOT +24 (Player 2).
    const uint32_t p_prof = read_be32(p_mgr + 20u);
    if (!valid_ptr(p_prof)) return;
    uint32_t comp = read_be32(p_prof + 116u);  // CStruct mp_info at +112, m_head at +4
    uint32_t live_crc = 0u;
    for (int guard = 0; guard < 64 && valid_ptr(comp); ++guard) {
      const uint32_t key = read_be32(comp + 4u);
      const uint32_t val = read_be32(comp + 8u);
      if (key == 0xA1DC81F9u && val != 0u) {
        live_crc = val;
        break;
      }
      comp = read_be32(comp + 12u);
    }
    if (live_crc == 0u) return;
    const uint32_t prev_crc = last_live_profile_crc_.exchange(live_crc, std::memory_order_acq_rel);
    if (live_crc != prev_crc) {
      OnGameSelectSkater(live_crc);
    }
  }

  // Returns true if this Player 0 draw was handled (either replaced via out_token != 0,
  // or hidden as a secondary body part via out_token == 0).
  // Returns false to render vanilla (e.g. when no custom skater is active, or for the skateboard).
  bool TryPreparePlayer0Draw(uint32_t chunk_ptr,
                             uint32_t inst_sscene,
                             uint32_t pal_addr,
                             uint32_t pal_num_bones,
                             uint64_t frame_index,
                             const uint8_t* base,
                             uint32_t& out_token) {
    out_token = 0;
    SyncFromLiveProfile(base);
    const int idx = active_index_.load(std::memory_order_acquire);
    if (idx < 0) return false;

    // Never hide the player's skateboard!
    if (inst_sscene != 0) {
      std::lock_guard<std::mutex> slk(skin_mutex_);
      if (board_sscenes_.count(inst_sscene) != 0) {
        return false;
      }
    }

    auto* native = ThawGetNativeRenderer();
    if (!native || !native->SupportsNativeSkinnedMesh()) return false;

    std::lock_guard<std::mutex> lk(mutex_);
    if (idx < 0 || idx >= static_cast<int>(entries_.size())) return false;
    auto& entry = entries_[idx];

    if (!entry.load_attempted) {
      entry.load_attempted = true;
      std::unordered_map<uint32_t, uint64_t> crc_to_tex;
      std::unordered_set<uint32_t> black_tex_crcs;
      if (!entry.tex_path.empty()) {
        detail::UploadTexWpcToNative(entry.tex_path, native, crc_to_tex, entry.native_tex_handles, &black_tex_crcs);
      }
      const uint64_t fallback_tex = entry.native_tex_handles.empty() ? 0ull : entry.native_tex_handles[0];
      entry.load_ok = detail::LoadSkinWpcToNative(entry.skin_path, crc_to_tex, black_tex_crcs, fallback_tex, native, entry);
      if (entry.load_ok) {
        REXLOG_CAT_WARN(
            ::rex::log::core(),
            "[CUSTOM-SKATER] Loaded '{}' (by {}): submeshes={} verts={} tris={} textures={} scale=({:.2f},{:.2f},{:.2f}) mesh={}",
            entry.display_name, entry.author,
            entry.submesh_count, entry.vert_count, entry.tri_count,
            entry.native_tex_handles.size(),
            entry.scale_x, entry.scale_y, entry.scale_z,
            entry.native_mesh_handle);
      } else {
        REXLOG_CAT_WARN(::rex::log::core(), "[CUSTOM-SKATER-ERR] Failed to load '{}': {}",
                        entry.display_name, entry.load_error);
      }
    }
    if (!entry.load_ok || entry.native_mesh_handle == 0) return false;
    if (!pal_addr || pal_num_bones == 0) return false;

    if (frame_number_ != frame_index) {
      frame_number_ = frame_index;
      frame_anchor_chunk_ = chunk_ptr;
      frame_token_ = 0;
    }

    // Secondary chunks of Player 0 (head, hair, shoes, extra mesh parts) -> hide cleanly
    if (chunk_ptr != frame_anchor_chunk_) {
      out_token = 0;
      return true;
    }

    // Reuse staged token for shadow / second pass in the same frame
    if (frame_token_ != 0) {
      out_token = frame_token_;
      return true;
    }

    const uint32_t bone_count = std::min(pal_num_bones, 64u);
    float bones[64 * 16];
    const uint32_t* src_u32 = reinterpret_cast<const uint32_t*>(base + pal_addr);
    uint32_t* dst_u32 = reinterpret_cast<uint32_t*>(bones);
    const uint32_t total_floats = bone_count * 16u;
    for (uint32_t i = 0; i < total_floats; ++i) {
      dst_u32[i] = __builtin_bswap32(src_u32[i]);
    }

    // Apply optional ScaleX/ScaleY/ScaleZ from skater.ini on the animated bone matrices
    if (std::fabs(entry.scale_x - 1.0f) > 1e-3f ||
        std::fabs(entry.scale_y - 1.0f) > 1e-3f ||
        std::fabs(entry.scale_z - 1.0f) > 1e-3f) {
      for (uint32_t b = 0; b < bone_count; ++b) {
        float* m = bones + b * 16u;
        // THAW bone matrices are 4x4 row-major (vector * M -> columns 0,1,2 are X,Y,Z output axes)
        for (int r = 0; r < 4; ++r) {
          m[r * 4 + 0] *= entry.scale_x;
          m[r * 4 + 1] *= entry.scale_y;
          m[r * 4 + 2] *= entry.scale_z;
        }
      }
    }

    rex::graphics::NativeSkinnedInstanceDesc inst_desc{};
    inst_desc.mesh_handle = entry.native_mesh_handle;
    inst_desc.bone_matrices = bones;
    inst_desc.bone_count = bone_count;
    inst_desc.submesh_mask = 0xFFFFFFFFu;
    // Lift non-PBR reTHAWed textures to match THAW's gamma-space vanilla character exposure
    // (native skinning UBO has ambient=0.30 + sun=0.45, total max ~0.75 at tint=1.0).
    inst_desc.tint_color[0] = 1.50f;
    inst_desc.tint_color[1] = 1.50f;
    inst_desc.tint_color[2] = 1.50f;
    inst_desc.tint_color[3] = 1.0f;

    const uint32_t token = native->StageNativeSkinnedDraw(inst_desc);
    if (token == 0) return false;

    frame_token_ = token;
    out_token = token;
    return true;
  }

 private:
  void ScanLocked() {
    scanned_ = true;
    // Preserve already-loaded Vulkan handles across Rescan() by canonical skin_path
    std::unordered_map<std::string, CustomSkaterEntry> existing;
    for (auto& e : entries_) {
      existing[e.id] = std::move(e);
    }
    entries_.clear();

    std::vector<std::filesystem::path> roots = {
        std::filesystem::path(thaw_paths::Path("mods/skaters")),
        std::filesystem::path("mods/skaters"),
    };

    std::unordered_set<std::string> seen_skins;
    std::unordered_set<uint32_t> used_name_crcs;
    std::error_code ec;
    for (const auto& root : roots) {
      if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) continue;
      for (auto it = std::filesystem::recursive_directory_iterator(
               root, std::filesystem::directory_options::skip_permission_denied, ec);
           it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) {
          ec.clear();
          continue;
        }
        if (!it->is_regular_file(ec)) continue;
        if (detail::ToLower(it->path().filename().string()) != "skater.ini") continue;

        CustomSkaterEntry entry;
        if (!detail::ParseSkaterIni(it->path(), entry)) continue;
        const auto canon = std::filesystem::weakly_canonical(entry.skin_path, ec).string();
        const std::string dedup_key = canon.empty() ? entry.skin_path.string() : canon;
        entry.id = dedup_key;
        if (!seen_skins.insert(dedup_key).second) continue;

        // Match skater_manager.py duplicate name_crc disambiguation
        if (!used_name_crcs.insert(entry.name_crc).second) {
          const std::string base_key = entry.name_key;
          for (int suffix = 2; suffix < 1000; ++suffix) {
            const std::string cand = base_key + "_" + std::to_string(suffix);
            const uint32_t cand_crc = detail::QbCrc(cand);
            if (used_name_crcs.insert(cand_crc).second) {
              entry.name_key = cand;
              entry.name_crc = cand_crc;
              break;
            }
          }
        }

        if (auto prev = existing.find(dedup_key); prev != existing.end() && prev->second.load_ok) {
          entry.load_attempted = prev->second.load_attempted;
          entry.load_ok = prev->second.load_ok;
          entry.native_mesh_handle = prev->second.native_mesh_handle;
          entry.native_tex_handles = std::move(prev->second.native_tex_handles);
          entry.vert_count = prev->second.vert_count;
          entry.tri_count = prev->second.tri_count;
          entry.submesh_count = prev->second.submesh_count;
        }
        entries_.push_back(std::move(entry));
      }
    }

    std::sort(entries_.begin(), entries_.end(),
              [](const CustomSkaterEntry& a, const CustomSkaterEntry& b) {
                return detail::ToLower(a.display_name) < detail::ToLower(b.display_name);
              });

    REXLOG_CAT_WARN(::rex::log::core(),
                    "[CUSTOM-SKATER] Discovered {} independent reTHAWed skater(s).",
                    entries_.size());
    for (const auto& e : entries_) {
      REXLOG_CAT_WARN(::rex::log::core(),
                      "[CUSTOM-SKATER]   '{}' crc={:#010x}",
                      e.display_name, e.name_crc);
    }
  }

  std::mutex mutex_;
  std::mutex skin_mutex_;
  std::unordered_set<uint32_t> board_sscenes_;
  bool scanned_ = false;
  std::vector<CustomSkaterEntry> entries_;
  std::atomic<int> active_index_{-1};
  std::atomic<uint32_t> last_live_profile_crc_{0};
  uint64_t frame_number_ = UINT64_MAX;
  uint32_t frame_anchor_chunk_ = 0;
  uint32_t frame_token_ = 0;
};

inline CustomSkaterManager& Manager() {
  static CustomSkaterManager s_mgr;
  return s_mgr;
}

struct LoadedWpcNpcMesh {
  uint64_t native_mesh_handle = 0;
  float scale_x = 1.0f;
  float scale_y = 1.0f;
  float scale_z = 1.0f;
  uint32_t vert_count = 0;
  uint32_t tri_count = 0;
  uint32_t submesh_count = 0;
};

// Reusable loader for replacing any NPC/ped with a reTHAWed skater folder
// (skater.ini + .skin.wpc + .tex.wpc) via mods/npcs/manifest.json "wpc_dir".
inline bool LoadWpcSkaterDirForNpc(const std::string& wpc_dir,
                                   rex::graphics::INativeRenderer* native,
                                   LoadedWpcNpcMesh& out) {
  if (!native || wpc_dir.empty()) return false;
  static std::mutex s_cache_mtx;
  static std::unordered_map<std::string, LoadedWpcNpcMesh> s_cache;

  std::error_code ec;
  std::filesystem::path dir(wpc_dir);
  if (!dir.is_absolute()) {
    std::filesystem::path p1(thaw_paths::Path(wpc_dir));
    if (std::filesystem::is_directory(p1, ec)) {
      dir = p1;
    }
  }
  if (!std::filesystem::is_directory(dir, ec)) return false;

  // Find skater.ini inside wpc_dir (direct child or 1 level deep)
  std::filesystem::path ini_path;
  for (auto it = std::filesystem::recursive_directory_iterator(
           dir, std::filesystem::directory_options::skip_permission_denied, ec);
       it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) {
      ec.clear();
      continue;
    }
    if (it->is_regular_file(ec) &&
        detail::ToLower(it->path().filename().string()) == "skater.ini") {
      ini_path = it->path();
      break;
    }
  }
  if (ini_path.empty()) return false;

  const std::string canon = std::filesystem::weakly_canonical(ini_path, ec).string();
  const std::string key = canon.empty() ? ini_path.string() : canon;
  {
    std::lock_guard<std::mutex> lk(s_cache_mtx);
    if (auto it = s_cache.find(key); it != s_cache.end() && it->second.native_mesh_handle != 0) {
      out = it->second;
      return true;
    }
  }

  CustomSkaterEntry entry;
  if (!detail::ParseSkaterIni(ini_path, entry)) return false;
  std::unordered_map<uint32_t, uint64_t> crc_to_tex;
  std::unordered_set<uint32_t> black_tex_crcs;
  if (!entry.tex_path.empty()) {
    detail::UploadTexWpcToNative(entry.tex_path, native, crc_to_tex, entry.native_tex_handles, &black_tex_crcs);
  }
  const uint64_t fallback_tex = entry.native_tex_handles.empty() ? 0ull : entry.native_tex_handles[0];
  if (!detail::LoadSkinWpcToNative(entry.skin_path, crc_to_tex, black_tex_crcs, fallback_tex, native, entry)) {
    return false;
  }

  LoadedWpcNpcMesh loaded;
  loaded.native_mesh_handle = entry.native_mesh_handle;
  loaded.scale_x = entry.scale_x;
  loaded.scale_y = entry.scale_y;
  loaded.scale_z = entry.scale_z;
  loaded.vert_count = entry.vert_count;
  loaded.tri_count = entry.tri_count;
  loaded.submesh_count = entry.submesh_count;
  {
    std::lock_guard<std::mutex> lk(s_cache_mtx);
    s_cache[key] = loaded;
  }
  out = loaded;
  return true;
}

}  // namespace thaw::custom_skaters
