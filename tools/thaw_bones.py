#!/usr/bin/env python3
"""
tools/thaw_bones.py
Canonical 52-bone hierarchy and strict joint resolver for THAW (thps7_human.ske).
"""

from typing import Dict, Optional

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
    15: "Bone_bicep_L_twist1",
    16: "Bone_bicep_L_twist2",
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
    27: "Bone_bicep_R_twist1",
    28: "Bone_bicep_R_twist2",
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

# 1. Exact canonical mapping
BONE_NAME_TO_INDEX: Dict[str, int] = {
    name: idx for idx, name in THPS7_HUMAN_BONE_NAMES.items()
}

# 2. Normalized mapping (lowercase, no underscores)
NORMALIZED_BONE_NAME_TO_INDEX: Dict[str, int] = {
    name.lower().replace("_", ""): idx for idx, name in THPS7_HUMAN_BONE_NAMES.items()
}

# 3. Explicit Mixamo / Humanoid mapping (used ONLY when --rig mixamo is specified)
MIXAMO_TO_THAW_BONE_MAP: Dict[str, int] = {
    "hips": 1,
    "pelvis": 1,
    "spine": 2,
    "spine1": 3,
    "spine2": 4,
    "chest": 4,
    "upperchest": 4,
    "neck": 29,
    "head": 30,
    "headtop_end": 30,
    "leftshoulder": 5,
    "leftarm": 6,
    "leftforearm": 7,
    "lefthand": 8,
    "lefthandthumb1": 13,
    "leftup_leg": 43,
    "leftupleg": 43,
    "leftleg": 44,
    "leftfoot": 45,
    "lefttoebase": 46,
    "rightshoulder": 17,
    "rightarm": 18,
    "rightforearm": 19,
    "righthand": 20,
    "righthandthumb1": 25,
    "rightup_leg": 39,
    "rightupleg": 39,
    "rightleg": 40,
    "rightfoot": 41,
    "righttoebase": 42,
}

# 4. Explicit PSX mapping (used ONLY when --rig psx is specified)
PSX_TO_THAW_BONE_MAP: Dict[str, int] = {
    "_rootjoint": 0,
    "hips_00": 1,
    "spine_01": 2,
    "chest_02": 4,
    "neck_03": 29,
    "head_04": 30,
    "shoulder.l_05": 5,
    "upper_arm.l_06": 6,
    "forearm.l_07": 7,
    "hand.l_08": 8,
    "thumb.l_09": 13,
    "shoulder.r_010": 17,
    "upper_arm.r_011": 18,
    "forearm.r_012": 19,
    "hand.r_013": 20,
    "thumb.r_014": 25,
    "thigh.l_015": 43,
    "shin.l_016": 44,
    "foot.l_017": 45,
    "toe.l_018": 46,
    "thigh.r_019": 39,
    "shin.r_020": 40,
    "foot.r_021": 41,
    "toe.r_022": 42,
}


def resolve_bone_name(joint_name: str, rig: str = "thaw") -> int:
    """
    Resolves a joint name to a THAW bone index 0..51.
    Strictly forbids default assignments or loose substring matching.
    """
    # 1. Exact canonical match
    if joint_name in BONE_NAME_TO_INDEX:
        return BONE_NAME_TO_INDEX[joint_name]

    # 2. Normalized canonical match
    norm = joint_name.lower().replace("_", "").replace(".", "").replace(" ", "")
    if norm in NORMALIZED_BONE_NAME_TO_INDEX:
        return NORMALIZED_BONE_NAME_TO_INDEX[norm]

    # 3. Optional explicit rig mapping
    if rig == "mixamo":
        if norm in MIXAMO_TO_THAW_BONE_MAP:
            return MIXAMO_TO_THAW_BONE_MAP[norm]
    elif rig == "psx":
        norm_psx = joint_name.lower()
        if norm_psx in PSX_TO_THAW_BONE_MAP:
            return PSX_TO_THAW_BONE_MAP[norm_psx]

    # Strict failure: NO fallback, NO default bone
    raise ValueError(
        f"ERROR: Joint '{joint_name}' (rig='{rig}') cannot be mapped to any canonical THAW bone (0..51)! "
        f"Available canonical names: {list(THPS7_HUMAN_BONE_NAMES.values())}"
    )
