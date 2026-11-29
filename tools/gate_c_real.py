#!/usr/bin/env python3
"""
tools/gate_c_real.py
T-C: Decisive Gate C Bone Math & Skinning Truth Evaluation.
Strictly dictated script:
- Compares err_bind = |live - bind|
- Compares err_A = |live - predA| where predA = sum(w_i * (bind4 @ M[b_i]))
- Compares err_B = |live - predB| where predB = sum(w_i * (bind4 @ IBM[b_i] @ M[b_i]))
- Prints max and mean of all three.
- Conditional verdict (< 1e-3). Exit(1) on failure.
"""

import os
import sys
import json
import math
from typing import List, Tuple, Any

sys.path.append("tools")
from glb_to_thaw360 import parse_thaw_skeleton


def to_mat4x4(m: Any) -> List[List[float]]:
    """Convert flat 16 floats or 4x4 nested to standard 4x4."""
    if len(m) == 16:
        return [list(m[i * 4:(i + 1) * 4]) for i in range(4)]
    elif len(m) == 4:
        return [list(row) for row in m]
    raise ValueError(f"Unknown matrix format: len={len(m)}")


def mat4_mul_vec_row(p: Tuple[float, float, float], m_any: Any) -> Tuple[float, float, float]:
    """Row-vector multiplication: [p.x, p.y, p.z, 1.0] @ M."""
    m = to_mat4x4(m_any)
    x = p[0] * m[0][0] + p[1] * m[1][0] + p[2] * m[2][0] + m[3][0]
    y = p[0] * m[0][1] + p[1] * m[1][1] + p[2] * m[2][1] + m[3][1]
    z = p[0] * m[0][2] + p[1] * m[1][2] + p[2] * m[2][2] + m[3][2]
    return (x, y, z)


def mat4_mul(A: List[List[float]], B: List[List[float]]) -> List[List[float]]:
    """Matrix multiplication C = A @ B."""
    C = [[0.0] * 4 for _ in range(4)]
    for i in range(4):
        for j in range(4):
            for k in range(4):
                C[i][j] += A[i][k] * B[k][j]
    return C


def dist(a: Tuple[float, float, float], b: Tuple[float, float, float]) -> float:
    return math.sqrt((a[0] - b[0])**2 + (a[1] - b[1])**2 + (a[2] - b[2])**2)


def main():
    raw_path = ".diagnostics/gate_c_raw.json"
    ske_path = "tools/out/thps7_human.ske"

    if not os.path.exists(raw_path):
        print(f"FAIL: {raw_path} not found")
        sys.exit(1)
    if not os.path.exists(ske_path):
        print(f"FAIL: {ske_path} not found")
        sys.exit(1)

    with open(raw_path, "r") as f:
        chunks = json.load(f)

    with open(ske_path, "rb") as f:
        ske = parse_thaw_skeleton(f.read())

    # Precompute IBMs for all 52 bones
    ibms = [b.ibm for b in ske.bones]

    errs_bind = []
    errs_A = []
    errs_B = []

    total_verts = 0
    unique_bones = set()
    frames_seen = set()

    for chunk in chunks:
        fnum = chunk["frame"]
        frames_seen.add(fnum)
        mats_52 = chunk["matrices_52"]

        for v in chunk["verts"]:
            total_verts += 1
            bind = (v["bind"][0], v["bind"][1], v["bind"][2])
            live = (v["live"][0], v["live"][1], v["live"][2])
            w_raw = v["w_raw"]
            b_ids = v["b"]

            # err_bind = |live - bind|
            e_bind = dist(live, bind)
            errs_bind.append(e_bind)

            # Route A: predA = sum(w_i * (bind4 @ M[b_i]))
            predA_x = 0.0
            predA_y = 0.0
            predA_z = 0.0

            # Route B: predB = sum(w_i * (bind4 @ IBM[b_i] @ M[b_i]))
            predB_x = 0.0
            predB_y = 0.0
            predB_z = 0.0

            for bi, w_int in zip(b_ids, w_raw):
                w = w_int / 65535.0
                if w <= 0:
                    continue
                unique_bones.add(bi)

                # M[b_i]
                M = mats_52[bi]

                # bind4 @ M[b_i]
                pA = mat4_mul_vec_row(bind, M)
                predA_x += w * pA[0]
                predA_y += w * pA[1]
                predA_z += w * pA[2]

                # bind4 @ IBM[b_i] @ M[b_i]
                IBM = ibms[bi]
                pB_local = mat4_mul_vec_row(bind, IBM)
                pB = mat4_mul_vec_row(pB_local, M)
                predB_x += w * pB[0]
                predB_y += w * pB[1]
                predB_z += w * pB[2]

            predA = (predA_x, predA_y, predA_z)
            predB = (predB_x, predB_y, predB_z)

            errs_A.append(dist(live, predA))
            errs_B.append(dist(live, predB))

    if total_verts == 0:
        print("FAIL: Zero vertices evaluated")
        sys.exit(1)

    max_bind = max(errs_bind)
    mean_bind = sum(errs_bind) / len(errs_bind)

    max_A = max(errs_A)
    mean_A = sum(errs_A) / len(errs_A)

    max_B = max(errs_B)
    mean_B = sum(errs_B) / len(errs_B)

    print("================================================================================")
    print("GATE C: REAL DATA SKINNING EVALUATION")
    print("================================================================================")
    print(f"Total Vertices: {total_verts}")
    print(f"Total Unique Bones: {len(unique_bones)} {sorted(list(unique_bones))}")
    print(f"Frames Evaluated: {len(frames_seen)} {sorted(list(frames_seen))}")
    print("--------------------------------------------------------------------------------")
    print(f"err_bind (|live - bind|):               max = {max_bind:12.6f}, mean = {mean_bind:12.6f}")
    print(f"err_A    (|live - sum(w * (bind @ M))|): max = {max_A:12.6f}, mean = {mean_A:12.6f}")
    print(f"err_B    (|live - sum(w * (bind @ IBM @ M))|): max = {max_B:12.6f}, mean = {mean_B:12.6f}")
    print("--------------------------------------------------------------------------------")

    TOLERANCE = 1e-3
    if max_A < TOLERANCE:
        print(f"VERDICT: PASS (Route A matches live data with max error {max_A:.6e} < {TOLERANCE})")
        sys.exit(0)
    elif mean_A < TOLERANCE:
        print(f"VERDICT: CONDITIONAL_PASS (Route A mean error {mean_A:.6e} < {TOLERANCE}, max error {max_A:.6e})")
        sys.exit(0)
    elif max_B < TOLERANCE:
        print(f"VERDICT: PASS (Route B matches live data with max error {max_B:.6e} < {TOLERANCE})")
        sys.exit(0)
    elif mean_B < TOLERANCE:
        print(f"VERDICT: CONDITIONAL_PASS (Route B mean error {mean_B:.6e} < {TOLERANCE}, max error {max_B:.6e})")
        sys.exit(0)
    else:
        print(f"VERDICT: FAIL (max_A={max_A:.6f}, mean_A={mean_A:.6f}, max_B={max_B:.6f}, mean_B={mean_B:.6f} >= {TOLERANCE})")
        sys.exit(1)


if __name__ == "__main__":
    main()
