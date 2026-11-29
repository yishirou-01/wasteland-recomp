#!/usr/bin/env python3
"""
tools/hptex.py
Converts an RGBA/RGB image (PNG or embedded GLB texture) into Xenos-tiled HPTX (.hptex)
ready for direct DMA upload into Xbox 360 ReXGlue guest physical memory.

Format (HPTX v1, Little-Endian header + Xenos-tiled swap16 payload):
  magic[4]   = b"HPTX"
  uint32     version = 1
  uint32     width
  uint32     height
  uint32     mips
  uint32     xenos_fmt  (18 = DXT1 -> 0x52, 20 = DXT5 -> 0x54)
  uint32     mip1_off   (byte offset of mip 1 from payload start; 0 if mips == 1)
  uint32     data_size  (aligned payload byte size)
  uint8[]    payload
"""

from __future__ import annotations

import argparse
import io
import json
import os
import struct
import sys
from pathlib import Path
from typing import Optional

from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))
import thaw_formats as tf
import compile_r17a as c17


def _is_pow2(n: int) -> bool:
    return n > 0 and (n & (n - 1)) == 0


def _next_or_clamp_pow2(n: int, max_dim: int = 2048) -> int:
    p = 1
    while p < n and p < max_dim:
        p <<= 1
    return min(p, max_dim)


def encode_image_to_hptex(
    img: Image.Image,
    out_path: str | Path,
    size: Optional[int] = 1024,
    flip_v: bool = False,
    fmt: str = "auto",
) -> dict:
    rgba_img = img.convert("RGBA")
    if size is not None:
        w = h = int(size)
        if not _is_pow2(w):
            raise ValueError(f"size must be power of two, got {w}")
        if rgba_img.size != (w, h):
            rgba_img = rgba_img.resize((w, h), Image.Resampling.LANCZOS)
    else:
        orig_w, orig_h = rgba_img.size
        w = min(2048, _next_or_clamp_pow2(orig_w, 2048))
        h = min(2048, _next_or_clamp_pow2(orig_h, 2048))
        if (w, h) != (orig_w, orig_h):
            rgba_img = rgba_img.resize((w, h), Image.Resampling.LANCZOS)

    if fmt == "auto":
        extrema = rgba_img.getextrema()
        has_alpha = extrema[3][0] < 250
        use_dxt5 = has_alpha
    elif fmt == "dxt5":
        use_dxt5 = True
    elif fmt == "dxt1":
        use_dxt5 = False
    else:
        raise ValueError(f"Unknown format: {fmt}")

    xenos_fmt = tf.XENON_FMT_DXT5 if use_dxt5 else tf.XENON_FMT_DXT1
    bb = tf.xenos_block_bytes(xenos_fmt)

    # Full mip chain down to 1x1
    mips = 1
    mw, mh = w, h
    while mw > 1 or mh > 1:
        mw = max(1, mw >> 1)
        mh = max(1, mh >> 1)
        mips += 1

    # Compute exact allocation length across all aligned macro-tile mips
    total_alloc = 0
    mw, mh = w, h
    mip1_off = 0
    for lvl in range(mips):
        ux = max(1, (mw + 3) // 4)
        uy = max(1, (mh + 3) // 4)
        aw = (ux + 31) & ~31
        ah = (uy + 31) & ~31
        lvl_sz = aw * ah * bb
        if lvl == 1:
            mip1_off = total_alloc
        total_alloc += lvl_sz
        mw = max(1, mw >> 1)
        mh = max(1, mh >> 1)

    total_alloc = (total_alloc + 4095) & ~4095
    slices = tf.xenos_mip_slices(w, h, mips, xenos_fmt, total_alloc)
    payload = bytearray(total_alloc)

    for mw, mh, moff, msz in slices:
        mip_img = rgba_img if (mw, mh) == (w, h) else rgba_img.resize((mw, mh), Image.Resampling.LANCZOS)
        rgba = mip_img.tobytes()
        if flip_v:
            rgba = tf.flip_rgba_rows(rgba, mw, mh)
        linear = tf.encode_dxt5_rgba(rgba, mw, mh) if use_dxt5 else c17.encode_dxt1_rgba(rgba, mw, mh)
        ux = max(1, (mw + 3) // 4)
        uy = max(1, (mh + 3) // 4)
        base_off = tf.xenos_surface_byte_offset(mw, mh, bb)
        tiled = tf.xenos_tile_units(
            linear, ux, uy, bb, swap_w=2, alloc_size=msz, source_base_offset=base_off, wrap_at_end=True
        )
        payload[moff : moff + msz] = tiled

    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    hdr = struct.pack("<4s7I", b"HPTX", 1, w, h, mips, xenos_fmt, mip1_off, len(payload))
    out_path.write_bytes(hdr + bytes(payload))

    return {
        "out_path": str(out_path),
        "width": w,
        "height": h,
        "mips": mips,
        "format": "DXT5" if use_dxt5 else "DXT1",
        "mip1_off": mip1_off,
        "payload_bytes": len(payload),
    }


def _resolve_tex_source(tex: dict) -> Optional[int]:
    src = tex.get("source")
    if src is not None:
        return src
    exts = tex.get("extensions", {})
    for ext_name in ("EXT_texture_webp", "KHR_texture_basisu", "MSFT_texture_dds"):
        if ext_name in exts and "source" in exts[ext_name]:
            return exts[ext_name]["source"]
    return None


def extract_glb_basecolor_image(glb_path: str | Path, material_idx: int = 0) -> Optional[Image.Image]:
    raw = Path(glb_path).read_bytes()
    magic, version, _ = struct.unpack_from("<4sII", raw, 0)
    if magic != b"glTF" or version != 2:
        raise ValueError(f"Invalid GLB: {glb_path}")
    jlen = struct.unpack_from("<I", raw, 12)[0]
    gltf = json.loads(raw[20 : 20 + jlen].decode("utf-8"))
    blen = struct.unpack_from("<I", raw, 20 + jlen)[0]
    bin_data = raw[20 + jlen + 8 : 20 + jlen + 8 + blen]

    mats = gltf.get("materials", [])
    img_idx = None
    if 0 <= material_idx < len(mats):
        pbr = mats[material_idx].get("pbrMetallicRoughness", {})
        bct = pbr.get("baseColorTexture")
        if bct and "index" in bct:
            tex = gltf["textures"][bct["index"]]
            img_idx = _resolve_tex_source(tex)

    if img_idx is None:
        images = gltf.get("images", [])
        for idx, im in enumerate(images):
            name = (im.get("name") or "").lower()
            if "normal" not in name and "metallic" not in name and "roughness" not in name:
                img_idx = idx
                break
        if img_idx is None and images:
            img_idx = 0

    if img_idx is None:
        return None

    im_info = gltf["images"][img_idx]
    bv = gltf["bufferViews"][im_info["bufferView"]]
    off = bv.get("byteOffset", 0)
    img_bytes = bin_data[off : off + bv["byteLength"]]
    return Image.open(io.BytesIO(img_bytes))


def extract_glb_pbr_texture(
    glb_path: str | Path, material_idx: int = 0, slot: str = "normalTexture"
) -> Optional[Image.Image]:
    """Extract normalTexture or metallicRoughnessTexture from a GLB material."""
    raw = Path(glb_path).read_bytes()
    magic, version, _ = struct.unpack_from("<4sII", raw, 0)
    if magic != b"glTF" or version != 2:
        return None
    jlen = struct.unpack_from("<I", raw, 12)[0]
    gltf = json.loads(raw[20 : 20 + jlen].decode("utf-8"))
    blen = struct.unpack_from("<I", raw, 20 + jlen)[0]
    bin_data = raw[20 + jlen + 8 : 20 + jlen + 8 + blen]

    mats = gltf.get("materials", [])
    if not (0 <= material_idx < len(mats)):
        return None
    mat = mats[material_idx]
    tex_ref = None
    if slot == "normalTexture":
        tex_ref = mat.get("normalTexture")
    elif slot == "metallicRoughnessTexture":
        tex_ref = mat.get("pbrMetallicRoughness", {}).get("metallicRoughnessTexture")
    if not tex_ref or "index" not in tex_ref:
        return None
    tex = gltf["textures"][tex_ref["index"]]
    img_idx = _resolve_tex_source(tex)
    if img_idx is None:
        return None
    im_info = gltf["images"][img_idx]
    bv = gltf["bufferViews"][im_info["bufferView"]]
    off = bv.get("byteOffset", 0)
    img_bytes = bin_data[off : off + bv["byteLength"]]
    return Image.open(io.BytesIO(img_bytes))


def main() -> int:
    ap = argparse.ArgumentParser(description="Encode PNG or GLB baseColor image into .hptex")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--png", help="Input PNG/image path")
    src.add_argument("--glb", help="Input GLB path (extracts baseColorTexture)")
    ap.add_argument("--mat", type=int, default=0, help="GLB material index (default 0)")
    ap.add_argument("--output", required=True, help="Output .hptex path")
    ap.add_argument("--size", type=int, default=1024, help="Square texture resolution (default 1024)")
    ap.add_argument("--flip-v", action="store_true", help="Flip image rows vertically")
    ap.add_argument("--fmt", choices=["auto", "dxt1", "dxt5"], default="auto")
    args = ap.parse_args()

    if args.png:
        img = Image.open(args.png)
    else:
        img = extract_glb_basecolor_image(args.glb, args.mat)
        if img is None:
            raise RuntimeError(f"No embedded baseColorTexture found in {args.glb}")

    info = encode_image_to_hptex(img, args.output, size=args.size, flip_v=args.flip_v, fmt=args.fmt)
    print(json.dumps(info, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
