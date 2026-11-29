#!/usr/bin/env python3
"""
tools/subdivide_hpmesh.py
Procedural subdivision of THAW .hpmesh models for Step 2b.
Supports 2x and 4x subdivision via triangle midpoint interpolation.
Maintains:
  - 4 bone influences per vertex (normalized strictly to 65535)
  - DEC3N normal packing
  - Complete Stream 1 attributes (Color RGBA + UV coordinate floats)
  - Bounding sphere recalculation
  - Output format: HPM2 (supports orig_vcnt / orig_fcnt fingerprint matching)
"""

import sys
import os
import struct
import math
from typing import List, Tuple, Dict, Sequence

sys.path.append("tools")
import thaw_formats as tf


def d3d9_strip_to_tris(strip: Sequence[int]) -> List[Tuple[int, int, int]]:
    tris: List[Tuple[int, int, int]] = []
    for k in range(len(strip) - 2):
        i0, i1, i2 = strip[k], strip[k + 1], strip[k + 2]
        if i0 == i1 or i1 == i2 or i0 == i2:
            continue
        tris.append((i0, i1, i2) if (k % 2 == 0) else (i0, i2, i1))
    return tris


def pack_dec3n(x: float, y: float, z: float) -> int:
    def q10(v: float) -> int:
        c = max(-1.0, min(1.0, v))
        iv = int(round(c * 511.0))
        iv = max(-511, min(511, iv))
        return iv & 0x3FF
    return q10(x) | (q10(y) << 10) | (q10(z) << 20)


class Vertex:
    def __init__(self, pos: Tuple[float, float, float],
                 norm: Tuple[float, float, float],
                 tan: Tuple[float, float, float],
                 bones: Tuple[int, int, int, int],
                 weights: Tuple[int, int, int, int],
                 raw_normal: int, raw_tangent: int,
                 uv_bytes: bytes):
        self.pos = pos
        self.norm = norm
        self.tan = tan
        self.bones = bones
        self.weights = weights
        self.raw_normal = raw_normal
        self.raw_tangent = raw_tangent
        self.uv_bytes = uv_bytes


def interpolate_vertex(v0: Vertex, v1: Vertex, stride1: int) -> Vertex:
    # 1. Position midpoint
    px = 0.5 * (v0.pos[0] + v1.pos[0])
    py = 0.5 * (v0.pos[1] + v1.pos[1])
    pz = 0.5 * (v0.pos[2] + v1.pos[2])

    # 2. Normal & tangent midpoints (independently normalized; never reuse normal as tangent)
    nx = 0.5 * (v0.norm[0] + v1.norm[0])
    ny = 0.5 * (v0.norm[1] + v1.norm[1])
    nz = 0.5 * (v0.norm[2] + v1.norm[2])
    nlen = math.sqrt(nx * nx + ny * ny + nz * nz)
    if nlen > 1e-6:
        nx /= nlen
        ny /= nlen
        nz /= nlen
    else:
        nx, ny, nz = 0.0, 1.0, 0.0
    norm_dec3n = pack_dec3n(nx, ny, nz)

    tx = 0.5 * (v0.tan[0] + v1.tan[0])
    ty = 0.5 * (v0.tan[1] + v1.tan[1])
    tz = 0.5 * (v0.tan[2] + v1.tan[2])
    tlen = math.sqrt(tx * tx + ty * ty + tz * tz)
    if tlen > 1e-6:
        tx /= tlen
        ty /= tlen
        tz /= tlen
    else:
        ax, ay, az = (1.0, 0.0, 0.0) if abs(nx) < 0.9 else (0.0, 1.0, 0.0)
        cx, cy, cz = ny * az - nz * ay, nz * ax - nx * az, nx * ay - ny * ax
        clen = math.sqrt(cx * cx + cy * cy + cz * cz) or 1.0
        tx, ty, tz = cx / clen, cy / clen, cz / clen
    tan_dec3n = pack_dec3n(tx, ty, tz)

    # 3. Stream 1 (UVs & colors)
    # Byte 0..3: Color RGBA
    c0 = [v0.uv_bytes[i] for i in range(4)]
    c1 = [v1.uv_bytes[i] for i in range(4)]
    mid_color = bytes([(c0[i] + c1[i]) // 2 for i in range(4)])

    # Remaining bytes: Big-Endian floats (UV coordinates)
    num_floats = (stride1 - 4) // 4
    mid_uv_floats = bytearray()
    for fi in range(num_floats):
        off = 4 + fi * 4
        f0 = struct.unpack_from(">f", v0.uv_bytes, off)[0]
        f1 = struct.unpack_from(">f", v1.uv_bytes, off)[0]
        f_mid = 0.5 * (f0 + f1)
        mid_uv_floats += struct.pack(">f", f_mid)
    mid_uv_bytes = mid_color + bytes(mid_uv_floats)

    # 4. Bone weights and influences (max 4 bones)
    bone_weight_map: Dict[int, float] = {}
    for bi, wi in zip(v0.bones, v0.weights):
        if wi > 0:
            bone_weight_map[bi] = bone_weight_map.get(bi, 0.0) + 0.5 * wi
    for bi, wi in zip(v1.bones, v1.weights):
        if wi > 0:
            bone_weight_map[bi] = bone_weight_map.get(bi, 0.0) + 0.5 * wi

    # Sort by weight descending
    sorted_influences = sorted(bone_weight_map.items(), key=lambda item: item[1], reverse=True)[:4]
    total_w = sum(w for _, w in sorted_influences) or 1.0

    out_bones = [0, 0, 0, 0]
    out_weights = [0, 0, 0, 0]
    w_sum = 0
    for idx, (b, w) in enumerate(sorted_influences):
        out_bones[idx] = b
        rw = int(round(w * 65535.0 / total_w))
        out_weights[idx] = rw
        w_sum += rw

    # Adjust rounding discrepancy on dominant bone
    if sorted_influences and w_sum != 65535:
        out_weights[0] += (65535 - w_sum)

    return Vertex(
        pos=(px, py, pz),
        norm=(nx, ny, nz),
        tan=(tx, ty, tz),
        bones=tuple(out_bones),
        weights=tuple(out_weights),
        raw_normal=norm_dec3n,
        raw_tangent=tan_dec3n,
        uv_bytes=mid_uv_bytes
    )


def subdivide_submesh(indices: List[int],
                      verts: List[Vertex],
                      stride1: int,
                      prim_type: int,
                      mode: str,
                      target_tris: int = 0) -> Tuple[List[int], List[Vertex]]:
    # Convert to triangle list if strip
    if prim_type == 6:
        tris = d3d9_strip_to_tris(indices)
    else:
        tris = [(indices[i], indices[i + 1], indices[i + 2]) for i in range(0, len(indices), 3)]

    new_verts = list(verts)
    edge_midpoint_map: Dict[Tuple[int, int], int] = {}

    def get_midpoint(i0: int, i1: int) -> int:
        edge = (min(i0, i1), max(i0, i1))
        if edge in edge_midpoint_map:
            return edge_midpoint_map[edge]
        mv = interpolate_vertex(new_verts[i0], new_verts[i1], stride1)
        new_idx = len(new_verts)
        new_verts.append(mv)
        edge_midpoint_map[edge] = new_idx
        return new_idx

    if target_tris > 0:
        # Iterative 4x while < target_tris / 2, then conformal red-green refinement to hit >= target_tris cleanly
        cur_tris = tris
        while len(cur_tris) * 4 <= target_tris:
            next_tris: List[Tuple[int, int, int]] = []
            for a, b, c in cur_tris:
                m_ab = get_midpoint(a, b)
                m_bc = get_midpoint(b, c)
                m_ca = get_midpoint(c, a)
                next_tris.append((a, m_ab, m_ca))
                next_tris.append((m_ab, b, m_bc))
                next_tris.append((m_ca, m_bc, c))
                next_tris.append((m_ab, m_bc, m_ca))
            cur_tris = next_tris

        if len(cur_tris) < target_tris:
            # Conformal red-green longest-edge split (zero T-junctions)
            edge_tri_count: Dict[Tuple[int, int], int] = {}
            for a, b, c in cur_tris:
                for u, v in ((a, b), (b, c), (c, a)):
                    e = (min(u, v), max(u, v))
                    edge_tri_count[e] = edge_tri_count.get(e, 0) + 1
            edges_sorted = sorted(
                edge_tri_count.keys(),
                key=lambda e: sum((new_verts[e[0]].pos[k] - new_verts[e[1]].pos[k]) ** 2 for k in range(3)),
                reverse=True,
            )
            marked = set()
            added_tris = 0
            needed = target_tris - len(cur_tris)
            for e in edges_sorted:
                marked.add(e)
                added_tris += edge_tri_count[e]
                if added_tris >= needed:
                    break

            refined: List[Tuple[int, int, int]] = []
            for a, b, c in cur_tris:
                e_ab = (min(a, b), max(a, b)) in marked
                e_bc = (min(b, c), max(b, c)) in marked
                e_ca = (min(c, a), max(c, a)) in marked
                cnt = int(e_ab) + int(e_bc) + int(e_ca)
                if cnt == 0:
                    refined.append((a, b, c))
                elif cnt == 3:
                    m_ab = get_midpoint(a, b)
                    m_bc = get_midpoint(b, c)
                    m_ca = get_midpoint(c, a)
                    refined.extend([(a, m_ab, m_ca), (m_ab, b, m_bc), (m_ca, m_bc, c), (m_ab, m_bc, m_ca)])
                elif cnt == 1:
                    if e_bc:
                        a, b, c = b, c, a
                    elif e_ca:
                        a, b, c = c, a, b
                    m = get_midpoint(a, b)
                    refined.extend([(a, m, c), (m, b, c)])
                else:  # cnt == 2: rotate so unmarked edge is (c, a) -> marked are (a, b) and (b, c)
                    if not e_ab:
                        a, b, c = b, c, a
                    elif not e_bc:
                        a, b, c = c, a, b
                    m_ab = get_midpoint(a, b)
                    m_bc = get_midpoint(b, c)
                    refined.append((m_ab, b, m_bc))
                    d1 = sum((new_verts[a].pos[k] - new_verts[m_bc].pos[k]) ** 2 for k in range(3))
                    d2 = sum((new_verts[c].pos[k] - new_verts[m_ab].pos[k]) ** 2 for k in range(3))
                    if d1 <= d2:
                        refined.extend([(a, m_ab, m_bc), (a, m_bc, c)])
                    else:
                        refined.extend([(a, m_ab, c), (m_ab, m_bc, c)])
            cur_tris = refined

        out_indices: List[int] = []
        for ta, tb, tc in cur_tris:
            out_indices.extend([ta, tb, tc])
        return out_indices, new_verts

    new_tris: List[Tuple[int, int, int]] = []

    if mode == "4x":
        # Full 1-iteration triangle midpoint subdivision (4 triangles per tri)
        for a, b, c in tris:
            m_ab = get_midpoint(a, b)
            m_bc = get_midpoint(b, c)
            m_ca = get_midpoint(c, a)
            new_tris.append((a, m_ab, m_ca))
            new_tris.append((m_ab, b, m_bc))
            new_tris.append((m_ca, m_bc, c))
            new_tris.append((m_ab, m_bc, m_ca))

    elif mode == "2x":
        # Split each triangle along its longest edge into 2 triangles
        for a, b, c in tris:
            pa, pb, pc = new_verts[a].pos, new_verts[b].pos, new_verts[c].pos
            d_ab = (pa[0]-pb[0])**2 + (pa[1]-pb[1])**2 + (pa[2]-pb[2])**2
            d_bc = (pb[0]-pc[0])**2 + (pb[1]-pc[1])**2 + (pb[2]-pc[2])**2
            d_ca = (pc[0]-pa[0])**2 + (pc[1]-pa[1])**2 + (pc[2]-pa[2])**2

            if d_ab >= d_bc and d_ab >= d_ca:
                m = get_midpoint(a, b)
                new_tris.append((a, m, c))
                new_tris.append((m, b, c))
            elif d_bc >= d_ab and d_bc >= d_ca:
                m = get_midpoint(b, c)
                new_tris.append((b, m, a))
                new_tris.append((m, c, a))
            else:
                m = get_midpoint(c, a)
                new_tris.append((c, m, b))
                new_tris.append((m, a, b))

    # Flatten indices into triangle list
    out_indices: List[int] = []
    for ta, tb, tc in new_tris:
        out_indices.extend([ta, tb, tc])

    return out_indices, new_verts


def subdivide_file(in_path: str, out_path: str, mode: str, target_tris: int = 0, total_tris: int = 0):
    print(f"Subdividing {in_path} -> {out_path} (mode={mode})...")
    with open(in_path, "rb") as f:
        magic = f.read(4)
        is_v3 = (magic == b"HPM3")
        is_v2 = (magic == b"HPM2") or is_v3
        num_meshes = struct.unpack("<I", f.read(4))[0]

        submeshes = []
        for mi in range(num_meshes):
            cx, cy, cz, rad, pad_0c = struct.unpack("<4fI", f.read(20))
            if is_v2:
                prim_type, orig_vcnt, orig_fcnt, vcnt, fcnt, s0, s1 = struct.unpack("<7I", f.read(28))
            else:
                prim_type, vcnt, fcnt, s0, s1 = struct.unpack("<5I", f.read(20))
                orig_vcnt, orig_fcnt = vcnt, fcnt

            indices = list(struct.unpack(f"<{fcnt}H", f.read(fcnt * 2))) if fcnt > 0 else []
            uv_raw = f.read(vcnt * s1) if vcnt > 0 else b""

            verts: List[Vertex] = []
            v_rec_size = 56 if is_v3 else 44
            for vi in range(vcnt):
                raw_v = f.read(v_rec_size)
                if is_v3:
                    px, py, pz, nx, ny, nz, tx, ty, tz = struct.unpack_from("<9f", raw_v, 0)
                    b0, b1, b2, b3 = struct.unpack_from("<4B", raw_v, 36)
                    w0, w1, w2, w3 = struct.unpack_from("<4H", raw_v, 40)
                    raw_norm, raw_tan = struct.unpack_from("<2I", raw_v, 48)
                else:
                    px, py, pz, nx, ny, nz = struct.unpack_from("<6f", raw_v, 0)
                    b0, b1, b2, b3 = struct.unpack_from("<4B", raw_v, 24)
                    w0, w1, w2, w3 = struct.unpack_from("<4H", raw_v, 28)
                    raw_norm = struct.unpack_from("<I", raw_v, 36)[0]
                    ax, ay, az = (1.0, 0.0, 0.0) if abs(nx) < 0.9 else (0.0, 1.0, 0.0)
                    cx_, cy_, cz_ = ny * az - nz * ay, nz * ax - nx * az, nx * ay - ny * ax
                    clen = math.sqrt(cx_ * cx_ + cy_ * cy_ + cz_ * cz_) or 1.0
                    tx, ty, tz = cx_ / clen, cy_ / clen, cz_ / clen
                    raw_tan = pack_dec3n(tx, ty, tz)
                uv_bytes = uv_raw[vi * s1 : (vi + 1) * s1]
                verts.append(Vertex(
                    pos=(px, py, pz), norm=(nx, ny, nz), tan=(tx, ty, tz),
                    bones=(b0, b1, b2, b3), weights=(w0, w1, w2, w3),
                    raw_normal=raw_norm, raw_tangent=raw_tan,
                    uv_bytes=uv_bytes
                ))

            submeshes.append({
                "sphere": (cx, cy, cz, rad),
                "orig_vcnt": orig_vcnt,
                "orig_fcnt": orig_fcnt,
                "pad_0c": pad_0c,
                "stride1": s1,
                "prim_type": prim_type,
                "indices": indices,
                "verts": verts
            })

    # Compute per-submesh target_tris when proportional --total-tris is requested
    per_sm_targets = [target_tris] * len(submeshes)
    if total_tris > 0 and submeshes:
        base_tris = [
            0 if not sm["indices"] else (len(d3d9_strip_to_tris(sm["indices"])) if sm["prim_type"] == 6 else (len(sm["indices"]) // 3))
            for sm in submeshes
        ]
        sum_base = max(1, sum(base_tris))
        per_sm_targets = [0 if bt == 0 else max(bt, round(total_tris * bt / sum_base)) for bt in base_tris]

    os.makedirs(os.path.dirname(out_path) or ".", exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(b"HPM3")
        f.write(struct.pack("<I", len(submeshes)))

        for mi, sm in enumerate(submeshes):
            orig_vcnt = sm["orig_vcnt"]
            orig_fcnt = sm["orig_fcnt"]
            s1 = sm["stride1"]
            prim = sm["prim_type"]

            if not sm["verts"] or not sm["indices"]:
                mcx, mcy, mcz, mrad = sm["sphere"]
                new_indices, new_verts = [], []
            else:
                new_indices, new_verts = subdivide_submesh(
                    sm["indices"], sm["verts"], s1, prim, mode, target_tris=per_sm_targets[mi]
                )

                # Recompute bounding sphere
                xs = [v.pos[0] for v in new_verts]
                ys = [v.pos[1] for v in new_verts]
                zs = [v.pos[2] for v in new_verts]
                mcx = 0.5 * (min(xs) + max(xs))
                mcy = 0.5 * (min(ys) + max(ys))
                mcz = 0.5 * (min(zs) + max(zs))
                mrad = max(math.sqrt((v.pos[0]-mcx)**2 + (v.pos[1]-mcy)**2 + (v.pos[2]-mcz)**2) for v in new_verts)

            new_vcnt = len(new_verts)
            new_fcnt = len(new_indices)
            new_prim = 4  # D3DPT_TRIANGLELIST

            print(f"  Submesh {mi}: orig=({orig_vcnt}v, {orig_fcnt}i) -> new=({new_vcnt}v, {new_fcnt}i tris={new_fcnt//3})")

            f.write(struct.pack("<4fI", mcx, mcy, mcz, mrad, sm["pad_0c"]))
            f.write(struct.pack("<7I", new_prim, orig_vcnt, orig_fcnt, new_vcnt, new_fcnt, 20, s1))

            # Indices
            for idx in new_indices:
                f.write(struct.pack("<H", idx))

            # Stream 1 static bytes
            for v in new_verts:
                f.write(v.uv_bytes)

            # Stream 0 vertices (56 B HPM3)
            for v in new_verts:
                f.write(struct.pack("<3f", *v.pos))
                f.write(struct.pack("<3f", *v.norm))
                f.write(struct.pack("<3f", *v.tan))
                f.write(struct.pack("<4B", *v.bones))
                f.write(struct.pack("<4H", *v.weights))
                f.write(struct.pack("<II", v.raw_normal, v.raw_tangent))

    print(f"Successfully exported {out_path}")


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description="Subdivide HPMESH models")
    parser.add_argument("--input", default=".diagnostics/vanilla_shirt.hpmesh", help="Input hpmesh file")
    parser.add_argument("--mode", choices=["2x", "4x"], default="4x", help="Subdivision mode")
    parser.add_argument("--target-tris", type=int, default=0, help="Target triangle count per submesh via conformal 4x + red-green split")
    parser.add_argument("--total-tris", type=int, default=0, help="Total target triangle count distributed proportionally across submeshes")
    parser.add_argument("--output", default=None, help="Output hpmesh file")
    args = parser.parse_args()

    in_f = args.input
    out_f = args.output
    if not out_f:
        base_name = os.path.basename(in_f)
        part = base_name.replace("vanilla_", "").replace(".hpmesh", "")
        out_f = f".diagnostics/subdiv{args.mode}_{part}.hpmesh"

    subdivide_file(in_f, out_f, args.mode, target_tris=args.target_tris, total_tris=args.total_tris)
