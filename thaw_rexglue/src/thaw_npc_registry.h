#pragma once

// =============================================================================
// thaw_npc_registry.h
// Multi-NPC High-Poly Model & Texture Runtime Replacement System (HPM3 + HPTX).
// Supports simultaneous distinct custom .glb NPCs (named story NPCs & generic
// walking pedestrians) with per-instance AVX2 skinning, Xenos DXT1/DXT5 textures,
// multi-part CModel*-scoped hiding, and dynamic UV stride adaptation.
// =============================================================================

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include "thaw_paths.h"
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/graphics/native_renderer.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/runtime.h>
#include <rex/system/xmemory.h>

#include "thaw_highpoly_pipeline.h"
#include "thirdparty/stb_image.h"

extern "C" rex::graphics::INativeRenderer* ThawGetNativeRenderer();

namespace thaw::npc {

// Neversoft THAW QBKey CRC32 (matches sub_82080B78 & thaw_formats.qbkey_ns)
inline uint32_t ComputeQBKey(const std::string& s) {
  uint32_t crc = 0xFFFFFFFFu;
  for (unsigned char ch : s) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch + 32);
    if (ch == '/') ch = '\\';
    crc ^= ch;
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc;
}

// Parse signed/unsigned decimal checksum strings used by THAW for PAK-resident NPC skins:
// e.g. "-1961609910\n" -> int32_t(-1961609910) -> uint32_t(0x8B14354A) ("ped_mindy.skin").
inline bool TryParseSignedDecimalKey(const std::string& raw, uint32_t& out_key) {
  if (raw.empty()) return false;
  size_t i = 0;
  bool neg = false;
  if (raw[i] == '-') {
    neg = true;
    ++i;
  }
  if (i >= raw.size() || raw[i] < '0' || raw[i] > '9') return false;
  int64_t val = 0;
  while (i < raw.size() && raw[i] >= '0' && raw[i] <= '9') {
    val = val * 10 + (raw[i] - '0');
    ++i;
  }
  if (i < raw.size() && static_cast<unsigned char>(raw[i]) >= 32 && raw[i] != '?') {
    return false;
  }
  if (neg) val = -val;
  out_key = static_cast<uint32_t>(static_cast<int32_t>(val));
  return true;
}

inline uint32_t ParseSkinToken(const std::string& tok) {
  if (tok.size() > 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
    return static_cast<uint32_t>(std::stoul(tok.substr(2), nullptr, 16));
  }
  uint32_t dec = 0;
  if (TryParseSignedDecimalKey(tok, dec)) return dec;
  return ComputeQBKey(tok);
}

inline bool NpcGuestReadable(uint32_t address, uint32_t size) {
  if (!size || address + size < address) return false;
  auto* runtime = rex::Runtime::instance();
  auto* memory = runtime ? runtime->memory() : nullptr;
  auto* heap = memory ? memory->LookupHeap(address) : nullptr;
  return heap && heap->QueryRangeAccess(address, address + size - 1) != rex::memory::PageAccess::kNoAccess;
}

// =============================================================================
// Minimal self-contained JSON parser (supports manifest.json objects/arrays)
// =============================================================================
namespace minijson {
struct Value {
  enum Kind { kNull, kBool, kNumber, kString, kArray, kObject } kind{kNull};
  bool b{false};
  double num{0.0};
  std::string str;
  std::vector<Value> arr;
  std::unordered_map<std::string, Value> obj;

  const Value* get(const std::string& k) const {
    if (kind != kObject) return nullptr;
    auto it = obj.find(k);
    return (it == obj.end()) ? nullptr : &it->second;
  }
  std::string as_str(const std::string& def = "") const { return (kind == kString) ? str : def; }
  bool as_bool(bool def = false) const { return (kind == kBool) ? b : def; }
  int as_int(int def = 0) const { return (kind == kNumber) ? static_cast<int>(num) : def; }
};

struct Parser {
  const std::string& src;
  size_t pos{0};

  void skip_ws() {
    while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
  }
  bool parse(Value& out) {
    skip_ws();
    if (pos >= src.size()) return false;
    char c = src[pos];
    if (c == '{') return parse_obj(out);
    if (c == '[') return parse_arr(out);
    if (c == '"') { out.kind = Value::kString; return parse_str(out.str); }
    if (c == 't' && src.compare(pos, 4, "true") == 0) { pos += 4; out.kind = Value::kBool; out.b = true; return true; }
    if (c == 'f' && src.compare(pos, 5, "false") == 0) { pos += 5; out.kind = Value::kBool; out.b = false; return true; }
    if (c == 'n' && src.compare(pos, 4, "null") == 0) { pos += 4; out.kind = Value::kNull; return true; }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      size_t start = pos;
      if (src[pos] == '-') ++pos;
      while (pos < src.size() && (std::isdigit(static_cast<unsigned char>(src[pos])) || src[pos] == '.' ||
                                  src[pos] == 'e' || src[pos] == 'E' || src[pos] == '+' || src[pos] == '-')) {
        ++pos;
      }
      out.kind = Value::kNumber;
      out.num = std::stod(src.substr(start, pos - start));
      return true;
    }
    return false;
  }
  bool parse_str(std::string& s) {
    if (pos >= src.size() || src[pos] != '"') return false;
    ++pos;
    s.clear();
    while (pos < src.size()) {
      char c = src[pos++];
      if (c == '"') return true;
      if (c == '\\' && pos < src.size()) {
        char e = src[pos++];
        if (e == '"' || e == '\\' || e == '/') s.push_back(e);
        else if (e == 'n') s.push_back('\n');
        else if (e == 't') s.push_back('\t');
        else if (e == 'r') s.push_back('\r');
        else s.push_back(e);
      } else {
        s.push_back(c);
      }
    }
    return false;
  }
  bool parse_arr(Value& out) {
    ++pos;
    out.kind = Value::kArray;
    skip_ws();
    if (pos < src.size() && src[pos] == ']') { ++pos; return true; }
    while (pos < src.size()) {
      Value elem;
      if (!parse(elem)) return false;
      out.arr.push_back(std::move(elem));
      skip_ws();
      if (pos < src.size() && src[pos] == ',') { ++pos; continue; }
      if (pos < src.size() && src[pos] == ']') { ++pos; return true; }
      return false;
    }
    return false;
  }
  bool parse_obj(Value& out) {
    ++pos;
    out.kind = Value::kObject;
    skip_ws();
    if (pos < src.size() && src[pos] == '}') { ++pos; return true; }
    while (pos < src.size()) {
      skip_ws();
      std::string key;
      if (!parse_str(key)) return false;
      skip_ws();
      if (pos >= src.size() || src[pos] != ':') return false;
      ++pos;
      Value val;
      if (!parse(val)) return false;
      out.obj.emplace(std::move(key), std::move(val));
      skip_ws();
      if (pos < src.size() && src[pos] == ',') { ++pos; continue; }
      if (pos < src.size() && src[pos] == '}') { ++pos; return true; }
      return false;
    }
    return false;
  }
};
}  // namespace minijson

// =============================================================================
// HPTX Texture Loader & Guest Physical Uploader
// =============================================================================
struct HptexAsset {
  uint32_t width{0};
  uint32_t height{0};
  uint32_t mips{0};
  uint32_t xenos_fmt{18};
  uint32_t mip1_off{0};
  uint32_t data_size{0};
  std::vector<uint8_t> payload;
  uint32_t guest_tex_obj{0};     // 52-byte D3DBaseTexture in guest physical RAM
  uint32_t guest_payload_ptr{0}; // 4 KiB-aligned tiled mip chain in guest physical RAM
  uint64_t native_tex_handle{0}; // 64-bit native Vulkan VkImage handle (Phase 1)
};

inline bool LoadHptexFile(const std::string& path, HptexAsset& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  char magic[4]{};
  f.read(magic, 4);
  if (std::memcmp(magic, "HPTX", 4) != 0) return false;
  uint32_t hdr[7]{};
  f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
  if (!f.good() || hdr[0] != 1) return false;
  out.width = hdr[1];
  out.height = hdr[2];
  out.mips = hdr[3];
  out.xenos_fmt = hdr[4];
  out.mip1_off = hdr[5];
  out.data_size = hdr[6];
  if (out.width == 0 || out.height == 0 || out.data_size == 0 || out.data_size > (64u * 1024u * 1024u)) {
    return false;
  }
  out.payload.resize(out.data_size);
  f.read(reinterpret_cast<char*>(out.payload.data()), out.data_size);
  return f.good();
}

inline bool UploadHptexToGuest(HptexAsset& tex) {
  if (tex.guest_tex_obj != 0) return true;
  auto* mem = rex::system::kernel_memory();
  if (!mem) return false;
  auto* pheap = mem->LookupHeapByType(true, 64 * 1024);
  auto* vbase = mem->virtual_membase();
  if (!pheap || !vbase) return false;

  const uint32_t total_bytes = thaw::highpoly::Align(4096u + tex.data_size, 64u * 1024u);
  uint32_t phys_addr = 0;
  if (!pheap->Alloc(total_bytes, 0x10000,
                    rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                    rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite,
                    false, &phys_addr) ||
      phys_addr == 0) {
    thaw::highpoly::WarnBoth("[NPC-TEX-ERR] Failed to allocate %u B in guest physical RAM for %ux%u HPTX.",
                             total_bytes, tex.width, tex.height);
    return false;
  }

  const uint32_t tex_obj = phys_addr;
  const uint32_t tex_data = phys_addr + 4096u;
  std::memset(vbase + tex_obj, 0, 4096u);
  std::memcpy(vbase + tex_data, tex.payload.data(), tex.data_size);

  const uint32_t ux = std::max(1u, (tex.width + 3u) / 4u);
  const uint32_t pitch_tiles = std::max(1u, (ux + 31u) / 32u);
  const uint32_t w4 = 0x80000002u | (pitch_tiles << 24);
  const uint32_t fmt_low = (tex.xenos_fmt == 20u) ? 0x54u : 0x52u;
  const uint32_t w5 = (tex_data & ~0xFFFu) | fmt_low;
  const uint32_t w6 = ((tex.height - 1u) << 13) | (tex.width - 1u);
  const uint32_t w7 = 0x00000D10u;
  const uint32_t w8 = (tex.mips > 1u) ? ((tex.mips - 1u) << 6) : 0u;
  const uint32_t w9 = (tex.mips > 1u)
                          ? (((tex_data + tex.mip1_off) & ~0xFFFu) | 0xA00u)
                          : 0x00000A00u;

  thaw::highpoly::WriteU32(vbase, tex_obj + 0, 0x400B0001u);
  thaw::highpoly::WriteU32(vbase, tex_obj + 4, 0x00000000u);
  thaw::highpoly::WriteU32(vbase, tex_obj + 8, 0xFFFF0000u);
  thaw::highpoly::WriteU32(vbase, tex_obj + 12, 0xFFFF0000u);
  thaw::highpoly::WriteU32(vbase, tex_obj + 16, w4);
  thaw::highpoly::WriteU32(vbase, tex_obj + 20, w5);
  thaw::highpoly::WriteU32(vbase, tex_obj + 24, w6);
  thaw::highpoly::WriteU32(vbase, tex_obj + 28, w7);
  thaw::highpoly::WriteU32(vbase, tex_obj + 32, w8);
  thaw::highpoly::WriteU32(vbase, tex_obj + 36, w9);
  thaw::highpoly::WriteU32(vbase, tex_obj + 40, 0x40030001u);
  thaw::highpoly::WriteU32(vbase, tex_obj + 44, 0x00000000u);
  thaw::highpoly::WriteU32(vbase, tex_obj + 48, 0xFFFF0000u);

  tex.guest_tex_obj = tex_obj;
  tex.guest_payload_ptr = tex_data;
  std::vector<uint8_t>().swap(tex.payload);

  thaw::highpoly::WarnBoth(
      "[NPC-TEX] Staged %ux%u (%u mips, fmt=0x%02x) -> D3DBaseTexture=0x%08x payload=0x%08x",
      tex.width, tex.height, tex.mips, fmt_low, tex.guest_tex_obj, tex.guest_payload_ptr);
  return true;
}

inline uint32_t XenosTiledBlockIndex(uint32_t bx, uint32_t by, uint32_t blocks_x, uint32_t log2_bb) {
  const uint32_t aligned_w = (blocks_x + 31u) & ~31u;
  const uint32_t macro = ((bx >> 5) + (by >> 5) * (aligned_w >> 5)) << (log2_bb + 7u);
  const uint32_t micro = ((bx & 7u) + ((by & 0xEu) << 2)) << log2_bb;
  const uint32_t offset = macro + ((micro & ~0xFu) << 1) + (micro & 0xFu) + ((by & 1u) << 4);
  const uint32_t addr =
      ((offset & ~0x1FFu) << 3) +
      ((by & 16u) << 7) +
      ((offset & 0x1C0u) << 2) +
      (((((by & 8u) >> 2) + (bx >> 3)) & 3u) << 6) +
      (offset & 0x3Fu);
  return addr >> log2_bb;
}

inline bool UploadHptexToNative(HptexAsset& tex, rex::graphics::INativeRenderer* native) {
  if (tex.native_tex_handle != 0) return true;
  if (!native || tex.payload.empty()) return false;

  const bool is_dxt5 = (tex.xenos_fmt == 20u);
  const uint32_t bb = is_dxt5 ? 16u : 8u;
  const uint32_t log2_bb = is_dxt5 ? 4u : 3u;
  const uint32_t mips = std::max(1u, tex.mips);

  std::vector<std::vector<uint8_t>> mip_buffers;
  std::vector<rex::graphics::NativeTextureMipDesc> mip_descs;
  mip_buffers.reserve(mips);
  mip_descs.reserve(mips);

  uint32_t cur = 0;
  uint32_t mw = tex.width;
  uint32_t mh = tex.height;
  const uint32_t alloc_size = static_cast<uint32_t>(tex.payload.size());
  for (uint32_t lvl = 0; lvl < mips; ++lvl) {
    const uint32_t ux = std::max(1u, (mw + 3u) / 4u);
    const uint32_t uy = std::max(1u, (mh + 3u) / 4u);
    const uint32_t aw = (ux + 31u) & ~31u;
    const uint32_t ah = (uy + 31u) & ~31u;
    uint32_t lvl_sz = aw * ah * bb;
    if (lvl == 0 && mips == 1) {
      lvl_sz = alloc_size;
    } else if (cur + lvl_sz > alloc_size) {
      if (cur >= alloc_size) break;
      lvl_sz = alloc_size - cur;
    }
    const uint8_t* tiled = tex.payload.data() + cur;
    const uint32_t base_off = (mw < 32u || mh < 32u) ? (32u * bb) : 0u;
    std::vector<uint8_t> linear(ux * uy * bb);
    for (uint32_t by = 0; by < uy; ++by) {
      for (uint32_t bx = 0; bx < ux; ++bx) {
        uint32_t src = base_off + XenosTiledBlockIndex(bx, by, ux, log2_bb) * bb;
        if (src >= lvl_sz) src %= lvl_sz;
        const uint32_t dst = (by * ux + bx) * bb;
        // 16-bit endian swap (swap_w = 2) for DXT1/DXT5 blocks
        for (uint32_t i = 0; i < bb; i += 2) {
          linear[dst + i] = tiled[src + i + 1];
          linear[dst + i + 1] = tiled[src + i];
        }
      }
    }
    rex::graphics::NativeTextureMipDesc md{};
    md.width = mw;
    md.height = mh;
    md.data = linear.data();
    md.size_bytes = static_cast<uint32_t>(linear.size());
    mip_buffers.push_back(std::move(linear));
    mip_descs.push_back(md);
    cur += lvl_sz;
    mw = std::max(1u, mw >> 1);
    mh = std::max(1u, mh >> 1);
  }
  if (mip_descs.empty()) return false;
  // Re-bind data pointers after mip_buffers vector growth
  for (size_t i = 0; i < mip_descs.size(); ++i) {
    mip_descs[i].data = mip_buffers[i].data();
  }

  rex::graphics::NativeTextureDesc desc{};
  desc.width = tex.width;
  desc.height = tex.height;
  desc.mip_count = static_cast<uint32_t>(mip_descs.size());
  desc.format = is_dxt5 ? rex::graphics::NativeTextureFormat::kBC3Unorm
                        : rex::graphics::NativeTextureFormat::kBC1Unorm;
  desc.mips = mip_descs.data();

  const uint64_t handle = native->RegisterNativeTexture(desc);
  if (handle == 0) {
    thaw::highpoly::WarnBoth("[NPC-NATIVE-TEX-ERR] Failed to register %ux%u (%u mips) in native Vulkan.",
                             tex.width, tex.height, desc.mip_count);
    return false;
  }
  tex.native_tex_handle = handle;
  std::vector<uint8_t>().swap(tex.payload);
  thaw::highpoly::WarnBoth(
      "[NPC-NATIVE-TEX] Uploaded %ux%u (%u mips, %s) -> handle=%llu (0 B guest RAM)",
      tex.width, tex.height, desc.mip_count, is_dxt5 ? "BC3" : "BC1",
      static_cast<unsigned long long>(handle));
  return true;
}

inline bool ShouldUseNativeGpuSkinning() {
  if (const char* env = std::getenv("THAW_NPC_NATIVE_GPU")) {
    if (std::strcmp(env, "0") == 0 || std::strcmp(env, "false") == 0) {
      return false;
    }
  }
  auto* native = ThawGetNativeRenderer();
  return native && native->SupportsNativeSkinnedMesh();
}

inline std::string LowercaseExt(const std::string& path) {
  std::string ext = std::filesystem::path(path).extension().string();
  for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext;
}

// Standard PC linear DDS (DXT1/BC1, DXT5/BC3, or RGBA8) -> native Vulkan VkImage (any resolution).
inline bool UploadDdsToNative(const std::string& path, HptexAsset& tex,
                              rex::graphics::INativeRenderer* native) {
  if (tex.native_tex_handle != 0) return true;
  if (!native) return false;
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f.is_open()) return false;
  const std::streamsize fsize = f.tellg();
  if (fsize < 128) return false;
  f.seekg(0);
  std::vector<uint8_t> raw(static_cast<size_t>(fsize));
  if (!f.read(reinterpret_cast<char*>(raw.data()), fsize)) return false;
  if (std::memcmp(raw.data(), "DDS ", 4) != 0) return false;

  auto rd32 = [&](size_t off) -> uint32_t {
    uint32_t v = 0;
    std::memcpy(&v, raw.data() + off, 4);
    return v;
  };
  const uint32_t height = rd32(12);
  const uint32_t width = rd32(16);
  const uint32_t mip_count = std::max(1u, rd32(28));
  const uint32_t pf_flags = rd32(80);
  const uint32_t fourcc = rd32(84);
  if (!width || !height) return false;

  rex::graphics::NativeTextureFormat fmt = rex::graphics::NativeTextureFormat::kRGBA8Unorm;
  uint32_t block_bytes = 0;  // 0 => uncompressed RGBA8 (4 bytes/pixel)
  if ((pf_flags & 0x4u) != 0u) {  // DDPF_FOURCC
    if (fourcc == 0x31545844u) {        // "DXT1"
      fmt = rex::graphics::NativeTextureFormat::kBC1Unorm;
      block_bytes = 8;
    } else if (fourcc == 0x35545844u) { // "DXT5"
      fmt = rex::graphics::NativeTextureFormat::kBC3Unorm;
      block_bytes = 16;
    } else {
      thaw::highpoly::WarnBoth("[NPC-NATIVE-TEX-ERR] Unsupported DDS FourCC 0x%08x in '%s'", fourcc, path.c_str());
      return false;
    }
  } else if (rd32(88) == 32u) {
    fmt = rex::graphics::NativeTextureFormat::kRGBA8Unorm;
    block_bytes = 0;
  } else {
    return false;
  }

  std::vector<rex::graphics::NativeTextureMipDesc> mip_descs;
  size_t off = 128;
  uint32_t mw = width, mh = height;
  for (uint32_t m = 0; m < mip_count; ++m) {
    const uint32_t msz = block_bytes
                             ? (std::max(1u, (mw + 3u) / 4u) * std::max(1u, (mh + 3u) / 4u) * block_bytes)
                             : (mw * mh * 4u);
    if (off + msz > raw.size()) break;
    rex::graphics::NativeTextureMipDesc md{};
    md.data = raw.data() + off;
    md.size_bytes = msz;
    md.width = mw;
    md.height = mh;
    mip_descs.push_back(md);
    off += msz;
    mw = std::max(1u, mw >> 1);
    mh = std::max(1u, mh >> 1);
  }
  if (mip_descs.empty()) return false;

  rex::graphics::NativeTextureDesc desc{};
  desc.format = fmt;
  desc.width = width;
  desc.height = height;
  desc.mips = mip_descs.data();
  desc.mip_count = static_cast<uint32_t>(mip_descs.size());
  const uint64_t handle = native->RegisterNativeTexture(desc);
  if (!handle) return false;
  tex.width = width;
  tex.height = height;
  tex.mips = desc.mip_count;
  tex.native_tex_handle = handle;
  thaw::highpoly::WarnBoth(
      "[NPC-NATIVE-TEX] Uploaded DDS %ux%u (%u mips) '%s' -> handle=%llu (0 B guest RAM)",
      width, height, desc.mip_count, path.c_str(), static_cast<unsigned long long>(handle));
  return true;
}

// Standard PNG/JPG/TGA/BMP -> RGBA8 + full box-filter mipmaps -> native Vulkan VkImage (any resolution).
inline bool UploadImageFileToNative(const std::string& path, HptexAsset& tex,
                                    rex::graphics::INativeRenderer* native) {
  if (tex.native_tex_handle != 0) return true;
  if (!native) return false;

  int w = 0, h = 0, comp = 0;
  stbi_uc* pixels = stbi_load(path.c_str(), &w, &h, &comp, 4);
  if (!pixels || w <= 0 || h <= 0) {
    thaw::highpoly::WarnBoth("[NPC-NATIVE-TEX-ERR] stbi_load failed for '%s'", path.c_str());
    return false;
  }

  std::vector<std::vector<uint8_t>> mip_buffers;
  std::vector<rex::graphics::NativeTextureMipDesc> mip_descs;

  const uint32_t base_w = static_cast<uint32_t>(w);
  const uint32_t base_h = static_cast<uint32_t>(h);
  std::vector<uint8_t> mip0(pixels, pixels + static_cast<size_t>(base_w) * base_h * 4u);
  stbi_image_free(pixels);

  uint32_t mw = base_w, mh = base_h;
  mip_buffers.push_back(std::move(mip0));
  mip_descs.push_back({nullptr, static_cast<uint32_t>(mip_buffers.back().size()), mw, mh});

  while (mw > 1u || mh > 1u) {
    const uint32_t nw = std::max(1u, mw >> 1);
    const uint32_t nh = std::max(1u, mh >> 1);
    const auto& src = mip_buffers.back();
    std::vector<uint8_t> dst(static_cast<size_t>(nw) * nh * 4u);
    for (uint32_t y = 0; y < nh; ++y) {
      const uint32_t sy0 = std::min(y * 2u, mh - 1u);
      const uint32_t sy1 = std::min(y * 2u + 1u, mh - 1u);
      for (uint32_t x = 0; x < nw; ++x) {
        const uint32_t sx0 = std::min(x * 2u, mw - 1u);
        const uint32_t sx1 = std::min(x * 2u + 1u, mw - 1u);
        const uint8_t* p00 = &src[(sy0 * mw + sx0) * 4u];
        const uint8_t* p10 = &src[(sy0 * mw + sx1) * 4u];
        const uint8_t* p01 = &src[(sy1 * mw + sx0) * 4u];
        const uint8_t* p11 = &src[(sy1 * mw + sx1) * 4u];
        uint8_t* out = &dst[(y * nw + x) * 4u];
        for (int c = 0; c < 4; ++c) {
          out[c] = static_cast<uint8_t>((uint32_t(p00[c]) + p10[c] + p01[c] + p11[c] + 2u) >> 2);
        }
      }
    }
    mip_buffers.push_back(std::move(dst));
    mip_descs.push_back({nullptr, static_cast<uint32_t>(mip_buffers.back().size()), nw, nh});
    mw = nw;
    mh = nh;
  }
  for (size_t i = 0; i < mip_descs.size(); ++i) {
    mip_descs[i].data = mip_buffers[i].data();
  }

  rex::graphics::NativeTextureDesc desc{};
  desc.format = rex::graphics::NativeTextureFormat::kRGBA8Unorm;
  desc.width = base_w;
  desc.height = base_h;
  desc.mips = mip_descs.data();
  desc.mip_count = static_cast<uint32_t>(mip_descs.size());
  const uint64_t handle = native->RegisterNativeTexture(desc);
  if (!handle) return false;
  tex.width = base_w;
  tex.height = base_h;
  tex.mips = desc.mip_count;
  tex.native_tex_handle = handle;
  thaw::highpoly::WarnBoth(
      "[NPC-NATIVE-TEX] Uploaded native image %ux%u (%u mips, RGBA8) '%s' -> handle=%llu (0 B guest RAM)",
      base_w, base_h, desc.mip_count, path.c_str(), static_cast<unsigned long long>(handle));
  return true;
}

// =============================================================================
// Multi-NPC Runtime Structures & Guest Arenas
// =============================================================================
struct RuntimeLoadedSkin {
  std::string filename;
  uint32_t skin_key{0};
  uint32_t key16{0};
  uint32_t tex_dict{0};
  uint32_t cscene{0};
  uint32_t sscene{0};
};

struct SharedNpcModel {
  std::string path_key;
  thaw::highpoly::HpModel model;
  // Static guest allocations per (submesh_idx, batch_idx) -> IB guest addr,
  // and per (submesh_idx | (stride1 << 16)) -> adapted VB1 guest addr
  std::vector<std::vector<uint32_t>> static_ib_guest;
  std::unordered_map<uint32_t, uint32_t> static_vb1_by_key;
};

struct NpcEntry {
  std::string id;
  std::vector<uint32_t> target_skins;
  std::vector<uint32_t> hide_skins;
  std::unordered_set<uint32_t> target_skin_set;
  std::unordered_set<uint32_t> keep_skin_set;
  bool hide_global{false};
  bool hide_other_parts{false};
  int model_idx{-1};
  std::vector<int> tex_indices;         // diffuse indices into shared_textures
  std::vector<int> normal_tex_indices;  // tangent-space normal map indices into shared_textures
  std::vector<int> orm_tex_indices;     // glTF ORM/metallic-roughness indices into shared_textures
  std::vector<int> submesh_tex_idx;
  uint64_t native_mesh_handle{0};       // 64-bit native Vulkan mesh handle (Phase 1)
  float scale_x{1.0f};
  float scale_y{1.0f};
  float scale_z{1.0f};
  float tint_scale{1.0f};
};

struct SSceneResolution {
  int target_npc_idx{-1};
  int hide_npc_idx{-1};
  uint32_t anchor_chunk{0};
  uint8_t anchor_s1{28};
};

struct NpcSubmeshDraw {
  uint32_t tex_obj{0};
  uint8_t s1{28};
  std::vector<uint32_t> batch_descs;
  std::vector<uint32_t> vb1_structs;
};

struct LiveSSceneState {
  uint32_t cmodel{0};
  uint32_t pal_addr{0};
  uint32_t pal_bones{0};
};

struct CachedFrameDraw {
  std::vector<NpcSubmeshDraw> submesh_draws;
};

class NpcRuntimeRegistry {
 public:
  static constexpr uint32_t kNumSlots = 4;
  static constexpr uint32_t kDynSlotBytes = 12u * 1024u * 1024u; // 12 MB/frame-slot -> 48 MB ring
  static constexpr uint32_t kStaticArenaBytes = 16u * 1024u * 1024u;

  std::mutex mutex;
  std::unordered_map<uint32_t, RuntimeLoadedSkin> sscene_to_skin;
  std::unordered_map<uint32_t, uint32_t> chunk_to_sscene;
  std::unordered_map<uint32_t, LiveSSceneState> sscene_to_live;
  std::unordered_map<uint32_t, int> target_skin_to_npc;
  std::unordered_map<uint32_t, std::vector<int>> hide_skin_to_npcs;
  struct CModelOwner {
    int npc_idx{-1};
    uint64_t last_frame{0};
  };
  std::unordered_map<uint32_t, CModelOwner> cmodel_to_npc;
  std::unordered_map<uint32_t, SSceneResolution> sscene_res_cache;

  std::vector<NpcEntry> npcs;
  std::vector<SharedNpcModel> shared_models;
  std::unordered_map<std::string, int> model_path_to_idx;
  std::vector<HptexAsset> shared_textures;
  std::unordered_map<std::string, int> tex_path_to_idx;
  std::string manifest_root;
  bool manifest_loaded{false};
  bool manifest_attempted{false};
  std::atomic<bool> has_active_npcs_{false};
  bool arenas_allocated{false};
  bool native_gpu_mode{false};

  // Lock-free fast check used on every world/character draw call.
  inline bool HasActiveNpcs() const {
    return has_active_npcs_.load(std::memory_order_relaxed);
  }

  uint64_t native_cache_frame{UINT64_MAX};
  std::unordered_map<uint64_t, uint32_t> native_token_cache;

  uint32_t static_arena_guest{0};
  uint32_t static_arena_cursor{0};
  uint32_t dyn_arena_guest{0};
  uint64_t slot_last_frame[kNumSlots]{};
  uint32_t slot_cursor[kNumSlots]{};
  std::unordered_map<uint64_t, CachedFrameDraw> slot_draw_cache[kNumSlots];

  // Step 2 standalone test texture
  HptexAsset step2_test_tex;
  bool step2_test_attempted{false};

  void RegisterLoadedSkin(const uint8_t* base,
                          const std::string& raw_name,
                          uint32_t key16,
                          uint32_t cscene,
                          uint32_t tex_dict,
                          uint32_t sscene) {
    if (!sscene) return;
    uint32_t parsed_key = 0;
    const uint32_t effective_key = TryParseSignedDecimalKey(raw_name, parsed_key) ? parsed_key : key16;
    std::lock_guard<std::mutex> lk(mutex);
    if (sscene_to_skin.size() >= 8192) return;
    sscene_to_skin[sscene] = RuntimeLoadedSkin{raw_name, effective_key, key16, tex_dict, cscene, sscene};
    // Clear cached sscene resolution if an address gets reused on level reload
    sscene_res_cache.erase(sscene);
    // Index small character/object sScene chunk pointers for sub_821B5488 world-pass interception.
    if (base && NpcGuestReadable(sscene + 36, 4)) {
      const uint32_t chunk_cnt = thaw::highpoly::ReadU32BE(base, sscene + 32);
      const uint32_t chunk_arr = thaw::highpoly::ReadU32BE(base, sscene + 28);
      if (chunk_arr && chunk_cnt > 0 && chunk_cnt <= 256 &&
          NpcGuestReadable(chunk_arr, chunk_cnt * 4u)) {
        for (uint32_t i = 0; i < chunk_cnt; ++i) {
          const uint32_t ch = thaw::highpoly::ReadU32BE(base, chunk_arr + i * 4u);
          if (ch) chunk_to_sscene[ch] = sscene;
        }
      }
    }
  }

  void RecordLiveSSceneState(uint32_t sscene, uint32_t cmodel, uint32_t pal_addr, uint32_t pal_bones) {
    if (!sscene || !pal_addr || pal_bones == 0 || pal_bones > 64) return;
    std::lock_guard<std::mutex> lk(mutex);
    sscene_to_live[sscene] = LiveSSceneState{cmodel, pal_addr, pal_bones};
  }

  bool LookupChunkLiveContext(const uint8_t* base,
                              uint32_t chunk_ptr,
                              uint32_t& out_sscene,
                              uint32_t& out_cmodel,
                              uint32_t& out_pal,
                              uint32_t& out_bones) {
    if (!chunk_ptr) return false;
    std::lock_guard<std::mutex> lk(mutex);
    auto it_ch = chunk_to_sscene.find(chunk_ptr);
    if (it_ch == chunk_to_sscene.end()) return false;
    out_sscene = it_ch->second;
    auto it_lv = sscene_to_live.find(out_sscene);
    if (it_lv == sscene_to_live.end()) return false;
    if (!it_lv->second.pal_addr || it_lv->second.pal_bones == 0 ||
        !NpcGuestReadable(it_lv->second.pal_addr, it_lv->second.pal_bones * 64u)) {
      return false;
    }
    out_cmodel = it_lv->second.cmodel;
    out_pal = it_lv->second.pal_addr;
    out_bones = it_lv->second.pal_bones;
    (void)base;
    return true;
  }

  bool IsChunkHiddenWithoutPalette(uint32_t chunk_ptr) {
    if (!chunk_ptr || !manifest_loaded) return false;
    std::lock_guard<std::mutex> lk(mutex);
    auto it_ch = chunk_to_sscene.find(chunk_ptr);
    if (it_ch == chunk_to_sscene.end()) return false;
    auto it_sk = sscene_to_skin.find(it_ch->second);
    if (it_sk == sscene_to_skin.end()) return false;
    const uint32_t skin_key = it_sk->second.skin_key;
    const uint32_t key16 = it_sk->second.key16;
    auto it_h = hide_skin_to_npcs.find(skin_key);
    if (it_h == hide_skin_to_npcs.end() && key16 != skin_key) {
      it_h = hide_skin_to_npcs.find(key16);
    }
    if (it_h == hide_skin_to_npcs.end()) return false;
    for (int h_npc : it_h->second) {
      if (npcs[h_npc].hide_global) return true;
    }
    return false;
  }

  void ClearRuntimeSceneCaches() {
    std::lock_guard<std::mutex> lk(mutex);
    cmodel_to_npc.clear();
    sscene_res_cache.clear();
    sscene_to_live.clear();
    native_token_cache.clear();
    native_cache_frame = UINT64_MAX;
    for (uint32_t s = 0; s < kNumSlots; ++s) {
      slot_draw_cache[s].clear();
      slot_cursor[s] = 0;
      slot_last_frame[s] = 0;
    }
  }

  uint32_t EnsureStep2TestTex(const std::string& path) {
    std::lock_guard<std::mutex> lk(mutex);
    if (step2_test_tex.guest_tex_obj != 0) return step2_test_tex.guest_tex_obj;
    if (step2_test_attempted) return 0;
    step2_test_attempted = true;
    if (!LoadHptexFile(path, step2_test_tex)) {
      thaw::highpoly::WarnBoth("[NPC-TEX-ERR] Failed to load Step 2 HPTX test file '%s'", path.c_str());
      return 0;
    }
    if (!UploadHptexToGuest(step2_test_tex)) return 0;
    return step2_test_tex.guest_tex_obj;
  }

  bool EnsureInitialized() {
    std::lock_guard<std::mutex> lk(mutex);
    if (manifest_attempted) return manifest_loaded;
    manifest_attempted = true;

    std::vector<std::string> candidates = {
        thaw_paths::Path("mods/npcs/manifest.json"),
        "mods/npcs/manifest.json",
        "../../mods/npcs/manifest.json",
    };
    std::string chosen_manifest;
    std::string json_text;
    for (const auto& p : candidates) {
      std::ifstream f(p);
      if (f.is_open()) {
        std::ostringstream ss;
        ss << f.rdbuf();
        json_text = ss.str();
        chosen_manifest = p;
        manifest_root = std::filesystem::path(p).parent_path().string();
        break;
      }
    }
    if (chosen_manifest.empty()) {
      REXLOG_CAT_INFO(::rex::log::core(), "[NPC] No mods/npcs/manifest.json found; vanilla NPCs active.");
      return false;
    }

    minijson::Value root;
    minijson::Parser parser{json_text};
    if (!parser.parse(root)) {
      thaw::highpoly::WarnBoth("[NPC-ERR] Failed to parse manifest JSON '%s'", chosen_manifest.c_str());
      return false;
    }
    const auto* npcs_val = root.get("npcs");
    if (!npcs_val || npcs_val->kind != minijson::Value::kArray || npcs_val->arr.empty()) {
      thaw::highpoly::WarnBoth("[NPC] Manifest '%s' has 0 entries.", chosen_manifest.c_str());
      return false;
    }

    const bool use_native = ShouldUseNativeGpuSkinning();
    auto* native_renderer = use_native ? ThawGetNativeRenderer() : nullptr;
    native_gpu_mode = use_native && (native_renderer != nullptr);
    if (native_gpu_mode) {
      thaw::highpoly::WarnBoth(
          "[NPC-NATIVE] Phase 1 64-bit Vulkan GPU skinning active (0 B Xbox 360 physical RAM).");
    }

    for (const auto& item : npcs_val->arr) {
      if (item.kind != minijson::Value::kObject) continue;
      NpcEntry entry;
      if (const auto* v = item.get("id")) entry.id = v->as_str();
      if (const auto* v = item.get("hide_global")) entry.hide_global = v->as_bool(false);
      if (const auto* v = item.get("hide_other_parts")) entry.hide_other_parts = v->as_bool(false);
      if (const auto* v = item.get("target_skins"); v && v->kind == minijson::Value::kArray) {
        for (const auto& tok : v->arr) {
          if (tok.kind == minijson::Value::kString && !tok.str.empty()) {
            const uint32_t k = ParseSkinToken(tok.str);
            entry.target_skins.push_back(k);
            entry.target_skin_set.insert(k);
          }
        }
      }
      if (const auto* v = item.get("hide_skins"); v && v->kind == minijson::Value::kArray) {
        for (const auto& tok : v->arr) {
          if (tok.kind == minijson::Value::kString && !tok.str.empty()) {
            entry.hide_skins.push_back(ParseSkinToken(tok.str));
          }
        }
      }
      if (const auto* v = item.get("keep_skins"); v && v->kind == minijson::Value::kArray) {
        for (const auto& tok : v->arr) {
          if (tok.kind == minijson::Value::kString && !tok.str.empty()) {
            entry.keep_skin_set.insert(ParseSkinToken(tok.str));
          }
        }
      }
      const auto* wpc_val = item.get("wpc_dir");
      if (wpc_val && wpc_val->kind == minijson::Value::kString && !wpc_val->str.empty() &&
          !entry.target_skins.empty()) {
        if (!native_gpu_mode || !native_renderer) {
          thaw::highpoly::WarnBoth("[NPC-WARN] Skipping reTHAWed wpc_dir='%s' for npc='%s' (native GPU skinning disabled)",
                                   wpc_val->str.c_str(), entry.id.c_str());
          continue;
        }
        thaw::custom_skaters::LoadedWpcNpcMesh wpc_loaded;
        if (!thaw::custom_skaters::LoadWpcSkaterDirForNpc(wpc_val->str, native_renderer, wpc_loaded)) {
          thaw::highpoly::WarnBoth("[NPC-ERR] Failed to load reTHAWed wpc_dir='%s' for npc='%s'",
                                   wpc_val->str.c_str(), entry.id.c_str());
          continue;
        }
        entry.native_mesh_handle = wpc_loaded.native_mesh_handle;
        entry.scale_x = wpc_loaded.scale_x;
        entry.scale_y = wpc_loaded.scale_y;
        entry.scale_z = wpc_loaded.scale_z;
        entry.tint_scale = 1.50f;

        const int npc_idx = static_cast<int>(npcs.size());
        for (uint32_t k : entry.target_skins) target_skin_to_npc[k] = npc_idx;
        for (uint32_t k : entry.hide_skins) hide_skin_to_npcs[k].push_back(npc_idx);

        thaw::highpoly::WarnBoth(
            "[NPC-REG] Registered #%d id='%s' (reTHAWed WPC '%s'): submeshes=%u verts=%u tris=%u scale=(%.2f,%.2f,%.2f) targets=%zu native_mesh=%llu",
            npc_idx, entry.id.c_str(), wpc_val->str.c_str(),
            wpc_loaded.submesh_count, wpc_loaded.vert_count, wpc_loaded.tri_count,
            entry.scale_x, entry.scale_y, entry.scale_z,
            entry.target_skins.size(),
            static_cast<unsigned long long>(entry.native_mesh_handle));

        npcs.push_back(std::move(entry));
        continue;
      }

      const auto* mesh_val = item.get("mesh");
      if (!mesh_val || mesh_val->kind != minijson::Value::kString || entry.target_skins.empty()) continue;

      const std::string mesh_path = manifest_root + "/" + mesh_val->str;
      if (auto it_m = model_path_to_idx.find(mesh_path); it_m != model_path_to_idx.end()) {
        entry.model_idx = it_m->second;
      } else {
        SharedNpcModel smod;
        smod.path_key = mesh_path;
        smod.model.name = entry.id;
        smod.model.stage = "npc";
        if (!thaw::highpoly::LoadHpMesh(mesh_path, smod.model)) {
          thaw::highpoly::WarnBoth("[NPC-ERR] Failed to load HPMESH '%s' for npc='%s'", mesh_path.c_str(), entry.id.c_str());
          continue;
        }
        smod.static_ib_guest.resize(smod.model.submeshes.size());
        entry.model_idx = static_cast<int>(shared_models.size());
        model_path_to_idx[mesh_path] = entry.model_idx;
        shared_models.push_back(std::move(smod));
      }

      auto load_tex_array = [&](const char* key_name, std::vector<int>& out_indices, bool native_only) {
        if (native_only && !native_gpu_mode) return;
        const auto* tarr = item.get(key_name);
        if (!tarr || tarr->kind != minijson::Value::kArray) return;
        for (const auto& tv : tarr->arr) {
          int tidx = -1;
          if (tv.kind == minijson::Value::kString && !tv.str.empty()) {
            const std::string tp = manifest_root + "/" + tv.str;
            if (auto it_t = tex_path_to_idx.find(tp); it_t != tex_path_to_idx.end()) {
              tidx = it_t->second;
            } else {
              HptexAsset asset;
              bool loaded_tex = false;
              if (native_gpu_mode) {
                const std::string ext = LowercaseExt(tp);
                if (ext == ".hptex") {
                  loaded_tex = LoadHptexFile(tp, asset) && UploadHptexToNative(asset, native_renderer);
                } else if (ext == ".dds") {
                  loaded_tex = UploadDdsToNative(tp, asset, native_renderer);
                } else {
                  loaded_tex = UploadImageFileToNative(tp, asset, native_renderer);
                }
              } else {
                loaded_tex = LoadHptexFile(tp, asset) && UploadHptexToGuest(asset);
              }
              if (loaded_tex) {
                tidx = static_cast<int>(shared_textures.size());
                tex_path_to_idx[tp] = tidx;
                shared_textures.push_back(std::move(asset));
              } else {
                thaw::highpoly::WarnBoth("[NPC-WARN] Failed loading texture '%s' (%s) for npc='%s'",
                                         tp.c_str(), key_name, entry.id.c_str());
              }
            }
          }
          out_indices.push_back(tidx);
        }
      };
      load_tex_array("textures", entry.tex_indices, false);
      load_tex_array("normal_textures", entry.normal_tex_indices, true);
      load_tex_array("orm_textures", entry.orm_tex_indices, true);

      const auto& mdl = shared_models[entry.model_idx].model;
      entry.submesh_tex_idx.assign(mdl.submeshes.size(), entry.tex_indices.empty() ? -1 : 0);
      if (const auto* starr = item.get("submesh_textures"); starr && starr->kind == minijson::Value::kArray) {
        for (size_t si = 0; si < mdl.submeshes.size() && si < starr->arr.size(); ++si) {
          entry.submesh_tex_idx[si] = starr->arr[si].as_int(-1);
        }
      }

      const int npc_idx = static_cast<int>(npcs.size());
      for (uint32_t k : entry.target_skins) target_skin_to_npc[k] = npc_idx;
      for (uint32_t k : entry.hide_skins) hide_skin_to_npcs[k].push_back(npc_idx);

      if (native_gpu_mode && native_renderer) {
        RegisterNpcNativeMesh(entry, native_renderer);
      }

      uint32_t total_v = 0, total_t = 0;
      for (const auto& sm : mdl.submeshes) {
        total_v += sm.vert_count;
        total_t += sm.index_count / 3;
      }
      thaw::highpoly::WarnBoth(
          "[NPC-REG] Registered #%d id='%s': submeshes=%zu verts=%u tris=%u textures=%zu targets=%zu hides=%zu hide_other=%d native_mesh=%llu",
          npc_idx, entry.id.c_str(), mdl.submeshes.size(), total_v, total_t,
          entry.tex_indices.size(), entry.target_skins.size(), entry.hide_skins.size(),
          entry.hide_other_parts ? 1 : 0,
          static_cast<unsigned long long>(entry.native_mesh_handle));

      npcs.push_back(std::move(entry));
    }

    if (npcs.empty()) return false;
    if (!native_gpu_mode) {
      if (!AllocateNpcArenas()) return false;
    }
    manifest_loaded = true;
    has_active_npcs_.store(true, std::memory_order_release);
    return true;
  }

  void RegisterNpcNativeMesh(NpcEntry& entry, rex::graphics::INativeRenderer* native) {
    if (!native || entry.model_idx < 0 ||
        entry.model_idx >= static_cast<int>(shared_models.size())) {
      return;
    }
    const auto& mdl = shared_models[entry.model_idx].model;
    std::vector<std::vector<rex::graphics::NativeSkinnedVertex>> sub_verts;
    std::vector<std::vector<uint32_t>> sub_indices;
    std::vector<rex::graphics::NativeMeshSubmeshDesc> sub_descs;
    sub_verts.reserve(mdl.submeshes.size());
    sub_indices.reserve(mdl.submeshes.size());
    sub_descs.reserve(mdl.submeshes.size());

    for (size_t si = 0; si < mdl.submeshes.size(); ++si) {
      const auto& sm = mdl.submeshes[si];
      if (sm.vert_count == 0 || sm.index_count == 0 || sm.verts.size() < sm.vert_count) continue;

      std::vector<rex::graphics::NativeSkinnedVertex> verts(sm.vert_count);
      const uint32_t s1 = sm.stride1;
      for (uint32_t vi = 0; vi < sm.vert_count; ++vi) {
        const auto& sv = sm.verts[vi];
        auto& dv = verts[vi];
        dv.pos[0] = sv.pos[0];
        dv.pos[1] = sv.pos[1];
        dv.pos[2] = sv.pos[2];
        dv.norm[0] = sv.norm[0];
        dv.norm[1] = sv.norm[1];
        dv.norm[2] = sv.norm[2];
        dv.tan[0] = sv.tan[0];
        dv.tan[1] = sv.tan[1];
        dv.tan[2] = sv.tan[2];
        dv.u = 0.0f;
        dv.v = 0.0f;
        dv.color = 0xFFFFFFFFu;
        if (s1 >= 12u && (vi + 1u) * s1 <= sm.uv_data.size()) {
          const uint8_t* src = sm.uv_data.data() + vi * s1;
          std::memcpy(&dv.color, src, 4);  // <4B RGBA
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
        if (wsum == 0) {
          dv.weights[0] = 65535u;
        }
        dv.pad = 0;
      }

      std::vector<uint32_t> indices;
      const size_t src_icnt = !sm.indices32.empty() ? sm.indices32.size() : sm.indices.size();
      auto get_idx = [&](size_t k) -> uint32_t {
        return !sm.indices32.empty() ? sm.indices32[k] : static_cast<uint32_t>(sm.indices[k]);
      };
      if (sm.prim_type == 6u) {
        // Expand triangle strip to 32-bit triangle list
        indices.reserve(src_icnt * 3u);
        for (size_t k = 0; k + 2 < src_icnt; ++k) {
          uint32_t i0 = get_idx(k);
          uint32_t i1 = get_idx(k + 1);
          uint32_t i2 = get_idx(k + 2);
          if (i0 == i1 || i1 == i2 || i0 == i2) continue;
          if (k & 1u) std::swap(i1, i2);
          indices.push_back(i0);
          indices.push_back(i1);
          indices.push_back(i2);
        }
      } else {
        indices.resize(src_icnt);
        for (size_t k = 0; k < src_icnt; ++k) {
          indices[k] = get_idx(k);
        }
      }
      if (indices.size() < 3) continue;

      uint64_t diff_tex = 0;
      uint64_t norm_tex = 0;
      uint64_t orm_tex = 0;
      const int local_ti = (si < entry.submesh_tex_idx.size()) ? entry.submesh_tex_idx[si] : -1;
      auto resolve_tex = [&](const std::vector<int>& vec) -> uint64_t {
        if (local_ti >= 0 && local_ti < static_cast<int>(vec.size())) {
          const int global_ti = vec[local_ti];
          if (global_ti >= 0 && global_ti < static_cast<int>(shared_textures.size())) {
            return shared_textures[global_ti].native_tex_handle;
          }
        }
        return 0;
      };
      diff_tex = resolve_tex(entry.tex_indices);
      norm_tex = resolve_tex(entry.normal_tex_indices);
      orm_tex = resolve_tex(entry.orm_tex_indices);

      sub_verts.push_back(std::move(verts));
      sub_indices.push_back(std::move(indices));
      rex::graphics::NativeMeshSubmeshDesc sd{};
      sd.vertex_count = static_cast<uint32_t>(sub_verts.back().size());
      sd.index_count = static_cast<uint32_t>(sub_indices.back().size());
      sd.diffuse_texture = diff_tex;
      sd.normal_texture = norm_tex;
      sd.orm_texture = orm_tex;
      sd.metallic_factor = orm_tex ? 1.0f : 0.0f;
      sd.roughness_factor = 1.0f;
      sd.flags = 0;
      sub_descs.push_back(sd);
    }

    if (sub_descs.empty()) return;
    for (size_t i = 0; i < sub_descs.size(); ++i) {
      sub_descs[i].vertices = sub_verts[i].data();
      sub_descs[i].indices = sub_indices[i].data();
    }
    rex::graphics::NativeMeshDesc mesh_desc{};
    mesh_desc.submesh_count = static_cast<uint32_t>(sub_descs.size());
    mesh_desc.submeshes = sub_descs.data();
    entry.native_mesh_handle = native->RegisterNativeSkinnedMesh(mesh_desc);
  }

  bool AllocateNpcArenas() {
    if (arenas_allocated) return true;
    auto* mem = rex::system::kernel_memory();
    if (!mem) return false;
    auto* pheap = mem->LookupHeapByType(true, 64 * 1024);
    auto* vbase = mem->virtual_membase();
    if (!pheap || !vbase) return false;

    const uint32_t dyn_bytes = kNumSlots * kDynSlotBytes;
    if (!pheap->Alloc(kStaticArenaBytes, 0x10000,
                      rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                      rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite,
                      false, &static_arena_guest) ||
        !pheap->Alloc(dyn_bytes, 0x10000,
                      rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                      rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite,
                      false, &dyn_arena_guest)) {
      thaw::highpoly::WarnBoth("[NPC-ERR] Failed to allocate NPC guest arenas (%u + %u B)!",
                               kStaticArenaBytes, dyn_bytes);
      return false;
    }
    std::memset(vbase + static_arena_guest, 0, kStaticArenaBytes);
    std::memset(vbase + dyn_arena_guest, 0, dyn_bytes);
    static_arena_cursor = 0;

    // Pre-upload all unique shared submesh index buffers (IBs) ONCE into static_arena_guest
    for (size_t mi = 0; mi < shared_models.size(); ++mi) {
      auto& smod = shared_models[mi];
      for (size_t si = 0; si < smod.model.submeshes.size(); ++si) {
        const auto& sm = smod.model.submeshes[si];
        smod.static_ib_guest[si].resize(sm.batches.size(), 0);
        for (size_t bi = 0; bi < sm.batches.size(); ++bi) {
          const auto& b = sm.batches[bi];
          const uint32_t ib_bytes = thaw::highpoly::Align(b.index_count * 2u, 16u);
          if (static_arena_cursor + ib_bytes > kStaticArenaBytes) {
            thaw::highpoly::WarnBoth("[NPC-ERR] Static arena overflow while uploading IB!");
            return false;
          }
          const uint32_t ib_guest = static_arena_guest + static_arena_cursor;
          static_arena_cursor += ib_bytes;
          for (uint32_t ii = 0; ii < b.index_count; ++ii) {
            thaw::highpoly::WriteU16(vbase, ib_guest + ii * 2u, b.local_indices[ii]);
          }
          smod.static_ib_guest[si][bi] = ib_guest;
        }
      }
    }

    arenas_allocated = true;
    thaw::highpoly::WarnBoth(
        "[NPC-ARENA] Allocated static=0x%08x (%.1f MB, used=%u B, models=%zu, textures=%zu) + dyn_ring=0x%08x (%u x %.1f MB = %.1f MB)",
        static_arena_guest, kStaticArenaBytes / (1024.0 * 1024.0), static_arena_cursor,
        shared_models.size(), shared_textures.size(),
        dyn_arena_guest, kNumSlots, kDynSlotBytes / (1024.0 * 1024.0), dyn_bytes / (1024.0 * 1024.0));
    return true;
  }

  // Upload/adapt Stream 1 (RGBA + UV pairs) to exact vanilla live_s1 ONCE per (shared_model, submesh, live_s1)
  uint32_t GetOrStageStaticVB1(uint8_t* base, int model_idx, size_t sm_idx, uint8_t live_s1) {
    auto& smod = shared_models[model_idx];
    const uint32_t key = (static_cast<uint32_t>(sm_idx) << 16) | live_s1;
    auto it = smod.static_vb1_by_key.find(key);
    if (it != smod.static_vb1_by_key.end()) return it->second;

    const auto& sm = smod.model.submeshes[sm_idx];
    const uint32_t vcnt = sm.vert_count;
    const uint32_t vb1_bytes = thaw::highpoly::Align(vcnt * static_cast<uint32_t>(live_s1), 16u);
    if (static_arena_cursor + vb1_bytes > kStaticArenaBytes) {
      thaw::highpoly::WarnBoth("[NPC-ERR] Static arena overflow while uploading VB1 (need %u B)!", vb1_bytes);
      return 0;
    }
    const uint32_t vb1_guest = static_arena_guest + static_arena_cursor;
    static_arena_cursor += vb1_bytes;

    if (live_s1 == sm.stride1 && sm.uv_data.size() >= vcnt * sm.stride1) {
      std::memcpy(base + vb1_guest, sm.uv_data.data(), vcnt * live_s1);
    } else {
      const uint32_t src_s1 = sm.stride1;
      const uint32_t src_uvs = (src_s1 >= 12u) ? ((src_s1 - 4u) / 8u) : 0u;
      const uint32_t dst_uvs = (live_s1 >= 12u) ? ((live_s1 - 4u) / 8u) : 0u;
      for (uint32_t vi = 0; vi < vcnt; ++vi) {
        const uint8_t* src = sm.uv_data.data() + vi * src_s1;
        uint8_t* dst = base + vb1_guest + vi * live_s1;
        std::memset(dst, 0, live_s1);
        if (src_s1 >= 4 && live_s1 >= 4) {
          std::memcpy(dst, src, 4);  // RGBA
        }
        for (uint32_t u = 0; u < dst_uvs && src_uvs > 0; ++u) {
          const uint32_t su = (u < src_uvs) ? u : 0u;
          std::memcpy(dst + 4 + u * 8, src + 4 + su * 8, 8);
        }
      }
    }
    smod.static_vb1_by_key[key] = vb1_guest;
    return vb1_guest;
  }

  // Must be called with mutex held OR inspects safely; locks internally.
  SSceneResolution ResolveSScene(const uint8_t* base,
                                 uint32_t inst_cmodel,
                                 uint32_t sscene,
                                 uint64_t current_frame) {
    std::lock_guard<std::mutex> lk(mutex);
    auto it_sk = sscene_to_skin.find(sscene);
    if (it_sk == sscene_to_skin.end()) return {};
    const uint32_t skin_key = it_sk->second.skin_key;
    const uint32_t key16 = it_sk->second.key16;

    auto it_t = target_skin_to_npc.find(skin_key);
    if (it_t == target_skin_to_npc.end() && key16 != skin_key) {
      it_t = target_skin_to_npc.find(key16);
    }
    if (it_t != target_skin_to_npc.end()) {
      if (inst_cmodel) cmodel_to_npc[inst_cmodel] = {it_t->second, current_frame};
      auto it_res = sscene_res_cache.find(sscene);
      if (it_res != sscene_res_cache.end() && it_res->second.anchor_chunk != 0) {
        return it_res->second;
      }
      // Find anchor chunk in sScene chunk pointer array (sscene+28 array, sscene+32 count)
      SSceneResolution res;
      res.target_npc_idx = it_t->second;
      const uint32_t chunk_cnt = thaw::highpoly::ReadU32BE(base, sscene + 32);
      const uint32_t chunk_arr = thaw::highpoly::ReadU32BE(base, sscene + 28);
      uint16_t best_vcnt = 0;
      uint32_t best_ch = 0;
      uint8_t best_s1 = 28;
      if (chunk_arr && chunk_cnt > 0 && chunk_cnt <= 256) {
        for (uint32_t i = 0; i < chunk_cnt; ++i) {
          const uint32_t ch = thaw::highpoly::ReadU32BE(base, chunk_arr + i * 4);
          if (!ch) continue;
          const uint16_t vcnt = __builtin_bswap16(*reinterpret_cast<const uint16_t*>(base + ch + 34));
          const uint32_t prim = thaw::highpoly::ReadU32BE(base, ch + 40);
          const uint8_t s1 = *(base + ch + 110);
          if ((prim == 6 || prim == 4) && s1 >= 20 && vcnt >= best_vcnt) {
            best_vcnt = vcnt;
            best_ch = ch;
            best_s1 = s1;
          }
        }
        if (!best_ch) {
          best_ch = thaw::highpoly::ReadU32BE(base, chunk_arr);
          if (best_ch) best_s1 = *(base + best_ch + 110);
        }
      }
      res.anchor_chunk = best_ch;
      res.anchor_s1 = best_s1 ? best_s1 : 28;
      sscene_res_cache[sscene] = res;
      return res;
    }

    auto is_fresh = [current_frame](const CModelOwner& o) -> bool {
      return current_frame <= o.last_frame + 2ull;
    };
    auto it_h = hide_skin_to_npcs.find(skin_key);
    if (it_h == hide_skin_to_npcs.end() && key16 != skin_key) {
      it_h = hide_skin_to_npcs.find(key16);
    }
    if (it_h != hide_skin_to_npcs.end()) {
      SSceneResolution res;
      int owner_npc = -1;
      if (inst_cmodel) {
        auto it_cm = cmodel_to_npc.find(inst_cmodel);
        if (it_cm != cmodel_to_npc.end() && is_fresh(it_cm->second)) {
          owner_npc = it_cm->second.npc_idx;
        }
      }
      for (int h_npc : it_h->second) {
        if (owner_npc == h_npc || npcs[h_npc].hide_global) {
          res.hide_npc_idx = h_npc;
          return res;
        }
      }
      return res;
    }
    if (inst_cmodel) {
      auto it_cm = cmodel_to_npc.find(inst_cmodel);
      if (it_cm != cmodel_to_npc.end() && is_fresh(it_cm->second)) {
        const auto& owner = npcs[it_cm->second.npc_idx];
        const bool is_target =
            owner.target_skin_set.count(skin_key) || owner.target_skin_set.count(key16);
        const bool is_keep =
            owner.keep_skin_set.count(skin_key) || owner.keep_skin_set.count(key16);
        if (owner.hide_other_parts && !is_target && !is_keep) {
          SSceneResolution res;
          res.hide_npc_idx = it_cm->second.npc_idx;
          return res;
        }
      }
    }
    return {};
  }

  // Phase 1 native 64-bit GPU skinning path.
  // Returns true if handled (out_token == 0 means hidden/cancelled; > 0 means emit anchor draw
  // tagged with c240 = { kNativeSkinnedDrawMagic, out_token, 0, 0 }).
  // Returns false if vanilla draw or legacy CPU fallback should run.
  bool PrepareNativeNpcDraw(uint32_t chunk_ptr,
                            uint32_t inst_cmodel,
                            uint32_t inst_sscene,
                            uint32_t pal_addr,
                            uint32_t pal_num_bones,
                            uint64_t frame_index,
                            uint8_t* base,
                            uint32_t& out_token) {
    out_token = 0;
    if (!EnsureInitialized() || !native_gpu_mode || !inst_sscene) return false;
    auto* native = ThawGetNativeRenderer();
    if (!native || !native->SupportsNativeSkinnedMesh()) return false;

    const auto res = ResolveSScene(base, inst_cmodel, inst_sscene, frame_index);
    if (res.hide_npc_idx >= 0) {
      out_token = 0;
      return true;
    }
    if (res.target_npc_idx < 0) return false;
    if (res.anchor_chunk != 0 && chunk_ptr != res.anchor_chunk) {
      out_token = 0;
      return true;
    }
    if (!pal_addr || pal_num_bones == 0) return false;

    std::lock_guard<std::mutex> lk(mutex);
    const auto& npc = npcs[res.target_npc_idx];
    if (npc.native_mesh_handle == 0) return false;

    if (native_cache_frame != frame_index) {
      native_cache_frame = frame_index;
      native_token_cache.clear();
    }
    const uint64_t cache_key = (static_cast<uint64_t>(pal_addr) << 32) | chunk_ptr;
    if (auto it = native_token_cache.find(cache_key); it != native_token_cache.end()) {
      out_token = it->second;
      return true;
    }

    const uint32_t bone_count = std::min(pal_num_bones, 64u);
    if (!NpcGuestReadable(pal_addr, bone_count * 64u)) return false;

    float bones[64 * 16];
    const uint32_t* src_u32 = reinterpret_cast<const uint32_t*>(base + pal_addr);
    uint32_t* dst_u32 = reinterpret_cast<uint32_t*>(bones);
    const uint32_t total_floats = bone_count * 16u;
    for (uint32_t i = 0; i < total_floats; ++i) {
      dst_u32[i] = __builtin_bswap32(src_u32[i]);
    }

    if (std::fabs(npc.scale_x - 1.0f) > 1e-3f ||
        std::fabs(npc.scale_y - 1.0f) > 1e-3f ||
        std::fabs(npc.scale_z - 1.0f) > 1e-3f) {
      for (uint32_t b = 0; b < bone_count; ++b) {
        float* m = bones + b * 16u;
        for (int r = 0; r < 4; ++r) {
          m[r * 4 + 0] *= npc.scale_x;
          m[r * 4 + 1] *= npc.scale_y;
          m[r * 4 + 2] *= npc.scale_z;
        }
      }
    }

    rex::graphics::NativeSkinnedInstanceDesc inst_desc{};
    inst_desc.mesh_handle = npc.native_mesh_handle;
    inst_desc.bone_matrices = bones;
    inst_desc.bone_count = bone_count;
    inst_desc.submesh_mask = 0xFFFFFFFFu;
    inst_desc.tint_color[0] = npc.tint_scale;
    inst_desc.tint_color[1] = npc.tint_scale;
    inst_desc.tint_color[2] = npc.tint_scale;
    inst_desc.tint_color[3] = 1.0f;

    const uint32_t token = native->StageNativeSkinnedDraw(inst_desc);
    if (token == 0) return false;

    static std::unordered_set<uint64_t> s_logged_native_draws;
    const uint64_t lkey = (static_cast<uint64_t>(res.target_npc_idx) << 32) | pal_addr;
    if (s_logged_native_draws.insert(lkey).second) {
      thaw::highpoly::WarnBoth(
          "[NPC-NATIVE-LIVE] GPU-skinned npc='%s' mesh=%llu bones=%u token=%u pal=0x%08x anchor=0x%08x",
          npc.id.c_str(), static_cast<unsigned long long>(npc.native_mesh_handle),
          bone_count, token, pal_addr, chunk_ptr);
    }

    native_token_cache[cache_key] = token;
    out_token = token;
    return true;
  }

  // Returns true if this draw was handled (either cancelled or replaced with custom batches),
  // filling out_groups; returns false if vanilla __imp__sub_821B50F0 should run unchanged.
  bool PrepareNpcDraw(uint32_t chunk_ptr,
                      uint32_t inst_cmodel,
                      uint32_t inst_sscene,
                      uint32_t pal_addr,
                      uint32_t pal_num_bones,
                      uint64_t frame_index,
                      uint8_t* base,
                      std::vector<NpcSubmeshDraw>& out_groups) {
    out_groups.clear();
    if (!EnsureInitialized() || !inst_sscene) return false;

    const auto res = ResolveSScene(base, inst_cmodel, inst_sscene, frame_index);
    if (res.hide_npc_idx >= 0) {
      // Secondary part (e.g. vanilla head/hat) belonging to a replaced full-body NPC -> cancel cleanly
      return true;
    }
    if (res.target_npc_idx < 0) return false;
    if (res.anchor_chunk != 0 && chunk_ptr != res.anchor_chunk) {
      // Extra vanilla chunks of the same target_skin -> cancel cleanly; anchor chunk draws all custom submeshes
      return true;
    }
    if (!pal_addr) return false;

    std::lock_guard<std::mutex> lk(mutex);
    const auto& npc = npcs[res.target_npc_idx];
    const auto& smod = shared_models[npc.model_idx];
    const uint32_t slot = static_cast<uint32_t>(frame_index % kNumSlots);
    const uint32_t slot_base = dyn_arena_guest + slot * kDynSlotBytes;
    if (slot_last_frame[slot] != frame_index) {
      slot_last_frame[slot] = frame_index;
      slot_cursor[slot] = 0;
      slot_draw_cache[slot].clear();
    }

    uint32_t r9 = 0;
    std::memcpy(&r9, base + 0x825D41FC, 4);
    r9 = __builtin_bswap32(r9);

    const uint32_t live_word_0c = thaw::highpoly::ReadU32BE(base, chunk_ptr + 12);
    uint64_t cache_key = (static_cast<uint64_t>(pal_addr) << 32) | chunk_ptr;
    if (r9 == 0) cache_key ^= 0x8000000000000000ULL;
    auto it_c = slot_draw_cache[slot].find(cache_key);
    if (it_c != slot_draw_cache[slot].end()) {
      for (const auto& grp : it_c->second.submesh_draws) {
        for (uint32_t desc : grp.batch_descs) {
          thaw::highpoly::WriteU32(base, desc + 12, live_word_0c);
        }
      }
      out_groups = it_c->second.submesh_draws;
      return true;
    }

    CachedFrameDraw cached;
    for (size_t si = 0; si < smod.model.submeshes.size(); ++si) {
      const auto& sm = smod.model.submeshes[si];
      if (sm.vert_count == 0 || sm.index_count == 0 || sm.batches.empty()) continue;

      const uint8_t live_s1 = res.anchor_s1 ? res.anchor_s1 : static_cast<uint8_t>(sm.stride1);
      const uint32_t vb1_guest = GetOrStageStaticVB1(base, npc.model_idx, si, live_s1);
      if (!vb1_guest) return false;

      const uint32_t num_batches = static_cast<uint32_t>(sm.batches.size());
      const uint32_t desc_area = thaw::highpoly::Align(num_batches * thaw::highpoly::DESC_HEADER_SIZE, 256u);
      const uint32_t vb0_bytes = thaw::highpoly::Align(sm.vert_count * 20u, 256u);
      if (slot_cursor[slot] + desc_area + vb0_bytes > kDynSlotBytes) {
        thaw::highpoly::WarnBoth("[NPC-WARN] Dynamic slot %u exhausted (%u/%u B) on npc='%s'; fallback vanilla.",
                                 slot, slot_cursor[slot] + desc_area + vb0_bytes, kDynSlotBytes, npc.id.c_str());
        return false;
      }

      const uint32_t desc_base = slot_base + slot_cursor[slot];
      const uint32_t vb0_guest = desc_base + desc_area;
      slot_cursor[slot] += desc_area + vb0_bytes;

      float live_cx = sm.sphere_cx, live_cy = sm.sphere_cy, live_cz = sm.sphere_cz;
      float live_rad = std::max(0.5f, sm.sphere_radius);
      thaw::highpoly::SkinSubmeshVertices(sm, frame_index, pal_addr, pal_num_bones, base, vb0_guest,
                                          live_cx, live_cy, live_cz, live_rad);

      NpcSubmeshDraw grp;
      grp.s1 = live_s1;
      const int local_ti = (si < npc.submesh_tex_idx.size()) ? npc.submesh_tex_idx[si] : -1;
      if (local_ti >= 0 && local_ti < static_cast<int>(npc.tex_indices.size())) {
        const int global_ti = npc.tex_indices[local_ti];
        if (global_ti >= 0 && global_ti < static_cast<int>(shared_textures.size())) {
          grp.tex_obj = shared_textures[global_ti].guest_tex_obj;
        }
      }

      for (uint32_t bi = 0; bi < num_batches; ++bi) {
        const auto& b = sm.batches[bi];
        const uint32_t boff = desc_base + bi * thaw::highpoly::DESC_HEADER_SIZE;
        const uint32_t vb0_struct = boff + 0x00;
        const uint32_t vb1_struct = boff + 0x14;
        const uint32_t ib_struct  = boff + 0x28;
        const uint32_t tbl_base   = boff + 0x40;
        const uint32_t tbl_entry  = (r9 != 0) ? (tbl_base + ((r9 - tbl_base) & 31u)) : tbl_base;
        const uint32_t clone_desc = boff + 0x80;

        const uint32_t vb0_guest_b = vb0_guest + b.v_start * 20u;
        const uint32_t vb1_guest_b = vb1_guest + b.v_start * static_cast<uint32_t>(live_s1);
        const uint32_t ib_guest_b  = smod.static_ib_guest[si][bi];
        const uint32_t uv_bytes_b  = b.vert_count * static_cast<uint32_t>(live_s1);

        thaw::highpoly::WriteU32(base, vb0_struct + 0, 0x40010001u);
        thaw::highpoly::WriteU32(base, vb0_struct + 4, 0u);
        thaw::highpoly::WriteU32(base, vb0_struct + 8, 0xFFFF0000u);
        thaw::highpoly::WriteU32(base, vb0_struct + 12, vb0_guest_b | 0x3u);
        thaw::highpoly::WriteU32(base, vb0_struct + 16, (b.vert_count * 20u) | 0x2u);

        thaw::highpoly::WriteU32(base, vb1_struct + 0, 0x40010001u);
        thaw::highpoly::WriteU32(base, vb1_struct + 4, 0u);
        thaw::highpoly::WriteU32(base, vb1_struct + 8, 0xFFFF0000u);
        thaw::highpoly::WriteU32(base, vb1_struct + 12, vb1_guest_b | 0x3u);
        thaw::highpoly::WriteU32(base, vb1_struct + 16, uv_bytes_b | 0x2u);

        thaw::highpoly::WriteU32(base, ib_struct + 0, 0x40020001u);
        thaw::highpoly::WriteU32(base, ib_struct + 4, 1u);
        thaw::highpoly::WriteU32(base, ib_struct + 8, 0xFFFF0000u);
        thaw::highpoly::WriteU32(base, ib_struct + 12, ib_guest_b);
        thaw::highpoly::WriteU32(base, ib_struct + 16, b.index_count * 2u);

        std::memset(base + tbl_entry, 0, 32);
        thaw::highpoly::WriteU32(base, tbl_entry + 0, vb0_struct);
        thaw::highpoly::WriteU32(base, tbl_entry + 4, vb0_struct);
        thaw::highpoly::WriteU32(base, tbl_entry + 8, vb0_struct);
        thaw::highpoly::WriteU32(base, tbl_entry + 12, vb0_struct);
        thaw::highpoly::WriteU8(base, tbl_entry + 28, 0);
        thaw::highpoly::WriteU8(base, tbl_entry + 29, 4);
        thaw::highpoly::WriteU8(base, tbl_entry + 30, 20);

        std::memcpy(base + clone_desc, base + chunk_ptr, 128);
        thaw::highpoly::WriteF32(base, clone_desc + 0, live_cx);
        thaw::highpoly::WriteF32(base, clone_desc + 4, live_cy);
        thaw::highpoly::WriteF32(base, clone_desc + 8, live_cz);
        thaw::highpoly::WriteU32(base, clone_desc + 12, live_word_0c);
        thaw::highpoly::WriteF32(base, clone_desc + 16, live_rad);

        thaw::highpoly::WriteU16(base, clone_desc + 32, static_cast<uint16_t>(b.index_count));
        thaw::highpoly::WriteU16(base, clone_desc + 34, static_cast<uint16_t>(b.vert_count));
        thaw::highpoly::WriteU32(base, clone_desc + 40, b.prim_type);

        grp.batch_descs.push_back(clone_desc);
        grp.vb1_structs.push_back(vb1_struct);
        thaw::highpoly::WriteU32(base, clone_desc + 80, vb1_struct);
        thaw::highpoly::WriteU32(base, clone_desc + 92, uv_bytes_b);
        thaw::highpoly::WriteU8(base, clone_desc + 108, 0);
        thaw::highpoly::WriteU8(base, clone_desc + 109, 1);
        thaw::highpoly::WriteU8(base, clone_desc + 110, live_s1);
        thaw::highpoly::WriteU32(base, clone_desc + 112, ib_struct);

        if (r9 != 0) {
          thaw::highpoly::WriteU32(base, clone_desc + 120, (tbl_entry - r9) >> 5);
        } else {
          thaw::highpoly::WriteU32(base, clone_desc + 80, vb0_struct);
          thaw::highpoly::WriteU32(base, clone_desc + 92, b.vert_count * 20u);
          thaw::highpoly::WriteU8(base, clone_desc + 108, 0);
          thaw::highpoly::WriteU8(base, clone_desc + 109, 1);
          thaw::highpoly::WriteU8(base, clone_desc + 110, 20);
          thaw::highpoly::WriteU32(base, clone_desc + 120, 0);
        }
        grp.batch_descs.push_back(clone_desc);
        grp.vb1_structs.push_back(vb1_struct);
      }
      cached.submesh_draws.push_back(std::move(grp));
    }

    static std::unordered_set<uint64_t> s_logged_draws;
    const uint64_t lkey = (static_cast<uint64_t>(res.target_npc_idx) << 32) | pal_addr;
    if (s_logged_draws.insert(lkey).second) {
      thaw::highpoly::WarnBoth(
          "[NPC-LIVE] Active replacement npc='%s' inst_cmodel=0x%08x sscene=0x%08x pal=0x%08x anchor=0x%08x (s1=%u)",
          npc.id.c_str(), inst_cmodel, inst_sscene, pal_addr, chunk_ptr, res.anchor_s1);
    }

    out_groups = cached.submesh_draws;
    slot_draw_cache[slot].emplace(cache_key, std::move(cached));
    return true;
  }
};

inline NpcRuntimeRegistry& Registry() {
  static NpcRuntimeRegistry s_reg;
  return s_reg;
}

// =============================================================================
// Vanilla Texture Override Registry (mods/textures/<checksum>.hptex)
// Replaces any vanilla pass-0 diffuse texture by its 32-bit Neversoft checksum
// while preserving 100% of vanilla meshes, skeletons, and cutscene lip-sync.
// =============================================================================
class TextureOverrideRegistry {
  struct Entry {
    std::string path;
    HptexAsset asset;
    bool attempted{false};
  };

  std::mutex mutex_;
  std::atomic<bool> scanned_{false};
  std::atomic<bool> has_any_{false};
  std::unordered_map<uint32_t, Entry> entries_;

  static bool ParseChecksumFromStem(const std::string& stem, uint32_t& out) {
    // Accept: "0x561bbc7b", "561bbc7b", or "any_label_0x561bbc7b"
    std::string hex;
    const size_t ox = stem.rfind("0x");
    const size_t oX = stem.rfind("0X");
    const size_t pos = (ox == std::string::npos) ? oX
                     : (oX == std::string::npos) ? ox
                                                 : std::max(ox, oX);
    if (pos != std::string::npos) {
      hex = stem.substr(pos + 2);
    } else if (stem.size() == 8) {
      hex = stem;
    } else {
      return false;
    }
    if (hex.empty() || hex.size() > 8) return false;
    for (char c : hex) {
      if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    try {
      out = static_cast<uint32_t>(std::stoul(hex, nullptr, 16));
      return out != 0;
    } catch (...) {
      return false;
    }
  }

  void EnsureScanned() {
    if (scanned_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(mutex_);
    if (scanned_.load(std::memory_order_relaxed)) return;

    const std::string candidates[] = {
        thaw_paths::Path("mods/textures"),
        "mods/textures",
        "../../mods/textures",
    };
    std::filesystem::path dir;
    for (const auto& c : candidates) {
      std::error_code ec;
      if (std::filesystem::is_directory(c, ec)) {
        dir = c;
        break;
      }
    }
    if (!dir.empty()) {
      std::error_code ec;
      for (const auto& de : std::filesystem::directory_iterator(dir, ec)) {
        if (!de.is_regular_file(ec)) continue;
        const std::string p = de.path().string();
        if (LowercaseExt(p) != ".hptex") continue;
        uint32_t csum = 0;
        if (!ParseChecksumFromStem(de.path().stem().string(), csum)) continue;
        entries_[csum] = Entry{p, {}, false};
      }
    }
    if (!entries_.empty()) {
      has_any_.store(true, std::memory_order_release);
      thaw::highpoly::WarnBoth("[TEX-OVERRIDE] Indexed %zu vanilla texture override(s) in %s",
                               entries_.size(), dir.string().c_str());
    }
    scanned_.store(true, std::memory_order_release);
  }

 public:
  bool HasOverrides() {
    if (!scanned_.load(std::memory_order_acquire)) EnsureScanned();
    return has_any_.load(std::memory_order_acquire);
  }

  uint32_t LookupGuestTex(uint32_t tex_checksum) {
    if (tex_checksum == 0 || !HasOverrides()) return 0;
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = entries_.find(tex_checksum);
    if (it == entries_.end()) return 0;
    Entry& e = it->second;
    if (!e.attempted) {
      e.attempted = true;
      if (LoadHptexFile(e.path, e.asset) && UploadHptexToGuest(e.asset)) {
        thaw::highpoly::WarnBoth(
            "[TEX-OVERRIDE] Bound 0x%08x <- '%s' (%ux%u, %u mips, D3DBaseTexture=0x%08x)",
            tex_checksum, e.path.c_str(), e.asset.width, e.asset.height,
            e.asset.mips, e.asset.guest_tex_obj);
      } else {
        thaw::highpoly::WarnBoth("[TEX-OVERRIDE-ERR] Failed to load '%s' for 0x%08x",
                                 e.path.c_str(), tex_checksum);
      }
    }
    return e.asset.guest_tex_obj;
  }
};

inline TextureOverrideRegistry& TexOverrides() {
  static TextureOverrideRegistry s_tex_overrides;
  return s_tex_overrides;
}

}  // namespace thaw::npc
