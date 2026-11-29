#!/usr/bin/env python3
"""
tools/export_vanilla_hpmesh.py
Exports vanilla THAW .skin.xen meshes to compact host .hpmesh (HPM3) binaries for Step 2a/2b.
Format (HPM3):
  Magic: 'HPM3' (4 bytes)
  Submesh Count: uint32
  Per Submesh:
    sphere: 4 floats (cx, cy, cz, radius) + pad_0c (uint32)
    header: prim_type, orig_vcnt, orig_fcnt, vert_count, index_count, stride0(20), stride1 (7 x uint32)
    indices: index_count * uint16
    uv_data: vert_count * stride1 bytes (Stream 1 raw bytes: RGBA + UV0..UVn)
    verts: vert_count * 56 bytes:
      pos: 3 floats (x, y, z)
      norm: 3 floats (nx, ny, nz) -> skinned to Stream 0 +0x0C
      tan: 3 floats (tx, ty, tz) -> skinned to Stream 0 +0x10 (THAW dP/dV bitangent)
      bones: 4 uint8 (b0, b1, b2, b3)
      weights: 4 uint16 (w0, w1, w2, w3)
      raw_normal: uint32 DEC3N
      raw_tangent: uint32 DEC3N
"""

import sys
import os
import struct

sys.path.append("tools")
import thaw_formats as tf


def export_hpmesh(skin_path: str, out_path: str):
    if not os.path.exists(skin_path):
        print(f"ERROR: {skin_path} does not exist")
        sys.exit(1)

    with open(skin_path, "rb") as f:
        sx = tf.parse_skin_xen(f.read())

    os.makedirs(os.path.dirname(out_path) or ".", exist_ok=True)
    with open(out_path, "wb") as f:
        # Magic 'HPM3' + submesh count (Little Endian for fast host loading)
        f.write(b"HPM3")
        f.write(struct.pack("<I", len(sx.meshes)))

        for mi, m in enumerate(sx.meshes):
            fcnt = len(m.indices)
            vcnt = sum(len(c.verts) for c in m.chunks)
            cx, cy, cz = struct.unpack_from(">3f", m.raw_header, 0)
            pad_0c = struct.unpack_from(">I", m.raw_header, 12)[0]
            radius = struct.unpack_from(">f", m.raw_header, 16)[0]
            prim_type = struct.unpack_from(">I", m.raw_header, 40)[0]
            stride1 = m.uv_stride

            f.write(struct.pack("<4fI", cx, cy, cz, radius, pad_0c))
            # HPM3: prim_type, orig_vcnt, orig_fcnt, vert_count, index_count, stride0, stride1
            f.write(struct.pack("<7I", prim_type, vcnt, fcnt, vcnt, fcnt, 20, stride1))

            # Indices (uint16)
            for idx in m.indices:
                f.write(struct.pack("<H", idx))

            # Stream 1 static bytes (raw byte-for-byte from .skin.xen)
            uv_bytes = m.uv_data[:vcnt * stride1]
            f.write(uv_bytes)

            # Vertices (56 bytes per bind vertex)
            for c in m.chunks:
                b0, b1, b2, b3 = c.bones
                for v in c.verts:
                    w0 = v.w0
                    w1 = v.w1
                    w2 = max(0, 65535 - w0 - w1)
                    w3 = 0
                    # sub_821B09F8 skins disk +16 (normal_raw) -> Stream 0 +0x0C,
                    # and disk +20 (tangent_raw) -> Stream 0 +0x10.
                    nx, ny, nz = tf.unpack_dec3n_lsb(v.normal_raw)
                    tx, ty, tz = tf.unpack_dec3n_lsb(v.tangent_raw)
                    f.write(struct.pack("<3f", *v.pos))
                    f.write(struct.pack("<3f", nx, ny, nz))
                    f.write(struct.pack("<3f", tx, ty, tz))
                    f.write(struct.pack("<4B", b0, b1, b2, b3))
                    f.write(struct.pack("<4H", w0, w1, w2, w3))
                    f.write(struct.pack("<II", v.normal_raw, v.tangent_raw))

            print(f"Exported {os.path.basename(skin_path)} mesh {mi}: {vcnt} verts, {fcnt} indices, stride1={stride1}, prim={prim_type}")


if __name__ == "__main__":
    iso_dir = "extracted_iso/data/models/skater_male"
    shared_dir = "extracted_iso/data/models/skater_shared"
    export_hpmesh(os.path.join(iso_dir, "socks_m_socks01.skin.xen"), ".diagnostics/vanilla_socks.hpmesh")
    export_hpmesh(os.path.join(iso_dir, "shirt_m_tanktop01.skin.xen"), ".diagnostics/vanilla_shirt.hpmesh")
    export_hpmesh(os.path.join(iso_dir, "shorts_m_cargo01.skin.xen"), ".diagnostics/vanilla_shorts.hpmesh")
    export_hpmesh(os.path.join(shared_dir, "shoes_boots01.skin.xen"), ".diagnostics/vanilla_shoes.hpmesh")
    export_hpmesh(os.path.join(iso_dir, "body_m_head.skin.xen"), ".diagnostics/vanilla_head.hpmesh")
    export_hpmesh(os.path.join(iso_dir, "hair_m_buzzed01.skin.xen"), ".diagnostics/vanilla_hair.hpmesh")
    export_hpmesh(os.path.join(iso_dir, "body_m_arms.skin.xen"), ".diagnostics/vanilla_arms.hpmesh")
    export_hpmesh(os.path.join(iso_dir, "body_m_hands.skin.xen"), ".diagnostics/vanilla_hands.hpmesh")
    export_hpmesh(os.path.join(shared_dir, "specs_aviator.skin.xen"), ".diagnostics/vanilla_specs.hpmesh")
    export_hpmesh(os.path.join(shared_dir, "acc_watch01_l.skin.xen"), ".diagnostics/vanilla_watch.hpmesh")

