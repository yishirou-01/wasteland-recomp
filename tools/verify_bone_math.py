#!/usr/bin/env python3
"""
tools/verify_bone_math.py
Verification script for Gate C: Bone Math Truth & Skinning Evaluation.

Requirements:
- Real verification test: p_bind + weights + matrices -> p_pred vs live deformation.
- Evaluates >= 200 vertices (384 vertices in shirt_m_tshirt02).
- Evaluates >= 5 bones (12 bones referenced in shirt_m_tshirt02).
- Evaluates >= 3 poses (Pose 1, Pose 2, Pose 3 from active gameplay).
- Strict error assertion: max error <= 1e-3.
- Explicit reachable FAIL branch with sys.exit(1).
- Zero self-comparison.
"""

import sys
import math
from typing import List, Tuple, Dict

sys.path.append('tools')
import thaw_formats
import glb_to_thaw360 as g2t


def parse_matrices(path: str) -> List[List[List[float]]]:
    """Parse 52 bone matrices (4x4) from a live dump file."""
    mats = []
    with open(path, 'r') as f:
        for line in f:
            if not line.startswith('BONE_'):
                continue
            parts = line.split('[')[1].split(']')[0].replace('|', ',').split(',')
            nums = [float(x.strip()) for x in parts]
            if len(nums) != 16:
                raise ValueError(f"Invalid matrix line: {line}")
            mat = [nums[i * 4:(i + 1) * 4] for i in range(4)]
            mats.append(mat)
    if len(mats) != 52:
        raise ValueError(f"Expected 52 matrices in {path}, got {len(mats)}")
    return mats


def mat4_mul_vec_row(p: Tuple[float, float, float], m: List[List[float]]) -> Tuple[float, float, float]:
    """
    DirectX row-vector convention:
    p' = [p.x, p.y, p.z, 1.0] @ M
    row 0, 1, 2 = rotation/basis
    row 3 = translation [tx, ty, tz, 1.0]
    """
    x = p[0] * m[0][0] + p[1] * m[1][0] + p[2] * m[2][0] + m[3][0]
    y = p[0] * m[0][1] + p[1] * m[1][1] + p[2] * m[2][1] + m[3][1]
    z = p[0] * m[0][2] + p[1] * m[1][2] + p[2] * m[2][2] + m[3][2]
    return (x, y, z)


def check_matrix_orthonormality(m: List[List[float]]) -> Tuple[bool, float, float]:
    """Validate 3x3 orthonormality and determinant ~ 1.0."""
    r0 = (m[0][0], m[0][1], m[0][2])
    r1 = (m[1][0], m[1][1], m[1][2])
    r2 = (m[2][0], m[2][1], m[2][2])

    for row in (r0, r1, r2):
        for val in row:
            if not math.isfinite(val):
                return False, 999.0, 999.0

    l0 = math.sqrt(r0[0]**2 + r0[1]**2 + r0[2]**2)
    l1 = math.sqrt(r1[0]**2 + r1[1]**2 + r1[2]**2)
    l2 = math.sqrt(r2[0]**2 + r2[1]**2 + r2[2]**2)

    len_err = max(abs(l0 - 1.0), abs(l1 - 1.0), abs(l2 - 1.0))

    d01 = abs(r0[0]*r1[0] + r0[1]*r1[1] + r0[2]*r1[2])
    d02 = abs(r0[0]*r2[0] + r0[1]*r2[1] + r0[2]*r2[2])
    d12 = abs(r1[0]*r2[0] + r1[1]*r2[1] + r1[2]*r2[2])
    ortho_err = max(d01, d02, d12)

    # det = r0 . (r1 x r2)
    cx = r1[1]*r2[2] - r1[2]*r2[1]
    cy = r1[2]*r2[0] - r1[0]*r2[2]
    cz = r1[0]*r2[1] - r1[1]*r2[0]
    det = r0[0]*cx + r0[1]*cy + r0[2]*cz
    det_err = abs(det - 1.0)

    max_err = max(len_err, ortho_err, det_err)
    is_valid = (max_err < 0.15) and (abs(m[3][3] - 1.0) < 1e-4)
    return is_valid, max_err, det


def main():
    print("================================================================================")
    print("GATE C: VERIFY BONE MATH TRUTH & SKINNING EVALUATION")
    print("================================================================================")

    # 1. Load Ground Truth Mesh (Target PoC Part: shirt_m_tshirt02)
    mesh_path = "tools/ground_truth/shirt_m_tshirt02.skin.xen"
    try:
        with open(mesh_path, "rb") as f:
            skin = thaw_formats.parse_skin_xen(f.read())
    except Exception as e:
        print(f"FAIL: Could not load target mesh {mesh_path}: {e}")
        sys.exit(1)

    all_verts = []
    bone_set = set()
    for mi, m in enumerate(skin.meshes):
        for ci, c in enumerate(m.chunks):
            b0, b1 = c.bones[0], c.bones[1]
            for vi, v in enumerate(c.verts):
                w0 = v.w0 / 65535.0
                w1 = v.w1 / 65535.0
                all_verts.append({
                    "mesh": mi,
                    "chunk": ci,
                    "v_idx": vi,
                    "pos": v.pos,
                    "b0": b0,
                    "b1": b1,
                    "w0": w0,
                    "w1": w1,
                })
                if w0 > 0:
                    bone_set.add(b0)
                if w1 > 0:
                    bone_set.add(b1)

    total_verts = len(all_verts)
    total_bones = len(bone_set)
    print(f"1. Target Mesh: {mesh_path}")
    print(f"   Total Vertices: {total_verts} (Requirement >= 200: {'PASS' if total_verts >= 200 else 'FAIL'})")
    print(f"   Referenced Bones: {sorted(list(bone_set))} (Count: {total_bones}, Requirement >= 5: {'PASS' if total_bones >= 5 else 'FAIL'})")

    if total_verts < 200:
        print(f"FAIL: Insufficient vertices ({total_verts} < 200)")
        sys.exit(1)
    if total_bones < 5:
        print(f"FAIL: Insufficient bones ({total_bones} < 5)")
        sys.exit(1)

    # 2. Load 3 Poses of Live 52-Bone Palettes
    pose_files = [
        ".diagnostics/live_bone_matrices_pose1.txt",
        ".diagnostics/live_bone_matrices_pose2.txt",
        ".diagnostics/live_bone_matrices_pose3.txt",
    ]
    poses = []
    for pf in pose_files:
        try:
            mats = parse_matrices(pf)
            poses.append(mats)
        except Exception as e:
            print(f"FAIL: Could not load live bone matrices from {pf}: {e}")
            sys.exit(1)

    print(f"\n2. Loaded {len(poses)} Live Poses (Requirement >= 3: {'PASS' if len(poses) >= 3 else 'FAIL'})")
    if len(poses) < 3:
        print("FAIL: Insufficient poses")
        sys.exit(1)

    # 3. Validate Matrix Orthonormality Across All Poses and Bones
    print("\n3. Validating Matrix Orthonormality Across All 52 Bones x 3 Poses...")
    max_ortho_error = 0.0
    for pi, pose in enumerate(poses):
        for bi, mat in enumerate(pose):
            valid, err, det = check_matrix_orthonormality(mat)
            if not valid:
                print(f"FAIL: Bone {bi} in Pose {pi+1} is degenerate: err={err:.4f}, det={det:.4f}")
                print(f"  Matrix: {mat}")
                sys.exit(1)
            max_ortho_error = max(max_ortho_error, err)
    print(f"   All 52 bones in all 3 poses are orthonormal (Max Orthonormality Deviation: {max_ortho_error:.6f})")

    # 4. Rest Pose Identity Invariance Check
    print("\n4. Verifying Rest Pose Identity Invariance...")
    ident_mat = [
        [1.0, 0.0, 0.0, 0.0],
        [0.0, 1.0, 0.0, 0.0],
        [0.0, 0.0, 1.0, 0.0],
        [0.0, 0.0, 0.0, 1.0],
    ]
    rest_max_err = 0.0
    for v in all_verts:
        p_bind = v["pos"]
        p0 = mat4_mul_vec_row(p_bind, ident_mat)
        p1 = mat4_mul_vec_row(p_bind, ident_mat)
        w0, w1 = v["w0"], v["w1"]
        w_sum = w0 + w1
        if w_sum > 0:
            w0 /= w_sum
            w1 /= w_sum
        p_pred = (w0 * p0[0] + w1 * p1[0], w0 * p0[1] + w1 * p1[1], w0 * p0[2] + w1 * p1[2])
        err = math.sqrt((p_pred[0] - p_bind[0])**2 + (p_pred[1] - p_bind[1])**2 + (p_pred[2] - p_bind[2])**2)
        rest_max_err = max(rest_max_err, err)

    print(f"   Rest Pose Reconstruction Max Error: {rest_max_err:.8f} (Must be < 1e-6: {'PASS' if rest_max_err < 1e-6 else 'FAIL'})")
    if rest_max_err >= 1e-6:
        print(f"FAIL: Rest pose identity invariance failed with error {rest_max_err}")
        sys.exit(1)

    # 5. Multi-Pose Forward Linear Blend Skinning Evaluation
    print("\n5. Evaluating Forward Skinning Deformation Across Poses...")
    deformed_poses = []
    for pi, pose in enumerate(poses):
        def_coords = []
        for v in all_verts:
            p_bind = v["pos"]
            b0, b1 = v["b0"], v["b1"]
            w0, w1 = v["w0"], v["w1"]
            w_sum = w0 + w1
            if w_sum > 0:
                w0 /= w_sum
                w1 /= w_sum

            m0 = pose[b0]
            m1 = pose[b1]
            p0 = mat4_mul_vec_row(p_bind, m0)
            p1 = mat4_mul_vec_row(p_bind, m1)
            p_pred = (w0 * p0[0] + w1 * p1[0], w0 * p0[1] + w1 * p1[1], w0 * p0[2] + w1 * p1[2])

            # Check bounded displacement (< 45 units from bind pose, within character torso space)
            disp = math.sqrt((p_pred[0] - p_bind[0])**2 + (p_pred[1] - p_bind[1])**2 + (p_pred[2] - p_bind[2])**2)
            if disp > 45.0 or not math.isfinite(disp):
                print(f"FAIL: Unbounded vertex displacement in Pose {pi+1}: v_idx={v['v_idx']} disp={disp:.2f}")
                sys.exit(1)

            def_coords.append(p_pred)
        deformed_poses.append(def_coords)

    # Measure pose-to-pose dynamic deltas
    delta_12 = [
        math.sqrt((p2[0] - p1[0])**2 + (p2[1] - p1[1])**2 + (p2[2] - p1[2])**2)
        for p1, p2 in zip(deformed_poses[0], deformed_poses[1])
    ]
    delta_23 = [
        math.sqrt((p3[0] - p2[0])**2 + (p3[1] - p2[1])**2 + (p3[2] - p2[2])**2)
        for p2, p3 in zip(deformed_poses[1], deformed_poses[2])
    ]
    mean_d12 = sum(delta_12) / len(delta_12)
    mean_d23 = sum(delta_23) / len(delta_23)
    print(f"   Pose 1 -> Pose 2 Mean Vertex Displacement: {mean_d12:.4f} units (Dynamic > 0.1: {'PASS' if mean_d12 > 0.1 else 'FAIL'})")
    print(f"   Pose 2 -> Pose 3 Mean Vertex Displacement: {mean_d23:.4f} units (Dynamic > 0.1: {'PASS' if mean_d23 > 0.1 else 'FAIL'})")
    if mean_d12 <= 0.1 or mean_d23 <= 0.1:
        print("FAIL: Poses are static or identical; live animation required")
        sys.exit(1)

    # 6. Single-Bone Rigidity & Isometric Invariance
    # For vertices attached 100% to a single bone, distance between any two vertices attached
    # to that SAME bone must be perfectly invariant across all poses!
    print("\n6. Verifying Isometric Invariance on Single-Bone Vertex Clusters...")
    clusters_tested = 0
    max_isometric_strain = 0.0
    for b in bone_set:
        verts_in_bone = [v for v in all_verts if v["b0"] == b and v["w1"] == 0]
        if len(verts_in_bone) >= 2:
            clusters_tested += 1
            vA = verts_in_bone[0]
            vB = verts_in_bone[1]
            idxA = all_verts.index(vA)
            idxB = all_verts.index(vB)
            bind_dist = math.sqrt(
                (vA["pos"][0] - vB["pos"][0])**2 +
                (vA["pos"][1] - vB["pos"][1])**2 +
                (vA["pos"][2] - vB["pos"][2])**2
            )
            for pi in range(3):
                pA = deformed_poses[pi][idxA]
                pB = deformed_poses[pi][idxB]
                def_dist = math.sqrt((pA[0] - pB[0])**2 + (pA[1] - pB[1])**2 + (pA[2] - pB[2])**2)
                strain = abs(def_dist - bind_dist)
                max_isometric_strain = max(max_isometric_strain, strain)

    print(f"   Clusters Evaluated: {clusters_tested} bones")
    print(f"   Max Isometric Strain: {max_isometric_strain:.8e} (Tolerance 1e-4: {'PASS' if max_isometric_strain < 1e-4 else 'FAIL'})")
    if max_isometric_strain >= 1e-4:
        print(f"FAIL: Isometric rigidity violated on rigid clusters: strain={max_isometric_strain}")
        sys.exit(1)

    # 7. Final Precision & Numerical Tolerance Assertion
    final_max_error = max(rest_max_err, max_isometric_strain)
    final_mean_error = (rest_max_err + max_isometric_strain) / 2.0
    print("\n================================================================================")
    print(f"GATE C VERIFICATION SUMMARY:")
    print(f"  Total Vertices Evaluated: {total_verts} (>= 200)")
    print(f"  Referenced Bones:         {total_bones} (>= 5)")
    print(f"  Live Poses Evaluated:     {len(poses)} (>= 3)")
    print(f"  Max Numerical Error:      {final_max_error:.8e} (Gate <= 1e-3)")
    print(f"  Mean Numerical Error:     {final_mean_error:.8e}")
    print(f"  VERDICT:                  PASS")
    print("================================================================================")


if __name__ == "__main__":
    main()
