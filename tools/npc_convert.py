#!/usr/bin/env python3
"""
tools/npc_convert.py
Generalized GLB -> THAW High-Poly NPC asset compiler (HPM3 + HPTX + manifest.json).

Converts ANY rigged .glb character model (Mixamo, PSX, THAW, Rigify, multi-primitive)
into retargeted 52-bone THAW bind space (HPM3, 4 bone influences, Lengyel tangents) +
Xenos-tiled DXT1/DXT5 textures (.hptex) and registers it under mods/npcs/manifest.json.
"""

from __future__ import annotations

import argparse
import io
import json
import math
import struct
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parent
ROOT_DIR = TOOLS_DIR.parent
sys.path.insert(0, str(TOOLS_DIR))

import thaw_formats as tf
import thaw_bones as tb
import glb_to_thaw360 as g2t
import glb_to_hpmesh as g2h
import hptex


# Built-in target presets for known THAW NPCs (body target_skins + secondary hide_skins)
NPC_PRESETS: Dict[str, dict] = {
    "mindy": {
        "target_skins": [
            "0x8b14354a",  # ped_mindy.skin
            "0xfaac430d",  # ped_mindy_xen.skin
            "0xc500ed6a",  # Cut_Mindy_Body.skin
            "0x731aeb87",  # Cut_Mindy_Body_Sketch.skin
            "0xc23f601d",  # Ped_Mindy_Full.skin
        ],
        "hide_skins": [
            "0xfbc26909",  # ped_mindy_head.skin
            "0x261d0127",  # igc_mindy_head.skin
            "0x6b5a76cc",  # ped_mindy_head_xen.skin
            "0x2c9e45de",  # Cut_Mindy_Head.skin
        ],
        "hide_global": True,
        "hide_other_parts": True,
    },
    "kelly": {
        "target_skins": [
            "0xab5f6b00",  # Cut_Kelly_Body.skin
            "0x96da56ac",  # ped_kelly.skin
        ],
        "hide_skins": [
            "0x42c1c3b4",  # Cut_Kelly_Head.skin
            "0x1198d4cd",  # ped_kelly_head.skin
        ],
        "hide_global": True,
        "hide_other_parts": True,
    },
    "hollywood_skater": {
        "target_skins": ["0xf77eace4"],   # spawns at Tight Tiger Hollywood
        "hide_skins": ["0xb25f8ffc", "0x842405e5", "0x71e46697"],
        "keep_skins": ["0xf3eb3f5d"],     # keep skateboard!
        "hide_global": False,
        "hide_other_parts": True,
    },
    "barber": {
        "target_skins": ["0x02d11fcc", "0x3d033892", "0x8b5258c8"],   # ped_barber.skin
        "hide_skins": [],
        "hide_global": False,
        "hide_other_parts": True,
    },
    "boone": {
        "target_skins": ["0x68f375a1", "0xfa0702a9"],   # ped_boone.skin + Cut_Boone_Body.skin
        "hide_skins": ["0xe62ca1f0", "0xc6c3f7e5", "0x1399aa1d"],  # + Cut_Boone_Head.skin
        "hide_global": True,
        "hide_other_parts": True,
    },
    "murphy": {
        "target_skins": ["0x2eb285d0", "0xf813763e", "0x2870d79e"],   # ped_murphy.skin + Cut_Murphy_Body/FULL.skin
        "hide_skins": ["0x7383715c", "0x118dde8a"],  # + Cut_Murphy_Head.skin
        "hide_global": True,
        "hide_other_parts": True,
    },
}


CC_BASE_TO_THAW_BONE_MAP: Dict[str, int] = {
    "boneroot": 0, "hip": 1, "pelvis": 1,
    "waist": 2, "spine01": 3, "spine02": 4,
    "l_ribstwist": 4, "r_ribstwist": 4, "l_breast": 4, "r_breast": 4,
    "necktwist01": 29, "necktwist02": 29,
    "head": 30, "facialbone": 30, "jawroot": 30, "upperjaw": 30,
    "tongue01": 30, "tongue02": 30, "tongue03": 30,
    "teeth01": 30, "teeth02": 30, "r_eye": 30, "l_eye": 30,
    "l_clavicle": 5, "l_upperarm": 6, "l_elbowsharebone": 6,
    "l_upperarmtwist01": 6, "l_upperarmtwist02": 6,
    "l_forearm": 7, "l_forearmtwist01": 7, "l_forearmtwist02": 7,
    "l_hand": 8,
    "l_index1": 11, "l_index2": 12, "l_index3": 12,
    "l_mid1": 9, "l_ring1": 9, "l_pinky1": 9,
    "l_mid2": 10, "l_mid3": 10, "l_ring2": 10, "l_ring3": 10, "l_pinky2": 10, "l_pinky3": 10,
    "l_thumb1": 13, "l_thumb2": 13, "l_thumb3": 13,
    "r_clavicle": 17, "r_upperarm": 18, "r_elbowsharebone": 18,
    "r_upperarmtwist01": 18, "r_upperarmtwist02": 18,
    "r_forearm": 19, "r_forearmtwist01": 19, "r_forearmtwist02": 19,
    "r_hand": 20,
    "r_index1": 21, "r_index2": 22, "r_index3": 22,
    "r_mid1": 23, "r_ring1": 23, "r_pinky1": 23,
    "r_mid2": 24, "r_mid3": 24, "r_ring2": 24, "r_ring3": 24, "r_pinky2": 24, "r_pinky3": 24,
    "r_thumb1": 25, "r_thumb2": 25, "r_thumb3": 25,
    "l_thigh": 43, "l_thightwist01": 43, "l_thightwist02": 43,
    "l_calf": 44, "l_calftwist01": 44, "l_calftwist02": 44, "l_kneesharebone": 44,
    "l_foot": 45,
    "l_toebase": 46, "l_toebasesharebone": 46, "l_bigtoe1": 46,
    "l_indextoe1": 46, "l_midtoe1": 46, "l_ringtoe1": 46, "l_pinkytoe1": 46,
    "r_thigh": 39, "r_thightwist01": 39, "r_thightwist02": 39,
    "r_calf": 40, "r_calftwist01": 40, "r_calftwist02": 40, "r_kneesharebone": 40,
    "r_foot": 41,
    "r_toebase": 42, "r_toebasesharebone": 42, "r_bigtoe1": 42,
    "r_indextoe1": 42, "r_midtoe1": 42, "r_ringtoe1": 42, "r_pinkytoe1": 42,
}


HUMANOID_BONE_MAP: Dict[str, int] = {
    # Root / Pelvis / Spine / Head (MMD, VRChat, Unity, Sketchfab, Blender)
    "hips": 1, "pelvis": 1, "center": 1, "hip": 1,
    "spine": 2, "spine1": 2, "waist": 2, "lower_body": 1,
    "chest": 3, "spine2": 3, "upper_body": 3,
    "upper_chest": 4, "upperchest": 4, "spine3": 4, "spine03": 4,
    "neck": 29,
    "head": 30,
    # Left Arm
    "left_shoulder": 5, "shoulder_l": 5, "l_shoulder": 5, "leftshoulder": 5, "left_clavicle": 5,
    "left_arm": 6, "arm_l": 6, "l_arm": 6, "leftarm": 6, "left_upper_arm": 6, "left_upperarm": 6, "upper_arm_l": 6,
    "left_elbow": 7, "elbow_l": 7, "l_elbow": 7, "left_forearm": 7, "left_lower_arm": 7, "forearm_l": 7, "lower_arm_l": 7,
    "left_wrist": 8, "wrist_l": 8, "l_wrist": 8, "left_hand": 8, "hand_l": 8, "lefthand": 8,
    # Right Arm
    "right_shoulder": 17, "shoulder_r": 17, "r_shoulder": 17, "rightshoulder": 17, "right_clavicle": 17,
    "right_arm": 18, "arm_r": 18, "r_arm": 18, "rightarm": 18, "right_upper_arm": 18, "right_upperarm": 18, "upper_arm_r": 18,
    "right_elbow": 19, "elbow_r": 19, "r_elbow": 19, "right_forearm": 19, "right_lower_arm": 19, "forearm_r": 19, "lower_arm_r": 19,
    "right_wrist": 20, "wrist_r": 20, "r_wrist": 20, "right_hand": 20, "hand_r": 20, "righthand": 20,
    # Left Leg
    "left_leg": 43, "leg_l": 43, "l_leg": 43, "left_thigh": 43, "left_upper_leg": 43, "left_upleg": 43, "thigh_l": 43, "upper_leg_l": 43,
    "left_knee": 44, "knee_l": 44, "l_knee": 44, "left_calf": 44, "left_lower_leg": 44, "left_shin": 44, "calf_l": 44, "shin_l": 44, "lower_leg_l": 44,
    "left_ankle": 45, "ankle_l": 45, "l_ankle": 45, "left_foot": 45, "foot_l": 45, "leftfoot": 45,
    "left_toe": 46, "toe_l": 46, "l_toe": 46, "left_toebase": 46, "left_toes": 46,
    # Right Leg
    "right_leg": 39, "leg_r": 39, "r_leg": 39, "right_thigh": 39, "right_upper_leg": 39, "right_upleg": 39, "thigh_r": 39, "upper_leg_r": 39,
    "right_knee": 40, "knee_r": 40, "r_knee": 40, "right_calf": 40, "right_lower_leg": 40, "right_shin": 40, "calf_r": 40, "shin_r": 40, "lower_leg_r": 40,
    "right_ankle": 41, "ankle_r": 41, "r_ankle": 41, "right_foot": 41, "foot_r": 41, "rightfoot": 41,
    "right_toe": 42, "toe_r": 42, "r_toe": 42, "right_toebase": 42, "right_toes": 42,
}


def resolve_joint_to_thaw(
    joint_name: str,
    rig: str,
    parent_thaw_idx: int,
) -> int:
    """Resolve GLB joint name -> THAW Ped52 bone index with clean CC3/Mixamo/MMD/Sketchfab/PSX/ancestor fallbacks."""
    import re
    clean = joint_name.split(":")[-1]
    low = clean.lower()
    if low.startswith("cc_base_"):
        cc_key = re.sub(r"_\d+$", "", low[len("cc_base_"):])
        if cc_key in CC_BASE_TO_THAW_BONE_MAP:
            return CC_BASE_TO_THAW_BONE_MAP[cc_key]
    for cand in (joint_name, clean):
        if cand in g2t.GLB_TO_THAW_BONE_MAP:
            return g2t.GLB_TO_THAW_BONE_MAP[cand]
        try:
            return tb.resolve_bone_name(cand, rig=rig)
        except Exception:
            pass
    # Normalize spaces/dashes/dots and strip Sketchfab numeric suffixes (_04, _081, _001_0238)
    norm = re.sub(r"[\s.\-]+", "_", low).strip("_")
    stripped = re.sub(r"(_\d+)+$", "", norm)
    for key in (norm, stripped):
        if key in HUMANOID_BONE_MAP:
            return HUMANOID_BONE_MAP[key]
        if key in CC_BASE_TO_THAW_BONE_MAP:
            return CC_BASE_TO_THAW_BONE_MAP[key]
        for r in ("thaw", "mixamo", "psx"):
            try:
                return tb.resolve_bone_name(key, rig=r)
            except Exception:
                pass
    # Heuristic fallback for auxiliary fingers/face/hair/skirt bones -> attach to parent bone
    if parent_thaw_idx >= 0:
        return parent_thaw_idx
    return 1  # Bone_Pelvis


def build_npc_retarget_table(
    glb_joints: List[g2t.GlbJoint],
    joint_to_thaw: Dict[int, int],
    thaw_ske: g2t.ThawSkeleton,
    positions_all: List[Tuple[float, float, float]],
    target_height: float = 71.4,
) -> Tuple[float, List[g2t.BoneRetargetEntry]]:
    ys = [p[1] for p in positions_all]
    y_min = min(ys) if ys else 0.0
    glb_h = (max(ys) - y_min) if ys else 1.0
    scale = target_height / max(1e-5, glb_h)

    thaw_bones = {b.index: b for b in thaw_ske.bones}
    glb_by_thaw: Dict[int, g2t.GlbJoint] = {}
    for j in glb_joints:
        tb_idx = joint_to_thaw[j.index]
        glb_by_thaw.setdefault(tb_idx, j)

    # Shortest-arc A-pose -> T-pose arm alignment using THAW bone indices 6->7->8 (L) & 18->19->20 (R)
    world_rots: Dict[int, Tuple[g2t.Mat3, float]] = {}
    for bicep_idx, forearm_idx, palm_idx in ((6, 7, 8), (18, 19, 20)):
        if bicep_idx in glb_by_thaw and forearm_idx in glb_by_thaw and palm_idx in glb_by_thaw:
            jb = glb_by_thaw[bicep_idx]
            jf = glb_by_thaw[forearm_idx]
            jp = glb_by_thaw[palm_idx]

            d_glb_b = g2t.v_sub(jf.world_pos, jb.world_pos)
            d_thaw_b = g2t.v_sub(thaw_bones[forearm_idx].world_pos, thaw_bones[bicep_idx].world_pos)
            if g2t.v_len(d_glb_b) > 1e-5 and g2t.v_len(d_thaw_b) > 1e-5:
                r_b, deg_b = g2t.mat3_shortest_arc(d_glb_b, d_thaw_b)
                world_rots[jb.index] = (r_b, deg_b)

            d_glb_f = g2t.v_sub(jp.world_pos, jf.world_pos)
            d_thaw_f = g2t.v_sub(thaw_bones[palm_idx].world_pos, thaw_bones[forearm_idx].world_pos)
            if g2t.v_len(d_glb_f) > 1e-5 and g2t.v_len(d_thaw_f) > 1e-5:
                r_f, deg_f = g2t.mat3_shortest_arc(d_glb_f, d_thaw_f)
                world_rots[jf.index] = (r_f, deg_f)
                for cj in glb_joints:
                    cur = cj.index
                    while cur != -1:
                        if cur == jf.index:
                            world_rots[cj.index] = (r_f, deg_f)
                            break
                        cur = glb_joints[cur].parent_joint_index

    p_target: Dict[int, g2t.Vec3] = {}
    roots = [j for j in glb_joints if j.parent_joint_index == -1]
    queue = list(roots)
    for r in roots:
        p_target[r.index] = g2t.v_scale(g2t.v_sub(r.world_pos, (0.0, y_min, 0.0)), scale)
    while queue:
        curr = queue.pop(0)
        for ch in glb_joints:
            if ch.parent_joint_index == curr.index:
                rot = world_rots.get(curr.index, (g2t.mat3_identity(), 0.0))[0]
                delta = g2t.v_scale(g2t.v_sub(ch.world_pos, curr.world_pos), scale)
                p_target[ch.index] = g2t.v_add(p_target[curr.index], g2t.mat3_mul_vec(rot, delta))
                queue.append(ch)

    table: List[g2t.BoneRetargetEntry] = []
    for j in glb_joints:
        tb_idx = joint_to_thaw[j.index]
        tb_obj = thaw_bones[tb_idx]
        rot3, deg = world_rots.get(j.index, (g2t.mat3_identity(), 0.0))
        tpos = p_target[j.index]
        mat_retarget = g2t.mat4_from_world_retarget(j.world_pos, tpos, rot3, scale)
        local_corr = g2t.mat4_mul_rowvec(g2t.mat4_mul_rowvec(j.bind_world, mat_retarget), tb_obj.ibm)
        table.append(
            g2t.BoneRetargetEntry(
                glb_index=j.index,
                glb_name=j.name,
                thaw_index=tb_idx,
                thaw_name=tb_obj.name,
                rotation_deg=deg,
                rot3=rot3,
                target_pos=tpos,
                mat_retarget=mat_retarget,
                local_correction=local_corr,
            )
        )
    return scale, table


def split_primitive_if_needed(
    positions: List[Tuple[float, float, float]],
    normals: List[Tuple[float, float, float]],
    uvs: List[Tuple[float, float]],
    colors: List[Tuple[int, int, int, int]],
    influences: List[List[Tuple[int, float]]],
    tri_indices: List[int],
    max_verts_per_chunk: int = 60000,
):
    """Split large meshes > 60k vertices so 16-bit HPM3 submesh indices never overflow."""
    if len(positions) <= max_verts_per_chunk:
        yield (positions, normals, uvs, colors, influences, tri_indices)
        return

    # Bucket triangles sequentially into vertex-bounded chunks
    cur_map: Dict[int, int] = {}
    c_pos, c_nrm, c_uv, c_col, c_inf, c_tri = [], [], [], [], [], []
    for t in range(0, len(tri_indices) - 2, 3):
        tri = (tri_indices[t], tri_indices[t + 1], tri_indices[t + 2])
        new_verts = sum(1 for vi in tri if vi not in cur_map)
        if len(c_pos) + new_verts > max_verts_per_chunk and c_tri:
            yield (c_pos, c_nrm, c_uv, c_col, c_inf, c_tri)
            cur_map = {}
            c_pos, c_nrm, c_uv, c_col, c_inf, c_tri = [], [], [], [], [], []
        for vi in tri:
            if vi not in cur_map:
                cur_map[vi] = len(c_pos)
                c_pos.append(positions[vi])
                c_nrm.append(normals[vi])
                c_uv.append(uvs[vi])
                c_col.append(colors[vi])
                c_inf.append(influences[vi])
            c_tri.append(cur_map[vi])
    if c_tri:
        yield (c_pos, c_nrm, c_uv, c_col, c_inf, c_tri)


def _load_vanilla_skin_weights(
    vanilla_npc_id: Optional[str],
    iso_root: Path,
) -> Tuple[List[Tuple[float, float, float]], List[List[Tuple[int, float]]], float, float]:
    """
    Load vanilla THAW vertex positions (inches) and native 52-bone influences
    for a given Mod Studio npc_id (loose or packed .skin.xen).
    """
    if not vanilla_npc_id:
        return [], [], 0.0, 0.0
    studio_dir = TOOLS_DIR / "mod_studio"
    if str(studio_dir) not in sys.path:
        sys.path.insert(0, str(studio_dir))
    try:
        import vanilla_extractor as ve
        item = ve.find_catalog_item(vanilla_npc_id)
        if not item:
            return [], [], 0.0, 0.0
        if item.get("source") == "pak":
            pak_path = ve.COMPRESSED_DIR / item["pak_rel"]
            entries = ve._read_pak_entries(pak_path)
            skin_idx = int(item["skin_entry_idx"])
            sx = tf.parse_skin_xen(entries[skin_idx].payload)
        else:
            skin_path = ve.MODELS_DIR / item["skin_rel"]
            if not skin_path.is_file():
                return [], [], 0.0, 0.0
            sx = tf.parse_skin_xen(skin_path.read_bytes())
    except Exception:
        return [], [], 0.0, 0.0

    v_pos: List[Tuple[float, float, float]] = []
    v_inf: List[List[Tuple[int, float]]] = []
    min_y = 1e9
    max_y = -1e9
    for m in sx.meshes:
        for c in m.chunks:
            cb = c.bones
            for v in c.verts:
                px, py, pz = v.pos
                v_pos.append((px, py, pz))
                if py < min_y: min_y = py
                if py > max_y: max_y = py
                w0 = v.w0 / 65535.0
                w1 = v.w1 / 65535.0
                w2 = max(0.0, 1.0 - w0 - w1)
                merged: Dict[int, float] = {}
                for b_idx, wf in ((cb[0], w0), (cb[1], w1), (cb[2], w2)):
                    if wf > 1e-4:
                        bi = int(b_idx) if 0 <= int(b_idx) < 52 else 0
                        merged[bi] = merged.get(bi, 0.0) + wf
                if not merged:
                    merged[int(cb[0]) if 0 <= int(cb[0]) < 52 else 0] = 1.0
                tw = sum(merged.values()) or 1.0
                top4 = sorted(merged.items(), key=lambda kv: kv[1], reverse=True)[:4]
                v_inf.append([(b, w / tw) for b, w in top4])
    if not v_pos:
        return [], [], 0.0, 0.0
    return v_pos, v_inf, min_y, max_y


def _build_nearest_weight_fn(
    v_pos: List[Tuple[float, float, float]],
    v_inf: List[List[Tuple[int, float]]],
    thaw_ske,
):
    """Return fast callable (px, py, pz) -> [(bone, weight), ...] using spatial hash grid."""
    if v_pos:
        cell = 2.0
        grid: Dict[Tuple[int, int, int], List[int]] = {}
        for idx, (vx, vy, vz) in enumerate(v_pos):
            key = (int(math.floor(vx / cell)), int(math.floor(vy / cell)), int(math.floor(vz / cell)))
            grid.setdefault(key, []).append(idx)

        def _nearest(px: float, py: float, pz: float) -> List[Tuple[int, float]]:
            cx = int(math.floor(px / cell))
            cy = int(math.floor(py / cell))
            cz = int(math.floor(pz / cell))
            best_d2 = 1e30
            best_i = -1
            for r in (1, 2, 4):
                for dx in range(-r, r + 1):
                    for dy in range(-r, r + 1):
                        for dz in range(-r, r + 1):
                            bucket = grid.get((cx + dx, cy + dy, cz + dz))
                            if not bucket:
                                continue
                            for idx in bucket:
                                vx, vy, vz = v_pos[idx]
                                d2 = (px - vx) ** 2 + (py - vy) ** 2 + (pz - vz) ** 2
                                if d2 < best_d2:
                                    best_d2 = d2
                                    best_i = idx
                if best_i >= 0:
                    return v_inf[best_i]
            # Full fallback if vertex is far outside vanilla bounds
            for idx, (vx, vy, vz) in enumerate(v_pos):
                d2 = (px - vx) ** 2 + (py - vy) ** 2 + (pz - vz) ** 2
                if d2 < best_d2:
                    best_d2 = d2
                    best_i = idx
            return v_inf[best_i] if best_i >= 0 else [(1, 1.0)]

        return _nearest

    # Fallback: nearest 2 THAW bones by world_pos
    bone_pts = [(b.index, b.world_pos) for b in thaw_ske.bones]

    def _nearest_bone(px: float, py: float, pz: float) -> List[Tuple[int, float]]:
        dists = sorted(
            ((math.sqrt((px - bx) ** 2 + (py - by) ** 2 + (pz - bz) ** 2) + 1e-4, bi) for bi, (bx, by, bz) in bone_pts),
            key=lambda x: x[0],
        )[:2]
        inv = [(bi, 1.0 / d) for d, bi in dists]
        s = sum(w for _, w in inv) or 1.0
        return [(bi, w / s) for bi, w in inv]

    return _nearest_bone


def convert_npc_glb(
    glb_path: Path,
    npc_id: str,
    target_skins: List[str],
    hide_skins: List[str],
    hide_global: bool = False,
    hide_other_parts: bool = False,
    keep_skins: Optional[List[str]] = None,
    mods_root: Path = ROOT_DIR / "mods/npcs",
    iso_root: Path = ROOT_DIR / "extracted_iso",
    tex_size: int = 1024,
    target_height: float = 71.4,
    rig: str = "mixamo",
    stride1: int = 28,
    rotate_yaw_deg: float = 0.0,
    native_64bit: bool = False,
    vanilla_npc_id: Optional[str] = None,
) -> dict:
    gltf, bin_data = g2h.parse_glb(str(glb_path))
    has_skin = bool(gltf.get("skins"))
    nodes = gltf.get("nodes", [])

    # Collect all mesh primitives & positions
    all_positions: List[Tuple[float, float, float]] = []
    raw_primitives = []
    for mesh in gltf.get("meshes", []):
        for prim in mesh.get("primitives", []):
            attrs = prim["attributes"]
            pos = [tuple(p) for p in g2h.read_gltf_accessor(gltf, bin_data, attrs["POSITION"])]
            all_positions.extend(pos)
            raw_primitives.append((prim, pos))
    if not raw_primitives:
        raise ValueError(f"GLB '{glb_path}' contains no mesh primitives!")

    ske_bytes = g2t.extract_skeleton_from_global_pak(str(iso_root))
    thaw_ske = g2t.parse_thaw_skeleton(ske_bytes)

    table = None
    unrigged_scale = 1.0 / 0.0254
    unrigged_offset = (0.0, 0.0, 0.0)
    nearest_weight_fn = None

    if has_skin:
        skin = gltf["skins"][0]
        node_parent: Dict[int, int] = {}
        for pidx, n in enumerate(nodes):
            for cidx in n.get("children", []):
                node_parent[cidx] = pidx
        node_to_joint = {nidx: ji for ji, nidx in enumerate(skin["joints"])}

        raw_ibms = g2h.read_gltf_accessor(gltf, bin_data, skin["inverseBindMatrices"])
        glb_joints: List[g2t.GlbJoint] = []
        for ji, nidx in enumerate(skin["joints"]):
            name = nodes[nidx].get("name", f"joint_{ji}")
            p_node = node_parent.get(nidx, -1)
            p_joint = node_to_joint.get(p_node, -1)
            c = raw_ibms[ji]
            ibm = (c[0:4], c[4:8], c[8:12], c[12:16])
            bind_world = g2t.mat4_inv_rowvec(ibm)
            wpos = (bind_world[3][0], bind_world[3][1], bind_world[3][2])
            glb_joints.append(g2t.GlbJoint(ji, nidx, p_joint, name, ibm, bind_world, wpos))

        # Top-down pass to guarantee parent joint exists before fallback resolution
        resolved = {}
        remaining = list(range(len(glb_joints)))
        while remaining:
            progressed = False
            next_rem = []
            for ji in remaining:
                j = glb_joints[ji]
                if j.parent_joint_index == -1 or j.parent_joint_index in resolved:
                    pt = resolved.get(j.parent_joint_index, -1)
                    resolved[ji] = resolve_joint_to_thaw(j.name, rig, pt)
                    progressed = True
                else:
                    next_rem.append(ji)
            remaining = next_rem
            if not progressed:
                for ji in remaining:
                    resolved[ji] = resolve_joint_to_thaw(glb_joints[ji].name, rig, -1)
                break
        joint_to_thaw = resolved

        if abs(rotate_yaw_deg) > 1e-4:
            rad = math.radians(rotate_yaw_deg)
            ca, sa = math.cos(rad), math.sin(rad)
            def rot_y(v):
                return (v[0] * ca + v[2] * sa, v[1], -v[0] * sa + v[2] * ca)
            all_positions = [rot_y(p) for p in all_positions]
            for j in glb_joints:
                j.world_pos = rot_y(j.world_pos)
                j.bind_world = (
                    (*rot_y(j.bind_world[0][:3]), 0.0),
                    (*rot_y(j.bind_world[1][:3]), 0.0),
                    (*rot_y(j.bind_world[2][:3]), 0.0),
                    (*rot_y(j.bind_world[3][:3]), 1.0),
                )
                j.ibm = g2t.mat4_inv_rowvec(j.bind_world)

        scale, table = build_npc_retarget_table(
            glb_joints, joint_to_thaw, thaw_ske, all_positions, target_height=target_height
        )
    else:
        # Unrigged GLB (e.g. edited vanilla mesh exported from Mod Studio):
        # Align to vanilla skin bounds & transfer native 52-bone THAW weights from nearest vanilla vertex!
        if abs(rotate_yaw_deg) > 1e-4:
            rad = math.radians(rotate_yaw_deg)
            ca, sa = math.cos(rad), math.sin(rad)
            all_positions = [(p[0] * ca + p[2] * sa, p[1], -p[0] * sa + p[2] * ca) for p in all_positions]
        v_pos, v_inf, v_min_y, v_max_y = _load_vanilla_skin_weights(vanilla_npc_id or npc_id, iso_root)
        g_min_y = min(p[1] for p in all_positions)
        g_max_y = max(p[1] for p in all_positions)
        g_h = max(1e-4, g_max_y - g_min_y)
        unrigged_scale = target_height / g_h
        base_y = v_min_y if v_pos else 0.0
        unrigged_offset = (0.0, base_y - g_min_y * unrigged_scale, 0.0)
        nearest_weight_fn = _build_nearest_weight_fn(v_pos, v_inf, thaw_ske)
        scale = unrigged_scale
        # If replacing a body-only vanilla skin (<64.5 in, no head), preserve the vanilla animated head!
        if v_pos and v_max_y < 64.5 and (base_y + target_height) < 64.5 and hide_skins:
            hide_skins = []
            hide_global = False
            hide_other_parts = False

    npc_dir = mods_root / npc_id
    npc_dir.mkdir(parents=True, exist_ok=True)

    # Extract and encode unique GLB materials -> .hptex or native 64-bit PBR PNGs
    mats = gltf.get("materials", [])
    mat_to_tex_idx: Dict[int, int] = {}
    tex_rel_paths: List[str] = []
    normal_rel_paths: List[str] = []
    orm_rel_paths: List[str] = []
    submesh_tex_indices: List[int] = []

    def ensure_material_tex(mat_idx: int) -> Tuple[int, Tuple[float, float, float, float]]:
        su, sv, ou, ov = 1.0, 1.0, 0.0, 0.0
        if 0 <= mat_idx < len(mats):
            pbr = mats[mat_idx].get("pbrMetallicRoughness", {})
            bct = pbr.get("baseColorTexture", {})
            ext = bct.get("extensions", {}).get("KHR_texture_transform", {})
            if "scale" in ext:
                su, sv = float(ext["scale"][0]), float(ext["scale"][1])
            if "offset" in ext:
                ou, ov = float(ext["offset"][0]), float(ext["offset"][1])

        if mat_idx in mat_to_tex_idx:
            return mat_to_tex_idx[mat_idx], (su, sv, ou, ov)

        img = hptex.extract_glb_basecolor_image(glb_path, max(0, mat_idx))
        if img is None:
            mat_to_tex_idx[mat_idx] = -1
            return -1, (su, sv, ou, ov)

        t_idx = len(tex_rel_paths)
        if native_64bit:
            tex_name = f"{npc_id}_mat{t_idx}.png"
            tex_out = npc_dir / tex_name
            img.convert("RGBA").save(tex_out)
            nrm_img = hptex.extract_glb_pbr_texture(glb_path, max(0, mat_idx), "normalTexture")
            if nrm_img is not None:
                nrm_name = f"{npc_id}_mat{t_idx}_normal.png"
                nrm_img.convert("RGBA").save(npc_dir / nrm_name)
                normal_rel_paths.append(f"{npc_id}/{nrm_name}")
            else:
                normal_rel_paths.append("")
            orm_img = hptex.extract_glb_pbr_texture(glb_path, max(0, mat_idx), "metallicRoughnessTexture")
            if orm_img is not None:
                # Bake glTF pbrMetallicRoughness.metallicFactor & roughnessFactor into ORM channels
                # so CC3/Sketchfab materials with metallicFactor=0 and white B channel don't render black.
                pbr_mat = mats[mat_idx].get("pbrMetallicRoughness", {}) if 0 <= mat_idx < len(mats) else {}
                mf = float(pbr_mat.get("metallicFactor", 1.0))
                rf = float(pbr_mat.get("roughnessFactor", 1.0))
                orm_rgba = orm_img.convert("RGBA")
                if mf < 0.999 or rf < 0.999:
                    r_ch, g_ch, b_ch, a_ch = orm_rgba.split()
                    if rf < 0.999:
                        g_ch = g_ch.point(lambda v: int(min(255, max(0, round(v * rf)))))
                    if mf < 0.999:
                        b_ch = b_ch.point(lambda v: int(min(255, max(0, round(v * mf)))))
                    from PIL import Image as _PilImage
                    orm_rgba = _PilImage.merge("RGBA", (r_ch, g_ch, b_ch, a_ch))
                orm_name = f"{npc_id}_mat{t_idx}_orm.png"
                orm_rgba.save(npc_dir / orm_name)
                orm_rel_paths.append(f"{npc_id}/{orm_name}")
            else:
                orm_rel_paths.append("")
        else:
            tex_name = f"{npc_id}_mat{t_idx}.hptex"
            tex_out = npc_dir / tex_name
            hptex.encode_image_to_hptex(img, tex_out, size=tex_size, flip_v=False, fmt="auto")
            normal_rel_paths.append("")
            orm_rel_paths.append("")
        tex_rel_paths.append(f"{npc_id}/{tex_name}")
        mat_to_tex_idx[mat_idx] = t_idx
        return t_idx, (su, sv, ou, ov)

    processed_submeshes = []
    total_verts_out = 0
    total_tris_out = 0

    for prim, pos_raw in raw_primitives:
        attrs = prim["attributes"]
        mat_idx = prim.get("material", 0)
        tex_idx, (su, sv, ou, ov) = ensure_material_tex(mat_idx)

        if abs(rotate_yaw_deg) > 1e-4:
            rad = math.radians(rotate_yaw_deg)
            ca, sa = math.cos(rad), math.sin(rad)
            pos_raw = [(p[0] * ca + p[2] * sa, p[1], -p[0] * sa + p[2] * ca) for p in pos_raw]
            nrm_raw = [
                (n[0] * ca + n[2] * sa, n[1], -n[0] * sa + n[2] * ca)
                for n in g2h.read_gltf_accessor(gltf, bin_data, attrs["NORMAL"])
            ]
        else:
            nrm_raw = [tuple(n) for n in g2h.read_gltf_accessor(gltf, bin_data, attrs["NORMAL"])]

        uv_raw = [(u * su + ou, v * sv + ov) for u, v in g2h.read_gltf_accessor(gltf, bin_data, attrs["TEXCOORD_0"])]
        tri_indices = (
            [x[0] for x in g2h.read_gltf_accessor(gltf, bin_data, prim["indices"])]
            if "indices" in prim
            else list(range(len(pos_raw)))
        )

        if "COLOR_0" in attrs:
            col_acc = gltf["accessors"][attrs["COLOR_0"]]
            col_vals = g2h.read_gltf_accessor(gltf, bin_data, attrs["COLOR_0"])
            ctype = col_acc["componentType"]
            colors_raw = []
            for c in col_vals:
                if ctype == 5121:
                    colors_raw.append((int(c[0]), int(c[1]), int(c[2]), int(c[3]) if len(c) > 3 else 255))
                elif ctype == 5123:
                    colors_raw.append((int(c[0]) >> 8, int(c[1]) >> 8, int(c[2]) >> 8, (int(c[3]) >> 8) if len(c) > 3 else 255))
                else:
                    colors_raw.append((
                        max(0, min(255, int(round(c[0] * 255)))),
                        max(0, min(255, int(round(c[1] * 255)))),
                        max(0, min(255, int(round(c[2] * 255)))),
                        max(0, min(255, int(round(c[3] * 255)))) if len(c) > 3 else 255,
                    ))
        else:
            colors_raw = [(0x80, 0x80, 0x80, 0x80)] * len(pos_raw)

        pos_thaw, nrm_thaw, inf_thaw = [], [], []
        if has_skin and "JOINTS_0" in attrs and "WEIGHTS_0" in attrs:
            j_raw = g2h.read_gltf_accessor(gltf, bin_data, attrs["JOINTS_0"])
            w_raw = g2h.read_gltf_accessor(gltf, bin_data, attrs["WEIGHTS_0"])
            # Apply LBS retargeting in double/float using ALL 4 weights
            for p_in, n_in, j4, w4 in zip(pos_raw, nrm_raw, j_raw, w_raw):
                active = [(j, w) for j, w in zip(j4, w4) if w > 1e-6] or [(0, 1.0)]
                w_sum = sum(w for _, w in active)
                active = [(j, w / w_sum) for j, w in active]
                px = py = pz = nx = ny = nz = 0.0
                merged: Dict[int, float] = {}
                for gi, wf in active:
                    ent = table[gi]
                    tp = g2t.mat4_transform_point_rowvec(p_in, ent.mat_retarget)
                    tn = g2t.mat3_mul_vec(ent.rot3, n_in)
                    px += wf * tp[0]; py += wf * tp[1]; pz += wf * tp[2]
                    nx += wf * tn[0]; ny += wf * tn[1]; nz += wf * tn[2]
                    merged[ent.thaw_index] = merged.get(ent.thaw_index, 0.0) + wf
                top4 = sorted(merged.items(), key=lambda kv: kv[1], reverse=True)[:4]
                tw = sum(w for _, w in top4) or 1.0
                pos_thaw.append((px, py, pz))
                nrm_thaw.append(g2t.v_norm((nx, ny, nz)))
                inf_thaw.append([(b, w / tw) for b, w in top4])
        else:
            ox, oy, oz = unrigged_offset
            for p_in, n_in in zip(pos_raw, nrm_raw):
                px = p_in[0] * unrigged_scale + ox
                py = p_in[1] * unrigged_scale + oy
                pz = p_in[2] * unrigged_scale + oz
                pos_thaw.append((px, py, pz))
                nrm_thaw.append(g2t.v_norm(n_in))
                inf_thaw.append(nearest_weight_fn(px, py, pz))

        chunks = (
            [(pos_thaw, nrm_thaw, uv_raw, colors_raw, inf_thaw, tri_indices)]
            if native_64bit
            else split_primitive_if_needed(
                pos_thaw, nrm_thaw, uv_raw, colors_raw, inf_thaw, tri_indices
            )
        )
        for c_pos, c_nrm, c_uv, c_col, c_inf, c_tri in chunks:
            tan_thaw = g2h.compute_thaw_tangents(c_pos, c_nrm, c_uv, c_tri)
            n_v = len(c_pos)
            xs = [p[0] for p in c_pos]
            ys = [p[1] for p in c_pos]
            zs = [p[2] for p in c_pos]
            mcx = 0.5 * (min(xs) + max(xs))
            mcy = 0.5 * (min(ys) + max(ys))
            mcz = 0.5 * (min(zs) + max(zs))
            mrad = max(math.sqrt((p[0] - mcx) ** 2 + (p[1] - mcy) ** 2 + (p[2] - mcz) ** 2) for p in c_pos)

            num_uv_pairs = max(1, (stride1 - 4) // 8)
            p_uvs = bytearray()
            p_verts = []
            for vi in range(n_v):
                u_val, v_val = c_uv[vi]
                v_uv = bytearray(struct.pack("<4B", *c_col[vi]))
                for _ in range(num_uv_pairs):
                    v_uv += struct.pack(">2f", u_val, v_val)
                while len(v_uv) < stride1:
                    v_uv += b"\x00"
                p_uvs += v_uv

                bones = [0, 0, 0, 0]
                weights_u16 = [0, 0, 0, 0]
                w_acc = 0
                for idx, (tb_idx, wf) in enumerate(c_inf[vi]):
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
            total_verts_out += n_v
            total_tris_out += len(c_tri) // 3

    hpmesh_name = f"{npc_id}.hpmesh"
    hpmesh_path = npc_dir / hpmesh_name
    use_hpm4 = native_64bit or any(sm["vcnt"] > 65535 for sm in processed_submeshes)
    with open(hpmesh_path, "wb") as f:
        f.write(b"HPM4" if use_hpm4 else b"HPM3")
        f.write(struct.pack("<I", len(processed_submeshes)))
        for sm in processed_submeshes:
            mcx, mcy, mcz, mrad = sm["sphere"]
            f.write(struct.pack("<4fI", mcx, mcy, mcz, mrad, 0x00000042))
            f.write(struct.pack("<7I", 4, 0, 0, sm["vcnt"], sm["fcnt"], 20, sm["stride1"]))
            idx_fmt = "I" if use_hpm4 else "H"
            f.write(struct.pack(f"<{len(sm['indices'])}{idx_fmt}", *sm["indices"]))
            f.write(sm["uv_bytes"])
            for pos, nrm, tan, bones, weights_u16, rn, rt in sm["verts"]:
                f.write(struct.pack("<3f3f3f4B4H2I", *pos, *nrm, *tan, *bones, *weights_u16, rn, rt))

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
    }
    if any(normal_rel_paths):
        new_entry["normal_textures"] = normal_rel_paths
    if any(orm_rel_paths):
        new_entry["orm_textures"] = orm_rel_paths
    npcs = [e for e in manifest.get("npcs", []) if e.get("id") != npc_id]
    npcs.append(new_entry)
    manifest["npcs"] = npcs
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    return {
        "npc_id": npc_id,
        "glb": str(glb_path),
        "scale_in_per_unit": round(scale, 4),
        "submeshes": len(processed_submeshes),
        "total_verts": total_verts_out,
        "total_tris": total_tris_out,
        "textures": tex_rel_paths,
        "target_skins": target_skins,
        "hide_skins": hide_skins,
        "manifest": str(manifest_path),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Convert a rigged GLB into a THAW High-Poly NPC entry")
    ap.add_argument("--glb", required=True, help="Input .glb model path")
    ap.add_argument("--id", required=True, help="NPC ID / folder name under mods/npcs/")
    ap.add_argument("--preset", choices=sorted(NPC_PRESETS.keys()), help="Use built-in THAW NPC preset")
    ap.add_argument("--target-skin", action="append", default=[], help="Target .skin checksum (0x...) or name/path")
    ap.add_argument("--hide-skin", action="append", default=[], help="Secondary .skin checksum/name to hide (e.g. head)")
    ap.add_argument("--keep-skin", action="append", default=[], help="Secondary .skin checksum/name to keep when --hide-other-parts is set (e.g. skateboard)")
    ap.add_argument("--hide-global", action="store_true", help="Hide hide-skins even across CModels")
    ap.add_argument("--hide-other-parts", action="store_true", help="Auto-hide all other skins on the same CModel instance (except --keep-skin)")
    ap.add_argument("--tex-size", type=int, default=1024, help="Texture size (512, 1024, 2048)")
    ap.add_argument("--height", type=float, default=71.4, help="Target THAW height in inches (default 71.4)")
    ap.add_argument("--rig", default="mixamo", choices=["mixamo", "psx", "thaw"], help="Primary bone naming fallback")
    ap.add_argument("--yaw", type=float, default=0.0, help="Rotate model yaw degrees around +Y if needed")
    ap.add_argument("--native-64bit", action="store_true", help="Emit HPM4 (32-bit indices, unlimited verts) + full-res PNG textures for Vulkan native GPU skinning")
    ap.add_argument("--vanilla-npc-id", default=None, help="Optional Mod Studio NPC ID for auto-transferring bone weights when input GLB has no skeleton")
    args = ap.parse_args()

    targets = list(args.target_skin)
    hides = list(args.hide_skin)
    keeps = list(args.keep_skin)
    hide_global = args.hide_global
    hide_other_parts = args.hide_other_parts
    if args.preset:
        p = NPC_PRESETS[args.preset]
        if not targets:
            targets = list(p["target_skins"])
        if not hides:
            hides = list(p["hide_skins"])
        if not keeps:
            keeps = list(p.get("keep_skins", []))
        hide_global = hide_global or bool(p.get("hide_global", False))
        hide_other_parts = hide_other_parts or bool(p.get("hide_other_parts", False))

    if not targets:
        raise SystemExit("Must specify --preset or at least one --target-skin")

    res = convert_npc_glb(
        glb_path=Path(args.glb),
        npc_id=args.id,
        target_skins=targets,
        hide_skins=hides,
        hide_global=hide_global,
        hide_other_parts=hide_other_parts,
        keep_skins=keeps,
        tex_size=args.tex_size,
        target_height=args.height,
        rig=args.rig,
        rotate_yaw_deg=args.yaw,
        native_64bit=args.native_64bit,
        vanilla_npc_id=args.vanilla_npc_id,
    )
    print(json.dumps(res, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
