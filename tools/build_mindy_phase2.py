#!/usr/bin/env python3
"""
Ronda 6 Complete Mindy Compiler, Pre-Flight Assertions (P1-P4 + IGC + Cutscenes),
Staging Injector (4 Zone Ped PAKs + 1 IGC PAK + 3 Mission PAKs + 10 Cutscene PAKs),
Self-Audit, and Offline Preview for GLB -> THAW Xbox 360.

Parity Rule: Every single PAK replaces body+head TOGETHER (or leaves both vanilla).
Never exposes a dummy head over a vanilla body in any gameplay, mission, or cutscene.

STRICT SAFETY RULE: NEVER modifies anything inside extracted_iso/.
Always reads vanilla sources from <file>.orig if present, else <file>.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import struct
import sys
from collections import defaultdict
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))

import glb_to_thaw360 as g2t
import thaw_formats as tf

ISO_ROOT = Path("/mnt/Almacenamiento/juegos/THAW/extracted_iso")
DEFAULT_GLB = Path("/mnt/Almacenamiento/juegos/THAW/modelodelusuario/female_character_psx.glb")
OUT_DIR = TOOLS_DIR / "out"
STAGING_DIR = OUT_DIR / "staging"

# --- Entry name_keys ---
K_PED_BODY_SKIN = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy.skin")           # 0x8B14354A
K_PED_BODY_TEX  = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy.tex")            # 0x5BF1BBCD
K_PED_HEAD_SKIN = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy_head.skin")      # 0xFBC26909

K_MIS_BODY_SKIN = 0xFAAC430D  # ped_mindy_xen.skin inside mission success PAKs
K_MIS_BODY_TEX  = 0xCB89C990  # ped_mindy_xen.tex  inside mission success PAKs
K_MIS_HEAD_SKIN = 0x6B5A76CC  # ped_mindy_head_xen.skin inside mission success PAKs

K_IGC_HEAD_SKIN = tf.qbkey_ns("models\\peds\\igc\\igc_mindy_head.skin")            # 0x261D0127

K_CUT_BODY_SKIN   = tf.qbkey_ns("models\\cutscenes\\cut_mindy_body.skin")          # 0xC500ED6A
K_CUT_BODY_TEX    = tf.qbkey_ns("models\\cutscenes\\cut_mindy_body.tex")
K_CUT_SKETCH_SKIN = tf.qbkey_ns("models\\cutscenes\\cut_mindy_body_sketch.skin")   # 0x731AEB87
K_CUT_SKETCH_TEX  = tf.qbkey_ns("models\\cutscenes\\cut_mindy_body_sketch.tex")
K_CUT_HEAD_SKIN   = tf.qbkey_ns("models\\cutscenes\\cut_mindy_head.skin")          # 0x2C9E45DE
K_FULL_SKIN       = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy_full.skin")    # 0xC23F601D
K_FULL_TEX        = tf.qbkey_ns("models\\peds\\ped_mindy\\ped_mindy_full.tex")

K_CUT_BODY_SKE = 0xEBECFF9F   # Cut_Mindy_Body 52-bone skeleton (67.25" female scale)
K_CUT_HEAD_SKE = 0x80D735A3   # Cut_Mindy_Head 39-bone facial skeleton

# --- Target PAK Registry (all 18 retail Mindy PAKs) ---
ZONE_PAKS = [
    ("z_hoped", "Compressed/Worlds/worldZones/Z_HO/z_hoped.pak.xen", "worlds\\worldzones\\z_ho\\z_hoped.pak.xen"),
    ("z_bhped", "Compressed/Worlds/worldZones/Z_BH/z_bhped.pak.xen", "worlds\\worldzones\\z_bh\\z_bhped.pak.xen"),
    ("z_smped", "Compressed/Worlds/worldZones/Z_SM/z_smped.pak.xen", "worlds\\worldzones\\z_sm\\z_smped.pak.xen"),
    ("z_srped", "Compressed/Worlds/worldZones/z_sr/z_srped.pak.xen", "worlds\\worldzones\\z_sr\\z_srped.pak.xen"),
]

IGC_PAK = ("igc_mindy", "Compressed/Pak/IGC/IGC_Mindy/igc_mindy.pak.xen", "pak\\igc\\igc_mindy\\igc_mindy.pak.xen")

MISSION_PAKS = [
    ("m_zhochinese_success", "Compressed/Missions/worldzones/m_zhochinese/m_zhochinese_success/m_zhochinese_success.pak.xen", "missions\\worldzones\\m_zhochinese\\m_zhochinese_success\\m_zhochinese_success.pak.xen"),
    ("m_zhogaps16_success",  "Compressed/Missions/worldzones/m_zhogaps16/m_zhogaps16_success/m_zhogaps16_success.pak.xen",   "missions\\worldzones\\m_zhogaps16\\m_zhogaps16_success\\m_zhogaps16_success.pak.xen"),
    ("m_zhogaps4_success",   "Compressed/Missions/worldzones/m_zhogaps4/m_zhogaps4_success/m_zhogaps4_success.pak.xen",      "missions\\worldzones\\m_zhogaps4\\m_zhogaps4_success\\m_zhogaps4_success.pak.xen"),
]

CUTSCENE_HO_PAKS = [
    ("ho_1c_main", "Compressed/Cutscenes/HO_1C/xen/ho_1c_main/ho_1c_main.pak.xen", "cutscenes\\ho_1c\\xen\\ho_1c_main\\ho_1c_main.pak.xen", "standard"),
    ("ho_2_main",  "Compressed/Cutscenes/HO_2/xen/ho_2_main/ho_2_main.pak.xen",    "cutscenes\\ho_2\\xen\\ho_2_main\\ho_2_main.pak.xen",    "standard"),
    ("ho_3_main",  "Compressed/Cutscenes/HO_3/xen/ho_3_main/ho_3_main.pak.xen",    "cutscenes\\ho_3\\xen\\ho_3_main\\ho_3_main.pak.xen",    "sketch"),
]

CUTSCENE_REST_PAKS = [
    ("bh_4_main",  "Compressed/Cutscenes/BH_4/xen/bh_4_main/bh_4_main.pak.xen",    "cutscenes\\bh_4\\xen\\bh_4_main\\bh_4_main.pak.xen",    "standard"),
    ("bh_11_main", "Compressed/Cutscenes/BH_11/xen/bh_11_main/bh_11_main.pak.xen", "cutscenes\\bh_11\\xen\\bh_11_main\\bh_11_main.pak.xen", "standard"),
    ("sr_5_main",  "Compressed/Cutscenes/SR_5/xen/sr_5_main/sr_5_main.pak.xen",    "cutscenes\\sr_5\\xen\\sr_5_main\\sr_5_main.pak.xen",    "standard"),
    ("sr_6_main",  "Compressed/Cutscenes/SR_6/xen/sr_6_main/sr_6_main.pak.xen",    "cutscenes\\sr_6\\xen\\sr_6_main\\sr_6_main.pak.xen",    "standard"),
    ("sr_8_main",  "Compressed/Cutscenes/SR_8/xen/sr_8_main/sr_8_main.pak.xen",    "cutscenes\\sr_8\\xen\\sr_8_main\\sr_8_main.pak.xen",    "standard"),
    ("sr_13_main", "Compressed/Cutscenes/SR_13/xen/sr_13_main/sr_13_main.pak.xen", "cutscenes\\sr_13\\xen\\sr_13_main\\sr_13_main.pak.xen", "standard"),
    ("vp_7_main",  "Compressed/Cutscenes/VP_7/xen/vp_7_main/vp_7_main.pak.xen",    "cutscenes\\vp_7\\xen\\vp_7_main\\vp_7_main.pak.xen",    "full"),
]

# --- Verified Vanilla Material & Texture Checksums (ZERO invented checksums) ---
TORSO_TEX_CSUM = 0x9C5B309D
TORSO_MAT_CSUM = 0xECD73DEC

VANILLA_HEAD_TEX_CSUM   = 0xDCDECB42
VANILLA_HEAD_MAT_CSUM   = 0xF035184F
VANILLA_HEAD_NAMED_CSUM = 0x37EA42D5

IGC_HEAD_MAT_CSUM   = 0x53B62B6D
IGC_HEAD_NAMED_CSUM = 0xFB668830
IGC_HEAD_TEX_CSUM   = 0x9C5B309D
IGC_HEAD_BONE_IDX   = 6

CUT_BODY_MAT_CSUM   = 0x53B62B43   # mat[7] of Cut_Mindy_Body.skin -> 0x9C5B309D
CUT_BODY_NAMED_CSUM = 0xFB668828
CUT_BODY_TEX_CSUM   = 0x9C5B309D

CUT_HEAD_MAT_CSUM   = 0xF0DCDA47   # mat[0] of Cut_Mindy_Head.skin -> 0x62C7CFB7
CUT_HEAD_NAMED_CSUM = 0x47A0E4FC
CUT_HEAD_TEX_CSUM   = 0x62C7CFB7   # entry [00] of Cut_Mindy_Head.tex (in_tex=True)
CUT_HEAD_BONE_IDX   = 6            # Bone_Head (0xDDEC28AF) in 39-bone 0x80D735A3

VP7_FULL_MAT_CSUM   = 0x74380E03   # mat[6] of Ped_Mindy_Full.skin -> 0x09DFD741
VP7_FULL_NAMED_CSUM = 0xADC8FAFF
VP7_FULL_TEX_CSUM   = 0x09DFD741   # entry [00] of Ped_Mindy_Full.tex (128x128 DXT5 2 mips)


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _vanilla_source(p: Path) -> Path:
    bak = p.with_name(p.name + ".orig")
    return bak if bak.is_file() else p


# =============================================================================
# 1. Generic In-Place DXT5 Texture Swapper (preserves entire vanilla .tex.xen)
# =============================================================================

def patch_tex_entry_in_place(
    img: Image.Image,
    orig_raw: bytes,
    target_csum: int,
    flip_v: bool = True,
) -> Tuple[bytes, dict]:
    """
    Keep the ENTIRE vanilla .tex.xen container intact (header, spare, 0xEF table,
    offsets, fetch constants, all other textures) and swap ONLY the payload of
    `target_csum` (must be DXT5 fmt=20, endian=1) at its exact native dims & mips.
    """
    tmpl = tf.parse_tex_xen(orig_raw)
    tidx = next((i for i, e in enumerate(tmpl.entries) if e.csum == target_csum), None)
    if tidx is None:
        raise RuntimeError(f"0x{target_csum:08X} not found in .tex.xen")

    te = tmpl.entries[tidx]
    assert te.xenos_format == tf.XENON_FMT_DXT5 and te.swap_width == 2, (
        f"Expected DXT5 endian=1 for 0x{target_csum:08X}, got fmt={te.xenos_format} swap={te.swap_width}"
    )
    payload_off = te.data_offset
    payload_len = te.alloc_size

    base_img = img.convert("RGBA")
    if base_img.size != (te.width, te.height):
        base_img = base_img.resize((te.width, te.height), Image.Resampling.LANCZOS)

    slices = tf.xenos_mip_slices(te.width, te.height, te.mips, te.xenos_format, payload_len)
    new_payload = bytearray(payload_len)
    for mw, mh, moff, msz in slices:
        mip_img = base_img if (mw, mh) == base_img.size else base_img.resize((mw, mh), Image.Resampling.LANCZOS)
        rgba = mip_img.tobytes()
        if flip_v:
            rgba = tf.flip_rgba_rows(rgba, mw, mh)
        dxt5_linear = tf.encode_dxt5_rgba(rgba, mw, mh)
        ux = max(1, (mw + 3) // 4)
        uy = max(1, (mh + 3) // 4)
        base_off = tf.xenos_surface_byte_offset(mw, mh, 16)
        tiled = tf.xenos_tile_units(
            dxt5_linear, ux, uy, 16, swap_w=2, alloc_size=msz, source_base_offset=base_off, wrap_at_end=True
        )
        new_payload[moff : moff + msz] = tiled

    out = bytearray(orig_raw)
    out[payload_off : payload_off + payload_len] = new_payload
    out_bytes = bytes(out)

    assert len(out_bytes) == len(orig_raw)
    assert out_bytes[:payload_off] == orig_raw[:payload_off]
    assert out_bytes[payload_off + payload_len :] == orig_raw[payload_off + payload_len :]
    reparsed = tf.parse_tex_xen(out_bytes)
    assert tf.serialize_tex_xen(reparsed) == out_bytes
    for i, (oe, ne) in enumerate(zip(tmpl.entries, reparsed.entries)):
        if i == tidx:
            assert ne.payload == bytes(new_payload)
        else:
            assert ne.payload == oe.payload and ne.rec32 == oe.rec32 and ne.aux40 == oe.aux40

    return out_bytes, {
        "bytes": len(out_bytes),
        "entries": len(reparsed.entries),
        "patched_entry_index": tidx,
        "patched_csum": f"0x{target_csum:08X}",
        "dims": f"{te.width}x{te.height}",
        "mips": te.mips,
        "patched_offset": f"0x{payload_off:X}",
        "patched_length": payload_len,
    }


# =============================================================================
# 2. Geometry Helpers
# =============================================================================

def compute_lengyel_tangents(
    positions: Sequence[Tuple[float, float, float]],
    normals: Sequence[Tuple[float, float, float]],
    uvs: Sequence[Tuple[float, float]],
    tri_indices: Sequence[int],
) -> List[Tuple[float, float, float]]:
    n_verts = len(positions)
    tan1 = [[0.0, 0.0, 0.0] for _ in range(n_verts)]
    for t in range(0, len(tri_indices), 3):
        i0, i1, i2 = tri_indices[t], tri_indices[t + 1], tri_indices[t + 2]
        p0, p1, p2 = positions[i0], positions[i1], positions[i2]
        w0, w1, w2 = uvs[i0], uvs[i1], uvs[i2]
        x1, y1, z1 = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
        x2, y2, z2 = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
        s1, t1 = w1[0] - w0[0], w1[1] - w0[1]
        s2, t2 = w2[0] - w0[0], w2[1] - w0[1]
        det = s1 * t2 - s2 * t1
        if abs(det) < 1e-10:
            continue
        r = 1.0 / det
        sx, sy, sz = (t2 * x1 - t1 * x2) * r, (t2 * y1 - t1 * y2) * r, (t2 * z1 - t1 * z2) * r
        for idx in (i0, i1, i2):
            tan1[idx][0] += sx
            tan1[idx][1] += sy
            tan1[idx][2] += sz

    out: List[Tuple[float, float, float]] = []
    for i in range(n_verts):
        nx, ny, nz = normals[i]
        tx, ty, tz = tan1[i]
        dot = nx * tx + ny * ty + nz * tz
        tx -= nx * dot
        ty -= ny * dot
        tz -= nz * dot
        l = math.sqrt(tx * tx + ty * ty + tz * tz)
        if l < 1e-6:
            ax, ay, az = (1.0, 0.0, 0.0) if abs(nx) < 0.9 else (0.0, 1.0, 0.0)
            tx, ty, tz = ny * az - nz * ay, nz * ax - nx * az, nx * ay - ny * ax
            l = math.sqrt(tx * tx + ty * ty + tz * tz) or 1.0
        out.append((tx / l, ty / l, tz / l))
    return out


def quantize_influences_65535(
    influences: Sequence[Tuple[int, float]]
) -> Tuple[Tuple[int, ...], int, int]:
    items = sorted(influences, key=lambda kv: kv[1], reverse=True)[:3]
    total = sum(w for _, w in items)
    if total <= 0.0:
        return ((items[0][0],), 65535, 0)
    norm = [(b, w / total) for b, w in items]

    if len(norm) == 1:
        return ((norm[0][0],), 65535, 0)
    if len(norm) == 2:
        w1 = int(round(norm[1][1] * 65535))
        if w1 <= 0:
            return ((norm[0][0],), 65535, 0)
        w0 = 65535 - w1
        if w0 < w1:
            return ((norm[1][0], norm[0][0]), w1, w0)
        return ((norm[0][0], norm[1][0]), w0, w1)

    w1 = int(round(norm[1][1] * 65535))
    w2 = int(round(norm[2][1] * 65535))
    if w2 <= 0:
        return quantize_influences_65535(norm[:2])
    w0 = 65535 - w1 - w2
    if w0 <= 0:
        return quantize_influences_65535(norm[:2])
    pairs = sorted(
        [(norm[0][0], w0), (norm[1][0], w1), (norm[2][0], w2)],
        key=lambda kv: kv[1],
        reverse=True,
    )
    assert pairs[0][1] + pairs[1][1] + pairs[2][1] == 65535
    return ((pairs[0][0], pairs[1][0], pairs[2][0]), pairs[0][1], pairs[1][1])


def tris_to_d3d9_strip(tris: Sequence[Tuple[int, int, int]]) -> List[int]:
    if not tris:
        return []
    a0, b0, c0 = tris[0]
    strip = [a0, b0, c0]
    for a, b, c in tris[1:]:
        prev = strip[-1]
        if len(strip) % 2 == 1:
            strip.extend([prev, a, a, c, b])
        else:
            strip.extend([prev, a, a, b, c])
    return strip


def d3d9_strip_to_tris(strip: Sequence[int]) -> List[Tuple[int, int, int]]:
    tris: List[Tuple[int, int, int]] = []
    for k in range(len(strip) - 2):
        i0, i1, i2 = strip[k], strip[k + 1], strip[k + 2]
        if i0 == i1 or i1 == i2 or i0 == i2:
            continue
        tris.append((i0, i1, i2) if (k % 2 == 0) else (i0, i2, i1))
    return tris


def build_dummy_cube_geometry(
    center: Tuple[float, float, float],
    bone_idx: int,
    half_extent: float = 0.25,
) -> Tuple[List[g2t.TransformedVertex], List[int]]:
    cx, cy, cz = center
    h = half_extent
    corners = [
        (-h, -h, -h), (h, -h, -h), (h, h, -h), (-h, h, -h),
        (-h, -h,  h), (h, -h,  h), (h, h,  h), (-h, h,  h),
    ]
    verts: List[g2t.TransformedVertex] = []
    for dx, dy, dz in corners:
        l = math.sqrt(dx * dx + dy * dy + dz * dz)
        verts.append(
            g2t.TransformedVertex(
                pos=(cx + dx, cy + dy, cz + dz),
                normal=(dx / l, dy / l, dz / l),
                uv=(0.25 if dx < 0 else 0.75, 0.25 if dy < 0 else 0.75),
                influences=[(bone_idx, 1.0)],
            )
        )
    tris = [
        4, 5, 6,  4, 6, 7,
        1, 0, 3,  1, 3, 2,
        5, 1, 2,  5, 2, 6,
        0, 4, 7,  0, 7, 3,
        7, 6, 2,  7, 2, 3,
        0, 1, 5,  0, 5, 4,
    ]
    return verts, tris


# =============================================================================
# 3. Skin Compiler (.skin.xen)
# =============================================================================

def build_single_mesh_skin_xen(
    verts_in: Sequence[g2t.TransformedVertex],
    tri_indices: Sequence[int],
    template_mat_1pass: bytes,
    template_scene_skin: tf.SkinXen,
    template_sd_mesh_skin: tf.SkinXen,
    mat_csum: int,
    named_csum: int,
    tex_csum: int,
    sector_name_csum: int,
    max_bone_count: int = 52,
    m_flags: int = 0x00000042,
    flip_v: bool = True,
) -> Tuple[bytes, dict]:
    mat_buf = bytearray(template_mat_1pass)
    struct.pack_into(">I", mat_buf, 0x00, mat_csum)
    struct.pack_into(">I", mat_buf, 0x04, named_csum)
    struct.pack_into(">I", mat_buf, 0x58, tex_csum)

    positions = [v.pos for v in verts_in]
    normals = [v.normal for v in verts_in]
    uvs_thaw = [(v.uv[0], (1.0 - v.uv[1]) if flip_v else v.uv[1]) for v in verts_in]
    tangents = compute_lengyel_tangents(positions, normals, uvs_thaw, tri_indices)

    for i, (p, n, t, uv) in enumerate(zip(positions, normals, tangents, uvs_thaw)):
        for val in (*p, *n, *t, *uv):
            if not math.isfinite(val):
                raise ValueError(f"Non-finite vertex attribute at vertex {i}: {val}")

    groups_c0: Dict[Tuple[int, ...], List[Tuple[int, int, int]]] = defaultdict(list)
    groups_c1: Dict[Tuple[int, ...], List[Tuple[int, int, int]]] = defaultdict(list)
    groups_c2: Dict[Tuple[int, ...], List[Tuple[int, int, int]]] = defaultdict(list)

    for old_vi, v in enumerate(verts_in):
        btuple, w0, w1 = quantize_influences_65535(v.influences)
        for b in btuple:
            if b < 0 or b >= max_bone_count:
                raise ValueError(f"Bone index out of range [0..{max_bone_count-1}]: {b}")
        if len(btuple) == 1:
            groups_c0[btuple].append((old_vi, w0, w1))
        elif len(btuple) == 2:
            groups_c1[btuple].append((old_vi, w0, w1))
        else:
            groups_c2[btuple].append((old_vi, w0, w1))

    chunks: List[tf.SkinVertChunk] = []
    old_to_new: Dict[int, int] = {}
    uv_buf = bytearray()
    new_idx = 0

    def emit_group(gmap: Dict[Tuple[int, ...], List[Tuple[int, int, int]]]) -> int:
        nonlocal new_idx
        cnt = 0
        for btuple in sorted(gmap.keys()):
            items = gmap[btuple]
            b4 = (btuple[0], btuple[1] if len(btuple) > 1 else 0, btuple[2] if len(btuple) > 2 else 0, 0)
            ch_verts: List[tf.SkinVertex] = []
            for old_vi, w0, w1 in items:
                old_to_new[old_vi] = new_idx
                new_idx += 1
                ch_verts.append(
                    tf.SkinVertex(
                        pos=positions[old_vi],
                        w1=w1,
                        w0=w0,
                        normal_raw=tf.pack_dec3n_lsb(*normals[old_vi]),
                        tangent_raw=tf.pack_dec3n_lsb(*tangents[old_vi]),
                        pad0=0xBAADF00D,
                        pad1=0xBAADF00D,
                    )
                )
                u, vv = uvs_thaw[old_vi]
                uv_buf.extend(b"\x80\x80\x80\x80")
                uv_buf.extend(struct.pack(">2f", u, vv))
            chunks.append(tf.SkinVertChunk(bones=b4, pad0=0x00A00000, pad1=0x00A00000, verts=ch_verts))
            cnt += 1
        return cnt

    c0 = emit_group(groups_c0)
    c1 = emit_group(groups_c1)
    c2 = emit_group(groups_c2)
    n_verts = new_idx
    assert n_verts == len(verts_in) and n_verts < 65536

    remapped_tris: List[Tuple[int, int, int]] = []
    for t in range(0, len(tri_indices), 3):
        a, b, c = old_to_new[tri_indices[t]], old_to_new[tri_indices[t + 1]], old_to_new[tri_indices[t + 2]]
        if a != b and b != c and a != c:
            remapped_tris.append((a, b, c))
    strip_indices = tris_to_d3d9_strip(remapped_tris)
    assert len(strip_indices) < 65536
    assert d3d9_strip_to_tris(strip_indices) == remapped_tris

    xs, ys, zs = [p[0] for p in positions], [p[1] for p in positions], [p[2] for p in positions]
    min_x, max_x, min_y, max_y, min_z, max_z = min(xs), max(xs), min(ys), max(ys), min(zs), max(zs)
    cx, cy, cz = 0.5 * (min_x + max_x), 0.5 * (min_y + max_y), 0.5 * (min_z + max_z)
    radius = max(math.sqrt((p[0] - cx) ** 2 + (p[1] - cy) ** 2 + (p[2] - cz) ** 2) for p in positions)

    babe_off = 0x20 + 16 + 476
    scene_start = 0x1020
    pad_len = scene_start - (babe_off + 8)
    babe_pad = bytearray(pad_len)
    struct.pack_into(">I", babe_pad, pad_len - 4, 234)

    sh = bytearray(template_scene_skin.scene_header)
    struct.pack_into(">I", sh, 0x20, 1)
    struct.pack_into(">I", sh, 0x24, 0)
    struct.pack_into(">I", sh, 0x28, 0)
    struct.pack_into(">I", sh, 0x2C, 1)
    struct.pack_into(">I", sh, 0x30, 1)
    struct.pack_into(">4f", sh, 0x40, min_x, min_y, min_z, 1.0)
    struct.pack_into(">4f", sh, 0x50, max_x, max_y, max_z, 1.0)
    struct.pack_into(">4f", sh, 0x60, 0.0, 0.0, 0.0, 0.0)
    struct.pack_into(">I", sh, 0x78, 1)
    struct.pack_into(">H", sh, 0x98, 1)

    sec = bytearray(template_scene_skin.sectors)
    struct.pack_into(">I", sec, 0x04, sector_name_csum)

    sec_info = bytearray(template_scene_skin.sector_infos)
    struct.pack_into(">4f", sec_info, 0x20, min_x, min_y, min_z, 0.0)
    struct.pack_into(">4f", sec_info, 0x30, max_x, max_y, max_z, 0.0)
    struct.pack_into(">I", sec_info, 0x5C, 1)

    mh = bytearray(template_sd_mesh_skin.meshes[0].raw_header)
    assert (m_flags & 0x40) != 0
    struct.pack_into(">3fIf", mh, 0x00, cx, cy, cz, m_flags, radius)
    struct.pack_into(">I", mh, 0x14, mat_csum)
    mh[0x18:0x1C] = bytes([20, 24, 32, 28])
    struct.pack_into(">HHHH", mh, 0x1C, 0xFF03, 0, len(strip_indices), n_verts)
    struct.pack_into(">II", mh, 0x24, 0x00019152, 6)
    mh[0x2C:0x40] = bytes(20)
    struct.pack_into(">IIII", mh, 0x40, 0, 0xFFFFFFFF, 0xFFFFFFFF, 0)
    struct.pack_into(">II", mh, 0x54, 0xFFFFFFFF, 0xFFFFFFFF)
    mh[0x60:0x6D] = bytes(13)
    mh[0x6D] = 1
    mh[0x6E] = 12
    mh[0x6F] = 0
    struct.pack_into(">I", mh, 0x78, 0)
    struct.pack_into(">I", mh, 0x7C, (max(64, len(strip_indices) // 5) << 16))

    arr1_raw = struct.pack(">I", 0xEAEAEAEA)
    after_mi = 0x170 + 128 + 4 + 4
    uv_off = (after_mi + 15) & ~15
    pre_uv_gap = bytes([0xAA] * (uv_off - after_mi))
    face_off = uv_off + 20 + len(uv_buf)
    face_end = face_off + 20 + len(strip_indices) * 2
    vert_off = max(0x2000, (face_end + 0xFFF) & ~0xFFF)

    mesh = tf.SkinMesh(
        raw_header=mh,
        uv_hdr20=template_sd_mesh_skin.meshes[0].uv_hdr20,
        uv_data=bytes(uv_buf),
        uv_face_gap=b"",
        face_hdr20=template_sd_mesh_skin.meshes[0].face_hdr20,
        indices=strip_indices,
        face_vert_gap=bytes(vert_off - face_end),
        vert_hdr20=struct.pack(">5I", 0xCAFEBAB4, 0xCAFEBAB4, 0xCAFEBAB4, 0xCAFEBAB4, 0),
        c0=c0, c1=c1, c2=c2, chunks=chunks, post_vert_gap=b"",
    )

    skin = tf.SkinXen(
        dq_rel=0,
        header_magic_words=template_scene_skin.header_magic_words,
        mat_ver=3, mat_hdr_sz=16, mat_tail=(0x10, 0xFFFFFFFF),
        materials=[bytes(mat_buf)],
        babe_pad=bytes(babe_pad),
        scene_header=sh,
        sectors=bytes(sec),
        sector_infos=bytes(sec_info),
        scene_pad32=bytes(32),
        meshes=[mesh],
        arr1_raw=arr1_raw,
        mesh_indices=[0],
        pre_uv_gap=pre_uv_gap,
        disqualifiers=template_scene_skin.disqualifiers,
    )
    out = tf.serialize_skin_xen(skin)
    reparsed = tf.parse_skin_xen(out)
    assert tf.serialize_skin_xen(reparsed) == out
    assert struct.unpack_from(">I", reparsed.scene_header, 0x9C)[0] == 0x170 + 128
    assert (struct.unpack_from(">I", reparsed.meshes[0].raw_header, 0x0C)[0] & 0x40) != 0

    return out, {
        "bytes": len(out),
        "verts": n_verts,
        "tris": len(remapped_tris),
        "strip_indices": len(strip_indices),
        "chunks": {"c0": c0, "c1": c1, "c2": c2, "total": c0 + c1 + c2},
        "aabb_min": [round(min_x, 3), round(min_y, 3), round(min_z, 3)],
        "aabb_max": [round(max_x, 3), round(max_y, 3), round(max_z, 3)],
        "m_flags": f"0x{m_flags:08X}",
        "mat_csum": f"0x{mat_csum:08X}",
        "tex_csum": f"0x{tex_csum:08X}",
        "max_bones": max_bone_count,
    }


# =============================================================================
# 4. Staging & Strict Self-Audit Helper
# =============================================================================

def stage_and_audit_pak(
    pak_label: str,
    rel_pak_path: str,
    toc_key_str: str,
    replacements: Dict[int, bytes],
    key_labels: Dict[int, str],
    out_pak_path: Path,
    category: str,
) -> dict:
    orig_pak_path = _vanilla_source(ISO_ROOT / rel_pak_path)
    orig_comp = orig_pak_path.read_bytes()
    orig_decomp = tf.lzss_decode(orig_comp)
    orig_pak = tf.parse_pak(orig_decomp)

    mod_pak = tf.parse_pak(orig_decomp)
    replaced_log: List[dict] = []
    for idx, e in enumerate(mod_pak.entries):
        if e.name_key in replacements:
            new_payload = replacements[e.name_key]
            replaced_log.append({
                "entry_index": idx,
                "label": key_labels[e.name_key],
                "name_key": f"0x{e.name_key:08X}",
                "old_offset": f"0x{e.abs_off:X}",
                "old_size": len(e.payload),
                "new_size": len(new_payload),
                "new_sha256": sha256_hex(new_payload),
            })
            e.payload = new_payload
            e.size = len(new_payload)

    expected = len(replacements)
    if len(replaced_log) != expected:
        raise RuntimeError(f"{pak_label}: expected {expected} replacements, got {len(replaced_log)}")

    new_decomp, _ = tf.serialize_pak(mod_pak, repack_align=4096)
    assert len(new_decomp) % 4096 == 0
    new_comp = tf.lzss_encode(new_decomp)
    out_pak_path.parent.mkdir(parents=True, exist_ok=True)
    out_pak_path.write_bytes(new_comp)

    # STRICT SELF-AUDIT FROM DISK
    reloaded_decomp = tf.lzss_decode(out_pak_path.read_bytes())
    assert reloaded_decomp == new_decomp
    reloaded_pak = tf.parse_pak(reloaded_decomp)
    assert len(reloaded_pak.entries) == len(orig_pak.entries)

    diff_count = unchanged_count = 0
    for idx, (oe, ne) in enumerate(zip(orig_pak.entries, reloaded_pak.entries)):
        assert oe.ext_key == ne.ext_key and oe.name_key == ne.name_key and oe.full_key == ne.full_key
        assert oe.flags == ne.flags and oe.unk14 == ne.unk14 and oe.unk18 == ne.unk18
        if oe.name_key in replacements:
            assert ne.payload == replacements[oe.name_key]
            assert (ne.abs_off & 0xFFF) == 0
            diff_count += 1
            for r in replaced_log:
                if r["entry_index"] == idx:
                    r["new_offset"] = f"0x{ne.abs_off:X}"
        else:
            assert ne.payload == oe.payload, f"{pak_label}[{idx}] UNEXPECTED DIFF!"
            unchanged_count += 1

    assert diff_count == expected and unchanged_count == len(orig_pak.entries) - expected

    return {
        "label": pak_label,
        "category": category,
        "iso_rel_path": rel_pak_path,
        "staged_path": str(out_pak_path),
        "toc_key_str": toc_key_str,
        "toc_csum": f"0x{tf.qbkey_ns(toc_key_str):08X}",
        "total_entries": len(orig_pak.entries),
        "replaced_count": diff_count,
        "unchanged_entries_verified": unchanged_count,
        "old_decomp_size": len(orig_decomp),
        "new_decomp_size": len(new_decomp),
        "old_comp_size": len(orig_comp),
        "new_comp_size": len(new_comp),
        "old_comp_sha256": sha256_hex(orig_comp),
        "new_comp_sha256": sha256_hex(new_comp),
        "replaced_entries": replaced_log,
    }


def export_offline_preview(
    skin_bytes: bytes,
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
    rgba = tf.decode_dxt5_rgba(linear, mw, mh)
    if flip_v:
        rgba = tf.flip_rgba_rows(rgba, mw, mh)
    Image.frombytes("RGBA", (mw, mh), rgba).save(out_png_path)
    png_bytes = out_png_path.read_bytes()

    skin = tf.parse_skin_xen(skin_bytes)
    m = skin.meshes[0]
    verts = [v for ch in m.chunks for v in ch.verts]
    INCH_TO_M = 0.0254
    pos_buf, nrm_buf, uv_buf = bytearray(), bytearray(), bytearray()
    min_p, max_p = [1e30] * 3, [-1e30] * 3
    for i, v in enumerate(verts):
        px, py, pz = v.pos[0] * INCH_TO_M, v.pos[1] * INCH_TO_M, v.pos[2] * INCH_TO_M
        pos_buf += struct.pack("<3f", px, py, pz)
        for k, val in enumerate((px, py, pz)):
            min_p[k], max_p[k] = min(min_p[k], val), max(max_p[k], val)
        nx, ny, nz = tf.unpack_dec3n_lsb(v.normal_raw)
        nl = math.sqrt(nx * nx + ny * ny + nz * nz) or 1.0
        nrm_buf += struct.pack("<3f", nx / nl, ny / nl, nz / nl)
        u, vv = struct.unpack_from(">2f", m.uv_data, i * m.uv_stride + 4)
        uv_buf += struct.pack("<2f", u, (1.0 - vv) if flip_v else vv)

    tris = d3d9_strip_to_tris(m.indices)
    idx_buf = b"".join(struct.pack("<3H", a, b, c) for a, b, c in tris)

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
        "asset": {"version": "2.0", "generator": "THAW360 Ronda6 Offline Preview"},
        "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": "Mindy_Decoded_THAW360_R6"}],
        "materials": [{"name": "Cut_NSN_Mindy_Torso_Decoded", "doubleSided": True,
                       "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.9}}],
        "textures": [{"source": 0}],
        "images": [{"bufferView": 4, "mimeType": "image/png"}],
        "meshes": [{"name": "ped_mindy_skin_xen_decoded",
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
            {"bufferView": 0, "componentType": 5126, "count": len(verts), "type": "VEC3", "min": min_p, "max": max_p},
            {"bufferView": 1, "componentType": 5126, "count": len(verts), "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": len(verts), "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": len(tris) * 3, "type": "SCALAR"},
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


def main() -> int:
    parser = argparse.ArgumentParser(description="Ronda 7 Complete Mindy Compiler (Ped + IGC + Missions + 10 Cutscenes)")
    parser.add_argument("--glb", default=str(DEFAULT_GLB))
    parser.add_argument("--targets", default=str(TOOLS_DIR / "targets.json"))
    parser.add_argument("--no-flip-v", action="store_true")
    args = parser.parse_args()

    targets_path = Path(args.targets)
    targets_cfg = json.loads(targets_path.read_text(encoding="utf-8")) if targets_path.is_file() else None
    flip_v = not args.no_flip_v
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    STAGING_DIR.mkdir(parents=True, exist_ok=True)

    print(f"=== RONDA 7 BUILD: PED + IGC + 3 MISSIONS + 10 CUTSCENES (flip_v={flip_v}) ===")
    if targets_cfg is not None:
        print(f"  Loaded target census: {targets_path} ({len(targets_cfg['paks'])} PAKs + {len(targets_cfg['loose_hd'])} loose HD)")
    thps7_ske = g2t.parse_thaw_skeleton(g2t.extract_skeleton_from_global_pak(str(ISO_ROOT)))
    glb = g2t.parse_glb_model(args.glb)
    glb_img = Image.open(io.BytesIO(glb.image_png))

    # Retarget #1: Gameplay Ped / Mission skeleton (thps7_human.ske, 71.4")
    scale_ped, table_ped = g2t.compute_retarget_table(glb, thps7_ske, target_height=71.4)
    verts_ped = g2t.transform_mesh_to_thaw_bind_pose(glb, table_ped, max_influences=3)

    # Retarget #2: Cutscene body skeleton (0xEBECFF9F from HO_2, 67.25" female proportion!)
    ho2_pak_orig = tf.parse_pak(tf.lzss_decode(_vanilla_source(ISO_ROOT / CUTSCENE_HO_PAKS[1][1]).read_bytes()))
    cut_body_ske = g2t.parse_thaw_skeleton(next(e.payload for e in ho2_pak_orig.entries if e.name_key == K_CUT_BODY_SKE))
    cut_head_ske = g2t.parse_thaw_skeleton(next(e.payload for e in ho2_pak_orig.entries if e.name_key == K_CUT_HEAD_SKE))
    assert len(cut_body_ske.bones) == 52 and len(cut_head_ske.bones) == 39
    scale_cut, table_cut = g2t.compute_retarget_table(glb, cut_body_ske, target_height=67.25)
    verts_cut = g2t.transform_mesh_to_thaw_bind_pose(glb, table_cut, max_influences=3)
    print(f"  Retarget scales: ped(thps7_human)={scale_ped:.3f} u/m (71.4\") | cutscene(0xEBECFF9F)={scale_cut:.3f} u/m (67.25\")")

    # Templates
    tmpl_hd_skin = tf.parse_skin_xen(_vanilla_source(ISO_ROOT / "data/models/peds/ped_mindy/ped_mindy_xen.skin.xen").read_bytes())
    tmpl_sd_skin = tf.parse_skin_xen(_vanilla_source(ISO_ROOT / "data/models/peds/ped_mindy/ped_mindy.skin.xen").read_bytes())
    tmpl_mat_1pass = tmpl_hd_skin.materials[0]  # validated 1-pass diffuse, double_sided=1

    # 1. Body .tex.xen (724,992 B in-place swap of 0x9C5B309D; shared by Ped, Missions, & 9 Cutscenes!)
    ped_tex_orig = _vanilla_source(ISO_ROOT / "data/models/peds/ped_mindy/ped_mindy_xen.tex.xen").read_bytes()
    body_tex, body_tex_info = patch_tex_entry_in_place(glb_img, ped_tex_orig, TORSO_TEX_CSUM, flip_v=flip_v)
    (OUT_DIR / "ped_mindy.tex.xen").write_bytes(body_tex)
    print(f"  [OK] ped_mindy.tex.xen       : {len(body_tex):9,d} B (256x256 DXT5 3-mip in-place 0x9C5B309D)")

    # 2. Ped/Mission Body .skin.xen & Dummy Head .skin.xen
    body_skin, body_stats = build_single_mesh_skin_xen(
        verts_ped, glb.tri_indices, tmpl_mat_1pass, tmpl_hd_skin, tmpl_sd_skin,
        TORSO_MAT_CSUM, 0x37EA42D5, TORSO_TEX_CSUM, tf.qbkey_ns("ped_mindy_custom"), 52, 0x42, flip_v,
    )
    (OUT_DIR / "ped_mindy.skin.xen").write_bytes(body_skin)

    head_v, head_t = build_dummy_cube_geometry((0.0, 60.0, -2.0), bone_idx=30)
    head_skin, head_stats = build_single_mesh_skin_xen(
        head_v, head_t, tmpl_mat_1pass, tmpl_hd_skin, tmpl_sd_skin,
        VANILLA_HEAD_MAT_CSUM, VANILLA_HEAD_NAMED_CSUM, VANILLA_HEAD_TEX_CSUM,
        tf.qbkey_ns("ped_mindy_head_dummy"), 52, 0x42, flip_v,
    )
    (OUT_DIR / "ped_mindy_head.skin.xen").write_bytes(head_skin)

    # 3. IGC Head dummy .skin.xen (16-bone IGC_Mindy_Head.ske, bone[6])
    orig_igc_pak = tf.parse_pak(tf.lzss_decode(_vanilla_source(ISO_ROOT / IGC_PAK[1]).read_bytes()))
    igc_ske = g2t.parse_thaw_skeleton(next(e.payload for e in orig_igc_pak.entries if e.payload[:4] == b"\x00\x01\x00\x30"))
    van_igc_skin = tf.parse_skin_xen(next(e.payload for e in orig_igc_pak.entries if e.name_key == K_IGC_HEAD_SKIN))
    igc_v, igc_t = build_dummy_cube_geometry((0.0, 66.0, -2.0), bone_idx=IGC_HEAD_BONE_IDX)
    igc_head_skin, igc_head_stats = build_single_mesh_skin_xen(
        igc_v, igc_t, van_igc_skin.materials[0], van_igc_skin, tmpl_sd_skin,
        IGC_HEAD_MAT_CSUM, IGC_HEAD_NAMED_CSUM, IGC_HEAD_TEX_CSUM,
        tf.qbkey_ns("igc_mindy_head_dummy"), len(igc_ske.bones), 0x42, flip_v,
    )
    (OUT_DIR / "igc_mindy_head.skin.xen").write_bytes(igc_head_skin)

    van_igc_tex_raw = next(e.payload for e in orig_igc_pak.entries if e.name_key == 0x354D90A7)
    igc_tex, igc_tex_info = patch_tex_entry_in_place(glb_img, van_igc_tex_raw, TORSO_TEX_CSUM, flip_v=flip_v)
    (OUT_DIR / "igc_mindy.tex.xen").write_bytes(igc_tex)
    print(f"  [OK] igc_mindy.tex.xen       : {len(igc_tex):9,d} B (256x256 DXT5 in-place 0x9C5B309D)")

    # 4. Cutscene Body .skin.xen (retargeted to 0xEBECFF9F 67.25", mat=0x53B62B43 -> 0x9C5B309D)
    van_cut_body = tf.parse_skin_xen(next(e.payload for e in ho2_pak_orig.entries if e.name_key == K_CUT_BODY_SKIN))
    cut_body_skin, cut_body_stats = build_single_mesh_skin_xen(
        verts_cut, glb.tri_indices, tmpl_mat_1pass, van_cut_body, tmpl_sd_skin,
        CUT_BODY_MAT_CSUM, CUT_BODY_NAMED_CSUM, CUT_BODY_TEX_CSUM,
        tf.qbkey_ns("cut_mindy_body_custom"), 52, 0x42, flip_v,
    )
    (OUT_DIR / "cut_mindy_body.skin.xen").write_bytes(cut_body_skin)
    print(f"  [OK] cut_mindy_body.skin.xen : {len(cut_body_skin):9,d} B (retargeted 0xEBECFF9F 67.25\", mat=0x53B62B43)")

    # 5. Cutscene Head dummy .skin.xen (39-bone 0x80D735A3, bone[6], mat=0xF0DCDA47 -> 0x62C7CFB7)
    van_cut_head = tf.parse_skin_xen(next(e.payload for e in ho2_pak_orig.entries if e.name_key == K_CUT_HEAD_SKIN))
    cut_hv, cut_ht = build_dummy_cube_geometry((0.0, 62.5, -1.5), bone_idx=CUT_HEAD_BONE_IDX)
    cut_head_skin, cut_head_stats = build_single_mesh_skin_xen(
        cut_hv, cut_ht, tmpl_mat_1pass, van_cut_head, tmpl_sd_skin,
        CUT_HEAD_MAT_CSUM, CUT_HEAD_NAMED_CSUM, CUT_HEAD_TEX_CSUM,
        tf.qbkey_ns("cut_mindy_head_dummy"), len(cut_head_ske.bones), 0x42, flip_v,
    )
    (OUT_DIR / "cut_mindy_head.skin.xen").write_bytes(cut_head_skin)
    print(f"  [OK] cut_mindy_head.skin.xen : {len(cut_head_skin):9,d} B (bone=6/39 Bone_Head, mat=0xF0DCDA47 -> 0x62C7CFB7)")

    # 6. VP_7 Ped_Mindy_Full .skin.xen + .tex.xen (128x128 DXT5 2-mip in-place 0x09DFD741)
    vp7_pak_orig = tf.parse_pak(tf.lzss_decode(_vanilla_source(ISO_ROOT / CUTSCENE_REST_PAKS[-1][1]).read_bytes()))
    van_vp7_skin = tf.parse_skin_xen(next(e.payload for e in vp7_pak_orig.entries if e.name_key == K_FULL_SKIN))
    van_vp7_tex_raw = next(e.payload for e in vp7_pak_orig.entries if e.name_key == K_FULL_TEX)
    vp7_tex, vp7_tex_info = patch_tex_entry_in_place(glb_img, van_vp7_tex_raw, VP7_FULL_TEX_CSUM, flip_v=flip_v)
    (OUT_DIR / "vp7_mindy_full.tex.xen").write_bytes(vp7_tex)

    vp7_skin, vp7_skin_stats = build_single_mesh_skin_xen(
        verts_cut, glb.tri_indices, tmpl_mat_1pass, van_vp7_skin, tmpl_sd_skin,
        VP7_FULL_MAT_CSUM, VP7_FULL_NAMED_CSUM, VP7_FULL_TEX_CSUM,
        tf.qbkey_ns("vp7_mindy_full_custom"), 52, 0x42, flip_v,
    )
    (OUT_DIR / "vp7_mindy_full.skin.xen").write_bytes(vp7_skin)
    print(f"  [OK] vp7_mindy_full.skin/.tex: {len(vp7_skin):,d} B / {len(vp7_tex):,d} B (128x128 DXT5 2-mip 0x09DFD741)")

    # 7. Offline Preview
    preview_info = export_offline_preview(body_skin, body_tex, OUT_DIR / "preview_mindy.glb", OUT_DIR / "preview_mindy_tex.png", flip_v)

    # 8. Stage & Self-Audit ALL Retail PAKs (driven by targets.json when present!)
    compiled_by_name: Dict[str, bytes] = {
        "ped_mindy.skin.xen": body_skin,
        "ped_mindy.tex.xen": body_tex,
        "ped_mindy_head.skin.xen": head_skin,
        "igc_mindy_head.skin.xen": igc_head_skin,
        "igc_mindy.tex.xen": igc_tex,
        "cut_mindy_body.skin.xen": cut_body_skin,
        "cut_mindy_head.skin.xen": cut_head_skin,
        "vp7_mindy_full.skin.xen": vp7_skin,
        "vp7_mindy_full.tex.xen": vp7_tex,
    }
    all_pak_reports: Dict[str, dict] = {}

    if targets_cfg is not None:
        print(f"\n=== STAGING & SELF-AUDIT ({len(targets_cfg['paks'])} PAKs from {targets_path.name}) ===")
        for pt in targets_cfg["paks"]:
            lbl = pt["label"]
            rel = pt["iso_rel_path"]
            tockey = pt["toc_key_str"]
            grp = pt["group"]
            repl = {int(e["name_key"], 16): compiled_by_name[e["compiled_asset"]] for e in pt["entries"]}
            lbls = {int(e["name_key"], 16): e["logical_name"] for e in pt["entries"]}
            rep = stage_and_audit_pak(lbl, rel, tockey, repl, lbls, STAGING_DIR / Path(rel).name, grp)
            all_pak_reports[lbl] = rep
            print(f"  [AUDIT PASS] {lbl:22s} ({grp:13s}): {rep['replaced_count']} replaced, {rep['unchanged_entries_verified']} intact | comp {rep['old_comp_size']:,d}->{rep['new_comp_size']:,d}")
    else:
        print("\n=== STAGING & SELF-AUDIT (ALL 18 RETAIL MINDY PAKS — fallback table) ===")
        ped_repl = {K_PED_BODY_SKIN: body_skin, K_PED_BODY_TEX: body_tex, K_PED_HEAD_SKIN: head_skin}
        ped_lbls = {K_PED_BODY_SKIN: "ped_mindy.skin", K_PED_BODY_TEX: "ped_mindy.tex", K_PED_HEAD_SKIN: "ped_mindy_head.skin"}
        for lbl, rel, tockey in ZONE_PAKS:
            rep = stage_and_audit_pak(lbl, rel, tockey, ped_repl, ped_lbls, STAGING_DIR / Path(rel).name, "zone_ped")
            all_pak_reports[lbl] = rep
            print(f"  [AUDIT PASS] {lbl:22s} (zone_ped) : {rep['replaced_count']} replaced, {rep['unchanged_entries_verified']} intact | comp {rep['old_comp_size']:,d}->{rep['new_comp_size']:,d}")

        igc_rep = stage_and_audit_pak(
            IGC_PAK[0], IGC_PAK[1], IGC_PAK[2],
            {K_IGC_HEAD_SKIN: igc_head_skin}, {K_IGC_HEAD_SKIN: "igc_mindy_head.skin"},
            STAGING_DIR / "igc_mindy.pak.xen", "igc",
        )
        all_pak_reports[IGC_PAK[0]] = igc_rep
        print(f"  [AUDIT PASS] {IGC_PAK[0]:22s} (igc)      : 1 replaced, {igc_rep['unchanged_entries_verified']} intact | comp {igc_rep['old_comp_size']:,d}->{igc_rep['new_comp_size']:,d}")

        mis_repl = {K_MIS_BODY_SKIN: body_skin, K_MIS_BODY_TEX: body_tex, K_MIS_HEAD_SKIN: head_skin}
        mis_lbls = {K_MIS_BODY_SKIN: "ped_mindy_xen.skin", K_MIS_BODY_TEX: "ped_mindy_xen.tex", K_MIS_HEAD_SKIN: "ped_mindy_head_xen.skin"}
        for lbl, rel, tockey in MISSION_PAKS:
            rep = stage_and_audit_pak(lbl, rel, tockey, mis_repl, mis_lbls, STAGING_DIR / Path(rel).name, "mission")
            all_pak_reports[lbl] = rep
            print(f"  [AUDIT PASS] {lbl:22s} (mission)  : 3 replaced, {rep['unchanged_entries_verified']} intact | comp {rep['old_comp_size']:,d}->{rep['new_comp_size']:,d}")

        for group_cat, plist in (("cutscene_ho", CUTSCENE_HO_PAKS), ("cutscene_rest", CUTSCENE_REST_PAKS)):
            for lbl, rel, tockey, kind in plist:
                if kind == "standard":
                    repl = {K_CUT_BODY_SKIN: cut_body_skin, K_CUT_BODY_TEX: body_tex, K_CUT_HEAD_SKIN: cut_head_skin}
                    lbls = {K_CUT_BODY_SKIN: "Cut_Mindy_Body.skin", K_CUT_BODY_TEX: "Cut_Mindy_Body.tex", K_CUT_HEAD_SKIN: "Cut_Mindy_Head.skin"}
                elif kind == "sketch":
                    repl = {K_CUT_SKETCH_SKIN: cut_body_skin, K_CUT_SKETCH_TEX: body_tex, K_CUT_HEAD_SKIN: cut_head_skin}
                    lbls = {K_CUT_SKETCH_SKIN: "Cut_Mindy_Body_Sketch.skin", K_CUT_SKETCH_TEX: "Cut_Mindy_Body_Sketch.tex", K_CUT_HEAD_SKIN: "Cut_Mindy_Head.skin"}
                elif kind == "full":
                    repl = {K_FULL_SKIN: vp7_skin, K_FULL_TEX: vp7_tex}
                    lbls = {K_FULL_SKIN: "Ped_Mindy_Full.skin", K_FULL_TEX: "Ped_Mindy_Full.tex"}
                else:
                    raise ValueError(kind)
                rep = stage_and_audit_pak(lbl, rel, tockey, repl, lbls, STAGING_DIR / Path(rel).name, group_cat)
                all_pak_reports[lbl] = rep
                print(f"  [AUDIT PASS] {lbl:22s} ({group_cat:13s}): {rep['replaced_count']} replaced, {rep['unchanged_entries_verified']} intact | comp {rep['old_comp_size']:,d}->{rep['new_comp_size']:,d}")

    # Preserve existing injection_history
    manifest_path = OUT_DIR / "manifest.json"
    prev_hist = []
    if manifest_path.is_file():
        try:
            prev_hist = json.loads(manifest_path.read_text(encoding="utf-8")).get("injection_history", [])
        except Exception:
            prev_hist = []

    orig_toc = _vanilla_source(ISO_ROOT / "data/compress.toc.xen").read_bytes()
    manifest = {
        "phase": "6",
        "source_glb": str(Path(args.glb).resolve()),
        "retarget_scale_ped_u_per_m": round(scale_ped, 6),
        "retarget_scale_cutscene_u_per_m": round(scale_cut, 6),
        "flip_v": flip_v,
        "compiled_assets": {
            "ped_mindy.skin.xen": {"path": str(OUT_DIR / "ped_mindy.skin.xen"), "sha256": sha256_hex(body_skin), **body_stats},
            "ped_mindy.tex.xen": {"path": str(OUT_DIR / "ped_mindy.tex.xen"), "sha256": sha256_hex(body_tex), **body_tex_info},
            "ped_mindy_head.skin.xen": {"path": str(OUT_DIR / "ped_mindy_head.skin.xen"), "sha256": sha256_hex(head_skin), **head_stats},
            "igc_mindy_head.skin.xen": {"path": str(OUT_DIR / "igc_mindy_head.skin.xen"), "sha256": sha256_hex(igc_head_skin), **igc_head_stats},
            "igc_mindy.tex.xen": {"path": str(OUT_DIR / "igc_mindy.tex.xen"), "sha256": sha256_hex(igc_tex), **igc_tex_info},
            "cut_mindy_body.skin.xen": {"path": str(OUT_DIR / "cut_mindy_body.skin.xen"), "sha256": sha256_hex(cut_body_skin), **cut_body_stats},
            "cut_mindy_head.skin.xen": {"path": str(OUT_DIR / "cut_mindy_head.skin.xen"), "sha256": sha256_hex(cut_head_skin), **cut_head_stats},
            "vp7_mindy_full.skin.xen": {"path": str(OUT_DIR / "vp7_mindy_full.skin.xen"), "sha256": sha256_hex(vp7_skin), **vp7_skin_stats},
            "vp7_mindy_full.tex.xen": {"path": str(OUT_DIR / "vp7_mindy_full.tex.xen"), "sha256": sha256_hex(vp7_tex), **vp7_tex_info},
        },
        "offline_preview": preview_info,
        "paks": all_pak_reports,
        "compress_toc_orig_sha256": sha256_hex(orig_toc),
        "injection_history": prev_hist,
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"\n  [OK] Staged all 18 PAKs & wrote {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
