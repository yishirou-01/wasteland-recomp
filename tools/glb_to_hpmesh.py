#!/usr/bin/env python3
"""
tools/glb_to_hpmesh.py
Converts glTF 2.0 .glb models to .hpmesh (HPM2) format for Step 2c / Phase 2D.
Uses canonical 52-bone mapping from thaw_bones.py (exact & normalized, strict, no defaults).
Supports both multi-primitive GLBs (1:1 submesh match) and single-primitive GLBs (Submesh 0 injected, rest cancelled).
"""

import sys
import os
import struct
import math
import json
from typing import List, Tuple, Dict, Any

sys.path.append(os.path.dirname(os.path.abspath(__file__)))
import thaw_bones as tb


def pack_dec3n(x: float, y: float, z: float) -> int:
    def q10(v: float) -> int:
        c = max(-1.0, min(1.0, v))
        iv = int(round(c * 511.0))
        iv = max(-511, min(511, iv))
        return iv & 0x3FF
    return q10(x) | (q10(y) << 10) | (q10(z) << 20)


def read_gltf_accessor(gltf: dict, bin_data: bytes, acc_idx: int) -> List[tuple]:
    acc = gltf["accessors"][acc_idx]
    bv = gltf["bufferViews"][acc["bufferView"]]
    off = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    cnt = acc["count"]
    ctype = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}[acc["componentType"]]
    ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[acc["type"]]
    fmt = f"<{ncomp}{ctype}"
    stride = bv.get("byteStride", struct.calcsize(fmt))
    return [struct.unpack_from(fmt, bin_data, off + i * stride) for i in range(cnt)]


def parse_glb(glb_path: str):
    with open(glb_path, "rb") as f:
        data = f.read()
    magic, version, length = struct.unpack_from("<4sII", data, 0)
    if magic != b"glTF" or version != 2:
        raise ValueError(f"Invalid GLB: magic={magic!r}, version={version}")
    json_len, json_type = struct.unpack_from("<II", data, 12)
    gltf = json.loads(data[20:20 + json_len].decode("utf-8"))
    bin_off = 20 + json_len
    bin_len, bin_type = struct.unpack_from("<II", data, bin_off)
    bin_data = data[bin_off + 8: bin_off + 8 + bin_len]
    return gltf, bin_data


def compute_thaw_tangents(positions: List[Tuple[float, float, float]],
                          normals: List[Tuple[float, float, float]],
                          uvs: List[Tuple[float, float]],
                          tri_indices: List[int]) -> List[Tuple[float, float, float]]:
    """
    Lengyel tangent-space dP/dV computation matching THAW Xbox 360 exporter convention
    (UV-area-weighted un-orthogonalized dP/dV packed to Stream 0 +0x10).
    Never falls back to copying normals; degenerate UVs synthesize an orthogonal tangent.
    """
    n_verts = len(positions)
    b_acc = [[0.0, 0.0, 0.0] for _ in range(n_verts)]
    for t in range(0, len(tri_indices) - 2, 3):
        i0, i1, i2 = tri_indices[t], tri_indices[t + 1], tri_indices[t + 2]
        p0, p1, p2 = positions[i0], positions[i1], positions[i2]
        w0, w1, w2 = uvs[i0], uvs[i1], uvs[i2]
        x1, y1, z1 = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
        x2, y2, z2 = p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]
        s1, t1 = w1[0] - w0[0], w1[1] - w0[1]
        s2, t2 = w2[0] - w0[0], w2[1] - w0[1]
        det = s1 * t2 - s2 * t1
        if abs(det) < 1e-12:
            continue
        r = 1.0 / det
        td = ((s1 * x2 - s2 * x1) * r, (s1 * y2 - s2 * y1) * r, (s1 * z2 - s2 * z1) * r)
        for ii in (i0, i1, i2):
            b_acc[ii][0] += td[0]
            b_acc[ii][1] += td[1]
            b_acc[ii][2] += td[2]

    out: List[Tuple[float, float, float]] = []
    for vi in range(n_verts):
        tx, ty, tz = b_acc[vi]
        blen = math.sqrt(tx * tx + ty * ty + tz * tz)
        if blen > 1e-8:
            out.append((tx / blen, ty / blen, tz / blen))
        else:
            nx, ny, nz = normals[vi]
            nlen = math.sqrt(nx * nx + ny * ny + nz * nz)
            if nlen > 1e-8:
                nx, ny, nz = nx / nlen, ny / nlen, nz / nlen
            else:
                nx, ny, nz = 0.0, 1.0, 0.0
            ax, ay, az = (1.0, 0.0, 0.0) if abs(nx) < 0.9 else (0.0, 1.0, 0.0)
            cx = ny * az - nz * ay
            cy = nz * ax - nx * az
            cz = nx * ay - ny * ax
            clen = math.sqrt(cx * cx + cy * cy + cz * cz) or 1.0
            out.append((cx / clen, cy / clen, cz / clen))
    return out


def convert_glb_to_hpmesh(glb_path: str,
                          vanilla_hpmesh_path: str,
                          out_hpmesh_path: str,
                          part_name: str = "shirt",
                          rig: str = "thaw",
                          recompute_tangents: bool = False):
    print(f"Converting GLB '{glb_path}' to HPMESH '{out_hpmesh_path}' (rig='{rig}', part='{part_name}')...")

    # 1. Parse GLB
    gltf, bin_data = parse_glb(glb_path)

    # 2. Build Joint-to-THAW Bone mapping
    if "skins" not in gltf or not gltf["skins"]:
        raise ValueError(f"GLB '{glb_path}' has no skin definition!")
    skin = gltf["skins"][0]

    joint_to_thaw: Dict[int, int] = {}
    for ji, node_idx in enumerate(skin["joints"]):
        joint_name = gltf["nodes"][node_idx].get("name", f"joint_{ji}")
        thaw_b = tb.resolve_bone_name(joint_name, rig=rig)
        joint_to_thaw[ji] = thaw_b

    # 3. Read vanilla template to get original submesh descriptors
    with open(vanilla_hpmesh_path, "rb") as f:
        magic = f.read(4)
        is_v3 = (magic == b"HPM3")
        is_v2 = (magic == b"HPM2") or is_v3
        v_rec_size = 56 if is_v3 else 44
        num_orig_meshes = struct.unpack("<I", f.read(4))[0]

        vanilla_submeshes = []
        for mi in range(num_orig_meshes):
            cx, cy, cz, rad, pad_0c = struct.unpack("<4fI", f.read(20))
            if is_v2:
                prim, orig_v, orig_f, vcnt, fcnt, s0, s1 = struct.unpack("<7I", f.read(28))
            else:
                prim, vcnt, fcnt, s0, s1 = struct.unpack("<5I", f.read(20))
                orig_v, orig_f = vcnt, fcnt

            f.seek(fcnt * 2 + vcnt * s1 + vcnt * v_rec_size, 1)
            vanilla_submeshes.append({
                "orig_vcnt": orig_v,
                "orig_fcnt": orig_f,
                "pad_0c": pad_0c,
                "stride1": s1
            })

    # 4. Extract primitives from GLB mesh
    primitives = gltf["meshes"][0]["primitives"]
    print(f"  GLB contains {len(primitives)} primitive(s), template has {num_orig_meshes} submesh(es)")

    submesh_results = []

    if len(primitives) == num_orig_meshes:
        # Multi-primitive 1:1 roundtrip match
        for mi, prim in enumerate(primitives):
            submesh_results.append((prim, vanilla_submeshes[mi]))
    elif len(primitives) == 1:
        # Single authored mesh -> Inject into Submesh 0, cancel remaining
        submesh_results.append((primitives[0], vanilla_submeshes[0]))
        for mi in range(1, num_orig_meshes):
            submesh_results.append((None, vanilla_submeshes[mi]))
    else:
        raise ValueError(
            f"GLB primitive count ({len(primitives)}) does not match template submesh count ({num_orig_meshes}) "
            f"and is not 1."
        )

    # 5. Process each submesh
    processed_submeshes = []
    for mi, (prim, v_info) in enumerate(submesh_results):
        if prim is None:
            # Cancelled submesh
            processed_submeshes.append({
                "vcnt": 0,
                "fcnt": 0,
                "prim_type": 4,
                "orig_vcnt": v_info["orig_vcnt"],
                "orig_fcnt": v_info["orig_fcnt"],
                "pad_0c": v_info["pad_0c"],
                "stride1": v_info["stride1"],
                "sphere": (0.0, 0.0, 0.0, 0.0),
                "indices": [],
                "uv_bytes": b"",
                "verts": []
            })
            continue

        attrs = prim["attributes"]
        positions = read_gltf_accessor(gltf, bin_data, attrs["POSITION"])
        normals = read_gltf_accessor(gltf, bin_data, attrs["NORMAL"])
        joints = read_gltf_accessor(gltf, bin_data, attrs["JOINTS_0"])
        weights = read_gltf_accessor(gltf, bin_data, attrs["WEIGHTS_0"])

        if "indices" in prim:
            tri_indices = [x[0] for x in read_gltf_accessor(gltf, bin_data, prim["indices"])]
        else:
            tri_indices = list(range(len(positions)))

        n_verts = len(positions)
        s1 = v_info["stride1"]
        num_uv_pairs = max(1, (s1 - 4) // 8)

        # R1.3 Multi-UV preservation: read each distinct TEXCOORD_k present in GLB,
        # falling back to TEXCOORD_0 only for slots absent from single-UV authored GLBs.
        uv0 = read_gltf_accessor(gltf, bin_data, attrs["TEXCOORD_0"])
        uv_channels: List[List[Tuple[float, float]]] = []
        for u_i in range(num_uv_pairs):
            attr_name = f"TEXCOORD_{u_i}"
            if attr_name in attrs:
                uv_channels.append(read_gltf_accessor(gltf, bin_data, attrs[attr_name]))
            else:
                uv_channels.append(uv0)

        # Vertex color preservation (D3DCOLOR RGBA bytes 0..3 of Stream 1)
        colors_raw: List[Tuple[int, int, int, int]] = []
        if "COLOR_0" in attrs:
            col_acc = gltf["accessors"][attrs["COLOR_0"]]
            col_vals = read_gltf_accessor(gltf, bin_data, attrs["COLOR_0"])
            ctype = col_acc["componentType"]
            for c in col_vals:
                if ctype == 5121:  # UNSIGNED_BYTE
                    r, g, b = int(c[0]), int(c[1]), int(c[2])
                    a = int(c[3]) if len(c) > 3 else 255
                elif ctype == 5123:  # UNSIGNED_SHORT
                    r, g, b = int(c[0]) >> 8, int(c[1]) >> 8, int(c[2]) >> 8
                    a = (int(c[3]) >> 8) if len(c) > 3 else 255
                else:  # FLOAT
                    r = max(0, min(255, int(round(c[0] * 255.0))))
                    g = max(0, min(255, int(round(c[1] * 255.0))))
                    b = max(0, min(255, int(round(c[2] * 255.0))))
                    a = max(0, min(255, int(round(c[3] * 255.0)))) if len(c) > 3 else 255
                colors_raw.append((r, g, b, a))
        else:
            colors_raw = [(0x80, 0x80, 0x80, 0x80)] * n_verts

        # R1.2 Tangent extraction or THAW Lengyel dP/dV computation (NEVER reuse normal as tangent)
        if ("TANGENT" in attrs) and not recompute_tangents:
            raw_tans = read_gltf_accessor(gltf, bin_data, attrs["TANGENT"])
            tangents: List[Tuple[float, float, float]] = []
            for t in raw_tans:
                tx, ty, tz = t[0], t[1], t[2]
                tlen = math.sqrt(tx * tx + ty * ty + tz * tz)
                if tlen > 1e-8:
                    tangents.append((tx / tlen, ty / tlen, tz / tlen))
                else:
                    tangents.append((1.0, 0.0, 0.0))
        else:
            tan_uv_idx = (num_uv_pairs - 2) if (num_uv_pairs >= 2 and f"TEXCOORD_{num_uv_pairs - 2}" in attrs) else 0
            tangents = compute_thaw_tangents(positions, normals, uv_channels[tan_uv_idx], tri_indices)

        # Compute bounding sphere
        xs = [p[0] for p in positions]
        ys = [p[1] for p in positions]
        zs = [p[2] for p in positions]
        mcx = 0.5 * (min(xs) + max(xs)) if n_verts else 0.0
        mcy = 0.5 * (min(ys) + max(ys)) if n_verts else 0.0
        mcz = 0.5 * (min(zs) + max(zs)) if n_verts else 0.0
        mrad = max(math.sqrt((p[0]-mcx)**2 + (p[1]-mcy)**2 + (p[2]-mcz)**2) for p in positions) if n_verts else 0.0

        p_verts = []
        p_uvs = bytearray()

        for vi in range(n_verts):
            px, py, pz = positions[vi]
            nx, ny, nz = normals[vi]
            tx, ty, tz = tangents[vi]

            norm_dec3n = pack_dec3n(nx, ny, nz)
            tan_dec3n = pack_dec3n(tx, ty, tz)

            j_vec = joints[vi]
            w_vec = weights[vi]

            # Reconstruct bones & weights
            thaw_b = [joint_to_thaw[j] for j in j_vec]
            raw_w = [int(round(w * 65535.0)) for w in w_vec]

            if sum(raw_w) == 65535 and raw_w[0] >= raw_w[1] >= raw_w[2] >= raw_w[3]:
                # Already canonical and descending (preserves roundtrip bit-identically)
                bones = list(thaw_b)
                final_weights = list(raw_w)
            else:
                # Need consolidation / sorting (e.g. authored mesh with floating weights)
                bone_w_map: Dict[int, float] = {}
                for k in range(4):
                    tb_idx = thaw_b[k]
                    wf = w_vec[k]
                    if wf > 0:
                        bone_w_map[tb_idx] = bone_w_map.get(tb_idx, 0.0) + wf

                sorted_w = sorted(bone_w_map.items(), key=lambda it: it[1], reverse=True)[:4]
                tot_w = sum(w for _, w in sorted_w) or 1.0

                bones = [0, 0, 0, 0]
                final_weights = [0, 0, 0, 0]
                w_acc = 0
                for idx, (tb_idx, wf) in enumerate(sorted_w):
                    bones[idx] = tb_idx
                    rw = int(round(wf * 65535.0 / tot_w))
                    final_weights[idx] = rw
                    w_acc += rw

                if sorted_w and w_acc != 65535:
                    final_weights[0] += (65535 - w_acc)

            # Stream 1 UV bytes: RGBA (4B) + per-channel UV pairs (Big-Endian floats)
            v_uv = bytearray(struct.pack("<4B", *colors_raw[vi]))
            for u_i in range(num_uv_pairs):
                u_val, v_val = uv_channels[u_i][vi]
                v_uv += struct.pack(">2f", u_val, v_val)
            while len(v_uv) < s1:
                v_uv += b"\x00"

            p_uvs += v_uv
            p_verts.append({
                "pos": (px, py, pz),
                "norm": (nx, ny, nz),
                "tan": (tx, ty, tz),
                "bones": tuple(bones),
                "weights": tuple(final_weights),
                "raw_normal": norm_dec3n,
                "raw_tangent": tan_dec3n
            })

        processed_submeshes.append({
            "vcnt": n_verts,
            "fcnt": len(tri_indices),
            "prim_type": 4, # D3DPT_TRIANGLELIST
            "orig_vcnt": v_info["orig_vcnt"],
            "orig_fcnt": v_info["orig_fcnt"],
            "pad_0c": v_info["pad_0c"],
            "stride1": s1,
            "sphere": (mcx, mcy, mcz, mrad),
            "indices": tri_indices,
            "uv_bytes": p_uvs,
            "verts": p_verts
        })

    # 6. Emit HPM3 file
    os.makedirs(os.path.dirname(out_hpmesh_path) or ".", exist_ok=True)
    with open(out_hpmesh_path, "wb") as f:
        f.write(b"HPM3")
        f.write(struct.pack("<I", len(processed_submeshes)))

        for mi, sm in enumerate(processed_submeshes):
            mcx, mcy, mcz, mrad = sm["sphere"]
            f.write(struct.pack("<4fI", mcx, mcy, mcz, mrad, sm["pad_0c"]))
            f.write(struct.pack("<7I", sm["prim_type"], sm["orig_vcnt"], sm["orig_fcnt"],
                                sm["vcnt"], sm["fcnt"], 20, sm["stride1"]))

            for idx in sm["indices"]:
                f.write(struct.pack("<H", idx))

            f.write(sm["uv_bytes"])

            for pv in sm["verts"]:
                f.write(struct.pack("<3f", *pv["pos"]))
                f.write(struct.pack("<3f", *pv["norm"]))
                f.write(struct.pack("<3f", *pv["tan"]))
                f.write(struct.pack("<4B", *pv["bones"]))
                f.write(struct.pack("<4H", *pv["weights"]))
                f.write(struct.pack("<II", pv["raw_normal"], pv["raw_tangent"]))

    print(f"Successfully generated '{out_hpmesh_path}':")
    for mi, sm in enumerate(processed_submeshes):
        print(f"  Submesh {mi}: {sm['vcnt']} verts, {sm['fcnt']} indices (orig: {sm['orig_vcnt']}v/{sm['orig_fcnt']}f)")


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description="Convert GLB to HPMESH")
    parser.add_argument("--glb", default="modelodelusuario/authored_shirt.glb")
    parser.add_argument("--template", default=".diagnostics/vanilla_shirt.hpmesh")
    parser.add_argument("--output", default=".diagnostics/authored_shirt.hpmesh")
    parser.add_argument("--part", default="shirt")
    parser.add_argument("--rig", default="thaw", choices=["thaw", "mixamo", "psx"])
    parser.add_argument("--recompute-tangents", action="store_true",
                        help="Ignore GLB TANGENT and recompute THAW Lengyel dP/dV tangents")
    args = parser.parse_args()

    convert_glb_to_hpmesh(args.glb, args.template, args.output, args.part, args.rig,
                          recompute_tangents=args.recompute_tangents)
