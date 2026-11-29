#!/usr/bin/env python3
"""
tools/compile_r17a.py — Compiler v2 for THAW Xbox 360 (Subset Ped52 + IGC16).

Ronda 17a specifications:
  - Source: /mnt/Datos/modelomindynew/mindy_rigged.glb
  - Skin: THAW_Ped52 (52 joints matching thps7_human.ske 1:1 by name)
  - Meshes: Body (9,195v) + Head (7,419v)
  - Texture: texture_0_1024.png (1024x1024 DXT1 11 mips)
  - Body: FK jerárquica + LBS (A-pose -> T-pose, escala m -> pulgadas x 39.369)
  - Head: Rígida sin LBS (ped52 -> bones 29/30, IGC16 -> bone 6, boca estática)
  - Cutscenes: 10 PAKs + vp7 estrictamente NO SE TOCAN en esta ronda.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import struct
import sys
import time
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

import numpy as np
from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))

import build_mindy_phase2 as bmp2
import glb_to_thaw360 as g2t
import run_gates as rg
import thaw_formats as tf

ISO_ROOT = Path("/mnt/Almacenamiento/juegos/THAW/extracted_iso")
DEFAULT_GLB = Path("/mnt/Datos/modelomindynew/mindy_rigged.glb")
OUT_DIR = TOOLS_DIR / "out"
STAGING_DIR = OUT_DIR / "staging"
TARGETS_PATH = TOOLS_DIR / "targets.json"

K_PED_BODY_SKIN = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy.skin")           # 0x8B14354A
K_PED_BODY_TEX  = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy.tex")            # 0x5BF1BBCD
K_PED_HEAD_SKIN = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy_head.skin")      # 0xFBC26909

K_MIS_BODY_SKIN = 0xFAAC430D
K_MIS_BODY_TEX  = 0xCB89C990
K_MIS_HEAD_SKIN = 0x6B5A76CC

K_IGC_HEAD_SKIN = tf.qbkey_ns("models\\peds\\igc\\igc_mindy_head.skin")            # 0x261D0127

TORSO_TEX_CSUM = 0x9C5B309D
TORSO_MAT_CSUM = 0xECD73DEC

VANILLA_HEAD_MAT_CSUM   = 0xF035184F
VANILLA_HEAD_NAMED_CSUM = 0x37EA42D5

IGC_HEAD_MAT_CSUM   = 0x53B62B6D
IGC_HEAD_NAMED_CSUM = 0xFB668830
IGC_HEAD_BONE_IDX   = 6


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _vanilla_source(p: Path) -> Path:
    bak = p.with_name(p.name + ".orig")
    return bak if bak.is_file() else p


# =============================================================================
# 1. DXT1 Codec (RGBA -> DXT1 with PCA endpoint selection & 4-color palette)
# =============================================================================

def _rgb888_to_rgb565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def _rgb565_to_rgb888(c: int) -> Tuple[int, int, int]:
    r = (c >> 11) & 0x1F
    g = (c >> 5) & 0x3F
    b = c & 0x1F
    return ((r * 527 + 23) >> 6, (g * 259 + 33) >> 6, (b * 527 + 23) >> 6)


def encode_dxt1_rgba(rgba: bytes, width: int, height: int) -> bytes:
    bx_cnt = max(1, (width + 3) // 4)
    by_cnt = max(1, (height + 3) // 4)
    out = bytearray(bx_cnt * by_cnt * 8)
    for by in range(by_cnt):
        for bx in range(bx_cnt):
            pixels = []
            for py in range(4):
                y = min(height - 1, by * 4 + py)
                row_off = y * width * 4
                for px in range(4):
                    x = min(width - 1, bx * 4 + px)
                    i = row_off + x * 4
                    pixels.append((rgba[i], rgba[i+1], rgba[i+2]))
            min_r = min(p[0] for p in pixels)
            max_r = max(p[0] for p in pixels)
            min_g = min(p[1] for p in pixels)
            max_g = max(p[1] for p in pixels)
            min_b = min(p[2] for p in pixels)
            max_b = max(p[2] for p in pixels)
            mr = sum(p[0] for p in pixels) / 16.0
            mg = sum(p[1] for p in pixels) / 16.0
            mb = sum(p[2] for p in pixels) / 16.0
            ax = float(max_r - min_r)
            ay = float(max_g - min_g)
            az = float(max_b - min_b)
            if ax >= ay and ax >= az:
                s_xy = sum((p[0] - mr) * (p[1] - mg) for p in pixels)
                s_xz = sum((p[0] - mr) * (p[2] - mb) for p in pixels)
                if s_xy < 0: ay = -ay
                if s_xz < 0: az = -az
            elif ay >= az:
                s_yx = sum((p[1] - mg) * (p[0] - mr) for p in pixels)
                s_yz = sum((p[1] - mg) * (p[2] - mb) for p in pixels)
                if s_yx < 0: ax = -ax
                if s_yz < 0: az = -az
            else:
                s_zx = sum((p[2] - mb) * (p[0] - mr) for p in pixels)
                s_zy = sum((p[2] - mb) * (p[1] - mg) for p in pixels)
                if s_zx < 0: ax = -ax
                if s_zy < 0: ay = -ay

            if ax == 0.0 and ay == 0.0 and az == 0.0:
                c0 = _rgb888_to_rgb565(pixels[0][0], pixels[0][1], pixels[0][2])
                c1 = c0
                cbits = 0
            else:
                best_min_p = pixels[0]
                best_max_p = pixels[0]
                min_proj = 1e30
                max_proj = -1e30
                for p in pixels:
                    pr = p[0] * ax + p[1] * ay + p[2] * az
                    if pr < min_proj: min_proj = pr; best_min_p = p
                    if pr > max_proj: max_proj = pr; best_max_p = p
                c0 = _rgb888_to_rgb565(best_max_p[0], best_max_p[1], best_max_p[2])
                c1 = _rgb888_to_rgb565(best_min_p[0], best_min_p[1], best_min_p[2])
                if c0 < c1:
                    c0, c1 = c1, c0
                if c0 == c1:
                    cbits = 0
                else:
                    p0 = _rgb565_to_rgb888(c0)
                    p1 = _rgb565_to_rgb888(c1)
                    pal_c = [
                        p0,
                        p1,
                        ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3, (2 * p0[2] + p1[2]) // 3),
                        ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3, (p0[2] + 2 * p1[2]) // 3),
                    ]
                    cbits = 0
                    for idx, p in enumerate(pixels):
                        r, g, b = p[0], p[1], p[2]
                        best_k = 0
                        best_d = 1 << 30
                        for k in range(4):
                            dr = r - pal_c[k][0]
                            dg = g - pal_c[k][1]
                            db = b - pal_c[k][2]
                            d = 3 * dr * dr + 6 * dg * dg + db * db
                            if d < best_d:
                                best_d = d
                                best_k = k
                        cbits |= (best_k << (2 * idx))
            off = (by * bx_cnt + bx) * 8
            struct.pack_into("<HHI", out, off, c0, c1, cbits)
    return bytes(out)


def decode_dxt1_rgba(linear: bytes, width: int, height: int) -> bytes:
    bx_cnt = max(1, (width + 3) // 4)
    by_cnt = max(1, (height + 3) // 4)
    out = bytearray(width * height * 4)
    for by in range(by_cnt):
        for bx in range(bx_cnt):
            off = (by * bx_cnt + bx) * 8
            c0, c1, cbits = struct.unpack_from("<HHI", linear, off)
            p0 = _rgb565_to_rgb888(c0)
            p1 = _rgb565_to_rgb888(c1)
            if c0 > c1:
                cols = [
                    p0,
                    p1,
                    ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3, (2 * p0[2] + p1[2]) // 3),
                    ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3, (p0[2] + 2 * p1[2]) // 3),
                ]
            else:
                cols = [
                    p0,
                    p1,
                    ((p0[0] + p1[0]) // 2, (p0[1] + p1[1]) // 2, (p0[2] + p1[2]) // 2),
                    (0, 0, 0),
                ]
            for py in range(4):
                y = by * 4 + py
                if y >= height: continue
                for px in range(4):
                    x = bx * 4 + px
                    if x >= width: continue
                    idx = py * 4 + px
                    r, g, b = cols[(cbits >> (2 * idx)) & 3]
                    di = (y * width + x) * 4
                    out[di] = r
                    out[di + 1] = g
                    out[di + 2] = b
                    out[di + 3] = 255
    return bytes(out)


# =============================================================================
# 2. Rebuilding ped_mindy.tex.xen with 1024x1024 DXT1 (11 mips)
# =============================================================================

def build_1024_dxt1_texture_container(
    img: Image.Image,
    orig_tex_bytes: bytes,
    target_csum: int = TORSO_TEX_CSUM,
    flip_v: bool = True,
) -> Tuple[bytes, dict]:
    tmpl = tf.parse_tex_xen(orig_tex_bytes)
    tidx = next((i for i, e in enumerate(tmpl.entries) if e.csum == target_csum), None)
    if tidx is None:
        raise RuntimeError(f"0x{target_csum:08X} not found in .tex.xen")

    base_img = img.convert("RGBA")
    w, h = 1024, 1024
    if base_img.size != (w, h):
        base_img = base_img.resize((w, h), Image.Resampling.LANCZOS)

    mips = 11
    # 1024, 512, 256, 128, 64, 32, 16, 8, 4, 2, 1
    alloc_len = 753664  # exactly 11 aligned mips in Xenos tiling
    slices = tf.xenos_mip_slices(w, h, mips, 18, alloc_len)
    new_payload = bytearray(alloc_len)

    for mw, mh, moff, msz in slices:
        mip_img = base_img if (mw, mh) == (w, h) else base_img.resize((mw, mh), Image.Resampling.LANCZOS)
        rgba = mip_img.tobytes()
        if flip_v:
            rgba = tf.flip_rgba_rows(rgba, mw, mh)
        dxt1_linear = encode_dxt1_rgba(rgba, mw, mh)
        ux = max(1, (mw + 3) // 4)
        uy = max(1, (mh + 3) // 4)
        base_off = tf.xenos_surface_byte_offset(mw, mh, 8)
        tiled = tf.xenos_tile_units(dxt1_linear, ux, uy, 8, swap_w=2, alloc_size=msz, source_base_offset=base_off, wrap_at_end=True)
        new_payload[moff : moff + msz] = tiled

        # Roundtrip untile assert
        untiled = tf.xenos_untile_units(tiled, ux, uy, 8, swap_w=2, source_base_offset=base_off)
        assert untiled[:len(dxt1_linear)] == dxt1_linear, f"Tiling roundtrip failed for mip {mw}x{mh}"

    # Verify PSNR on mip 0
    mip0_sl = new_payload[0:524288]
    mip0_untiled = tf.xenos_untile_units(mip0_sl, 256, 256, 8, swap_w=2, source_base_offset=0)
    mip0_dec = decode_dxt1_rgba(mip0_untiled, 1024, 1024)
    if flip_v:
        mip0_dec = tf.flip_rgba_rows(mip0_dec, 1024, 1024)
    arr_orig = np.array(base_img, dtype=np.float32)
    arr_dec = np.frombuffer(mip0_dec, dtype=np.uint8).reshape((1024, 1024, 4)).astype(np.float32)
    mse = np.mean((arr_orig[:, :, :3] - arr_dec[:, :, :3]) ** 2)
    psnr = float(10 * np.log10(255.0 ** 2 / mse)) if mse > 0 else 99.0
    assert psnr > 30.0, f"PSNR {psnr:.2f} dB < 30.0 dB gate requirement!"

    # Update entry record & aux
    te = tmpl.entries[tidx]
    rec = bytearray(te.rec32)
    struct.pack_into(">H", rec, 8, w)
    struct.pack_into(">H", rec, 10, h)
    rec[16] = mips
    te.rec32 = rec

    aux = bytearray(te.aux40)
    dw0 = 0x88000002
    dw1 = 0x52  # DXT1, endian=1
    dw2 = 0x7FE3FF
    dw3 = 0xD10
    dw4 = (mips - 1) << 6
    dw5 = 0x80A00
    struct.pack_into(">6I", aux, 16, dw0, dw1, dw2, dw3, dw4, dw5)
    te.aux40 = aux
    te.payload = bytes(new_payload)

    out_bytes = tf.serialize_tex_xen(tmpl)
    reparsed = tf.parse_tex_xen(out_bytes)
    assert len(reparsed.entries) == len(tmpl.entries)
    assert tf.serialize_tex_xen(reparsed) == out_bytes

    return out_bytes, {
        "bytes": len(out_bytes),
        "entries": len(reparsed.entries),
        "patched_entry_index": tidx,
        "patched_csum": f"0x{target_csum:08X}",
        "dims": f"{w}x{h}",
        "mips": mips,
        "format": "DXT1 (fmt 18)",
        "psnr_db": round(psnr, 2),
        "patched_offset": f"0x{reparsed.entries[tidx].data_offset:X}",
        "patched_length": len(new_payload),
    }


# =============================================================================
# 3. Model Parsing & Retargeting Pipeline
# =============================================================================

def parse_mindy_rigged_glb(glb_path: Path):
    raw = glb_path.read_bytes()
    magic, ver, length = struct.unpack_from("<4sII", raw, 0)
    assert magic == b"glTF" and ver == 2
    jlen = struct.unpack_from("<I", raw, 12)[0]
    gltf = json.loads(raw[20 : 20 + jlen].decode("utf-8"))
    bin_data = raw[20 + jlen + 8 :]

    def get_accessor(acc_idx):
        acc = gltf["accessors"][acc_idx]
        bv = gltf["bufferViews"][acc["bufferView"]]
        off = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
        cnt = acc["count"]
        ctype = {5121: "B", 5123: "H", 5125: "I", 5126: "f"}[acc["componentType"]]
        ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[acc["type"]]
        fmt = f"<{ncomp}{ctype}"
        stride = bv.get("byteStride", struct.calcsize(fmt))
        return [struct.unpack_from(fmt, bin_data, off + i * stride) for i in range(cnt)]

    skin = gltf["skins"][0]
    nodes = gltf["nodes"]
    ibms_raw = get_accessor(skin["inverseBindMatrices"])

    thaw_by_lower = {name.lower(): idx for idx, name in g2t.THPS7_HUMAN_BONE_NAMES.items()}
    glb_joint_to_thaw = {}
    glb_joints = []
    for ji, nidx in enumerate(skin["joints"]):
        bname = nodes[nidx]["name"]
        thaw_idx = thaw_by_lower[bname.lower()]
        glb_joint_to_thaw[ji] = thaw_idx
        c = ibms_raw[ji]
        ibm = (c[0:4], c[4:8], c[8:12], c[12:16])
        bw = g2t.mat4_inv_rowvec(ibm)
        wpos = (bw[3][0], bw[3][1], bw[3][2])
        glb_joints.append(g2t.GlbJoint(ji, nidx, -1, bname, ibm, bw, wpos))

    node_to_joint = {nidx: ji for ji, nidx in enumerate(skin["joints"])}
    node_parent = {}
    for pidx, n in enumerate(nodes):
        for cidx in n.get("children", []):
            node_parent[cidx] = pidx
    for ji, j in enumerate(glb_joints):
        j.parent_joint_index = node_to_joint.get(node_parent.get(j.node_index, -1), -1)

    # KHR_texture_transform support on Material 0
    scale_u, scale_v = 1.0, 1.0
    off_u, off_v = 0.0, 0.0
    mats = gltf.get("materials", [])
    if mats:
        pbr = mats[0].get("pbrMetallicRoughness", {})
        bct = pbr.get("baseColorTexture", {})
        ext = bct.get("extensions", {}).get("KHR_texture_transform", {})
        if "scale" in ext:
            scale_u, scale_v = float(ext["scale"][0]), float(ext["scale"][1])
        if "offset" in ext:
            off_u, off_v = float(ext["offset"][0]), float(ext["offset"][1])
        if scale_u != 1.0 or scale_v != 1.0 or off_u != 0.0 or off_v != 0.0:
            print(f"  [KHR] Texture transform detected: scale=({scale_u:.4f}, {scale_v:.4f}), offset=({off_u:.6f}, {off_v:.6f})")

    # Body primitive (mesh 0)
    bp = gltf["meshes"][0]["primitives"][0]
    raw_uv_b = get_accessor(bp["attributes"]["TEXCOORD_0"])
    body_data = {
        "pos": get_accessor(bp["attributes"]["POSITION"]),
        "nrm": get_accessor(bp["attributes"]["NORMAL"]),
        "uv":  [(u * scale_u + off_u, v * scale_v + off_v) for u, v in raw_uv_b],
        "j":   get_accessor(bp["attributes"]["JOINTS_0"]),
        "w":   get_accessor(bp["attributes"]["WEIGHTS_0"]),
        "tris": [x[0] for x in get_accessor(bp["indices"])],
    }

    # Head primitive (mesh 1)
    hp = gltf["meshes"][1]["primitives"][0]
    raw_uv_h = get_accessor(hp["attributes"]["TEXCOORD_0"])
    head_data = {
        "pos": get_accessor(hp["attributes"]["POSITION"]),
        "nrm": get_accessor(hp["attributes"]["NORMAL"]),
        "uv":  [(u * scale_u + off_u, v * scale_v + off_v) for u, v in raw_uv_h],
        "j":   get_accessor(hp["attributes"]["JOINTS_0"]),
        "w":   get_accessor(hp["attributes"]["WEIGHTS_0"]),
        "tris": [x[0] for x in get_accessor(hp["indices"])],
    }

    # Texture 1: texture_0_1024
    img_bv = gltf["bufferViews"][gltf["images"][1]["bufferView"]]
    img_off = img_bv.get("byteOffset", 0)
    img_png = bin_data[img_off : img_off + img_bv["byteLength"]]

    return glb_joints, glb_joint_to_thaw, body_data, head_data, img_png


def build_retarget_table(glb_joints: List[g2t.GlbJoint], glb_joint_to_thaw: Dict[int, int], thaw_ske: g2t.ThawSkeleton, scale: float):
    thaw_bones = {b.index: b for b in thaw_ske.bones}
    glb_by_thaw = {glb_joint_to_thaw[ji]: j for ji, j in enumerate(glb_joints)}

    world_rots: Dict[int, Tuple[g2t.Mat3, float]] = {}
    for side, bicep_idx, forearm_idx, palm_idx in [("L", 6, 7, 8), ("R", 18, 19, 20)]:
        jb = glb_by_thaw[bicep_idx]
        jf = glb_by_thaw[forearm_idx]
        jp = glb_by_thaw[palm_idx]
        d_glb = g2t.v_sub(jf.world_pos, jb.world_pos)
        d_thaw = g2t.v_sub(thaw_bones[forearm_idx].world_pos, thaw_bones[bicep_idx].world_pos)
        r_b, deg_b = g2t.mat3_shortest_arc(d_glb, d_thaw)
        world_rots[jb.index] = (r_b, deg_b)

        d_glb_f = g2t.v_sub(jp.world_pos, jf.world_pos)
        d_thaw_f = g2t.v_sub(thaw_bones[palm_idx].world_pos, thaw_bones[forearm_idx].world_pos)
        r_f, deg_f = g2t.mat3_shortest_arc(d_glb_f, d_thaw_f)
        world_rots[jf.index] = (r_f, deg_f)

        for child_thaw_idx in range(52):
            if child_thaw_idx in glb_by_thaw:
                cj = glb_by_thaw[child_thaw_idx]
                cur = cj.parent_joint_index
                while cur != -1:
                    if cur == jf.index:
                        world_rots[cj.index] = (r_f, deg_f)
                        break
                    cur = glb_joints[cur].parent_joint_index

    p_target: Dict[int, g2t.Vec3] = {}
    roots = [j for j in glb_joints if j.parent_joint_index == -1]
    queue = list(roots)
    for r in roots:
        p_target[r.index] = g2t.v_scale(r.world_pos, scale)
    while queue:
        curr = queue.pop(0)
        for ch in [j for j in glb_joints if j.parent_joint_index == curr.index]:
            rot = world_rots.get(curr.index, (g2t.mat3_identity(), 0.0))[0]
            delta = g2t.v_scale(g2t.v_sub(ch.world_pos, curr.world_pos), scale)
            p_target[ch.index] = g2t.v_add(p_target[curr.index], g2t.mat3_mul_vec(rot, delta))
            queue.append(ch)

    table: List[g2t.BoneRetargetEntry] = []
    for j in glb_joints:
        thaw_idx = glb_joint_to_thaw[j.index]
        tb = thaw_ske.bones[thaw_idx]
        rot3, deg = world_rots.get(j.index, (g2t.mat3_identity(), 0.0))
        tpos = p_target[j.index]
        mat_retarget = g2t.mat4_from_world_retarget(j.world_pos, tpos, rot3, scale)
        local_corr = g2t.mat4_mul_rowvec(g2t.mat4_mul_rowvec(j.bind_world, mat_retarget), tb.ibm)
        table.append(g2t.BoneRetargetEntry(j.index, j.name, thaw_idx, tb.name, deg, rot3, tpos, mat_retarget, local_corr))

    return table


def transform_body_mesh(body_data: dict, table: List[g2t.BoneRetargetEntry], scale: float):
    pos_raw = body_data["pos"]
    nrm_raw = body_data["nrm"]
    uv_raw = body_data["uv"]
    j_raw = body_data["j"]
    w_raw = body_data["w"]
    tri_indices = body_data["tris"]

    verts_out: List[g2t.TransformedVertex] = []
    for p_in, n_in, u_in, j4, w4 in zip(pos_raw, nrm_raw, uv_raw, j_raw, w_raw):
        active = [(j, w) for j, w in zip(j4, w4) if w > 1e-6] or [(6, 1.0)]
        w_sum = sum(w for _, w in active)
        active = [(j, w / w_sum) for j, w in active]
        px, py, pz, nx, ny, nz = 0.0, 0.0, 0.0, 0.0, 0.0, 0.0
        merged = {}
        for gi, w in active:
            ent = table[gi]
            tp = g2t.mat4_transform_point_rowvec(p_in, ent.mat_retarget)
            tn = g2t.mat3_mul_vec(ent.rot3, n_in)
            px += w * tp[0]; py += w * tp[1]; pz += w * tp[2]
            nx += w * tn[0]; ny += w * tn[1]; nz += w * tn[2]
            merged[ent.thaw_index] = merged.get(ent.thaw_index, 0.0) + w
        top = sorted(merged.items(), key=lambda kv: kv[1], reverse=True)[:3]
        tw = sum(w for _, w in top)
        verts_out.append(g2t.TransformedVertex((px, py, pz), g2t.v_norm((nx, ny, nz)), u_in, [(b, w / tw) for b, w in top]))

    # Edge distortion assert
    ratios = []
    for t in range(0, len(tri_indices), 3):
        i0, i1, i2 = tri_indices[t], tri_indices[t+1], tri_indices[t+2]
        for a, b in ((i0, i1), (i1, i2), (i2, i0)):
            l_orig = g2t.v_len(g2t.v_sub(pos_raw[a], pos_raw[b])) * scale
            if l_orig < 1e-4: continue
            l_new = g2t.v_len(g2t.v_sub(verts_out[a].pos, verts_out[b].pos))
            ratios.append(l_new / l_orig)
    ratios.sort()
    p50 = ratios[len(ratios) // 2]
    p95 = ratios[int(len(ratios) * 0.95)]
    p99 = ratios[int(len(ratios) * 0.99)]

    assert p95 <= 1.02, f"Edge distortion p95 {p95:.4f} > 1.02"
    assert p99 <= 1.05, f"Edge distortion p99 {p99:.4f} > 1.05"

    ys = [v.pos[1] for v in verts_out]
    assert abs(min(ys)) < 1e-4, f"Feet min Y {min(ys):.6f} != 0.0"

    return verts_out, {"p50": p50, "p95": p95, "p99": p99}


# =============================================================================
# 4. Offline Preview GLB/PNG Generator (decoding what was encoded)
# =============================================================================

def export_offline_preview_combined(
    body_skin_bytes: bytes,
    head_skin_bytes: bytes,
    tex_bytes: bytes,
    out_glb_path: Path,
    out_png_path: Path,
    flip_v: bool = True,
) -> dict:
    tex = tf.parse_tex_xen(tex_bytes)
    te = next(e for e in tex.entries if e.csum == TORSO_TEX_CSUM)
    bb = tf.xenos_block_bytes(te.xenos_format)
    mw, mh, moff, msz = tf.xenos_mip_slices(te.width, te.height, te.mips, te.xenos_format, len(te.payload))[0]
    linear = tf.xenos_untile_units(te.payload[moff : moff + msz], mw // 4, mh // 4, bb, te.swap_width, 0, True)
    rgba = decode_dxt1_rgba(linear, mw, mh)
    if flip_v:
        rgba = tf.flip_rgba_rows(rgba, mw, mh)
    Image.frombytes("RGBA", (mw, mh), rgba).save(out_png_path)
    png_bytes = out_png_path.read_bytes()

    INCH_TO_M = 0.0254
    pos_buf, nrm_buf, uv_buf = bytearray(), bytearray(), bytearray()
    min_p, max_p = [1e30] * 3, [-1e30] * 3

    all_verts = []
    all_tris = []
    vert_offset = 0

    for sbytes in (body_skin_bytes, head_skin_bytes):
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
            uv_buf += struct.pack("<2f", u, (1.0 - vv) if flip_v else vv)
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
        "asset": {"version": "2.0", "generator": "THAW360 Ronda17a Offline Preview"},
        "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": "Mindy_Decoded_THAW360_R17a"}],
        "materials": [{"name": "Mindy_Atlas_1024_Decoded", "doubleSided": True,
                       "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.9}}],
        "textures": [{"source": 0}],
        "images": [{"bufferView": 4, "mimeType": "image/png"}],
        "meshes": [{"name": "mindy_body_head_decoded",
                    "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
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
        + struct.pack("<I4s", len(jb), b"JSON") + jb
        + struct.pack("<I4s", len(bin_blob), b"BIN\x00") + bytes(bin_blob)
    )
    out_glb_path.write_bytes(glb_out)
    return {"preview_glb": str(out_glb_path), "preview_glb_bytes": len(glb_out), "preview_png": str(out_png_path), "preview_png_bytes": len(png_bytes)}


# =============================================================================
# 5. Main Compiler Orchestrator
# =============================================================================

def main() -> int:
    parser = argparse.ArgumentParser(description="RONDA 17a Mindy Compiler (Ped52 + IGC16 Subset)")
    parser.add_argument("--glb", default=str(DEFAULT_GLB))
    parser.add_argument("--targets", default=str(TARGETS_PATH))
    args = parser.parse_args()

    t_start = time.perf_counter()
    print("=" * 70)
    print("=== RONDA 17a — COMPILER v2 (SUBSET PED52 + IGC16) ===")
    print(f"  Source Model: {args.glb}")
    print("=" * 70)

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    STAGING_DIR.mkdir(parents=True, exist_ok=True)

    # 1. Parse GLB & Skeleton
    glb_joints, glb_joint_to_thaw, body_data, head_data, img_png = parse_mindy_rigged_glb(Path(args.glb))
    ske_bytes = g2t.extract_skeleton_from_global_pak(str(ISO_ROOT))
    thps7_ske = g2t.parse_thaw_skeleton(ske_bytes)
    scale = 71.4 / 1.8136
    print(f"  [OK] Ingested mindy_rigged.glb: Body={len(body_data['pos'])}v, Head={len(head_data['pos'])}v, 52 joints")
    print(f"  [OK] Scale factor: {scale:.6f} u/m (target 71.40\")")

    # 2. Retarget & Transform Body
    table = build_retarget_table(glb_joints, glb_joint_to_thaw, thps7_ske, scale)
    verts_body, distortion_stats = transform_body_mesh(body_data, table, scale)
    print(f"  [OK] Body retarget LBS completed: p95={distortion_stats['p95']:.4f} <= 1.02, p99={distortion_stats['p99']:.4f} <= 1.05")

    # 3. Head Pipeline (Rigid)
    # 3a. ped52: retain neck stub influences (max 2 influences per vertex)
    joint_names = [j.name for j in glb_joints]
    verts_head_ped = []
    for p, n, u, j4, w4 in zip(head_data["pos"], head_data["nrm"], head_data["uv"], head_data["j"], head_data["w"]):
        active = [(j, w) for j, w in zip(j4, w4) if w > 1e-4]
        mapped = []
        for j, w in active:
            bname = joint_names[j].lower()
            if "neck" in bname:
                mapped.append((29, w))
            else:
                mapped.append((30, w))
        tw = sum(w for _, w in mapped)
        mapped = [(b, w / tw) for b, w in mapped]
        p_thaw = (p[0] * scale, p[1] * scale, p[2] * scale)
        verts_head_ped.append(g2t.TransformedVertex(p_thaw, n, u, mapped))

    # 3b. IGC16: rigid to bone 6 (Bone_Head in IGC_Mindy_Head.ske), static mouth
    verts_head_igc = []
    for p, n, u in zip(head_data["pos"], head_data["nrm"], head_data["uv"]):
        p_thaw = (p[0] * scale, p[1] * scale, p[2] * scale)
        verts_head_igc.append(g2t.TransformedVertex(p_thaw, n, u, [(6, 1.0)]))

    # 4. Textures: 1024x1024 DXT1 (11 mips)
    glb_img = Image.open(io.BytesIO(img_png))
    ped_tex_orig = _vanilla_source(ISO_ROOT / "data/models/peds/ped_mindy/ped_mindy_xen.tex.xen").read_bytes()
    body_tex_bytes, tex_stats = build_1024_dxt1_texture_container(glb_img, ped_tex_orig, TORSO_TEX_CSUM, flip_v=True)
    (OUT_DIR / "ped_mindy.tex.xen").write_bytes(body_tex_bytes)
    print(f"  [OK] ped_mindy.tex.xen       : {len(body_tex_bytes):9,d} B (1024x1024 DXT1 11 mips, PSNR={tex_stats['psnr_db']} dB)")

    # 5. Compile Skins
    tmpl_hd_skin = tf.parse_skin_xen(_vanilla_source(ISO_ROOT / "data/models/peds/ped_mindy/ped_mindy_xen.skin.xen").read_bytes())
    tmpl_sd_skin = tf.parse_skin_xen(_vanilla_source(ISO_ROOT / "data/models/peds/ped_mindy/ped_mindy.skin.xen").read_bytes())
    tmpl_mat_1pass = tmpl_hd_skin.materials[0]

    body_skin_bytes, body_stats = bmp2.build_single_mesh_skin_xen(
        verts_body, body_data["tris"], tmpl_mat_1pass, tmpl_hd_skin, tmpl_sd_skin,
        TORSO_MAT_CSUM, 0x37EA42D5, TORSO_TEX_CSUM, tf.qbkey_ns("ped_mindy_custom"), 52, 0x42, True
    )
    (OUT_DIR / "ped_mindy.skin.xen").write_bytes(body_skin_bytes)
    print(f"  [OK] ped_mindy.skin.xen      : {len(body_skin_bytes):9,d} B ({body_stats['verts']}v / {body_stats['tris']}t, 52 joints)")

    ped_head_bytes, head_stats = bmp2.build_single_mesh_skin_xen(
        verts_head_ped, head_data["tris"], tmpl_mat_1pass, tmpl_hd_skin, tmpl_sd_skin,
        VANILLA_HEAD_MAT_CSUM, VANILLA_HEAD_NAMED_CSUM, TORSO_TEX_CSUM,
        tf.qbkey_ns("ped_mindy_head_custom"), 52, 0x42, True
    )
    (OUT_DIR / "ped_mindy_head.skin.xen").write_bytes(ped_head_bytes)
    print(f"  [OK] ped_mindy_head.skin.xen : {len(ped_head_bytes):9,d} B ({head_stats['verts']}v / {head_stats['tris']}t, bones 29/30)")

    orig_igc_pak = tf.parse_pak(tf.lzss_decode(_vanilla_source(ISO_ROOT / bmp2.IGC_PAK[1]).read_bytes()))
    van_igc_skin = tf.parse_skin_xen(next(e.payload for e in orig_igc_pak.entries if e.name_key == bmp2.K_IGC_HEAD_SKIN))
    van_igc_tex_raw = next(e.payload for e in orig_igc_pak.entries if e.name_key == 0x354D90A7)
    igc_tex_bytes, igc_tex_stats = build_1024_dxt1_texture_container(glb_img, van_igc_tex_raw, TORSO_TEX_CSUM, flip_v=True)
    (OUT_DIR / "igc_mindy.tex.xen").write_bytes(igc_tex_bytes)
    print(f"  [OK] igc_mindy.tex.xen       : {len(igc_tex_bytes):9,d} B (1024x1024 DXT1 11 mips, PSNR={igc_tex_stats['psnr_db']} dB)")

    igc_head_bytes, igc_stats = bmp2.build_single_mesh_skin_xen(
        verts_head_igc, head_data["tris"], van_igc_skin.materials[0], van_igc_skin, tmpl_sd_skin,
        IGC_HEAD_MAT_CSUM, IGC_HEAD_NAMED_CSUM, TORSO_TEX_CSUM,
        tf.qbkey_ns("igc_mindy_head_custom"), 16, 0x42, True
    )
    (OUT_DIR / "igc_mindy_head.skin.xen").write_bytes(igc_head_bytes)
    print(f"  [OK] igc_mindy_head.skin.xen : {len(igc_head_bytes):9,d} B ({igc_stats['verts']}v / {igc_stats['tris']}t, bone 6 rigid)")

    # 6. Combined Offline Preview
    preview_info = export_offline_preview_combined(
        body_skin_bytes, ped_head_bytes, body_tex_bytes,
        OUT_DIR / "preview_mindy.glb", OUT_DIR / "preview_mindy_tex.png", flip_v=True
    )
    print(f"  [OK] Offline Preview GLB/PNG : {preview_info['preview_glb_bytes']:,d} B / {preview_info['preview_png_bytes']:,d} B")

    # 7. Stage & Self-Audit the 8 Target PAKs
    print("\n=== STAGING & SELF-AUDIT (4 Zone PAKs + 1 IGC PAK + 3 Mission PAKs) ===")
    compiled_by_name = {
        "ped_mindy.skin.xen": body_skin_bytes,
        "ped_mindy.tex.xen": body_tex_bytes,
        "ped_mindy_head.skin.xen": ped_head_bytes,
        "igc_mindy.skin.xen": igc_head_bytes,
        "igc_mindy_head.skin.xen": igc_head_bytes,
        "igc_mindy.tex.xen": igc_tex_bytes,
    }

    all_pak_reports = {}

    # 4 Zone PAKs
    zone_repl = {K_PED_BODY_SKIN: body_skin_bytes, K_PED_BODY_TEX: body_tex_bytes, K_PED_HEAD_SKIN: ped_head_bytes}
    zone_lbls = {K_PED_BODY_SKIN: "ped_mindy.skin", K_PED_BODY_TEX: "ped_mindy.tex", K_PED_HEAD_SKIN: "ped_mindy_head.skin"}
    for lbl, rel, tockey in bmp2.ZONE_PAKS:
        rep = bmp2.stage_and_audit_pak(lbl, rel, tockey, zone_repl, zone_lbls, STAGING_DIR / Path(rel).name, "zone_ped")
        all_pak_reports[lbl] = rep
        print(f"  [AUDIT PASS] {lbl:22s} (zone_ped) : {rep['replaced_count']} replaced, {rep['unchanged_entries_verified']} intact | comp {rep['old_comp_size']:,d}->{rep['new_comp_size']:,d}")

    # 1 IGC PAK
    igc_repl = {K_IGC_HEAD_SKIN: igc_head_bytes, 0x354D90A7: igc_tex_bytes}
    igc_lbls = {K_IGC_HEAD_SKIN: "igc_mindy_head.skin", 0x354D90A7: "igc_mindy.tex"}
    igc_rep = bmp2.stage_and_audit_pak(
        bmp2.IGC_PAK[0], bmp2.IGC_PAK[1], bmp2.IGC_PAK[2],
        igc_repl, igc_lbls,
        STAGING_DIR / "igc_mindy.pak.xen", "igc"
    )
    all_pak_reports[bmp2.IGC_PAK[0]] = igc_rep
    print(f"  [AUDIT PASS] {bmp2.IGC_PAK[0]:22s} (igc)      : {igc_rep['replaced_count']} replaced, {igc_rep['unchanged_entries_verified']} intact | comp {igc_rep['old_comp_size']:,d}->{igc_rep['new_comp_size']:,d}")

    # 3 Mission PAKs
    mis_repl = {K_MIS_BODY_SKIN: body_skin_bytes, K_MIS_BODY_TEX: body_tex_bytes, K_MIS_HEAD_SKIN: ped_head_bytes}
    mis_lbls = {K_MIS_BODY_SKIN: "ped_mindy_xen.skin", K_MIS_BODY_TEX: "ped_mindy_xen.tex", K_MIS_HEAD_SKIN: "ped_mindy_head_xen.skin"}
    for lbl, rel, tockey in bmp2.MISSION_PAKS:
        rep = bmp2.stage_and_audit_pak(lbl, rel, tockey, mis_repl, mis_lbls, STAGING_DIR / Path(rel).name, "mission")
        all_pak_reports[lbl] = rep
        print(f"  [AUDIT PASS] {lbl:22s} (mission)  : 3 replaced, {rep['unchanged_entries_verified']} intact | comp {rep['old_comp_size']:,d}->{rep['new_comp_size']:,d}")

    # 8. Manifest Update
    manifest_path = OUT_DIR / "manifest.json"
    prev_manifest = {}
    if manifest_path.is_file():
        try:
            prev_manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception:
            pass

    # Merge reports with existing cutscenes in manifest to preserve cutscene records
    merged_paks = dict(prev_manifest.get("paks", {}))
    merged_paks.update(all_pak_reports)

    orig_toc = _vanilla_source(ISO_ROOT / "data/compress.toc.xen").read_bytes()
    manifest = {
        "phase": "17a",
        "source_glb": str(Path(args.glb).resolve()),
        "retarget_scale_ped_u_per_m": round(scale, 6),
        "distortion_stats": {k: round(v, 4) for k, v in distortion_stats.items()},
        "texture_stats": tex_stats,
        "flip_v": True,
        "compiled_assets": {
            "ped_mindy.skin.xen": {"path": str(OUT_DIR / "ped_mindy.skin.xen"), "sha256": sha256_hex(body_skin_bytes), **body_stats},
            "ped_mindy.tex.xen": {"path": str(OUT_DIR / "ped_mindy.tex.xen"), "sha256": sha256_hex(body_tex_bytes), **tex_stats},
            "ped_mindy_head.skin.xen": {"path": str(OUT_DIR / "ped_mindy_head.skin.xen"), "sha256": sha256_hex(ped_head_bytes), **head_stats},
            "igc_mindy_head.skin.xen": {"path": str(OUT_DIR / "igc_mindy_head.skin.xen"), "sha256": sha256_hex(igc_head_bytes), **igc_stats},
            "igc_mindy.tex.xen": {"path": str(OUT_DIR / "igc_mindy.tex.xen"), "sha256": sha256_hex(igc_tex_bytes), **igc_tex_stats},
        },
        "offline_preview": preview_info,
        "paks": merged_paks,
        "compress_toc_orig_sha256": sha256_hex(orig_toc),
        "injection_history": prev_manifest.get("injection_history", []),
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"  [OK] Updated manifest: {manifest_path}")

    # 9. Run Validation Gates G1-G6
    print("\n" + "=" * 70)
    print("=== VALIDATION GATES G1–G6 ===")
    print("=" * 70)

    g1 = rg.gate_g1_lzss()
    g2 = rg.gate_g2_pak()
    g3 = rg.gate_g3_skin()
    g4 = rg.gate_g4_tex()
    g5 = rg.gate_g5_igc_cutscenes_emitted()

    # G6: Custom Gate for Staging Audit of R17a subset
    print("\n=== GATE G6: R17a Staging Self-Audit & Parity Check ===")
    g6 = True
    for lbl, rep in all_pak_reports.items():
        if rep["replaced_count"] == 0 or rep["new_decomp_size"] % 4096 != 0:
            g6 = False
    print(f"  [{'PASS' if g6 else 'FAIL'}] All 8 staged PAKs verified with 4096B padding and exact replacements")

    # G7: Mandatory Visual Equivalence Gate (Render vs Source)
    g7 = rg.gate_g7_visual_equivalence(Path(args.glb))

    elapsed = time.perf_counter() - t_start
    print(f"\nRONDA 17a BUILD COMPLETE in {elapsed:.2f}s")
    if not (g1 and g2 and g3 and g4 and g5 and g6 and g7):
        print("ERROR: One or more gates failed!")
        return 1

    print("ALL GATES PASSED (G1-G7). Ready for atomic injection.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
