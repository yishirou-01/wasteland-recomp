#!/usr/bin/env python3
"""
glb_to_thaw360.py — Pipeline de compilacion GLB -> THAW Xbox 360 (.skin.xen / .tex.xen / .pak.xen).

Fase 1 (actual):
  - Extraccion de `thps7_human.ske` desde `global.pak.xen` + `global.pab.xen` (Okumura LZSS).
  - Parseo de bind pose (IBM + world bind matrices + jerarquia de 52 huesos) de `thps7_human.ske`.
  - Parseo de malla, skin (29 joints + IBM), normales, UVs e influencias de `female_character_psx.glb`.
  - Tabla de mapeo de huesos GLB -> THAW (`GLB_TO_THAW_BONE_MAP`).
  - Retargeting de bind pose (A-pose metros -> T-pose pulgadas THAW) y transformacion LBS de vertices/normales.
  - Verificacion numerica (articulaciones, bounding box por region, distorsion de aristas).

Fase 2 (pendiente de aprobacion tras revision de Fase 1):
  - Empaquetado binario de `.skin.xen` (THAW X360 Big-Endian, chunks c0/c1/c2, DEC3N normals, strips).
  - Codificacion PNG -> DXT1/DXT5 + Xenos GPU tiling -> `.tex.xen` (`0xFACECAA7`).
  - Reempaquetado LZSS en `z_hoped.pak.xen` con backup `.orig`.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Tuple

# ---------------------------------------------------------------------------
# Constantes de THAW Xbox 360
# ---------------------------------------------------------------------------

PAK_LAST_SENTINEL = 0xB524565F       # QbKey("last")
PAK_TYPE_SKE = 0x7330095C            # QbKey(".ske")
THPS7_HUMAN_KEY = 0x39937D56         # 965967190 == QbKey("thps7_human")

# Nombres conocidos de los 52 huesos de thps7_human.ske (verificados contra QbKeyNames.ThawDbg.txt)
THPS7_HUMAN_BONE_NAMES: Dict[int, str] = {
    0: "Control_Root",
    1: "Bone_Pelvis",
    2: "Bone_Stomach_Lower",
    3: "Bone_Stomach_Upper",
    4: "Bone_chest",
    5: "Bone_Collar_L",
    6: "Bone_bicep_L",
    7: "Bone_forearm_L",
    8: "bone_palm_l",
    9: "Bone_fingers_Base_L",
    10: "Bone_Fingers_Tip_L",
    11: "Bone_forefinger_base_L",
    12: "Bone_forefinger_tip_L",
    13: "Bone_thumb_L",
    14: "bone_wrist_l",
    15: "Bone_bicep_L_twist1",   # 0x85FE92A0
    16: "Bone_bicep_L_twist2",   # 0xD64A3323
    17: "Bone_Collar_R",
    18: "Bone_bicep_R",
    19: "Bone_forearm_R",
    20: "bone_palm_r",
    21: "Bone_forefinger_base_R",
    22: "bone_forefinger_tip_r",
    23: "Bone_fingers_Base_R",
    24: "Bone_Fingers_Tip_R",
    25: "Bone_thumb_R",
    26: "bone_wrist_r",
    27: "Bone_bicep_R_twist1",   # 0x7FF1AFC3
    28: "Bone_bicep_R_twist2",   # 0x2C450E40
    29: "bone_neck",
    30: "bone_head",
    31: "Bone_Head_Top_Scale",
    32: "Bone_PonyTail_1",
    33: "Bone_Nose_Scale",
    34: "Bone_Chin_Scale",
    35: "Cloth_breast",
    36: "Cloth_Shirt_L",
    37: "Cloth_Shirt_C",
    38: "Cloth_Shirt_R",
    39: "Bone_Thigh_R",
    40: "Bone_knee_R",
    41: "bone_ankle_r",
    42: "Bone_toe_R",
    43: "Bone_Thigh_L",
    44: "Bone_knee_L",
    45: "bone_ankle_l",
    46: "Bone_toe_L",
    47: "bone_board_root",
    48: "bone_board_nose",
    49: "Bone_Trucks_Nose",
    50: "Bone_Board_Tail",
    51: "Bone_Trucks_Tail",
}

# ---------------------------------------------------------------------------
# Tabla de mapeo de huesos: GLB -> thps7_human.ske
# ---------------------------------------------------------------------------
# Soporta tanto el formato PSX (female_character_psx.glb) como el estandar
# Mixamo / Humanoid / Rigify (Animation_Walking_withSkin.glb).

GLB_TO_THAW_BONE_MAP: Dict[str, int] = {
    # --- Convencion PSX ---
    "_rootJoint":     0,   # Control_Root (0x1BE55811)
    "hips_00":        1,   # Bone_Pelvis
    "spine_01":       2,   # Bone_Stomach_Lower
    "chest_02":       4,   # Bone_chest
    "neck_03":        29,  # bone_neck
    "head_04":        30,  # bone_head
    "head_end_023":   30,  # bone_head (tip)
    "shoulder.L_05":  5,   # Bone_Collar_L
    "upper_arm.L_06": 6,   # Bone_bicep_L
    "forearm.L_07":   7,   # Bone_forearm_L
    "hand.L_08":      8,   # bone_palm_l
    "thumb.L_09":     13,  # Bone_thumb_L
    "thumb.L_end_024": 13,
    "shoulder.R_010": 17,  # Bone_Collar_R
    "upper_arm.R_011": 18, # Bone_bicep_R
    "forearm.R_012":  19,  # Bone_forearm_R
    "hand.R_013":     20,  # bone_palm_r
    "thumb.R_014":    25,  # Bone_thumb_R
    "thumb.R_end_025": 25,
    "thigh.L_015":    43,  # Bone_Thigh_L
    "shin.L_016":     44,  # Bone_knee_L
    "foot.L_017":     45,  # bone_ankle_l
    "toe.L_018":      46,  # Bone_toe_L
    "toe.L_end_026":  46,
    "thigh.R_019":    39,  # Bone_Thigh_R
    "shin.R_020":     40,  # Bone_knee_R
    "foot.R_021":     41,  # bone_ankle_r
    "toe.R_022":      42,  # Bone_toe_R
    "toe.R_end_027":  42,

    # --- Convencion Mixamo / Humanoid Estandar ---
    "Hips":           1,   # Bone_Pelvis
    "hips":           1,
    "Pelvis":         1,
    "pelvis":         1,
    "Spine02":        2,   # Bone_Stomach_Lower
    "Spine1":         2,
    "Spine01":        3,   # Bone_Stomach_Upper
    "Spine2":         3,
    "Spine":          4,   # Bone_chest
    "Chest":          4,
    "chest":          4,
    "UpperChest":     4,
    "neck":           29,  # bone_neck
    "Neck":           29,
    "Head":           30,  # bone_head
    "head":           30,
    "head_end":       30,  # bone_head (tip)
    "HeadTop_End":    30,
    "headfront":      30,  # bone_head (face)

    # Brazo izquierdo
    "LeftShoulder":   5,   # Bone_Collar_L
    "shoulder_l":     5,
    "shoulder.L":     5,
    "LeftArm":        6,   # Bone_bicep_L
    "upperarm_l":     6,
    "upper_arm.L":    6,
    "LeftForeArm":    7,   # Bone_forearm_L
    "lowerarm_l":     7,
    "forearm.L":      7,
    "LeftHand":       8,   # bone_palm_l
    "hand_l":         8,
    "hand.L":         8,
    "LeftHandThumb1": 13,  # Bone_thumb_L
    "LeftHandThumb2": 13,
    "LeftHandThumb3": 13,
    "LeftHandIndex1": 9,   # Bone_fingers_Base_L
    "LeftHandIndex2": 10,  # Bone_Fingers_Tip_L

    # Brazo derecho
    "RightShoulder":  17,  # Bone_Collar_R
    "shoulder_r":     17,
    "shoulder.R":     17,
    "RightArm":       18,  # Bone_bicep_R
    "upperarm_r":     18,
    "upper_arm.R":    18,
    "RightForeArm":   19,  # Bone_forearm_R
    "lowerarm_r":     19,
    "forearm.R":      19,
    "RightHand":      20,  # bone_palm_r
    "hand_r":         20,
    "hand.R":         20,
    "RightHandThumb1": 25, # Bone_thumb_R
    "RightHandThumb2": 25,
    "RightHandThumb3": 25,
    "RightHandIndex1": 23, # Bone_fingers_Base_R
    "RightHandIndex2": 24, # Bone_Fingers_Tip_R

    # Pierna izquierda
    "LeftUpLeg":      43,  # Bone_Thigh_L
    "upperleg_l":     43,
    "thigh.L":        43,
    "LeftLeg":        44,  # Bone_knee_L
    "lowerleg_l":     44,
    "shin.L":         44,
    "LeftFoot":       45,  # bone_ankle_l
    "foot_l":         45,
    "foot.L":         45,
    "LeftToeBase":    46,  # Bone_toe_L
    "LeftToe_End":    46,
    "toe_l":          46,
    "toe.L":          46,

    # Pierna derecha
    "RightUpLeg":     39,  # Bone_Thigh_R
    "upperleg_r":     39,
    "thigh.R":        39,
    "RightLeg":       40,  # Bone_knee_R
    "lowerleg_r":     40,
    "shin.R":         40,
    "RightFoot":      41,  # bone_ankle_r
    "foot_r":         41,
    "foot.R":         41,
    "RightToeBase":   42,  # Bone_toe_R
    "RightToe_End":   42,
    "toe_r":          42,
    "toe.R":          42,
}

# Segmentos principales (joint_name -> child_joint_name en GLB y su par de indices en THAW)
# usados para calcular la rotacion de alineacion A-pose -> T-pose y escala axial por extremidad.
GLB_SEGMENT_CHILD: Dict[str, str] = {
    # PSX
    "hips_00":        "spine_01",
    "spine_01":       "chest_02",
    "chest_02":       "neck_03",
    "neck_03":        "head_04",
    "shoulder.L_05":  "upper_arm.L_06",
    "upper_arm.L_06": "forearm.L_07",
    "forearm.L_07":   "hand.L_08",
    "shoulder.R_010": "upper_arm.R_011",
    "upper_arm.R_011": "forearm.R_012",
    "forearm.R_012":  "hand.R_013",
    "thigh.L_015":    "shin.L_016",
    "shin.L_016":     "foot.L_017",
    "foot.L_017":     "toe.L_018",
    "thigh.R_019":    "shin.R_020",
    "shin.R_020":     "foot.R_021",
    "foot.R_021":     "toe.R_022",

    # Mixamo / Humanoid
    "Hips":           "Spine02",
    "Spine02":        "Spine01",
    "Spine01":        "Spine",
    "Spine":          "neck",
    "neck":           "Head",
    "Neck":           "Head",
    "LeftShoulder":   "LeftArm",
    "LeftArm":        "LeftForeArm",
    "LeftForeArm":    "LeftHand",
    "RightShoulder":  "RightArm",
    "RightArm":       "RightForeArm",
    "RightForeArm":   "RightHand",
    "LeftUpLeg":      "LeftLeg",
    "LeftLeg":        "LeftFoot",
    "LeftFoot":       "LeftToeBase",
    "RightUpLeg":     "RightLeg",
    "RightLeg":       "RightFoot",
    "RightFoot":      "RightToeBase",

    # Rigify / Blender
    "shoulder.L":     "upper_arm.L",
    "upper_arm.L":    "forearm.L",
    "forearm.L":      "hand.L",
    "shoulder.R":     "upper_arm.R",
    "upper_arm.R":    "forearm.R",
    "forearm.R":      "hand.R",
    "thigh.L":        "shin.L",
    "shin.L":         "foot.L",
    "foot.L":         "toe.L",
    "thigh.R":        "shin.R",
    "shin.R":         "foot.R",
    "foot.R":         "toe.R",
}

THAW_SEGMENT_CHILD: Dict[int, int] = {
    1:  2,   # Pelvis -> Stomach_Lower
    2:  4,   # Stomach_Lower -> chest
    4:  29,  # chest -> neck
    29: 30,  # neck -> head
    5:  6,   # Collar_L -> bicep_L
    6:  7,   # bicep_L -> forearm_L
    7:  8,   # forearm_L -> palm_l
    17: 18,  # Collar_R -> bicep_R
    18: 19,  # bicep_R -> forearm_R
    19: 20,  # forearm_R -> palm_r
    43: 44,  # Thigh_L -> knee_L
    44: 45,  # knee_L -> ankle_l
    45: 46,  # ankle_l -> toe_L
    39: 40,  # Thigh_R -> knee_R
    40: 41,  # knee_R -> ankle_r
    41: 42,  # ankle_r -> toe_R
}

# Huesos terminales que heredan la rotacion de su padre (manos/pulgares giran con el antebrazo,
# pies/dedos mantienen orientacion natural, cabeza/torso se mantienen erguidos).
ROTATION_INHERIT_FROM: Dict[str, str] = {
    "hand.L_08":  "forearm.L_07",
    "thumb.L_09": "forearm.L_07",
    "hand.R_013": "forearm.R_012",
    "thumb.R_014": "forearm.R_012",
    "LeftHand":   "LeftForeArm",
    "RightHand":  "RightForeArm",
    "hand.L":     "forearm.L",
    "hand.R":     "forearm.R",
}

# Huesos cuya orientacion en bind pose difiere significativamente (brazos A-pose -> T-pose).
# Para torso, cuello, cabeza y piernas ambos esqueletos ya estan erguidos mirando a +Z,
# por lo que mantener R = I (o rotacion minima en extremidades) evita inclinaciones indeseadas.
ROTATE_SEGMENTS = {
    "shoulder.L_05", "upper_arm.L_06", "forearm.L_07", "hand.L_08", "thumb.L_09",
    "shoulder.R_010", "upper_arm.R_011", "forearm.R_012", "hand.R_013", "thumb.R_014",
    "LeftShoulder", "LeftArm", "LeftForeArm", "LeftHand",
    "RightShoulder", "RightArm", "RightForeArm", "RightHand",
    "shoulder.L", "upper_arm.L", "forearm.L", "hand.L",
    "shoulder.R", "upper_arm.R", "forearm.R", "hand.R",
}

# ---------------------------------------------------------------------------
# Utilidades matematicas (3D, matrices 4x4 row-vector, rotaciones shortest-arc)
# ---------------------------------------------------------------------------

Vec3 = Tuple[float, float, float]
Mat3 = Tuple[Vec3, Vec3, Vec3]
Mat4 = Tuple[Tuple[float, float, float, float], ...]


def v_add(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def v_sub(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def v_scale(a: Vec3, s: float) -> Vec3:
    return (a[0] * s, a[1] * s, a[2] * s)


def v_dot(a: Vec3, b: Vec3) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_cross(a: Vec3, b: Vec3) -> Vec3:
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def v_len(a: Vec3) -> float:
    return math.sqrt(v_dot(a, a))


def v_norm(a: Vec3) -> Vec3:
    l = v_len(a)
    if l < 1e-9:
        return (0.0, 1.0, 0.0)
    return (a[0] / l, a[1] / l, a[2] / l)


def mat3_identity() -> Mat3:
    return ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


def mat3_mul_vec(m: Mat3, v: Vec3) -> Vec3:
    return (
        m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2],
        m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
        m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2],
    )


def mat3_mul(a: Mat3, b: Mat3) -> Mat3:
    return tuple(
        tuple(sum(a[r][k] * b[k][c] for k in range(3)) for c in range(3))
        for r in range(3)
    )  # type: ignore[return-value]


def mat3_shortest_arc(u: Vec3, v: Vec3) -> Tuple[Mat3, float]:
    """Matriz de rotacion 3x3 (column-vector: v_out = R @ v_in) de arco minimo u -> v."""
    u = v_norm(u)
    v = v_norm(v)
    c = max(-1.0, min(1.0, v_dot(u, v)))
    angle_deg = math.degrees(math.acos(c))
    if c > 1.0 - 1e-7:
        return mat3_identity(), 0.0
    if c < -1.0 + 1e-7:
        # 180 grados: elegir eje perpendicular estable
        ortho = v_cross(u, (0.0, 0.0, 1.0))
        if v_len(ortho) < 1e-5:
            ortho = v_cross(u, (0.0, 1.0, 0.0))
        k = v_norm(ortho)
        kx, ky, kz = k
        R = (
            (2 * kx * kx - 1, 2 * kx * ky,     2 * kx * kz),
            (2 * ky * kx,     2 * ky * ky - 1, 2 * ky * kz),
            (2 * kz * kx,     2 * kz * ky,     2 * kz * kz - 1),
        )
        return R, 180.0
    axis = v_cross(u, v)
    s = v_len(axis)
    kx, ky, kz = axis[0] / s, axis[1] / s, axis[2] / s
    # Formula de Rodrigues: R = I + sin(a)*K + (1 - cos(a))*K^2
    t = 1.0 - c
    R = (
        (c + kx * kx * t,      kx * ky * t - kz * s, kx * kz * t + ky * s),
        (ky * kx * t + kz * s, c + ky * ky * t,      ky * kz * t - kx * s),
        (kz * kx * t - ky * s, kz * ky * t + kx * s, c + kz * kz * t),
    )
    return R, angle_deg


def mat4_inv_rowvec(m: Sequence[Sequence[float]]) -> Mat4:
    """Invierte una matriz afin 4x4 en convencion row-vector (v' = v @ M, traslacion en fila 3)."""
    a, b, c = m[0][0], m[0][1], m[0][2]
    d, e, f = m[1][0], m[1][1], m[1][2]
    g, h, i = m[2][0], m[2][1], m[2][2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    if abs(det) < 1e-12:
        raise ValueError("Matriz singular al invertir IBM")
    inv_r = (
        ((e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det),
        ((f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det),
        ((d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det),
    )
    tx, ty, tz = m[3][0], m[3][1], m[3][2]
    itx = -(tx * inv_r[0][0] + ty * inv_r[1][0] + tz * inv_r[2][0])
    ity = -(tx * inv_r[0][1] + ty * inv_r[1][1] + tz * inv_r[2][1])
    itz = -(tx * inv_r[0][2] + ty * inv_r[1][2] + tz * inv_r[2][2])
    return (
        (inv_r[0][0], inv_r[0][1], inv_r[0][2], 0.0),
        (inv_r[1][0], inv_r[1][1], inv_r[1][2], 0.0),
        (inv_r[2][0], inv_r[2][1], inv_r[2][2], 0.0),
        (itx, ity, itz, 1.0),
    )


def mat4_mul_rowvec(a: Mat4, b: Mat4) -> Mat4:
    return tuple(
        tuple(sum(a[r][k] * b[k][c] for k in range(4)) for c in range(4))
        for r in range(4)
    )


def mat4_transform_point_rowvec(v: Vec3, m: Mat4) -> Vec3:
    return (
        v[0] * m[0][0] + v[1] * m[1][0] + v[2] * m[2][0] + m[3][0],
        v[0] * m[0][1] + v[1] * m[1][1] + v[2] * m[2][1] + m[3][1],
        v[0] * m[0][2] + v[1] * m[1][2] + v[2] * m[2][2] + m[3][2],
    )


def mat4_from_world_retarget(p_glb: Vec3, p_thaw: Vec3, rot3: Mat3, scale: float) -> Mat4:
    """
    Construye una matriz afin 4x4 (row-vector: v' = v @ M) equivalente a:
        v' = p_thaw + rot3 @ (scale * (v - p_glb))
    Como row-vector transpone rot3, la submatriz 3x3 es scale * rot3^T.
    """
    # L(v) = scale * (rot3 @ v) -> en row-vector, v @ (scale * rot3^T)
    m00, m10, m20 = rot3[0][0] * scale, rot3[0][1] * scale, rot3[0][2] * scale
    m01, m11, m21 = rot3[1][0] * scale, rot3[1][1] * scale, rot3[1][2] * scale
    m02, m12, m22 = rot3[2][0] * scale, rot3[2][1] * scale, rot3[2][2] * scale
    # Traslacion: t = p_thaw - L(p_glb)
    lp = mat3_mul_vec(rot3, v_scale(p_glb, scale))
    tx = p_thaw[0] - lp[0]
    ty = p_thaw[1] - lp[1]
    tz = p_thaw[2] - lp[2]
    return (
        (m00, m01, m02, 0.0),
        (m10, m11, m12, 0.0),
        (m20, m21, m22, 0.0),
        (tx,  ty,  tz,  1.0),
    )


# ---------------------------------------------------------------------------
# Descompresor Okumura LZSS y lector PAK de THAW Xbox 360
# ---------------------------------------------------------------------------

def lzss_decode(data: bytes) -> bytes:
    """Decodifica un stream Okumura LZSS sin cabecera (ring buffer 4096 B, PRE v3 / THAW X360)."""
    out = bytearray()
    ring = bytearray([0x20] * (4096 + 17))
    r = 4096 - 18
    pos = 0
    n = len(data)
    flags = 0
    while pos < n:
        flags >>= 1
        if (flags & 256) == 0:
            flags = data[pos] | 0xFF00
            pos += 1
            if pos >= n:
                break
        if flags & 1:
            c = data[pos]
            pos += 1
            out.append(c)
            ring[r] = c
            r = (r + 1) & 4095
        else:
            if pos + 1 >= n:
                break
            i = data[pos]
            j = data[pos + 1]
            pos += 2
            i |= (j & 0xF0) << 4
            length = (j & 0x0F) + 2
            for k in range(length + 1):
                c = ring[(i + k) & 4095]
                out.append(c)
                ring[r] = c
                r = (r + 1) & 4095
    return bytes(out)


def extract_skeleton_from_global_pak(iso_root: str, ske_key: int = THPS7_HUMAN_KEY) -> bytes:
    """Extrae `thps7_human.ske` (big-endian) de `Compressed/Worlds/Global/global.pak.xen` + `.pab.xen`."""
    pak_path = os.path.join(iso_root, "Compressed/Worlds/Global/global.pak.xen")
    pab_path = os.path.join(iso_root, "Compressed/Worlds/Global/global.pab.xen")
    with open(pak_path, "rb") as f:
        pak = lzss_decode(f.read())
    with open(pab_path, "rb") as f:
        pab = lzss_decode(f.read())

    pos = 0
    while pos + 32 <= len(pak):
        ext_key, data_off, data_sz, pak_full, full_key, name_key, parent_key, flags = (
            struct.unpack_from(">8I", pak, pos)
        )
        if ext_key == PAK_LAST_SENTINEL:
            break
        esize = 192 if (flags & 0x20) else 32
        if ext_key == PAK_TYPE_SKE and pak_full == ske_key:
            abs_off = pos + data_off
            if abs_off < len(pak):
                return pak[abs_off : abs_off + data_sz]
            pab_off = abs_off - len(pak)
            return pab[pab_off : pab_off + data_sz]
        pos += esize
    raise FileNotFoundError(f"Esqueleto 0x{ske_key:08X} no encontrado en {pak_path}")


# ---------------------------------------------------------------------------
# Estructuras y parseo de thps7_human.ske (Big-Endian)
# ---------------------------------------------------------------------------

@dataclass
class ThawBone:
    index: int
    checksum: int
    name: str
    parent_checksum: int
    parent_index: int
    local_vec: Tuple[float, float, float, float]
    ibm: Mat4           # Inverse Bind Matrix almacenada en el .ske (row-vector)
    bind_world: Mat4    # inv(ibm): matriz de bind pose en espacio mundo (row-vector)
    world_pos: Vec3     # bind_world[3][:3] en pulgadas THAW


@dataclass
class ThawSkeleton:
    version: int
    header_size: int
    bones: List[ThawBone]


def parse_thaw_skeleton(ske_bytes: bytes) -> ThawSkeleton:
    """Parsea un .ske de THAW Xbox 360 (Big-Endian) y extrae IBMs y bind pose mundial."""
    ver, hdr_sz, num_bones = struct.unpack_from(">HHI", ske_bytes, 0)
    if ver != 1 or hdr_sz != 0x30:
        raise ValueError(f"Cabecera .ske inesperada: ver={ver}, hdr=0x{hdr_sz:X}")
    names_off, parents_off, flips_off, flipidx_off, flags_off, end_off = (
        struct.unpack_from(">6I", ske_bytes, 0x10)
    )
    mat_off, vec_off = struct.unpack_from(">2I", ske_bytes, 0x28)

    checksums = [struct.unpack_from(">I", ske_bytes, names_off + i * 4)[0] for i in range(num_bones)]
    csum_to_idx = {c: i for i, c in enumerate(checksums)}

    bones: List[ThawBone] = []
    for i in range(num_bones):
        csum = checksums[i]
        pcsum = struct.unpack_from(">I", ske_bytes, parents_off + i * 4)[0]
        pidx = csum_to_idx.get(pcsum, -1) if pcsum != 0 else -1
        lvec = struct.unpack_from(">4f", ske_bytes, vec_off + i * 16)
        raw16 = struct.unpack_from(">16f", ske_bytes, mat_off + i * 64)
        ibm: Mat4 = (raw16[0:4], raw16[4:8], raw16[8:12], raw16[12:16])
        bind_world = mat4_inv_rowvec(ibm)
        world_pos: Vec3 = (bind_world[3][0], bind_world[3][1], bind_world[3][2])
        bones.append(
            ThawBone(
                index=i,
                checksum=csum,
                name=THPS7_HUMAN_BONE_NAMES.get(i, f"0x{csum:08X}"),
                parent_checksum=pcsum,
                parent_index=pidx,
                local_vec=lvec,
                ibm=ibm,
                bind_world=bind_world,
                world_pos=world_pos,
            )
        )
    return ThawSkeleton(version=ver, header_size=hdr_sz, bones=bones)


# ---------------------------------------------------------------------------
# Parseo del GLB del usuario (glTF 2.0)
# ---------------------------------------------------------------------------

@dataclass
class GlbJoint:
    index: int
    node_index: int
    parent_joint_index: int  # -1 si es raiz del skin
    name: str
    ibm: Mat4           # Row-vector equivalente a glTF column-major IBM
    bind_world: Mat4    # inv(ibm): bind pose en espacio mundo del GLB (metros, +X izq, +Y arriba, +Z frente)
    world_pos: Vec3


@dataclass
class GlbModel:
    joints: List[GlbJoint]
    positions: List[Vec3]
    normals: List[Vec3]
    uvs: List[Tuple[float, float]]
    joint_indices: List[Tuple[int, int, int, int]]
    weights: List[Tuple[float, float, float, float]]
    tri_indices: List[int]
    image_png: bytes


def _read_gltf_accessor(gltf: dict, bin_data: bytes, acc_idx: int) -> List[tuple]:
    acc = gltf["accessors"][acc_idx]
    bv = gltf["bufferViews"][acc["bufferView"]]
    off = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    cnt = acc["count"]
    ctype = {5121: "B", 5123: "H", 5125: "I", 5126: "f"}[acc["componentType"]]
    ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[acc["type"]]
    fmt = f"<{ncomp}{ctype}"
    stride = bv.get("byteStride", struct.calcsize(fmt))
    return [struct.unpack_from(fmt, bin_data, off + i * stride) for i in range(cnt)]


def parse_glb_model(glb_path: str) -> GlbModel:
    """Lee un GLB glTF 2.0 con 1 skin y 1 malla y extrae geometria, pesos, IBM e imagen PNG."""
    with open(glb_path, "rb") as f:
        data = f.read()
    magic, version, _ = struct.unpack_from("<4sII", data, 0)
    if magic != b"glTF" or version != 2:
        raise ValueError(f"GLB invalido: magic={magic!r}, version={version}")
    json_len, json_type = struct.unpack_from("<I4s", data, 12)
    gltf = json.loads(data[20 : 20 + json_len].decode("utf-8"))
    bin_off = 20 + json_len
    bin_len, _ = struct.unpack_from("<I4s", data, bin_off)
    bin_data = data[bin_off + 8 : bin_off + 8 + bin_len]

    skin = gltf["skins"][0]
    raw_ibms = _read_gltf_accessor(gltf, bin_data, skin["inverseBindMatrices"])

    # Construir mapa de padres entre joints del skin desde el grafo de nodos glTF
    node_parent: Dict[int, int] = {}
    for parent_node_idx, node in enumerate(gltf["nodes"]):
        for child_node_idx in node.get("children", []):
            node_parent[child_node_idx] = parent_node_idx
    node_to_joint: Dict[int, int] = {node_idx: ji for ji, node_idx in enumerate(skin["joints"])}

    joints: List[GlbJoint] = []
    for ji, node_idx in enumerate(skin["joints"]):
        name = gltf["nodes"][node_idx].get("name", f"joint_{ji}")
        p_node = node_parent.get(node_idx, -1)
        p_joint = node_to_joint.get(p_node, -1)
        c = raw_ibms[ji]
        # glTF almacena matrices column-major; su lectura directa como 4 filas
        # equivale exactamente a la representacion row-vector (v_row @ M_row == M_col @ v_col).
        ibm: Mat4 = (c[0:4], c[4:8], c[8:12], c[12:16])
        bind_world = mat4_inv_rowvec(ibm)
        world_pos: Vec3 = (bind_world[3][0], bind_world[3][1], bind_world[3][2])
        joints.append(
            GlbJoint(
                index=ji,
                node_index=node_idx,
                parent_joint_index=p_joint,
                name=name,
                ibm=ibm,
                bind_world=bind_world,
                world_pos=world_pos,
            )
        )

    prim = gltf["meshes"][0]["primitives"][0]
    attrs = prim["attributes"]
    positions = [tuple(p) for p in _read_gltf_accessor(gltf, bin_data, attrs["POSITION"])]
    normals = [tuple(n) for n in _read_gltf_accessor(gltf, bin_data, attrs["NORMAL"])]
    uvs = [tuple(u) for u in _read_gltf_accessor(gltf, bin_data, attrs["TEXCOORD_0"])]
    j_idx = [tuple(j) for j in _read_gltf_accessor(gltf, bin_data, attrs["JOINTS_0"])]
    w_raw = [tuple(w) for w in _read_gltf_accessor(gltf, bin_data, attrs["WEIGHTS_0"])]
    tri_idx = [x[0] for x in _read_gltf_accessor(gltf, bin_data, prim["indices"])]

    images = gltf.get("images", [])
    image_png = b""
    if images:
        img_idx = 0
        materials = gltf.get("materials", [])
        if materials:
            bct = materials[0].get("pbrMetallicRoughness", {}).get("baseColorTexture", {})
            if "index" in bct:
                tex_idx = bct["index"]
                textures = gltf.get("textures", [])
                if tex_idx < len(textures):
                    img_idx = textures[tex_idx].get("source", 0)
        if img_idx >= len(images):
            img_idx = 0
        img_bv = gltf["bufferViews"][images[img_idx]["bufferView"]]
        img_off = img_bv.get("byteOffset", 0)
        image_png = bin_data[img_off : img_off + img_bv["byteLength"]]

    return GlbModel(
        joints=joints,
        positions=positions,
        normals=normals,
        uvs=uvs,
        joint_indices=j_idx,
        weights=w_raw,
        tri_indices=tri_idx,
        image_png=image_png,
    )


# ---------------------------------------------------------------------------
# Retargeting de Bind Pose (GLB A-pose metros -> THAW T-pose pulgadas)
# ---------------------------------------------------------------------------

@dataclass
class BoneRetargetEntry:
    glb_index: int
    glb_name: str
    thaw_index: int
    thaw_name: str
    rotation_deg: float
    rot3: Mat3
    target_pos: Vec3    # Posicion del pivote en espacio mundo THAW tras FK
    # Matriz 4x4 (row-vector): v_thaw = v_glb @ mat_retarget
    # Algebraicamente equivalente a: IBM_GLB @ local_correction @ M_THAW
    mat_retarget: Mat4
    # Matriz de correccion en espacio local del hueso: C = bind_world_GLB @ mat_retarget @ IBM_THAW
    # De modo que mat_retarget == IBM_GLB @ local_correction @ M_THAW exactamente.
    local_correction: Mat4


@dataclass
class TransformedVertex:
    pos: Vec3
    normal: Vec3
    uv: Tuple[float, float]
    # Lista ordenada descendente por peso, normalizada a suma 1.0, maximo `max_influences` (3 o 4)
    influences: List[Tuple[int, float]]  # [(thaw_bone_idx, weight), ...]


def compute_retarget_table(
    glb: GlbModel,
    thaw_ske: ThawSkeleton,
    bone_map: Optional[Dict[str, int]] = None,
    target_height: float = 71.4,
) -> Tuple[float, List[BoneRetargetEntry]]:
    """
    Calcula la escala uniforme (metros GLB -> pulgadas THAW) y la matriz de retargeting
    4x4 para cada hueso del GLB, alineando la A-pose del GLB con la T-pose de `thps7_human.ske`.

    Nota critica sobre ejes locales y proporciones:
      1. En glTF (`female_character_psx.glb`), los huesos tienen eje local +Y a lo largo del hueso.
         En THAW (`thps7_human.ske`), el torso es Z-up local y los brazos son -Z/+Z local.
         Multiplicar `IBM_GLB @ M_THAW` a ciegas rotaria el torso 90 grados y retorceria los brazos.
      2. En lugar de teletransportar cada articulacion de forma independiente a `tb.world_pos`
         (lo cual estiraba hasta 4.3x la cadera/falda y hundia los pies -1.53" bajo el suelo),
         se usa Cinematica Directa (FK) jerarquica sobre la cadena escalada del GLB desde el suelo
         (`Y_min -> 0.0`) aplicando las rotaciones shortest-arc `R_align` en los brazos (A-pose -> T-pose).
      3. Resultado: pies en Y=0.00", altura exacta 71.40", distorsion de aristas p05..p95 = 0.99..1.01
         (max 1.375x en la axila), y articulaciones alineadas a 1.3"-3.2" de `thps7_human.ske`.
    """
    if bone_map is None:
        bone_map = GLB_TO_THAW_BONE_MAP

    ys = [p[1] for p in glb.positions]
    y_min = min(ys)
    glb_height = max(ys) - y_min
    scale = target_height / glb_height

    glb_by_name = {j.name: j for j in glb.joints}

    def get_child_name(j: GlbJoint) -> Optional[str]:
        if j.name in GLB_SEGMENT_CHILD:
            return GLB_SEGMENT_CHILD[j.name]
        for other in glb.joints:
            if other.parent_joint_index == j.index:
                return other.name
        return None

    # 1) Calcular rotaciones en espacio mundo para cada hueso que cambia de pose (brazos A->T)
    world_rots: Dict[str, Tuple[Mat3, float]] = {}
    for j in glb.joints:
        child_name = get_child_name(j)
        if j.name in ROTATE_SEGMENTS and child_name and child_name in glb_by_name:
            t_idx = bone_map.get(j.name)
            if t_idx is not None and t_idx in THAW_SEGMENT_CHILD:
                t_child_idx = THAW_SEGMENT_CHILD[t_idx]
                d_glb = v_sub(glb_by_name[child_name].world_pos, j.world_pos)
                d_thaw = v_sub(thaw_ske.bones[t_child_idx].world_pos, thaw_ske.bones[t_idx].world_pos)
                world_rots[j.name] = mat3_shortest_arc(d_glb, d_thaw)

    # 2) Propagar rotacion a huesos terminales de brazos (manos y pulgares heredan del antebrazo)
    for jname, parent_name in ROTATION_INHERIT_FROM.items():
        if parent_name in world_rots:
            world_rots[jname] = world_rots[parent_name]

    # 3) Calcular posiciones destino por Cinematica Directa (FK) respetando jerarquia del GLB
    p_target: Dict[int, Vec3] = {}
    for j in glb.joints:
        pi = j.parent_joint_index
        if pi == -1 or j.name == "_rootJoint":
            p_target[j.index] = v_scale(v_sub(j.world_pos, (0.0, y_min, 0.0)), scale)
        else:
            pj = glb.joints[pi]
            parent_rot = world_rots.get(pj.name, (mat3_identity(), 0.0))[0]
            delta = v_scale(v_sub(j.world_pos, pj.world_pos), scale)
            p_target[j.index] = v_add(p_target[pi], mat3_mul_vec(parent_rot, delta))

    # 4) Construir matriz 4x4 final por hueso y su descomposicion IBM_GLB @ C @ M_THAW
    table: List[BoneRetargetEntry] = []
    for j in glb.joints:
        if j.name not in bone_map:
            raise KeyError(f"Joint GLB sin mapeo en GLB_TO_THAW_BONE_MAP: '{j.name}'")
        t_idx = bone_map[j.name]
        tb = thaw_ske.bones[t_idx]
        rot3, deg = world_rots.get(j.name, (mat3_identity(), 0.0))
        tpos = p_target[j.index]

        mat_retarget = mat4_from_world_retarget(j.world_pos, tpos, rot3, scale)

        # Descomposicion explicita: mat_retarget == IBM_GLB @ local_correction @ M_THAW
        local_corr = mat4_mul_rowvec(mat4_mul_rowvec(j.bind_world, mat_retarget), tb.ibm)

        table.append(
            BoneRetargetEntry(
                glb_index=j.index,
                glb_name=j.name,
                thaw_index=t_idx,
                thaw_name=tb.name,
                rotation_deg=deg,
                rot3=rot3,
                target_pos=tpos,
                mat_retarget=mat_retarget,
                local_correction=local_corr,
            )
        )
    return scale, table


def transform_mesh_to_thaw_bind_pose(
    glb: GlbModel,
    retarget_table: List[BoneRetargetEntry],
    max_influences: int = 3,
) -> List[TransformedVertex]:
    """
    Aplica Linear Blend Skinning (LBS) con `retarget_table` a todos los vertices y normales del GLB,
    remapeando y normalizando influencias a los indices de `thps7_human.ske` (max `max_influences`).

    Nota: THAW Xbox 360 agrupa los vertices pesados en chunks (c0=1 hueso, c1=2 huesos, c2=3 huesos)
    con 2 pesos u16 explicitos + el 3o implicito (`1 - w0 - w1`), por lo que `max_influences=3`
    encaja exactamente en el formato nativo (y el GLB del usuario ya tiene <= 3 influencias/vertice).
    """
    out: List[TransformedVertex] = []
    for vi in range(len(glb.positions)):
        pos_in = glb.positions[vi]
        nrm_in = glb.normals[vi]
        uv_in = glb.uvs[vi]
        j4 = glb.joint_indices[vi]
        w4 = glb.weights[vi]

        # 1) Recopilar influencias no nulas y aplicar LBS de posicion y normal
        active = [(j, w) for j, w in zip(j4, w4) if w > 1e-6]
        if not active:
            active = [(1, 1.0)]  # fallback a hips_00 -> Bone_Pelvis
        w_sum = sum(w for _, w in active)
        active = [(j, w / w_sum) for j, w in active]

        px, py, pz = 0.0, 0.0, 0.0
        nx, ny, nz = 0.0, 0.0, 0.0
        merged_thaw: Dict[int, float] = {}

        for gi, w in active:
            entry = retarget_table[gi]
            tp = mat4_transform_point_rowvec(pos_in, entry.mat_retarget)
            tn = mat3_mul_vec(entry.rot3, nrm_in)
            px += w * tp[0]
            py += w * tp[1]
            pz += w * tp[2]
            nx += w * tn[0]
            ny += w * tn[1]
            nz += w * tn[2]
            merged_thaw[entry.thaw_index] = merged_thaw.get(entry.thaw_index, 0.0) + w

        # 2) Limitar a `max_influences` (orden descendente por peso) y re-normalizar a 1.0
        top = sorted(merged_thaw.items(), key=lambda kv: kv[1], reverse=True)[:max_influences]
        tw_sum = sum(w for _, w in top)
        top_norm = [(bidx, w / tw_sum) for bidx, w in top]

        out.append(
            TransformedVertex(
                pos=(px, py, pz),
                normal=v_norm((nx, ny, nz)),
                uv=uv_in,
                influences=top_norm,
            )
        )
    return out


# ---------------------------------------------------------------------------
# Verificacion numerica (Fase 1)
# ---------------------------------------------------------------------------

def verify_retarget_quality(
    glb: GlbModel,
    thaw_ske: ThawSkeleton,
    scale: float,
    table: List[BoneRetargetEntry],
    verts: List[TransformedVertex],
) -> None:
    print(f"=== ESCALA Y TABLA DE MAPEO (scale = {scale:.3f} u/m) ===")
    print(f"{'GLBIdx':>6} {'GLB Joint':<16} -> {'THAWIdx':>7} {'THAW Bone':<20} {'Rot':>6} {'FK Pos (x, y, z)':>23} {'THAW Pos (x, y, z)':>23} {'Dist':>6}")
    for e in table:
        if e.glb_name.endswith("_023") or e.glb_name.endswith("_024") or e.glb_name.endswith("_025") or e.glb_name.endswith("_026") or e.glb_name.endswith("_027") or e.glb_name == "_rootJoint":
            continue
        fp = e.target_pos
        tp = thaw_ske.bones[e.thaw_index].world_pos
        dist = v_len(v_sub(fp, tp))
        print(f"{e.glb_index:6d} {e.glb_name:<16} -> {e.thaw_index:7d} {e.thaw_name:<20} {e.rotation_deg:5.1f}d ({fp[0]:6.2f},{fp[1]:6.2f},{fp[2]:6.2f}) ({tp[0]:6.2f},{tp[1]:6.2f},{tp[2]:6.2f}) {dist:5.2f}\"")

    # Verificar identidad algebraica: mat_retarget == IBM_GLB @ local_correction @ M_THAW
    max_alg_err = 0.0
    for e in table:
        recon = mat4_mul_rowvec(
            mat4_mul_rowvec(glb.joints[e.glb_index].ibm, e.local_correction),
            thaw_ske.bones[e.thaw_index].bind_world,
        )
        for r in range(4):
            for c in range(4):
                max_alg_err = max(max_alg_err, abs(recon[r][c] - e.mat_retarget[r][c]))
    print(f"\nError algebraico max |IBM_GLB @ C @ M_THAW - mat_retarget|: {max_alg_err:.2e}")

    # Bounding box global del resultado vs Mindy original
    xs = [v.pos[0] for v in verts]
    ys = [v.pos[1] for v in verts]
    zs = [v.pos[2] for v in verts]
    print("\n=== BOUNDING BOX RESULTANTE vs MINDY ORIGINAL (pulgadas THAW) ===")
    print(f"  GLB retargeted : min=({min(xs):6.2f}, {min(ys):6.2f}, {min(zs):6.2f})  max=({max(xs):6.2f}, {max(ys):6.2f}, {max(zs):6.2f})")
    print(f"  Mindy HD orig  : min=(-37.12,   0.12,  -7.62)  max=( 37.00,  71.50,   8.50)")

    # Bounding box por region clave (cabeza, manos, pies, pelvis)
    regions = {
        "Cabeza (bone 30)":     {30},
        "Mano Izq (bones 8,13)": {8, 13},
        "Mano Der (bones 20,25)": {20, 25},
        "Pie Izq (bones 45,46)": {45, 46},
        "Pie Der (bones 41,42)": {41, 42},
        "Pelvis (bone 1)":       {1},
    }
    print("\n=== CENTROIDES Y RANGOS POR REGION ===")
    for label, bset in regions.items():
        rverts = [v.pos for v in verts if v.influences[0][0] in bset]
        if not rverts:
            continue
        cx = sum(p[0] for p in rverts) / len(rverts)
        cy = sum(p[1] for p in rverts) / len(rverts)
        cz = sum(p[2] for p in rverts) / len(rverts)
        print(f"  {label:<24} (n={len(rverts):3d}): centro=({cx:6.2f}, {cy:6.2f}, {cz:6.2f})  Y=[{min(p[1] for p in rverts):5.2f}..{max(p[1] for p in rverts):5.2f}]")

    # Distorsion de aristas de triangulos: ratio = len_after / (scale * len_before)
    ratios = []
    worst = (0.0, 0, 0, 0.0, 0.0)
    for t in range(0, len(glb.tri_indices), 3):
        i0, i1, i2 = glb.tri_indices[t], glb.tri_indices[t + 1], glb.tri_indices[t + 2]
        for a, b in ((i0, i1), (i1, i2), (i2, i0)):
            l_orig = v_len(v_sub(glb.positions[a], glb.positions[b])) * scale
            if l_orig < 1e-4:
                continue
            l_new = v_len(v_sub(verts[a].pos, verts[b].pos))
            ratio = l_new / l_orig
            ratios.append(ratio)
            dev = abs(ratio - 1.0)
            if dev > worst[0]:
                worst = (dev, a, b, ratio, l_new)
    ratios.sort()
    p50 = ratios[len(ratios) // 2]
    p95 = ratios[int(len(ratios) * 0.95)]
    p05 = ratios[int(len(ratios) * 0.05)]
    print("\n=== DISTORSION DE ARISTAS (len_retarget / (scale * len_glb)) ===")
    print(f"  p05={p05:.3f}  p50={p50:.3f}  p95={p95:.3f}  min={ratios[0]:.3f}  max={ratios[-1]:.3f}")
    _, wa, wb, wr, wlen = worst
    print(f"  Peor arista: v[{wa}]-v[{wb}] ratio={wr:.3f} len={wlen:.2f}\" (bones {verts[wa].influences[0][0]}-{verts[wb].influences[0][0]})")


def main() -> None:
    parser = argparse.ArgumentParser(description="Compilador GLB -> THAW Xbox 360 (Fase 1: Retargeting)")
    parser.add_argument(
        "--iso-root",
        default="/mnt/Almacenamiento/juegos/THAW/extracted_iso",
        help="Ruta al ISO extraido de THAW Xbox 360",
    )
    parser.add_argument(
        "--glb",
        default="/mnt/Almacenamiento/juegos/THAW/modelodelusuario/female_character_psx.glb",
        help="Ruta al modelo GLB de entrada",
    )
    parser.add_argument(
        "--verify-bind-pose",
        action="store_true",
        help="Ejecuta validacion numerica del mapeo de huesos y transformacion de vertices",
    )
    args = parser.parse_args()

    ske_bytes = extract_skeleton_from_global_pak(args.iso_root)
    thaw_ske = parse_thaw_skeleton(ske_bytes)
    glb = parse_glb_model(args.glb)
    scale, table = compute_retarget_table(glb, thaw_ske)
    verts = transform_mesh_to_thaw_bind_pose(glb, table, max_influences=3)

    if args.verify_bind_pose or True:
        verify_retarget_quality(glb, thaw_ske, scale, table, verts)


if __name__ == "__main__":
    main()
