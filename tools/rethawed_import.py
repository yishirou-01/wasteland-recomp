#!/usr/bin/env python3
"""
tools/rethawed_import.py

Imports reTHAWed / THAW PC skater mods (folder or .zip containing
skater.ini + *.skin.wpc + *.tex.wpc) directly into Wasteland Recomp's
native 64-bit Vulkan GPU-skinned character format (HPM4 + PNG textures +
preview.glb + mods/npcs/manifest.json).

Because .skin.wpc meshes are already rigged to the canonical 52-bone THAW
skeleton (thps7_human.ske, bone_index = raw_u8 // 3) in THAW inches, no
external retargeting or Blender pass is required — rigging and animations
transfer 1:1 with zero distortion.
"""

from __future__ import annotations

import argparse
import configparser
import io
import json
import math
import os
import struct
import sys
import tempfile
import zipfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
if str(TOOLS_DIR / "mod_studio") not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR / "mod_studio"))

import glb_to_hpmesh as g2h


def _decode_dxt_to_image(raw: bytes, w: int, h: int, dxt: int, bpp: int) -> Image.Image:
    if dxt in (1, 2, 3, 5):
        fourcc = {1: b"DXT1", 2: b"DXT3", 3: b"DXT3", 5: b"DXT5"}[dxt]
        dds_hdr = struct.pack(
            "<4s7I44s2I4s5I5I",
            b"DDS ",
            124,
            0x00081007,
            h,
            w,
            len(raw),
            0,
            1,
            b"\x00" * 44,
            32,
            0x4,
            fourcc,
            0,
            0,
            0,
            0,
            0,
            0x1000,
            0,
            0,
            0,
            0,
        )
        im = Image.open(io.BytesIO(dds_hdr + raw))
        im.load()
        return im.convert("RGBA")
    if bpp == 32 and len(raw) >= w * h * 4:
        return Image.frombytes("RGBA", (w, h), raw[: w * h * 4], "raw", "BGRA")
    if bpp == 24 and len(raw) >= w * h * 3:
        return Image.frombytes("RGB", (w, h), raw[: w * h * 3], "raw", "BGR").convert("RGBA")
    return Image.new("RGBA", (max(1, w), max(1, h)), (200, 200, 200, 255))


def parse_tex_wpc(data: bytes) -> Dict[int, Image.Image]:
    """Parse a THAW PC .tex.wpc archive -> {texture_crc: PIL.Image (RGBA)}."""
    if len(data) < 8:
        raise ValueError("Empty or truncated .tex.wpc")
    magic, version, count = struct.unpack_from("<IHH", data, 0)
    if magic != 0xABADD00D:
        raise ValueError(f"Invalid .tex.wpc magic: 0x{magic:08X}")
    textures: Dict[int, Image.Image] = {}
    off = 8
    for _ in range(count):
        if off + 24 > len(data):
            break
        e_magic, _e_ver, _e_unk, crc, w, h, _rw, _rh, mips, bpp, dxt, pal_sz = struct.unpack_from(
            "<IHHIHHHHBBBB", data, off
        )
        if e_magic != 0xABADD00D:
            # Try scanning forward up to 64 bytes for next 0xABADD00D header
            nxt = data.find(b"\x0d\xd0\xad\xab", off)
            if nxt < 0:
                break
            off = nxt
            e_magic, _e_ver, _e_unk, crc, w, h, _rw, _rh, mips, bpp, dxt, pal_sz = struct.unpack_from(
                "<IHHIHHHHBBBB", data, off
            )
        off += 24
        if pal_sz > 0:
            off += pal_sz * 4
        mip0_bytes = b""
        for m in range(max(1, mips)):
            if dxt in (1, 2, 3, 5):
                if off + 4 > len(data):
                    break
                msz = struct.unpack_from("<I", data, off)[0]
                off += 4
                chunk = data[off : off + msz]
                off += msz
            else:
                mw = max(1, w >> m)
                mh = max(1, h >> m)
                msz = mw * mh * max(1, bpp // 8)
                chunk = data[off : off + msz]
                off += msz
            if m == 0:
                mip0_bytes = chunk
        if mip0_bytes and w > 0 and h > 0:
            textures[crc] = _decode_dxt_to_image(mip0_bytes, w, h, dxt, bpp)
    return textures


def _unpack_dec3n_signed(val: int) -> Tuple[float, float, float]:
    """Unpack THAW PC 11-11-10 signed packed normal."""
    x = val & 0x7FF
    if x >= 1024:
        x -= 2048
    y = (val >> 11) & 0x7FF
    if y >= 1024:
        y -= 2048
    z = (val >> 22) & 0x3FF
    if z >= 512:
        z -= 1024
    nx, ny, nz = x / 1023.0, y / 1023.0, z / 511.0
    ln = math.sqrt(nx * nx + ny * ny + nz * nz)
    if ln > 1e-6:
        return (nx / ln, ny / ln, nz / ln)
    return (0.0, 1.0, 0.0)


def _unpack_weights_11_11_10(pw: int) -> Tuple[float, float, float]:
    w0 = (pw & 0x7FF) / 1023.0
    w1 = ((pw >> 11) & 0x7FF) / 1023.0
    w2 = ((pw >> 22) & 0x3FF) / 511.0
    s = w0 + w1 + w2
    if s > 1e-6:
        return (w0 / s, w1 / s, w2 / s)
    return (1.0, 0.0, 0.0)


def _strip_to_trilist(indices: List[int]) -> List[int]:
    tris: List[int] = []
    for i in range(len(indices) - 2):
        a, b, c = indices[i], indices[i + 1], indices[i + 2]
        if a == b or b == c or a == c:
            continue
        if (i & 1) == 0:
            tris.extend((a, b, c))
        else:
            tris.extend((a, c, b))
    return tris


def parse_skin_wpc(data: bytes) -> Tuple[Dict[int, int], List[Dict[str, Any]]]:
    """
    Parse a THAW PC .skin.wpc file.
    Returns:
      mat_to_tex: {material_crc: diffuse_texture_crc}
      meshes: list of dicts with pos, nrm, uv, col, bones, weights, indices, mat_crc
    """
    if len(data) < 0x40:
        raise ValueError("Truncated .skin.wpc")

    # Locate 0xBABEFACE scene marker
    mat_sec_size = struct.unpack_from("<I", data, 0x24)[0]
    scene_magic_off = 0x20 + mat_sec_size
    if scene_magic_off + 4 > len(data) or struct.unpack_from("<I", data, scene_magic_off)[0] != 0xBABEFACE:
        found = data.find(b"\xCE\xFA\xBE\xBA", 0x20)
        if found < 0:
            raise ValueError("Could not find 0xBABEFACE scene header in .skin.wpc")
        scene_magic_off = found

    # Parse materials table (between 0x30 and scene_magic_off)
    num_mats = struct.unpack_from("<H", data, 0x22)[0]
    mat_start = 0x20 + struct.unpack_from("<I", data, 0x28)[0]
    mat_to_tex: Dict[int, int] = {}
    if num_mats > 0 and mat_start < scene_magic_off:
        # Walk materials; standard THAW PC material with 1 pass is 0x120 bytes,
        # multi-pass adds 0x80 per extra pass (pass_count at +0x08).
        moff = mat_start
        for _ in range(num_mats):
            if moff + 0x48 > scene_magic_off:
                break
            mat_crc = struct.unpack_from("<I", data, moff)[0]
            pass_count = struct.unpack_from("<I", data, moff + 0x08)[0]
            tex_crc = struct.unpack_from("<I", data, moff + 0x40)[0]
            mat_to_tex[mat_crc] = tex_crc
            step = 0xA0 + max(1, min(pass_count, 8)) * 0x80
            moff += step

    scene_base = scene_magic_off + 4
    # In THAW PC CScene: at scene_base + 0x8C is mesh_count, +0xA0 is smesh_table_rel
    num_meshes = struct.unpack_from("<I", data, scene_base + 0x8C)[0]
    smesh_rel = struct.unpack_from("<I", data, scene_base + 0xA0)[0]
    smesh_base = scene_base + smesh_rel

    meshes: List[Dict[str, Any]] = []
    for mi in range(num_meshes):
        moff = smesh_base + mi * 0xE0
        if moff + 0xE0 > len(data):
            break
        mat_crc = struct.unpack_from("<I", data, moff + 0x20)[0]
        stride = data[moff + 0x24]
        flags = struct.unpack_from("<I", data, moff + 0x28)[0]
        vcnt = struct.unpack_from("<H", data, moff + 0x32)[0]
        icnt = struct.unpack_from("<I", data, moff + 0x34)[0]
        prim_type = struct.unpack_from("<I", data, moff + 0x64)[0]
        ib_rel = struct.unpack_from("<I", data, moff + 0x68)[0]
        vb_rel = struct.unpack_from("<I", data, moff + 0x88)[0]
        if vcnt == 0 or icnt < 3 or stride < 12:
            continue

        # Locate vertex buffer data (find exact byte_size == vcnt * stride after vb_rel)
        vb_hdr = scene_base + vb_rel
        expected_vb = vcnt * stride
        vb_data_off = -1
        for probe in range(0, 64, 4):
            if vb_hdr + probe + 4 <= len(data) and struct.unpack_from("<I", data, vb_hdr + probe)[0] == expected_vb:
                vb_data_off = vb_hdr + probe + 4
                break
        if vb_data_off < 0 or vb_data_off + expected_vb > len(data):
            raise ValueError(f"Mesh {mi}: could not locate vertex buffer (expected {expected_vb} bytes)")

        # Locate index buffer data (find exact byte_size == icnt * 2 after ib_rel)
        ib_hdr = scene_base + ib_rel
        expected_ib = icnt * 2
        ib_data_off = -1
        for probe in range(0, 64, 4):
            if ib_hdr + probe + 4 <= len(data) and struct.unpack_from("<I", data, ib_hdr + probe)[0] == expected_ib:
                ib_data_off = ib_hdr + probe + 4
                break
        if ib_data_off < 0 or ib_data_off + expected_ib > len(data):
            raise ValueError(f"Mesh {mi}: could not locate index buffer (expected {expected_ib} bytes)")

        raw_indices = list(struct.unpack_from(f"<{icnt}H", data, ib_data_off))
        if prim_type == 5:
            tri_indices = _strip_to_trilist(raw_indices)
        else:
            tri_indices = [idx for idx in raw_indices]
            if len(tri_indices) % 3 != 0:
                tri_indices = tri_indices[: (len(tri_indices) // 3) * 3]

        # Determine vertex attribute offsets inside `stride`
        # Standard THAW PC skinned vertex (40 bytes):
        #   0: pos (12B), 12: weights (4B, 11-11-10), 16: bones (8B, 4x uint16 = bone_idx * 3),
        #   24: normal (4B), 28: color (4B), 32: uv0 (8B)
        # Some meshes have 2 UV sets (stride 48) or no vertex color (stride 36) or unskinned.
        has_weights = (flags & 0x10) != 0
        pos_list: List[Tuple[float, float, float]] = []
        nrm_list: List[Tuple[float, float, float]] = []
        uv_list: List[Tuple[float, float]] = []
        col_list: List[Tuple[int, int, int, int]] = []
        inf_list: List[List[Tuple[int, float]]] = []

        for vi in range(vcnt):
            vo = vb_data_off + vi * stride
            x, y, z = struct.unpack_from("<3f", data, vo)
            pos_list.append((x, y, z))

            cur = vo + 12
            if has_weights and stride >= 24:
                pw = struct.unpack_from("<I", data, cur)[0]
                b0, b1, b2, b3 = struct.unpack_from("<4H", data, cur + 4)
                w0, w1, w2 = _unpack_weights_11_11_10(pw)
                w3 = max(0.0, 1.0 - (w0 + w1 + w2))
                infs: List[Tuple[int, float]] = []
                for b_raw, wf in ((b0, w0), (b1, w1), (b2, w2), (b3, w3)):
                    if wf > 1e-4:
                        bi = min(51, max(0, b_raw // 3))
                        infs.append((bi, wf))
                if not infs:
                    infs.append((1, 1.0))
                inf_list.append(infs)
                cur += 12  # 4B weights + 4B bones + 4B pad
            else:
                inf_list.append([(1, 1.0)])

            # Normal (4B DEC3N) if present
            if cur + 4 <= vo + stride - 8:
                n_raw = struct.unpack_from("<I", data, cur)[0]
                nrm_list.append(_unpack_dec3n_signed(n_raw))
                cur += 4
            else:
                nrm_list.append((0.0, 1.0, 0.0))

            # Color (4B BGRA, THAW PC 0x80 == 1.0 neutral)
            if cur + 4 <= vo + stride - 8:
                cb, cg, cr, ca = struct.unpack_from("<4B", data, cur)
                col_list.append((
                    min(255, cr * 2),
                    min(255, cg * 2),
                    min(255, cb * 2),
                    min(255, ca * 2) if ca <= 128 else 255,
                ))
                cur += 4
            else:
                col_list.append((255, 255, 255, 255))

            # First UV pair
            if cur + 8 <= vo + stride:
                u, v = struct.unpack_from("<2f", data, cur)
            else:
                u, v = 0.0, 0.0
            uv_list.append((u, v))

        # Check triangle winding against vertex normals (flip if inverted)
        dot_acc = 0.0
        sample_tris = min(len(tri_indices) // 3, 250)
        for ti in range(sample_tris):
            i0, i1, i2 = tri_indices[ti * 3], tri_indices[ti * 3 + 1], tri_indices[ti * 3 + 2]
            p0, p1, p2 = pos_list[i0], pos_list[i1], pos_list[i2]
            e1 = (p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2])
            e2 = (p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2])
            fn = (
                e1[1] * e2[2] - e1[2] * e2[1],
                e1[2] * e2[0] - e1[0] * e2[2],
                e1[0] * e2[1] - e1[1] * e2[0],
            )
            vn = nrm_list[i0]
            dot_acc += fn[0] * vn[0] + fn[1] * vn[1] + fn[2] * vn[2]
        if dot_acc < 0.0:
            for ti in range(0, len(tri_indices), 3):
                tri_indices[ti + 1], tri_indices[ti + 2] = tri_indices[ti + 2], tri_indices[ti + 1]

        meshes.append({
            "mat_crc": mat_crc,
            "pos": pos_list,
            "nrm": nrm_list,
            "uv": uv_list,
            "col": col_list,
            "inf": inf_list,
            "indices": tri_indices,
        })

    return mat_to_tex, meshes


def write_preview_glb(
    out_glb: Path,
    meshes: List[Dict[str, Any]],
    tex_png_bytes: List[bytes],
    submesh_tex_indices: List[int],
) -> None:
    """Write a lightweight, self-contained glTF 2.0 .glb for Mod Studio's Three.js viewer."""
    bin_blob = bytearray()
    buffer_views: List[Dict[str, Any]] = []
    accessors: List[Dict[str, Any]] = []
    images: List[Dict[str, Any]] = []
    textures: List[Dict[str, Any]] = []
    materials: List[Dict[str, Any]] = []
    primitives: List[Dict[str, Any]] = []

    def add_view(raw: bytes, target: Optional[int] = None) -> int:
        while len(bin_blob) % 4 != 0:
            bin_blob.append(0)
        offset = len(bin_blob)
        bin_blob.extend(raw)
        bv: Dict[str, Any] = {"buffer": 0, "byteOffset": offset, "byteLength": len(raw)}
        if target is not None:
            bv["target"] = target
        idx = len(buffer_views)
        buffer_views.append(bv)
        return idx

    for ti, png_data in enumerate(tex_png_bytes):
        bv_idx = add_view(png_data)
        images.append({"bufferView": bv_idx, "mimeType": "image/png"})
        textures.append({"source": ti})
        materials.append({
            "name": f"mat_{ti}",
            "pbrMetallicRoughness": {
                "baseColorTexture": {"index": ti},
                "metallicFactor": 0.0,
                "roughnessFactor": 0.75,
            },
            "doubleSided": True,
        })

    if not materials:
        materials.append({
            "name": "default",
            "pbrMetallicRoughness": {"metallicFactor": 0.0, "roughnessFactor": 0.75},
            "doubleSided": True,
        })

    # Convert THAW inches -> meters (0.0254) for Three.js viewer scale
    IN_TO_M = 0.0254
    for mi, m in enumerate(meshes):
        vcnt = len(m["pos"])
        icnt = len(m["indices"])
        if vcnt == 0 or icnt < 3:
            continue
        pos_m = [(p[0] * IN_TO_M, p[1] * IN_TO_M, p[2] * IN_TO_M) for p in m["pos"]]
        pmin = [min(p[k] for p in pos_m) for k in range(3)]
        pmax = [max(p[k] for p in pos_m) for k in range(3)]

        pos_raw = b"".join(struct.pack("<3f", *p) for p in pos_m)
        nrm_raw = b"".join(struct.pack("<3f", *n) for n in m["nrm"])
        uv_raw = b"".join(struct.pack("<2f", u, v) for (u, v) in m["uv"])
        idx_raw = struct.pack(f"<{icnt}I", *m["indices"])

        bv_pos = add_view(pos_raw, 34962)
        bv_nrm = add_view(nrm_raw, 34962)
        bv_uv = add_view(uv_raw, 34962)
        bv_idx = add_view(idx_raw, 34963)

        acc_pos = len(accessors)
        accessors.append({
            "bufferView": bv_pos, "componentType": 5126, "count": vcnt,
            "type": "VEC3", "min": pmin, "max": pmax,
        })
        acc_nrm = len(accessors)
        accessors.append({
            "bufferView": bv_nrm, "componentType": 5126, "count": vcnt, "type": "VEC3",
        })
        acc_uv = len(accessors)
        accessors.append({
            "bufferView": bv_uv, "componentType": 5126, "count": vcnt, "type": "VEC2",
        })
        acc_idx = len(accessors)
        accessors.append({
            "bufferView": bv_idx, "componentType": 5125, "count": icnt, "type": "SCALAR",
        })

        mat_idx = submesh_tex_indices[mi] if mi < len(submesh_tex_indices) else 0
        primitives.append({
            "attributes": {"POSITION": acc_pos, "NORMAL": acc_nrm, "TEXCOORD_0": acc_uv},
            "indices": acc_idx,
            "material": min(mat_idx, len(materials) - 1),
        })

    while len(bin_blob) % 4 != 0:
        bin_blob.append(0)

    gltf: Dict[str, Any] = {
        "asset": {"version": "2.0", "generator": "Wasteland Recomp reTHAWed Importer"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": "reTHAWed_Skater"}],
        "meshes": [{"name": "reTHAWed_Skater", "primitives": primitives}],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(bin_blob)}],
    }
    if images:
        gltf["images"] = images
        gltf["textures"] = textures

    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_blob)
    with open(out_glb, "wb") as f:
        f.write(struct.pack("<3I", 0x46546C67, 2, total_len))
        f.write(struct.pack("<2I", len(json_bytes), 0x4E4F534A))
        f.write(json_bytes)
        f.write(struct.pack("<2I", len(bin_blob), 0x004E4942))
        f.write(bin_blob)


def import_rethawed_skater(
    source_path: Path,
    npc_id: str,
    mods_root: Path,
    target_skins: List[str],
    hide_skins: List[str],
    keep_skins: Optional[List[str]] = None,
    hide_global: bool = False,
    hide_other_parts: bool = False,
) -> Dict[str, Any]:
    """Import a reTHAWed skater folder or .zip into mods/npcs/<npc_id>/."""
    tmp_dir: Optional[tempfile.TemporaryDirectory] = None
    try:
        if source_path.is_file() and source_path.suffix.lower() == ".zip":
            tmp_dir = tempfile.TemporaryDirectory(prefix="rethawed_import_")
            with zipfile.ZipFile(source_path, "r") as zf:
                zf.extractall(tmp_dir.name)
            work_dir = Path(tmp_dir.name)
        elif source_path.is_dir():
            work_dir = source_path
        else:
            raise ValueError(f"Expected a reTHAWed skater folder or .zip: {source_path}")

        # Find .skin.wpc, .tex.wpc, and optional skater.ini
        skin_files = sorted(work_dir.rglob("*.skin.wpc"))
        tex_files = sorted(work_dir.rglob("*.tex.wpc"))
        ini_files = sorted(work_dir.rglob("skater.ini"))
        if not skin_files:
            raise ValueError("No .skin.wpc file found in reTHAWed skater package")

        skater_name = source_path.stem
        skater_author = ""
        if ini_files:
            cp = configparser.ConfigParser()
            cp.read_string(ini_files[0].read_text(encoding="utf-8", errors="ignore"))
            skater_name = cp.get("ModInfo", "Name", fallback=skater_name)
            skater_author = cp.get("ModInfo", "Author", fallback="")

        skin_path = skin_files[0]
        tex_path = tex_files[0] if tex_files else None

        textures_by_crc: Dict[int, Image.Image] = {}
        if tex_path and tex_path.is_file():
            textures_by_crc = parse_tex_wpc(tex_path.read_bytes())

        mat_to_tex, meshes = parse_skin_wpc(skin_path.read_bytes())
        if not meshes:
            raise ValueError(f"No valid meshes decoded from {skin_path.name}")

        npc_dir = mods_root / npc_id
        npc_dir.mkdir(parents=True, exist_ok=True)

        # Save textures as full-res PNGs (native 64-bit Vulkan renderer)
        crc_to_tex_idx: Dict[int, int] = {}
        tex_rel_paths: List[str] = []
        tex_png_bytes: List[bytes] = []

        def ensure_tex_idx(tex_crc: int) -> int:
            if tex_crc in crc_to_tex_idx:
                return crc_to_tex_idx[tex_crc]
            img = textures_by_crc.get(tex_crc)
            if img is None:
                if textures_by_crc:
                    # Fallback to first texture if CRC doesn't match
                    img = next(iter(textures_by_crc.values()))
                else:
                    img = Image.new("RGBA", (64, 64), (200, 200, 200, 255))
            idx = len(tex_rel_paths)
            fname = f"tex_{idx}.png"
            buf = io.BytesIO()
            img.save(buf, format="PNG")
            raw_png = buf.getvalue()
            (npc_dir / fname).write_bytes(raw_png)
            tex_rel_paths.append(f"{npc_id}/{fname}")
            tex_png_bytes.append(raw_png)
            crc_to_tex_idx[tex_crc] = idx
            return idx

        # Build HPM4 submeshes
        stride1 = 12
        processed_submeshes: List[Dict[str, Any]] = []
        submesh_tex_indices: List[int] = []
        total_verts = 0
        total_tris = 0

        for m in meshes:
            c_pos = m["pos"]
            c_nrm = m["nrm"]
            c_uv = m["uv"]
            c_col = m["col"]
            c_inf = m["inf"]
            c_tri = m["indices"]
            n_v = len(c_pos)
            if n_v == 0 or len(c_tri) < 3:
                continue

            tex_crc = mat_to_tex.get(m["mat_crc"], 0)
            tex_idx = ensure_tex_idx(tex_crc)

            tan_thaw = g2h.compute_thaw_tangents(c_pos, c_nrm, c_uv, c_tri)
            xs = [p[0] for p in c_pos]
            ys = [p[1] for p in c_pos]
            zs = [p[2] for p in c_pos]
            mcx = 0.5 * (min(xs) + max(xs))
            mcy = 0.5 * (min(ys) + max(ys))
            mcz = 0.5 * (min(zs) + max(zs))
            mrad = max(
                math.sqrt((p[0] - mcx) ** 2 + (p[1] - mcy) ** 2 + (p[2] - mcz) ** 2) for p in c_pos
            )

            p_uvs = bytearray()
            p_verts = []
            for vi in range(n_v):
                u_val, v_val = c_uv[vi]
                p_uvs += struct.pack("<4B", *c_col[vi])
                p_uvs += struct.pack(">2f", u_val, v_val)

                bones = [0, 0, 0, 0]
                weights_u16 = [0, 0, 0, 0]
                w_acc = 0
                for idx, (tb_idx, wf) in enumerate(c_inf[vi][:4]):
                    bones[idx] = tb_idx
                    rw = int(round(wf * 65535.0))
                    weights_u16[idx] = rw
                    w_acc += rw
                if c_inf[vi] and w_acc != 65535:
                    weights_u16[0] = max(0, weights_u16[0] + (65535 - w_acc))

                nx, ny, nz = c_nrm[vi]
                tx, ty, tz = tan_thaw[vi]
                p_verts.append((
                    c_pos[vi], (nx, ny, nz), (tx, ty, tz),
                    tuple(bones), tuple(weights_u16),
                    g2h.pack_dec3n(nx, ny, nz), g2h.pack_dec3n(tx, ty, tz),
                ))

            processed_submeshes.append({
                "vcnt": n_v,
                "fcnt": len(c_tri),
                "stride1": stride1,
                "sphere": (mcx, mcy, mcz, mrad),
                "indices": c_tri,
                "uv_bytes": bytes(p_uvs),
                "verts": p_verts,
            })
            submesh_tex_indices.append(tex_idx)
            total_verts += n_v
            total_tris += len(c_tri) // 3

        hpmesh_name = f"{npc_id}.hpmesh"
        hpmesh_path = npc_dir / hpmesh_name
        with open(hpmesh_path, "wb") as f:
            f.write(b"HPM4")
            f.write(struct.pack("<I", len(processed_submeshes)))
            for sm in processed_submeshes:
                mcx, mcy, mcz, mrad = sm["sphere"]
                f.write(struct.pack("<4fI", mcx, mcy, mcz, mrad, 0x00000042))
                f.write(struct.pack("<7I", 4, 0, 0, sm["vcnt"], sm["fcnt"], 20, sm["stride1"]))
                f.write(struct.pack(f"<{len(sm['indices'])}I", *sm["indices"]))
                f.write(sm["uv_bytes"])
                for pos, nrm, tan, bones, weights_u16, rn, rt in sm["verts"]:
                    f.write(struct.pack("<3f3f3f4B4H2I", *pos, *nrm, *tan, *bones, *weights_u16, rn, rt))

        # Write preview.glb for Mod Studio's Three.js 3D viewport
        write_preview_glb(npc_dir / "preview.glb", meshes, tex_png_bytes, submesh_tex_indices)

        # Update mods/npcs/manifest.json
        manifest_path = mods_root / "manifest.json"
        if manifest_path.is_file():
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        else:
            manifest = {"schema_version": 1, "npcs": []}

        new_entry = {
            "id": npc_id,
            "target_skins": target_skins,
            "hide_skins": hide_skins,
            "keep_skins": list(keep_skins or []),
            "hide_global": hide_global,
            "hide_other_parts": hide_other_parts,
            "mesh": f"{npc_id}/{hpmesh_name}",
            "textures": tex_rel_paths,
            "submesh_textures": submesh_tex_indices,
            "source_format": "rethawed_wpc",
            "source_name": skater_name,
        }
        npcs = [e for e in manifest.get("npcs", []) if e.get("id") != npc_id]
        npcs.append(new_entry)
        manifest["npcs"] = npcs
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

        return {
            "npc_id": npc_id,
            "name": skater_name,
            "author": skater_author,
            "submeshes": len(processed_submeshes),
            "total_verts": total_verts,
            "total_tris": total_tris,
            "textures": tex_rel_paths,
            "hpmesh": str(hpmesh_path),
            "preview_glb": str(npc_dir / "preview.glb"),
            "manifest": str(manifest_path),
        }
    finally:
        if tmp_dir is not None:
            tmp_dir.cleanup()


def main() -> int:
    ap = argparse.ArgumentParser(description="Import a reTHAWed skater (.skin.wpc + .tex.wpc) into Wasteland Recomp")
    ap.add_argument("--src", required=True, help="Path to reTHAWed skater folder or .zip")
    ap.add_argument("--id", required=True, help="Target NPC/Skater catalog ID (e.g. skater_pro__pro_hawk, mindy, ...)")
    ap.add_argument("--mods-root", default="mods/npcs", help="Path to mods/npcs directory")
    ap.add_argument("--preset", default=None, help="Optional npc_convert.py preset name")
    ap.add_argument("--target-skin", action="append", default=[], help="Target skin checksum or stem (repeatable)")
    ap.add_argument("--hide-skin", action="append", default=[], help="Hide skin checksum or stem (repeatable)")
    ap.add_argument("--keep-skin", action="append", default=[], help="Keep skin checksum or stem (repeatable)")
    ap.add_argument("--hide-global", action="store_true")
    ap.add_argument("--hide-other-parts", action="store_true")
    args = ap.parse_args()

    target_skins = list(args.target_skin)
    hide_skins = list(args.hide_skin)
    keep_skins = list(args.keep_skin)
    hide_global = args.hide_global
    hide_other_parts = args.hide_other_parts

    if args.preset:
        import npc_convert as nc
        p = nc.NPC_PRESETS[args.preset]
        if not target_skins:
            target_skins = list(p["target_skins"])
        if not hide_skins:
            hide_skins = list(p["hide_skins"])
        if not keep_skins:
            keep_skins = list(p.get("keep_skins", []))
        hide_global = hide_global or bool(p.get("hide_global", False))
        hide_other_parts = hide_other_parts or bool(p.get("hide_other_parts", False))

    if not target_skins:
        import vanilla_extractor as ve
        item = ve.find_catalog_item(args.id)
        preview = ve.extract_vanilla_npc_preview(args.id)
        if item and item.get("skin_rel"):
            rel_bs = str(item["skin_rel"]).replace("/", "\\")
            rel_no_xen = rel_bs[:-4] if rel_bs.lower().endswith(".xen") else rel_bs
            # THAW CScene::Load hashes "models\<rel_no_xen>" (e.g. models\skater_pro\skater_hawk.skin)
            for cand in (
                f"models\\{rel_no_xen}",
                f"models\\{rel_bs}",
                rel_no_xen,
                Path(rel_no_xen).name,
            ):
                if cand not in target_skins:
                    target_skins.append(cand)
        if preview and preview.get("skin_checksum"):
            if preview["skin_checksum"] not in target_skins:
                target_skins.append(preview["skin_checksum"])
        if target_skins:
            # Full-body reTHAWed skater replaces all body/head parts of the target
            # character while keeping their skateboard deck/trucks visible.
            hide_other_parts = True
            for board_tok in (
                "0xf3eb3f5d",
                "models\\skater_male\\board_default_xen.skin.xen",
                "models\\skater_male\\board_default_xen.skin",
                "models\\skater_male\\board_default.skin.xen",
                "models\\skater_male\\board_default.skin",
                "models\\skater_shared\\board_default.skin.xen",
                "models\\skater_shared\\board_default.skin",
                "board_default_xen.skin.xen",
                "board_default_xen.skin",
                "board_default.skin.xen",
                "board_default.skin",
                "models\\peds\\ped_skateboards\\ped_skateboard_01.skin.xen",
                "models\\peds\\ped_skateboards\\ped_skateboard_02.skin.xen",
                "models\\peds\\ped_skateboards\\ped_skateboard_03.skin.xen",
                "models\\peds\\ped_skateboards\\ped_skateboard_04.skin.xen",
                "models\\peds\\ped_skateboards\\ped_skateboard_01.skin",
                "models\\peds\\ped_skateboards\\ped_skateboard_02.skin",
                "models\\peds\\ped_skateboards\\ped_skateboard_03.skin",
                "models\\peds\\ped_skateboards\\ped_skateboard_04.skin",
            ):
                if board_tok not in keep_skins:
                    keep_skins.append(board_tok)

    if not target_skins:
        raise SystemExit("Could not resolve target_skins; specify --preset or --target-skin")

    res = import_rethawed_skater(
        source_path=Path(args.src),
        npc_id=args.id,
        mods_root=Path(args.mods_root),
        target_skins=target_skins,
        hide_skins=hide_skins,
        keep_skins=keep_skins,
        hide_global=hide_global,
        hide_other_parts=hide_other_parts,
    )
    print(json.dumps(res, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
