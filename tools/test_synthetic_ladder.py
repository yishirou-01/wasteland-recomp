#!/usr/bin/env python3
"""
tools/test_synthetic_ladder.py
Task G: Synthetic triangle ladder for shirt_m_tshirt02.
Tests rungs: 1k, 2k, 4k, 8k, 16k, 32k, 64k, 128k triangles.
Evaluates serialization, asset header 16-bit bounds, and exact breaking points.
"""

import sys
import math
import struct
from pathlib import Path
from typing import List, Tuple

sys.path.append('tools')
import thaw_formats as tf
import build_mindy_phase2 as bmp2
import glb_to_thaw360 as g2t

def generate_cylinder_mesh(target_tris: int) -> Tuple[List[g2t.TransformedVertex], List[int]]:
    """
    Generates a cylinder/torso-shaped mesh with approximately target_tris triangles.
    Vertices are weighted to Bone 1 (Bone_Torso) with weight 1.0.
    """
    # Grid of slices and stacks: 2 triangles per quad
    # target_tris = 2 * slices * stacks
    slices = max(8, int(math.sqrt(target_tris * 2)))
    stacks = max(2, target_tris // (2 * slices))
    
    verts: List[g2t.TransformedVertex] = []
    tri_indices: List[int] = []
    
    radius = 6.0  # ~6 inches radius (torso scale)
    height = 16.0 # ~16 inches height
    y_base = 35.0 # waist height
    
    for stack in range(stacks + 1):
        v_coord = stack / stacks
        y = y_base + v_coord * height
        for sl in range(slices + 1):
            u_coord = sl / slices
            angle = u_coord * 2.0 * math.pi
            nx = math.cos(angle)
            nz = math.sin(angle)
            ny = 0.0
            px = nx * radius
            pz = nz * radius
            py = y
            # 1 influence: bone 1 (torso)
            verts.append(g2t.TransformedVertex(
                pos=(px, py, pz),
                normal=(nx, ny, nz),
                uv=(u_coord, v_coord),
                influences=[(1, 1.0)]
            ))
            
    # Generate triangle indices
    for stack in range(stacks):
        for sl in range(slices):
            i0 = stack * (slices + 1) + sl
            i1 = (stack + 1) * (slices + 1) + sl
            i2 = i0 + 1
            i3 = i1 + 1
            # Quad: (i0, i1, i2) and (i2, i1, i3)
            tri_indices.extend([i0, i1, i2, i2, i1, i3])
            if len(tri_indices) // 3 >= target_tris:
                break
        if len(tri_indices) // 3 >= target_tris:
            break
            
    return verts, tri_indices

def main():
    print("================================================================================")
    print("TASK G: SYNTHETIC TRIANGLE LADDER TEST (shirt_m_tshirt02)")
    print("================================================================================")
    
    # Load templates from vanilla ISO
    iso_root = Path("extracted_iso")
    mindy_xen_path = iso_root / "data/models/peds/ped_mindy/ped_mindy_xen.skin.xen"
    mindy_sd_path = iso_root / "data/models/peds/ped_mindy/ped_mindy.skin.xen"
    tmpl_scene = tf.parse_skin_xen(mindy_xen_path.read_bytes())
    tmpl_sd = tf.parse_skin_xen(mindy_sd_path.read_bytes())
    tmpl_mat = tmpl_scene.materials[0]
    
    rungs = [1000, 2000, 4000, 8000, 16000, 32000, 64000, 128000]
    
    mat_csum = 0xEF377C6D  # shirt_m_tshirt02 submesh 0 mat
    named_csum = 0x12345678
    tex_csum = 0x87654321
    sec_csum = 0x9ABCDEF0
    
    out_dir = Path("tools/out/synthetic_ladder")
    out_dir.mkdir(parents=True, exist_ok=True)
    
    summary = []
    
    for r in rungs:
        print(f"\n--- Testing Rung: {r:,} triangles ---")
        verts, tris = generate_cylinder_mesh(r)
        actual_tris = len(tris) // 3
        print(f"Generated mesh: {len(verts):,} verts, {actual_tris:,} triangles ({len(tris):,} indices)")
        
        # Check if exceeds 16-bit vertex limit
        if len(verts) >= 65536:
            err = f"BREAK: Vertex count {len(verts):,} >= 65,536 (exceeds sMesh uint16 vert_count)"
            print(f"  [FAIL] {err}")
            summary.append((r, len(verts), actual_tris, 0, 0, "FAIL", err))
            continue
            
        try:
            skin_bytes, stats = bmp2.build_single_mesh_skin_xen(
                verts_in=verts,
                tri_indices=tris,
                template_mat_1pass=tmpl_mat,
                template_scene_skin=tmpl_scene,
                template_sd_mesh_skin=tmpl_sd,
                mat_csum=mat_csum,
                named_csum=named_csum,
                tex_csum=tex_csum,
                sector_name_csum=sec_csum,
                max_bone_count=52,
                m_flags=0x00000042
            )
            out_file = out_dir / f"ladder_{r}.skin.xen"
            out_file.write_bytes(skin_bytes)
            strip_idx = stats["strip_indices"]
            print(f"  [PASS] Serialized: {len(skin_bytes):,} B, Strip Indices: {strip_idx:,}, Verts: {stats['verts']:,}")
            summary.append((r, stats['verts'], stats['tris'], strip_idx, len(skin_bytes), "PASS", "OK"))
        except Exception as e:
            err = f"BREAK: {type(e).__name__}: {e}"
            print(f"  [FAIL] {err}")
            summary.append((r, len(verts), actual_tris, 0, 0, "FAIL", err))
            
    print("\n================================================================================")
    print("SYNTHETIC LADDER SUMMARY TABLE")
    print("================================================================================")
    print(f"{'Rung':>8} | {'Verts':>7} | {'Tris':>7} | {'StripIdx':>8} | {'Size (B)':>10} | {'Status':>6} | {'Details'}")
    print("-" * 88)
    for r, v, t, s_idx, sz, status, det in summary:
        print(f"{r:>8,d} | {v:>7,d} | {t:>7,d} | {s_idx:>8,d} | {sz:>10,d} | {status:>6s} | {det}")
    print("================================================================================")

if __name__ == "__main__":
    main()
