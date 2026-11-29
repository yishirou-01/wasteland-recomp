#!/usr/bin/env python3
"""
tools/export_hpmesh_to_glb.py
Exports .hpmesh models to standard rigged glTF 2.0 .glb files with THAW skeleton.
Preserves submeshes as separate glTF primitives within the mesh for 1:1 roundtrip.
"""

import sys
import os
import struct
import json
import math
from typing import List, Tuple, Dict

sys.path.append("tools")
import glb_to_thaw360 as g2t
import thaw_bones as tb


def d3d9_strip_to_tris(strip: List[int]) -> List[Tuple[int, int, int]]:
    tris = []
    for k in range(len(strip) - 2):
        i0, i1, i2 = strip[k], strip[k + 1], strip[k + 2]
        if i0 == i1 or i1 == i2 or i0 == i2:
            continue
        tris.append((i0, i1, i2) if (k % 2 == 0) else (i0, i2, i1))
    return tris


def export_hpmesh_to_glb(hpmesh_path: str, ske_path: str, out_glb_path: str):
    with open(ske_path, "rb") as f:
        ske = g2t.parse_thaw_skeleton(f.read())

    with open(hpmesh_path, "rb") as f:
        magic = f.read(4)
        is_v3 = (magic == b"HPM3")
        is_v2 = (magic == b"HPM2") or is_v3
        num_meshes = struct.unpack("<I", f.read(4))[0]

        primitives_data = []

        for mi in range(num_meshes):
            cx, cy, cz, rad, pad_0c = struct.unpack("<4fI", f.read(20))
            if is_v2:
                prim_type, orig_vcnt, orig_fcnt, vcnt, fcnt, s0, s1 = struct.unpack("<7I", f.read(28))
            else:
                prim_type, vcnt, fcnt, s0, s1 = struct.unpack("<5I", f.read(20))
                orig_vcnt, orig_fcnt = vcnt, fcnt

            indices = list(struct.unpack(f"<{fcnt}H", f.read(fcnt * 2)))
            uv_raw = f.read(vcnt * s1)

            if prim_type == 6:
                tris = d3d9_strip_to_tris(indices)
                tri_indices = []
                for a, b, c in tris:
                    tri_indices.extend([a, b, c])
            else:
                tri_indices = list(indices)

            num_uv_sets = max(1, (s1 - 4) // 8) if s1 >= 12 else 0
            positions: List[Tuple[float, float, float]] = []
            normals: List[Tuple[float, float, float]] = []
            tangents: List[Tuple[float, float, float, float]] = []
            uv_sets: List[List[Tuple[float, float]]] = [[] for _ in range(num_uv_sets)]
            colors: List[Tuple[int, int, int, int]] = []
            joints: List[Tuple[int, int, int, int]] = []
            weights: List[Tuple[float, float, float, float]] = []

            v_rec_size = 56 if is_v3 else 44
            for vi in range(vcnt):
                raw_v = f.read(v_rec_size)
                if is_v3:
                    px, py, pz, nx, ny, nz, tx, ty, tz = struct.unpack_from("<9f", raw_v, 0)
                    b0, b1, b2, b3 = struct.unpack_from("<4B", raw_v, 36)
                    w0, w1, w2, w3 = struct.unpack_from("<4H", raw_v, 40)
                    tlen = math.sqrt(tx * tx + ty * ty + tz * tz)
                    if tlen > 1e-8:
                        tx, ty, tz = tx / tlen, ty / tlen, tz / tlen
                    else:
                        tx, ty, tz = 1.0, 0.0, 0.0
                    tangents.append((tx, ty, tz, 1.0))
                else:
                    px, py, pz, nx, ny, nz = struct.unpack_from("<6f", raw_v, 0)
                    b0, b1, b2, b3 = struct.unpack_from("<4B", raw_v, 24)
                    w0, w1, w2, w3 = struct.unpack_from("<4H", raw_v, 28)

                c_off = vi * s1
                if s1 >= 4:
                    colors.append(struct.unpack_from("<4B", uv_raw, c_off))
                for u_i in range(num_uv_sets):
                    uv_off = c_off + 4 + u_i * 8
                    u, v = struct.unpack_from(">2f", uv_raw, uv_off)
                    uv_sets[u_i].append((u, v))

                positions.append((px, py, pz))
                normals.append((nx, ny, nz))
                joints.append((b0, b1, b2, b3))
                weights.append((w0 / 65535.0, w1 / 65535.0, w2 / 65535.0, w3 / 65535.0))

            primitives_data.append({
                "orig_vcnt": orig_vcnt,
                "orig_fcnt": orig_fcnt,
                "pad_0c": pad_0c,
                "stride1": s1,
                "positions": positions,
                "normals": normals,
                "tangents": tangents if is_v3 else None,
                "uv_sets": uv_sets,
                "colors": colors,
                "joints": joints,
                "weights": weights,
                "tri_indices": tri_indices,
            })

    # Pack binary buffers
    buffer_views = []
    accessors = []
    bin_blob = bytearray()

    def pad4(b: bytes) -> bytes:
        rem = len(b) & 3
        return b if rem == 0 else b + bytes(4 - rem)

    def add_buffer_view(data: bytes, target: int = 34962) -> int:
        nonlocal bin_blob
        view_idx = len(buffer_views)
        offset = len(bin_blob)
        length = len(data)
        buffer_views.append({"buffer": 0, "byteOffset": offset, "byteLength": length, "target": target})
        bin_blob += pad4(data)
        return view_idx

    primitives_json = []

    for prim in primitives_data:
        vcnt = len(prim["positions"])
        pos_b = b"".join(struct.pack("<3f", *p) for p in prim["positions"])
        norm_b = b"".join(struct.pack("<3f", *n) for n in prim["normals"])
        joint_b = b"".join(struct.pack("<4H", *j) for j in prim["joints"])
        weight_b = b"".join(struct.pack("<4f", *w) for w in prim["weights"])
        idx_b = b"".join(struct.pack("<H", idx) for idx in prim["tri_indices"])

        min_p = [min(p[c] for p in prim["positions"]) for c in range(3)] if vcnt else [0, 0, 0]
        max_p = [max(p[c] for p in prim["positions"]) for c in range(3)] if vcnt else [0, 0, 0]

        v_pos = add_buffer_view(pos_b, 34962)
        v_norm = add_buffer_view(norm_b, 34962)
        v_joint = add_buffer_view(joint_b, 34962)
        v_weight = add_buffer_view(weight_b, 34962)
        v_idx = add_buffer_view(idx_b, 34963)

        acc_pos = len(accessors)
        accessors.append({"bufferView": v_pos, "componentType": 5126, "count": vcnt, "type": "VEC3", "min": min_p, "max": max_p})
        acc_norm = len(accessors)
        accessors.append({"bufferView": v_norm, "componentType": 5126, "count": vcnt, "type": "VEC3"})

        prim_attrs = {
            "POSITION": acc_pos,
            "NORMAL": acc_norm,
        }

        if prim["tangents"] is not None:
            tan_b = b"".join(struct.pack("<4f", *t) for t in prim["tangents"])
            v_tan = add_buffer_view(tan_b, 34962)
            acc_tan = len(accessors)
            accessors.append({"bufferView": v_tan, "componentType": 5126, "count": vcnt, "type": "VEC4"})
            prim_attrs["TANGENT"] = acc_tan

        for u_i, uvs in enumerate(prim["uv_sets"]):
            uv_b = b"".join(struct.pack("<2f", *uv) for uv in uvs)
            v_uv = add_buffer_view(uv_b, 34962)
            acc_uv = len(accessors)
            accessors.append({"bufferView": v_uv, "componentType": 5126, "count": vcnt, "type": "VEC2"})
            prim_attrs[f"TEXCOORD_{u_i}"] = acc_uv

        if prim["colors"]:
            col_b = b"".join(struct.pack("<4B", *c) for c in prim["colors"])
            v_col = add_buffer_view(col_b, 34962)
            acc_col = len(accessors)
            accessors.append({"bufferView": v_col, "componentType": 5121, "count": vcnt, "type": "VEC4", "normalized": True})
            prim_attrs["COLOR_0"] = acc_col

        acc_joint = len(accessors)
        accessors.append({"bufferView": v_joint, "componentType": 5123, "count": vcnt, "type": "VEC4"})
        acc_weight = len(accessors)
        accessors.append({"bufferView": v_weight, "componentType": 5126, "count": vcnt, "type": "VEC4"})
        prim_attrs["JOINTS_0"] = acc_joint
        prim_attrs["WEIGHTS_0"] = acc_weight

        acc_idx = len(accessors)
        accessors.append({"bufferView": v_idx, "componentType": 5123, "count": len(prim["tri_indices"]), "type": "SCALAR"})

        primitives_json.append({
            "attributes": prim_attrs,
            "indices": acc_idx,
            "extras": {
                "orig_vcnt": prim["orig_vcnt"],
                "orig_fcnt": prim["orig_fcnt"],
                "stride1": prim["stride1"]
            }
        })

    # IBM buffer (52 bones * 16 floats, column-major in glTF 2.0)
    ibm_bytes = bytearray()
    for b in ske.bones:
        for col in range(4):
            for row in range(4):
                ibm_bytes += struct.pack("<f", b.ibm[row][col])

    v_ibm = add_buffer_view(bytes(ibm_bytes), 0)
    buffer_views[v_ibm].pop("target", None)
    acc_ibm = len(accessors)
    accessors.append({"bufferView": v_ibm, "componentType": 5126, "count": 52, "type": "MAT4"})

    # Nodes
    nodes = [{"name": "Mesh_Shirt", "mesh": 0, "skin": 0}]
    joint_nodes = list(range(1, 53))
    for b in ske.bones:
        nodes.append({
            "name": b.name,
            "translation": [b.world_pos[0], b.world_pos[1], b.world_pos[2]]
        })

    gltf = {
        "asset": {"version": "2.0", "generator": "THAW HPMESH Exporter v2"},
        "scene": 0,
        "scenes": [{"nodes": [0] + joint_nodes}],
        "nodes": nodes,
        "skins": [{
            "inverseBindMatrices": acc_ibm,
            "joints": joint_nodes,
            "name": "thps7_human"
        }],
        "meshes": [{
            "name": "shirt_mesh",
            "primitives": primitives_json
        }],
        "buffers": [{"byteLength": len(bin_blob)}],
        "bufferViews": buffer_views,
        "accessors": accessors
    }

    jb = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(jb) & 3:
        jb += b" "

    glb_out = (
        b"glTF"
        + struct.pack("<II", 2, 12 + 8 + len(jb) + 8 + len(bin_blob))
        + struct.pack("<II", len(jb), 0x4E4F534A)  # 'JSON'
        + jb
        + struct.pack("<II", len(bin_blob), 0x004E4942)  # 'BIN\0'
        + bin_blob
    )

    os.makedirs(os.path.dirname(out_glb_path) or ".", exist_ok=True)
    with open(out_glb_path, "wb") as f:
        f.write(glb_out)
    total_v = sum(len(p["positions"]) for p in primitives_data)
    total_t = sum(len(p["tri_indices"]) // 3 for p in primitives_data)
    print(f"Exported {out_glb_path} ({len(primitives_data)} primitives, {total_v} verts, {total_t} tris, 52 joints)")


if __name__ == "__main__":
    export_hpmesh_to_glb(
        ".diagnostics/vanilla_shirt.hpmesh",
        "tools/ground_truth/thps7_human.ske",
        ".diagnostics/vanilla_shirt.glb"
    )
