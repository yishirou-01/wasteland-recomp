#!/usr/bin/env python3
"""
tools/mod_studio/skater_manager.py

Standardized manager for unlimited independent reTHAWed custom skaters in THAW:
  - Canonical folder: mods/skaters/<skater-folder>/
    (each skater folder contains skater.ini, *.skin.wpc, *.tex.wpc, and optional portrait image)
  - Non-destructive vanilla backups stored in .cache/mod_studio/vanilla_skaters_paks/
    (zero dependency on external backup directories!)
  - Dynamically extends master_skater_list (skater_profile.qb.xen), enables native
    HScrollingMenu horizontal scrolling (skateshop.qb.xen), packs 32x64 DXT5 portraits
    (z_mainmenu.pak.xen + zone_sizes_xen.qb.xen), and syncs data/compress.toc.xen
    for ANY number of installed skaters (0, 1, 10, 50+).
  - Supports uploading reTHAWed .zip packages, deleting skaters, syncing from disk,
    and 1-click restore to 100% vanilla.
"""

from __future__ import annotations

import configparser
import copy
import io
import json
import os
import re
import shutil
import struct
import sys
import zipfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from PIL import Image, ImageDraw, ImageOps

REPO_ROOT = Path(__file__).resolve().parents[2]
DATA_ROOT = Path(os.environ["THAW_DATA_DIR"]).resolve() if os.environ.get("THAW_DATA_DIR") else REPO_ROOT
TOOLS_DIR = REPO_ROOT / "tools"
STUDIO_DIR = Path(__file__).resolve().parent
for _p in (str(TOOLS_DIR), str(STUDIO_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import thaw_formats as tf
import board_manager as bm
import hptex

ISO_ROOT = DATA_ROOT / "extracted_iso"
MODS_SKATERS_DIR = DATA_ROOT / "mods" / "skaters"
MODS_TEX_DIR = DATA_ROOT / "mods" / "textures"
VANILLA_BACKUP_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_skaters_paks"
COMPRESS_TOC_PATH = ISO_ROOT / "data" / "compress.toc.xen"

Z_MAINMENU_REL = Path("Compressed/Worlds/worldZones/z_mainmenu/z_mainmenu.pak.xen")
QB_STEMS = ("qb", "qb_s", "qb_f", "qb_g", "qb_i")


def qb_crc(s: str) -> int:
    crc = 0xFFFFFFFF
    for c in s.lower().encode("ascii", errors="ignore"):
        crc ^= c
        for _ in range(8):
            crc = (crc >> 1) ^ 0xEDB88320 if (crc & 1) else (crc >> 1)
    return crc & 0xFFFFFFFF


def make_slug(display_name: str, skin_stem: str) -> str:
    raw = f"{display_name}_{skin_stem}".lower()
    slug = re.sub(r"[^a-z0-9]+", "_", raw).strip("_")
    return slug[:40] or "skater"


def _sanitize_folder_name(name: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9._() -]+", "_", name).strip(" ._-")
    return cleaned[:64] or "custom_skater"


def _ensure_vanilla_backup(rel: Path, fallback_vanilla_iso: Optional[Path] = None) -> Path:
    """Return path to untouched vanilla copy of `rel` inside VANILLA_BACKUP_DIR."""
    bkp = VANILLA_BACKUP_DIR / rel
    if bkp.is_file():
        return bkp
    bkp.parent.mkdir(parents=True, exist_ok=True)
    if fallback_vanilla_iso is not None and (fallback_vanilla_iso / rel).is_file():
        shutil.copy2(fallback_vanilla_iso / rel, bkp)
        return bkp
    live = ISO_ROOT / rel
    if not live.is_file():
        raise FileNotFoundError(f"Missing required game archive: {live}")
    shutil.copy2(live, bkp)
    return bkp


def discover_skaters(skaters_root: Path = MODS_SKATERS_DIR) -> List[Dict[str, Any]]:
    """Recursively discover all valid reTHAWed custom skaters under mods/skaters/."""
    if not skaters_root.is_dir():
        return []

    seen_skins = set()
    used_name_crcs = set()
    entries: List[Dict[str, Any]] = []

    for ini_path in sorted(skaters_root.rglob("skater.ini")):
        if not ini_path.is_file():
            continue
        # Skip hidden backup directories
        rel_parts = ini_path.relative_to(skaters_root).parts
        if any(p.startswith(".") for p in rel_parts):
            continue

        cp = configparser.ConfigParser(strict=False)
        cp.read_string(ini_path.read_text(encoding="utf-8", errors="ignore"))

        mod_name = cp.get("ModInfo", "Name", fallback="").strip()
        author = cp.get("ModInfo", "Author", fallback="").strip()
        description = cp.get("ModInfo", "Description", fallback="").strip()
        skater_name = cp.get("SkaterInfo", "Name", fallback="").strip()
        skin_name = cp.get("SkaterInfo", "SkinName", fallback="").strip()
        mesh_val = cp.get("SkaterInfo", "Mesh", fallback="").strip()
        portrait_val = cp.get("SkaterInfo", "Portrait", fallback="").strip()
        is_female = cp.get("SkaterInfo", "IsFemale", fallback="0").strip() == "1"

        def _get_float(key: str, default: float = 1.0) -> float:
            try:
                v = float(cp.get("SkaterInfo", key, fallback=str(default)).strip())
                return max(0.1, min(4.0, v))
            except Exception:
                return default

        scale_x = _get_float("ScaleX", 1.0)
        scale_y = _get_float("ScaleY", 1.0)
        scale_z = _get_float("ScaleZ", 1.0)

        d = ini_path.parent
        skin_path: Optional[Path] = None
        if mesh_val:
            mfile = mesh_val if mesh_val.lower().endswith(".wpc") else (mesh_val + ".wpc")
            if (d / mfile).is_file():
                skin_path = d / mfile
        if skin_path is None:
            cands = sorted(d.glob("*.skin.wpc"))
            if cands:
                skin_path = cands[0]
        if skin_path is None:
            continue

        canon = str(skin_path.resolve())
        if canon in seen_skins:
            continue
        seen_skins.add(canon)

        # Locate optional matching .tex.wpc
        tex_path: Optional[Path] = None
        stem_base = skin_path.name
        if stem_base.lower().endswith(".skin.wpc"):
            tex_cand = d / (stem_base[:-9] + ".tex.wpc")
            if tex_cand.is_file():
                tex_path = tex_cand
        if tex_path is None:
            tcands = sorted(d.glob("*.tex.wpc"))
            if tcands:
                tex_path = tcands[0]

        disp = skater_name or mod_name or d.name
        if skin_name and skin_name.lower() not in disp.lower():
            disp = f"{disp} ({skin_name})"

        # Locate portrait image
        portrait_path: Optional[Path] = None
        if portrait_val:
            for ext in ("", ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".webp"):
                cand = d / (portrait_val + ext)
                if cand.is_file():
                    portrait_path = cand
                    break
        if portrait_path is None:
            for ext in ("*.png", "*.jpg", "*.jpeg", "*.webp"):
                imgs = sorted(d.glob(ext))
                if imgs:
                    portrait_path = imgs[0]
                    break

        skin_stem = skin_path.name
        for suf in (".skin.wpc", ".wpc"):
            if skin_stem.lower().endswith(suf):
                skin_stem = skin_stem[: -len(suf)]
                break

        slug = make_slug(disp, skin_stem)
        name_key_str = f"custom_skater_{slug}"
        icon_key_str = f"ss_custom_{slug}"
        # Guarantee unique CRCs even if two packs share a display name + filename
        suffix_n = 2
        while qb_crc(name_key_str) in used_name_crcs:
            name_key_str = f"custom_skater_{slug}_{suffix_n}"
            icon_key_str = f"ss_custom_{slug}_{suffix_n}"
            suffix_n += 1
        used_name_crcs.add(qb_crc(name_key_str))

        parts = disp.split()
        first_name = parts[0] if parts else disp
        last_name = " ".join(parts[1:]) if len(parts) > 1 else ""
        top_folder = rel_parts[0] if rel_parts else d.name

        entries.append({
            "id": slug,
            "folder": top_folder,
            "rel_dir": str(d.relative_to(skaters_root)),
            "display_name": disp,
            "first_name": first_name,
            "last_name": last_name,
            "author": author,
            "description": description,
            "is_female": is_female,
            "scale": [scale_x, scale_y, scale_z],
            "skin_path": str(skin_path),
            "tex_path": str(tex_path) if tex_path else "",
            "portrait_path": str(portrait_path) if portrait_path else "",
            "name_key": name_key_str,
            "name_crc": qb_crc(name_key_str),
            "icon_key": icon_key_str,
            "icon_crc": qb_crc(icon_key_str),
        })

    entries.sort(key=lambda e: e["display_name"].lower())
    return entries


def build_portrait_image(
    portrait_path: str,
    label: str,
    flip_for_xenos: bool = True,
    width: int = 32,
    height: int = 64,
) -> Image.Image:
    """Create a 1:2 vertical RGBA portrait matching THAW's select-skater icons."""
    if portrait_path and Path(portrait_path).is_file():
        im = Image.open(portrait_path).convert("RGBA")
        im = ImageOps.fit(im, (width, height), method=Image.Resampling.LANCZOS, centering=(0.5, 0.25))
    else:
        im = Image.new("RGBA", (width, height), (42, 48, 62, 255))
        dr = ImageDraw.Draw(im)
        dr.rectangle([1, 1, width - 2, height - 2], outline=(240, 175, 45, 255), width=max(1, width // 32))
    return ImageOps.flip(im) if flip_for_xenos else im


def patch_skater_profile_qb(qb_bytes: bytes, skaters: List[Dict[str, Any]]) -> bytes:
    """Replace master_skater_list in-place inside skater_profile.qb.xen and cleanly
    relocate the 7 trailing sections with zero shared pointers."""
    if not skaters:
        return qb_bytes

    src = qb_bytes
    msl_crc = struct.pack(">I", qb_crc("master_skater_list"))
    sec_hdr = b"\x00\x20\x0c\x00" + msl_crc
    sec_off = src.find(sec_hdr)
    if sec_off < 0:
        raise RuntimeError("Could not find master_skater_list SectionArray in skater_profile.qb.xen")

    file_crc = struct.unpack_from(">I", src, sec_off + 8)[0]
    arr_ptr = struct.unpack_from(">I", src, sec_off + 12)[0]
    arr_type, orig_count, orig_data_ptr = struct.unpack_from(">III", src, arr_ptr)
    orig_elem_ptrs = list(struct.unpack_from(f">{orig_count}I", src, orig_data_ptr))

    k_display_name = qb_crc("display_name")
    k_first_name = qb_crc("first_name")
    k_last_name = qb_crc("last_name")
    k_name = qb_crc("name")
    k_select_icon = qb_crc("select_icon")
    k_is_male = qb_crc("is_male")
    k_is_secret = qb_crc("is_secret")

    # Locate trailing sections after master_skater_list
    next_sec_off = -1
    for off in range(0x5B00, len(src) - 20, 4):
        w = struct.unpack_from(">I", src, off)[0]
        if (w & 0xFFFF00FF) == 0x00200000:
            nc, fc, dp, nx = struct.unpack_from(">IIII", src, off + 4)
            if fc == file_crc and dp == off + 20:
                next_sec_off = off
                break
    if next_sec_off < 0:
        raise RuntimeError("Could not locate trailing sections after master_skater_list")

    trailing_secs: List[Tuple[int, int, int, int, int]] = []
    for off in range(next_sec_off, len(src) - 16, 4):
        w = struct.unpack_from(">I", src, off)[0]
        if (w & 0xFFFF00FF) == 0x00200000:
            nc, fc, dp, nx = struct.unpack_from(">IIII", src, off + 4)
            if fc == file_crc and dp == off + 20:
                trailing_secs.append((w, nc, fc, dp, nx))

    buf = bytearray(src[:sec_off])

    def align4() -> None:
        while len(buf) % 4 != 0:
            buf.append(0)

    def append_cstr(s_bytes: bytes) -> int:
        align4()
        off = len(buf)
        buf.extend(s_bytes + b"\x00")
        align4()
        return off

    def deep_clone_array(src_off: int) -> int:
        align4()
        dst_off = len(buf)
        at, cnt, dp = struct.unpack_from(">III", src, src_off)
        t = (at >> 8) & 0xFF
        if cnt == 0:
            buf.extend(struct.pack(">III", at, 0, 0))
            return dst_off
        if cnt == 1:
            if t == 0x0A:
                buf.extend(struct.pack(">III", at, 1, 0))
                child = deep_clone_struct(dp, None)
                struct.pack_into(">I", buf, dst_off + 8, child)
            elif t == 0x0C:
                buf.extend(struct.pack(">III", at, 1, 0))
                child = deep_clone_array(dp)
                struct.pack_into(">I", buf, dst_off + 8, child)
            elif t == 0x03:
                buf.extend(struct.pack(">III", at, 1, 0))
                end = src.find(b"\x00", dp)
                child = append_cstr(src[dp:end])
                struct.pack_into(">I", buf, dst_off + 8, child)
            else:
                buf.extend(struct.pack(">III", at, 1, dp))
            return dst_off

        table_off = dst_off + 12
        buf.extend(struct.pack(">III", at, cnt, table_off))
        buf.extend(b"\x00" * (cnt * 4))
        raw_elems = struct.unpack_from(f">{cnt}I", src, dp)
        for i, ev in enumerate(raw_elems):
            if t == 0x0A:
                new_ev = deep_clone_struct(ev, None)
            elif t == 0x0C:
                new_ev = deep_clone_array(ev)
            elif t == 0x03:
                end = src.find(b"\x00", ev)
                new_ev = append_cstr(src[ev:end])
            else:
                new_ev = ev
            struct.pack_into(">I", buf, table_off + i * 4, new_ev)
        return dst_off

    def deep_clone_struct(src_off: int, overrides: Optional[Dict[str, Any]]) -> int:
        align4()
        dst_off = len(buf)
        shdr, cur = struct.unpack_from(">II", src, src_off)
        items: List[Tuple[int, int, int]] = []
        while cur != 0:
            itype, ikey, ival, inext = struct.unpack_from(">IIII", src, cur)
            if overrides is not None and ikey == k_is_secret:
                cur = inext
                continue
            items.append((itype, ikey, ival))
            cur = inext

        if not items:
            buf.extend(struct.pack(">II", shdr, 0))
            return dst_off

        first_item_off = dst_off + 8
        buf.extend(struct.pack(">II", shdr, first_item_off))

        for idx, (itype, ikey, ival) in enumerate(items):
            align4()
            item_off = len(buf)
            buf.extend(b"\x00" * 16)
            t = (itype >> 16) & 0x7F
            if overrides is not None and ikey == k_display_name:
                out_val = append_cstr(overrides["display_name"].encode("latin1", errors="replace"))
            elif overrides is not None and ikey == k_first_name:
                out_val = append_cstr(overrides["first_name"].encode("latin1", errors="replace"))
            elif overrides is not None and ikey == k_last_name:
                out_val = append_cstr((overrides["last_name"] or overrides["first_name"]).encode("latin1", errors="replace"))
            elif overrides is not None and ikey == k_name:
                out_val = overrides["name_crc"]
            elif overrides is not None and ikey == k_select_icon:
                out_val = overrides["icon_crc"]
            elif overrides is not None and ikey == k_is_male:
                out_val = 0 if overrides["is_female"] else 1
            elif t == 0x03:
                end = src.find(b"\x00", ival)
                out_val = append_cstr(src[ival:end])
            elif t == 0x0A:
                out_val = deep_clone_struct(ival, None)
            elif t == 0x0C:
                out_val = deep_clone_array(ival)
            else:
                out_val = ival
            align4()
            next_off = len(buf) if (idx + 1 < len(items)) else 0
            struct.pack_into(">IIII", buf, item_off, itype, ikey, out_val, next_off)
        return dst_off

    new_sec_off = len(buf)
    new_arr_ptr = new_sec_off + 20
    new_data_ptr = new_arr_ptr + 12
    total_count = len(orig_elem_ptrs) + len(skaters)

    buf.extend(struct.pack(">IIIII", 0x00200C00, qb_crc("master_skater_list"), file_crc, new_arr_ptr, 0))
    buf.extend(struct.pack(">III", arr_type, total_count, new_data_ptr))
    ptr_table_off = len(buf)
    buf.extend(b"\x00" * (total_count * 4))

    new_elem_ptrs: List[int] = []
    # Keep Ped_skater at the very end so custom skaters appear right after the pro roster
    tmpl_ptr = orig_elem_ptrs[2]
    for ep in orig_elem_ptrs[:-1]:
        new_elem_ptrs.append(deep_clone_struct(ep, None))
    for sk in skaters:
        new_elem_ptrs.append(deep_clone_struct(tmpl_ptr, sk))
    new_elem_ptrs.append(deep_clone_struct(orig_elem_ptrs[-1], None))

    for i, ep in enumerate(new_elem_ptrs):
        assert new_sec_off <= ep < len(buf)
        struct.pack_into(">I", buf, ptr_table_off + i * 4, ep)

    for w, nc, fc, dp, nx in trailing_secs:
        align4()
        s_off = len(buf)
        s_dp = s_off + 20
        t = (w >> 8) & 0xFF
        buf.extend(struct.pack(">IIIII", w, nc, fc, s_dp, 0))
        if t == 0x0A:
            deep_clone_struct(dp, None)
        elif t == 0x0C:
            deep_clone_array(dp)
        elif t == 0x07:
            u, usz, csz = struct.unpack_from(">III", src, dp)
            buf.extend(struct.pack(">III", u, usz, csz))
            buf.extend(src[dp + 12 : dp + 12 + csz])
            align4()
        else:
            raise RuntimeError(f"Unexpected trailing QB section type 0x{t:02x}")

    align4()
    struct.pack_into(">I", buf, 4, len(buf))
    return bytes(buf)


def patch_skateshop_qb(qb_bytes: bytes, total_visible_skaters: int) -> bytes:
    """Convert select_skater_hmenu_anchor to HScrollingMenu when custom skaters are installed."""
    if total_visible_skaters <= 15:
        return qb_bytes

    buf = bytearray(qb_bytes)
    fn_crc_u32 = qb_crc("create_select_skater_hmenu")
    sec_hdr = b"\x00\x20\x07\x00" + struct.pack(">I", fn_crc_u32)
    sec_off = buf.find(sec_hdr)
    if sec_off < 0:
        return qb_bytes

    file_crc = struct.unpack_from(">I", buf, sec_off + 8)[0]
    data_ptr = struct.unpack_from(">I", buf, sec_off + 12)[0]
    unk, usz, csz = struct.unpack_from(">III", buf, data_ptr)
    raw = bytes(buf[data_ptr + 12 : data_ptr + 12 + csz])
    body = bytearray(tf.lzss_decode(raw) if csz < usz else raw)

    c_container = struct.pack("<I", qb_crc("containerelement"))
    c_hscroll = struct.pack("<I", qb_crc("HScrollingMenu"))
    pos_ct = body.find(c_container)
    if pos_ct < 0 or pos_ct > 120:
        return qb_bytes
    body[pos_ct : pos_ct + 4] = c_hscroll

    pos_close = body.find(b"\x01\x04", pos_ct)
    if pos_close < 0 or pos_close > 150:
        return qb_bytes

    extra = bytearray()
    extra += b"\x01\x16" + struct.pack("<I", qb_crc("just")) + b"\x07\x05\x16" + struct.pack("<I", qb_crc("left")) + b"\x16" + struct.pack("<I", qb_crc("top")) + b"\x06"
    extra += b"\x01\x16" + struct.pack("<I", qb_crc("internal_just")) + b"\x07\x05\x16" + struct.pack("<I", qb_crc("left")) + b"\x16" + struct.pack("<I", qb_crc("top")) + b"\x06"
    extra += b"\x01\x16" + struct.pack("<I", qb_crc("dims")) + b"\x07\x1f" + struct.pack("<ff", 560.0, 80.0)
    extra += b"\x01\x16" + struct.pack("<I", qb_crc("num_items_to_show")) + b"\x07\x17" + struct.pack("<i", 15)
    body[pos_close:pos_close] = extra

    while len(body) % 4 != 0:
        if len(body) >= 1 and body[-1] == 0x24:
            body.insert(len(body) - 1, 0x01)
        else:
            body.append(0x01)

    struct.pack_into(">I", buf, sec_off + 4, (fn_crc_u32 ^ 1) & 0xFFFFFFFF)

    while len(buf) % 4 != 0:
        buf.append(0)
    new_sec_off = len(buf)
    new_data_ptr = new_sec_off + 20
    new_usz = len(body)
    buf.extend(struct.pack(">IIIII", 0x00200700, fn_crc_u32, file_crc, new_data_ptr, 0))
    buf.extend(struct.pack(">III", unk, new_usz, new_usz))
    buf.extend(body)

    struct.pack_into(">I", buf, 4, len(buf))
    return bytes(buf)


def patch_zone_sizes_qb(qb_bytes: bytes, new_z_mainmenu_size: int) -> bytes:
    """Update Z_Mainmenu's pre-allocated byte size in scripts\\zone_sizes_xen.qb.xen."""
    buf = bytearray(qb_bytes)
    zm_crc = struct.pack(">I", qb_crc("Z_Mainmenu"))
    sz_crc = struct.pack(">I", qb_crc("size"))
    pos = buf.find(zm_crc)
    if pos < 0:
        return qb_bytes
    spos = buf.find(sz_crc, pos, pos + 64)
    if spos < 0:
        return qb_bytes
    struct.pack_into(">I", buf, spos + 4, new_z_mainmenu_size)
    return bytes(buf)


def _patch_z_mainmenu(vanilla_pak: Path, out_pak: Path, skaters: List[Dict[str, Any]]) -> Tuple[int, int, int]:
    raw_vanilla = tf.lzss_decode(vanilla_pak.read_bytes())
    if not skaters:
        comp = vanilla_pak.read_bytes()
        out_pak.parent.mkdir(parents=True, exist_ok=True)
        out_pak.write_bytes(comp)
        return 0, len(raw_vanilla), len(comp)

    pak = tf.parse_pak(raw_vanilla)
    tmpl = next((e for e in pak.entries if e.name_key == 0x857FE458), None)
    if tmpl is None:
        raise RuntimeError("Could not find ss_hawk (0x857fe458) in z_mainmenu.pak.xen")

    insert_pos = -1
    for i, e in enumerate(pak.entries):
        if e.ext_key == 0xDAD5E950:
            insert_pos = i + 1
    if insert_pos < 0:
        insert_pos = len(pak.entries) - 1

    existing_nks = {e.name_key for e in pak.entries}
    MODS_TEX_DIR.mkdir(parents=True, exist_ok=True)
    new_entries = []
    for sk in skaters:
        if sk["icon_crc"] in existing_nks:
            continue
        # 1. Base 32x64 DXT5 .img.xen in z_mainmenu.pak.xen tagged with HDBD for HD upgrade
        im_base = build_portrait_image(sk["portrait_path"], sk["display_name"], flip_for_xenos=True, width=32, height=64)
        img_bytes, _ = bm.encode_image_to_img_xen(im_base, width=32, height=64, fmt="dxt5", hd_tag_csum=sk["icon_crc"])
        # 2. Crisp HD 256x512 .hptex in mods/textures/ loaded automatically at runtime by Vulkan HDBD hook
        im_hd = build_portrait_image(sk["portrait_path"], sk["display_name"], flip_for_xenos=True, width=256, height=512)
        hptex_path = MODS_TEX_DIR / f"0x{sk['icon_crc']:08x}.hptex"
        hptex.encode_image_to_hptex(im_hd, hptex_path, size=None, flip_v=False, fmt="auto")

        new_e = copy.copy(tmpl)
        new_e.name_key = sk["icon_crc"]
        new_e.full_key = 0
        new_e.name_raw = b""
        new_e.payload = img_bytes
        new_e.size = len(img_bytes)
        new_e.post_pad = b""
        new_entries.append(new_e)
        existing_nks.add(sk["icon_crc"])

    pak.entries = pak.entries[:insert_pos] + new_entries + pak.entries[insert_pos:]
    toc_end = sum(192 if (e.flags & 0x20) else 32 for e in pak.entries)
    toc_aligned = (toc_end + 4095) & ~4095
    pak.toc_pad = b"\x00" * (toc_aligned - toc_end)

    rebuilt_pak, _ = tf.serialize_pak(pak, repack_align=None)
    comp_pak = tf.lzss_encode(rebuilt_pak)
    out_pak.parent.mkdir(parents=True, exist_ok=True)
    out_pak.write_bytes(comp_pak)
    return len(new_entries), len(rebuilt_pak), len(comp_pak)


def _patch_qb_pair(
    vanilla_pak: Path,
    vanilla_pab: Path,
    out_pak: Path,
    out_pab: Path,
    skaters: List[Dict[str, Any]],
    new_z_mainmenu_size: int,
) -> Tuple[Tuple[int, int], Tuple[int, int]]:
    raw_pak = tf.lzss_decode(vanilla_pak.read_bytes())
    raw_pab = tf.lzss_decode(vanilla_pab.read_bytes())
    if not skaters:
        cpak = vanilla_pak.read_bytes()
        cpab = vanilla_pab.read_bytes()
        out_pak.write_bytes(cpak)
        out_pab.write_bytes(cpab)
        return (len(raw_pak), len(cpak)), (len(raw_pab), len(cpab))

    pak = tf.parse_pak(raw_pak, raw_pab)
    total_visible = 15 + len(skaters)
    for e in pak.entries:
        nm = (e.name or "").lower()
        if nm.endswith("skater_profile.qb.xen"):
            e.payload = patch_skater_profile_qb(e.payload, skaters)
            e.size = len(e.payload)
            e.post_pad = b"\x00" * ((32 - (e.size % 32)) % 32)
        elif nm.endswith("skateshop.qb.xen"):
            e.payload = patch_skateshop_qb(e.payload, total_visible)
            e.size = len(e.payload)
            e.post_pad = b"\x00" * ((32 - (e.size % 32)) % 32)
        elif new_z_mainmenu_size > 0 and nm.endswith("zone_sizes_xen.qb.xen"):
            e.payload = patch_zone_sizes_qb(e.payload, new_z_mainmenu_size)
            e.size = len(e.payload)

    rebuilt_pak, rebuilt_pab = tf.serialize_pak(pak, repack_align=None)
    assert rebuilt_pab is not None
    rem4k = len(rebuilt_pab) % 4096
    if rem4k:
        rebuilt_pab = rebuilt_pab + (b"\x00" * (4096 - rem4k))

    comp_pak = tf.lzss_encode(rebuilt_pak)
    comp_pab = tf.lzss_encode(rebuilt_pab)
    out_pak.write_bytes(comp_pak)
    out_pab.write_bytes(comp_pab)
    return (len(rebuilt_pak), len(comp_pak)), (len(rebuilt_pab), len(comp_pab))


def sync_roster(
    skaters_root: Path = MODS_SKATERS_DIR,
    fallback_vanilla_iso: Optional[Path] = None,
) -> Dict[str, Any]:
    """Scan mods/skaters/ and sync THAW's native Select Skater bar, portraits, and compress.toc.xen.
    When 0 skaters are present, cleanly restores 100% vanilla archives."""
    skaters_root.mkdir(parents=True, exist_ok=True)
    skaters = discover_skaters(skaters_root)

    toc_updates: List[Tuple[int, int, int]] = []

    # 1. z_mainmenu.pak.xen
    v_zmm = _ensure_vanilla_backup(Z_MAINMENU_REL, fallback_vanilla_iso)
    added_icons, zmm_d, zmm_c = _patch_z_mainmenu(v_zmm, ISO_ROOT / Z_MAINMENU_REL, skaters)
    toc_updates.append((qb_crc("worlds\\worldzones\\z_mainmenu\\z_mainmenu.pak.xen"), zmm_d, zmm_c))

    # 2. qb*.pak.xen + qb*.pab.xen
    patched_qbs: List[str] = []
    for stem in QB_STEMS:
        pak_rel = Path("Compressed/Pak") / f"{stem}.pak.xen"
        pab_rel = Path("Compressed/Pak") / f"{stem}.pab.xen"
        if not (ISO_ROOT / pak_rel).is_file() and not (VANILLA_BACKUP_DIR / pak_rel).is_file():
            continue
        v_pak = _ensure_vanilla_backup(pak_rel, fallback_vanilla_iso)
        v_pab = _ensure_vanilla_backup(pab_rel, fallback_vanilla_iso)
        (pk_d, pk_c), (pb_d, pb_c) = _patch_qb_pair(
            v_pak,
            v_pab,
            ISO_ROOT / pak_rel,
            ISO_ROOT / pab_rel,
            skaters,
            new_z_mainmenu_size=zmm_d,
        )
        toc_updates.append((qb_crc(f"pak\\{stem}.pak.xen"), pk_d, pk_c))
        toc_updates.append((qb_crc(f"pak\\{stem}.pab.xen"), pb_d, pb_c))
        patched_qbs.append(stem)

    # 3. Sync data/compress.toc.xen (preserving any other modded entries from board/hud/world managers)
    _ensure_vanilla_backup(Path("data/compress.toc.xen"), fallback_vanilla_iso)
    toc_raw = COMPRESS_TOC_PATH.read_bytes()
    patched_toc, toc_log = tf.patch_compress_toc(toc_raw, toc_updates)
    COMPRESS_TOC_PATH.write_bytes(patched_toc)

    # 4. Write roster.json metadata
    roster_path = skaters_root / "roster.json"
    roster_path.write_text(json.dumps({"skaters": skaters}, indent=2) + "\n", encoding="utf-8")

    return {
        "ok": True,
        "count": len(skaters),
        "vanilla_mode": len(skaters) == 0,
        "added_icons": added_icons,
        "patched_qbs": patched_qbs,
        "toc_synced": len(toc_log),
        "skaters": skaters,
    }


def restore_vanilla(fallback_vanilla_iso: Optional[Path] = None) -> Dict[str, Any]:
    """Restore 100% vanilla z_mainmenu.pak.xen + qb*.pak/pab.xen + compress.toc.xen entries
    without deleting user files from mods/skaters/."""
    toc_updates: List[Tuple[int, int, int]] = []
    v_zmm = _ensure_vanilla_backup(Z_MAINMENU_REL, fallback_vanilla_iso)
    _, zmm_d, zmm_c = _patch_z_mainmenu(v_zmm, ISO_ROOT / Z_MAINMENU_REL, [])
    toc_updates.append((qb_crc("worlds\\worldzones\\z_mainmenu\\z_mainmenu.pak.xen"), zmm_d, zmm_c))

    for stem in QB_STEMS:
        pak_rel = Path("Compressed/Pak") / f"{stem}.pak.xen"
        pab_rel = Path("Compressed/Pak") / f"{stem}.pab.xen"
        if not (ISO_ROOT / pak_rel).is_file() and not (VANILLA_BACKUP_DIR / pak_rel).is_file():
            continue
        v_pak = _ensure_vanilla_backup(pak_rel, fallback_vanilla_iso)
        v_pab = _ensure_vanilla_backup(pab_rel, fallback_vanilla_iso)
        (pk_d, pk_c), (pb_d, pb_c) = _patch_qb_pair(
            v_pak, v_pab, ISO_ROOT / pak_rel, ISO_ROOT / pab_rel, [], 0
        )
        toc_updates.append((qb_crc(f"pak\\{stem}.pak.xen"), pk_d, pk_c))
        toc_updates.append((qb_crc(f"pak\\{stem}.pab.xen"), pb_d, pb_c))

    toc_raw = COMPRESS_TOC_PATH.read_bytes()
    patched_toc, toc_log = tf.patch_compress_toc(toc_raw, toc_updates)
    COMPRESS_TOC_PATH.write_bytes(patched_toc)
    return {"ok": True, "vanilla_mode": True, "toc_synced": len(toc_log)}


def install_skater_zip(zip_bytes: bytes, filename: str = "skater.zip") -> Dict[str, Any]:
    """Extract a reTHAWed skater .zip archive into mods/skaters/<name>/ and sync roster."""
    MODS_SKATERS_DIR.mkdir(parents=True, exist_ok=True)
    stem = _sanitize_folder_name(Path(filename).stem)
    target_dir = MODS_SKATERS_DIR / stem
    n = 2
    while target_dir.exists():
        target_dir = MODS_SKATERS_DIR / f"{stem}_{n}"
        n += 1

    with zipfile.ZipFile(io.BytesIO(zip_bytes)) as zf:
        members = [m for m in zf.infolist() if not m.is_dir()]
        has_ini = any(Path(m.filename).name.lower() == "skater.ini" for m in members)
        has_skin = any(m.filename.lower().endswith(".skin.wpc") for m in members)
        if not has_ini or not has_skin:
            raise ValueError("El archivo .zip debe contener skater.ini y al menos un archivo .skin.wpc (formato reTHAWed).")

        target_dir.mkdir(parents=True, exist_ok=True)
        resolved_root = target_dir.resolve()
        for m in members:
            # Guard against zip-slip path traversal
            rel = Path(*[p for p in Path(m.filename).parts if p not in ("", ".", "..", "/")])
            if not rel.parts:
                continue
            dst = (target_dir / rel).resolve()
            if not str(dst).startswith(str(resolved_root)):
                continue
            dst.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(m) as src_f, open(dst, "wb") as out_f:
                shutil.copyfileobj(src_f, out_f)

    res = sync_roster()
    res["installed_folder"] = target_dir.name
    return res


def delete_skater(skater_id: str) -> Dict[str, Any]:
    """Delete a custom skater by id (slug) or top-level folder name, then re-sync roster."""
    skaters = discover_skaters()
    target = next((s for s in skaters if s["id"] == skater_id or s["folder"] == skater_id), None)
    if target is None:
        raise KeyError(f"Skater not found: {skater_id}")

    rel_dir = Path(target["rel_dir"])
    dir_to_remove = (MODS_SKATERS_DIR / rel_dir).resolve()
    root_resolved = MODS_SKATERS_DIR.resolve()
    if not str(dir_to_remove).startswith(str(root_resolved)) or dir_to_remove == root_resolved:
        raise ValueError("Invalid skater directory")

    shutil.rmtree(dir_to_remove, ignore_errors=True)
    # Clean up empty parent folder if this was a multi-skin pack subfolder
    parent = dir_to_remove.parent
    while parent != root_resolved and parent.is_dir() and not any(parent.iterdir()):
        parent.rmdir()
        parent = parent.parent

    res = sync_roster()
    res["deleted"] = skater_id
    return res


def get_portrait_png_bytes(skater_id: str) -> bytes:
    """Return an upright PNG preview of the custom skater's portrait."""
    skaters = discover_skaters()
    sk = next((s for s in skaters if s["id"] == skater_id), None)
    if sk is None:
        raise KeyError(f"Skater not found: {skater_id}")
    if sk["portrait_path"] and Path(sk["portrait_path"]).is_file():
        im = Image.open(sk["portrait_path"]).convert("RGBA")
        im = ImageOps.fit(im, (128, 256), method=Image.Resampling.LANCZOS, centering=(0.5, 0.25))
    else:
        im = build_portrait_image("", sk["display_name"], flip_for_xenos=False).resize((128, 256), Image.Resampling.NEAREST)
    buf = io.BytesIO()
    im.save(buf, format="PNG")
    return buf.getvalue()
