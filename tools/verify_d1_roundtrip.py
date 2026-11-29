#!/usr/bin/env python3
"""
tools/verify_d1_roundtrip.py
Gate D1: Bit-identical roundtrip verification for bone mapping and weights.
Exports vanilla shirt to GLB, reimports to HPMESH, and compares bones[4] and weights[4].
Exits 0 on bit-identical match (0 discrepancies), exits 1 on failure.
"""

import os
import sys
import struct
import json

sys.path.append(os.path.dirname(os.path.abspath(__file__)))
import export_hpmesh_to_glb as exporter
import glb_to_hpmesh as importer


def verify_d1_roundtrip():
    vanilla_hpmesh = ".diagnostics/vanilla_shirt.hpmesh"
    ske_path = "tools/ground_truth/thps7_human.ske"
    intermediate_glb = ".diagnostics/vanilla_shirt_roundtrip.glb"
    reimported_hpmesh = ".diagnostics/reimport_shirt.hpmesh"
    output_metrics = ".diagnostics/d1_roundtrip.json"

    print("=== D1 Roundtrip Verification ===")
    print(f"1. Exporting '{vanilla_hpmesh}' to '{intermediate_glb}'...")
    exporter.export_hpmesh_to_glb(vanilla_hpmesh, ske_path, intermediate_glb)

    print(f"2. Reimporting '{intermediate_glb}' to '{reimported_hpmesh}'...")
    importer.convert_glb_to_hpmesh(intermediate_glb, vanilla_hpmesh, reimported_hpmesh, part_name="shirt", rig="thaw")

    print(f"3. Comparing bones[4] and weights[4] vertex-by-vertex...")
    discrepancies = []
    total_verts = 0

    with open(vanilla_hpmesh, "rb") as f_orig, open(reimported_hpmesh, "rb") as f_rec:
        magic_orig, num_m_orig = struct.unpack("<4sI", f_orig.read(8))
        magic_rec, num_m_rec = struct.unpack("<4sI", f_rec.read(8))
        vsize_o = 56 if magic_orig == b"HPM3" else 44
        vsize_r = 56 if magic_rec == b"HPM3" else 44

        if num_m_orig != num_m_rec:
            print(f"FAIL: Submesh count mismatch! orig={num_m_orig}, rec={num_m_rec}")
            sys.exit(1)

        uv_mismatches = 0
        for mi in range(num_m_orig):
            # Read orig submesh header
            f_orig.seek(20, 1) # sphere
            p_o, ov_o, of_o, vcnt_o, fcnt_o, s0_o, s1_o = struct.unpack("<7I", f_orig.read(28))
            f_orig.seek(fcnt_o * 2, 1)
            uv_o = f_orig.read(vcnt_o * s1_o)

            # Read rec submesh header
            f_rec.seek(20, 1) # sphere
            p_r, ov_r, of_r, vcnt_r, fcnt_r, s0_r, s1_r = struct.unpack("<7I", f_rec.read(28))
            f_rec.seek(fcnt_r * 2, 1)
            uv_r = f_rec.read(vcnt_r * s1_r)

            if vcnt_o != vcnt_r:
                print(f"FAIL: Submesh {mi} vertex count mismatch: orig={vcnt_o}, rec={vcnt_r}")
                sys.exit(1)
            if uv_o != uv_r:
                uv_mismatches += 1

            b_off_o = 36 if vsize_o == 56 else 24
            w_off_o = 40 if vsize_o == 56 else 28
            b_off_r = 36 if vsize_r == 56 else 24
            w_off_r = 40 if vsize_r == 56 else 28

            for vi in range(vcnt_o):
                total_verts += 1
                raw_o = f_orig.read(vsize_o)
                raw_r = f_rec.read(vsize_r)

                b_o = struct.unpack_from("<4B", raw_o, b_off_o)
                w_o = struct.unpack_from("<4H", raw_o, w_off_o)

                b_r = struct.unpack_from("<4B", raw_r, b_off_r)
                w_r = struct.unpack_from("<4H", raw_r, w_off_r)

                if b_o != b_r or w_o != w_r:
                    disc = {
                        "submesh": mi,
                        "vert_idx": vi,
                        "orig_bones": list(b_o),
                        "orig_weights": list(w_o),
                        "rec_bones": list(b_r),
                        "rec_weights": list(w_r)
                    }
                    discrepancies.append(disc)

    result = {
        "gate": "D1",
        "description": "Roundtrip bone mapping, weight, and Stream 1 multi-UV bit-identity",
        "total_submeshes": num_m_orig,
        "total_vertices": total_verts,
        "discrepancies_count": len(discrepancies),
        "uv_submesh_mismatches": uv_mismatches,
        "discrepancies": discrepancies,
        "status": "PASS" if (len(discrepancies) == 0 and uv_mismatches == 0) else "FAIL"
    }

    os.makedirs(os.path.dirname(output_metrics) or ".", exist_ok=True)
    with open(output_metrics, "w") as f:
        json.dump(result, f, indent=2)

    print(f"Total vertices compared: {total_verts}")
    print(f"Discrepancies count: {len(discrepancies)}, UV submesh mismatches: {uv_mismatches}")
    print(f"Wrote metrics to '{output_metrics}'")

    if len(discrepancies) > 0 or uv_mismatches > 0:
        print(f"FAIL: {len(discrepancies)} bone/weight discrepancies, {uv_mismatches} UV mismatches!")
        sys.exit(1)
    else:
        print("PASS: D1 + R1.3 roundtrip gate bit-identical (0 discrepancies, 0 UV mismatches)!")
        sys.exit(0)


if __name__ == "__main__":
    verify_d1_roundtrip()
