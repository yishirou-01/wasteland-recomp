#!/usr/bin/env python3
"""
Gate G7: End-to-End Visual Equivalence Evaluation.
Compares a render of the compiled skin with decoded Xenos texture
against a render of the compiled skin with the pristine source PNG texture.
Thresholds: PSNR > 35.0 dB, Silhouette Color Difference < 2.0%.
"""
from __future__ import annotations

import io
import json
import math
import struct
import subprocess
from pathlib import Path
from typing import Tuple

import numpy as np
from PIL import Image

import build_mindy_phase2 as bmp2
import thaw_formats as tf


def decode_dxt1_rgba(linear: bytes, width: int, height: int) -> bytes:
    rgba = bytearray(width * height * 4)
    bx_cnt = width // 4
    by_cnt = height // 4

    def r565(c: int) -> Tuple[int, int, int]:
        r = (c >> 11) & 0x1F
        g = (c >> 5) & 0x3F
        b = c & 0x1F
        return ((r * 527 + 23) >> 6, (g * 259 + 33) >> 6, (b * 527 + 23) >> 6)

    for by in range(by_cnt):
        for bx in range(bx_cnt):
            blk_off = (by * bx_cnt + bx) * 8
            c0, c1, lookup = struct.unpack_from("<HHI", linear, blk_off)
            r0, g0, b0 = r565(c0)
            r1, g1, b1 = r565(c1)
            if c0 > c1:
                pal = [
                    (r0, g0, b0, 255),
                    (r1, g1, b1, 255),
                    ((2 * r0 + r1 + 1) // 3, (2 * g0 + g1 + 1) // 3, (2 * b0 + b1 + 1) // 3, 255),
                    ((r0 + 2 * r1 + 1) // 3, (g0 + 2 * g1 + 1) // 3, (b0 + 2 * b1 + 1) // 3, 255),
                ]
            else:
                pal = [
                    (r0, g0, b0, 255),
                    (r1, g1, b1, 255),
                    ((r0 + r1) // 2, (g0 + g1) // 2, (b0 + b1) // 2, 255),
                    (0, 0, 0, 0),
                ]
            for py in range(4):
                for px in range(4):
                    code = (lookup >> ((py * 4 + px) * 2)) & 3
                    pix = pal[code]
                    dx = bx * 4 + px
                    dy = by * 4 + py
                    dst_idx = (dy * width + dx) * 4
                    rgba[dst_idx : dst_idx + 4] = bytes(pix)
    return bytes(rgba)


def _build_preview_glb(
    skin_body_bytes: bytes,
    skin_head_bytes: bytes,
    png_bytes: bytes,
    out_glb_path: Path,
    flip_v_export: bool = True,
) -> None:
    INCH_TO_M = 0.0254
    pos_buf, nrm_buf, uv_buf = bytearray(), bytearray(), bytearray()
    min_p, max_p = [1e30] * 3, [-1e30] * 3
    all_verts, all_tris = [], []
    vert_offset = 0

    for sbytes in (skin_body_bytes, skin_head_bytes):
        sk = tf.parse_skin_xen(sbytes)
        m = sk.meshes[0]
        v_list = [v for ch in m.chunks for v in ch.verts]
        for i, v in enumerate(v_list):
            px, py, pz = v.pos[0] * INCH_TO_M, v.pos[1] * INCH_TO_M, v.pos[2] * INCH_TO_M
            pos_buf += struct.pack("<3f", px, py, pz)
            for k, val in enumerate((px, py, pz)):
                min_p[k], max_p[k] = min(min_p[k], val), max(max_p[k], val)
            nx, ny, nz = tf.unpack_dec3n_lsb(v.normal_raw)
            nl = math.sqrt(nx * nx + ny * ny + nz * nz) or 1.0
            nrm_buf += struct.pack("<3f", nx / nl, ny / nl, nz / nl)
            u, vv = struct.unpack_from(">2f", m.uv_data, i * m.uv_stride + 4)
            uv_buf += struct.pack("<2f", u, (1.0 - vv) if flip_v_export else vv)
        tris = bmp2.d3d9_strip_to_tris(m.indices)
        for a, b, c in tris:
            all_tris.append((a + vert_offset, b + vert_offset, c + vert_offset))
        vert_offset += len(v_list)
        all_verts.extend(v_list)

    idx_buf = b"".join(struct.pack("<3H", a, b, c) for a, b, c in all_tris)

    def pad4(b: bytes) -> bytes:
        rem = len(b) & 3
        return b if rem == 0 else b + bytes(4 - rem)

    parts = [bytes(pos_buf), bytes(nrm_buf), bytes(uv_buf), idx_buf, png_bytes]
    offsets, lengths, bin_blob = [], [], bytearray()
    for part in parts:
        offsets.append(len(bin_blob))
        lengths.append(len(part))
        bin_blob += pad4(part)

    gltf = {
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}],
        "materials": [
            {
                "name": "mat",
                "pbrMetallicRoughness": {
                    "baseColorTexture": {"index": 0},
                    "metallicFactor": 0.0,
                    "roughnessFactor": 0.9,
                },
            }
        ],
        "textures": [{"source": 0}],
        "images": [{"bufferView": 4, "mimeType": "image/png"}],
        "meshes": [
            {
                "primitives": [
                    {
                        "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                        "indices": 3,
                        "material": 0,
                    }
                ]
            }
        ],
        "buffers": [{"byteLength": len(bin_blob)}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": offsets[0], "byteLength": lengths[0], "target": 34962},
            {"buffer": 0, "byteOffset": offsets[1], "byteLength": lengths[1], "target": 34962},
            {"buffer": 0, "byteOffset": offsets[2], "byteLength": lengths[2], "target": 34962},
            {"buffer": 0, "byteOffset": offsets[3], "byteLength": lengths[3], "target": 34963},
            {"buffer": 0, "byteOffset": offsets[4], "byteLength": lengths[4]},
        ],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": len(all_verts), "type": "VEC3", "min": min_p, "max": max_p},
            {"bufferView": 1, "componentType": 5126, "count": len(all_verts), "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": len(all_verts), "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": len(all_tris) * 3, "type": "SCALAR"},
        ],
    }
    jb = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(jb) & 3:
        jb += b" "
    glb_out = (
        struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(jb) + 8 + len(bin_blob))
        + struct.pack("<I4s", len(jb), b"JSON")
        + jb
        + struct.pack("<I4s", len(bin_blob), b"BIN\x00")
        + bytes(bin_blob)
    )
    out_glb_path.write_bytes(glb_out)


def run_g7_evaluation(
    skin_body_bytes: bytes,
    skin_head_bytes: bytes,
    tex_body_bytes: bytes,
    source_png_bytes: bytes,
    work_dir: Path,
    target_tex_csum: int = 0x9C5B309D,
) -> dict:
    work_dir.mkdir(parents=True, exist_ok=True)
    glb_src = work_dir / "g7_render_src.glb"
    glb_dec = work_dir / "g7_render_dec.glb"
    png_src = work_dir / "g7_render_src.png"
    png_dec = work_dir / "g7_render_dec.png"

    # Decode Xenos texture from tex container
    tex = tf.parse_tex_xen(tex_body_bytes)
    te = next((e for e in tex.entries if e.csum == target_tex_csum), None)
    if te is None:
        raise ValueError(f"Target texture csum 0x{target_tex_csum:08X} not found in container")

    bb = tf.xenos_block_bytes(te.xenos_format)
    mw, mh, moff, msz = tf.xenos_mip_slices(te.width, te.height, te.mips, te.xenos_format, len(te.payload))[0]
    linear = tf.xenos_untile_units(te.payload[moff : moff + msz], mw // 4, mh // 4, bb, te.swap_width, 0, True)
    rgba = tf.decode_dxt5_rgba(linear, mw, mh)
    # flip rows to match glTF orientation
    rgba_flipped = tf.flip_rgba_rows(rgba, mw, mh)
    dec_png_buf = io.BytesIO()
    Image.frombytes("RGBA", (mw, mh), rgba_flipped).save(dec_png_buf, format="PNG")
    dec_png_bytes = dec_png_buf.getvalue()

    # Build GLBs using compiled skin UVs
    _build_preview_glb(skin_body_bytes, skin_head_bytes, source_png_bytes, glb_src, flip_v_export=True)
    _build_preview_glb(skin_body_bytes, skin_head_bytes, dec_png_bytes, glb_dec, flip_v_export=True)

    # Render both models using Blender headless
    blender_script = f"""
import bpy, math

def render_model(glb_path, out_png):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x = 1024
    scene.render.resolution_y = 1024
    world = bpy.data.worlds.new('W')
    scene.world = world

    bpy.ops.import_scene.gltf(filepath=glb_path)
    cam_data = bpy.data.cameras.new('C')
    cam_obj = bpy.data.objects.new('C', cam_data)
    scene.collection.objects.link(cam_obj)
    scene.camera = cam_obj

    ldata = bpy.data.lights.new('L', 'SUN')
    ldata.energy = 3.0
    lobj = bpy.data.objects.new('L', ldata)
    lobj.rotation_euler = (math.radians(45), 0, math.radians(45))
    scene.collection.objects.link(lobj)

    cam_obj.location = (0.0, -3.0, 1.0)
    cam_obj.rotation_euler = (math.radians(90), 0, 0)
    scene.render.filepath = out_png
    bpy.ops.render.render(write_still=True)

render_model(r'{str(glb_src)}', r'{str(png_src)}')
render_model(r'{str(glb_dec)}', r'{str(png_dec)}')
"""
    subprocess.run(["/usr/bin/blender", "-b", "--python-expr", blender_script], check=True, capture_output=True)

    # Compute PSNR & Silhouette Difference
    im_src = Image.open(png_src).convert("RGB")
    im_dec = Image.open(png_dec).convert("RGB")

    arr_s = np.array(im_src, dtype=np.float32)
    arr_d = np.array(im_dec, dtype=np.float32)

    mse_whole = float(np.mean((arr_s - arr_d) ** 2))
    psnr_whole = float(10 * np.log10(255.0 ** 2 / mse_whole)) if mse_whole > 0 else 99.0

    bg_color = arr_s[0, 0]
    diff_from_bg = np.max(np.abs(arr_s - bg_color), axis=2)
    mask = diff_from_bg > 5.0

    mse_fg = float(np.mean((arr_s[mask] - arr_d[mask]) ** 2))
    psnr_fg = float(10 * np.log10(255.0 ** 2 / mse_fg)) if mse_fg > 0 else 99.0

    pixel_diffs = np.max(np.abs(arr_s[mask] - arr_d[mask]), axis=1) / 255.0
    color_diff_pct = float(np.mean(pixel_diffs > 0.05) * 100.0)

    passed = (psnr_fg >= 35.0) and (color_diff_pct < 2.0)
    return {
        "pass": passed,
        "psnr_foreground_db": round(psnr_fg, 2),
        "psnr_whole_frame_db": round(psnr_whole, 2),
        "silhouette_diff_pct": round(color_diff_pct, 3),
        "render_src_png": str(png_src),
        "render_dec_png": str(png_dec),
    }
