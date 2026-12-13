#!/usr/bin/env python3
"""
tools/mod_studio/hud_manager.py
Manages THAW HUD, Compass, Polaroid, and Menu sprite textures stored in:
  - Compressed/Worlds/Global/global{,_s,_f,_g,_i,_net}.pak.xen + .pab.xen (158 HUD/Menu sprites)
  - Compressed/Pak/singleplayer/singleplayer.pak.xen (32 Compass & Polaroid sprites)
"""
from __future__ import annotations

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

from PIL import Image

STUDIO_DIR = Path(__file__).resolve().parent
REPO_ROOT = STUDIO_DIR.parents[1]
DATA_ROOT = Path(os.environ["THAW_DATA_DIR"]).resolve() if os.environ.get("THAW_DATA_DIR") else REPO_ROOT
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
if str(STUDIO_DIR) not in sys.path:
    sys.path.insert(0, str(STUDIO_DIR))

import thaw_formats as tf
import compile_r17a as c17
import board_manager as bm
import hptex

COMPRESSED_DIR = DATA_ROOT / "extracted_iso" / "Compressed"
COMPRESS_TOC_PATH = DATA_ROOT / "extracted_iso" / "data" / "compress.toc.xen"
HUD_PAK_BACKUP_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_hud_paks"
HUD_PNG_CACHE_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_hud_png"
HUD_CATALOG_CACHE = DATA_ROOT / ".cache" / "mod_studio" / "hud_catalog_v1.json"
MODS_HUD_SRC_DIR = DATA_ROOT / "mods" / "hud" / "sources"
MODS_TEX_DIR = DATA_ROOT / "mods" / "textures"

IMG_EXT_KEY = 0xDAD5E950

GLOBAL_VARIANTS: List[Tuple[str, str]] = [
    ("Worlds/Global/global.pak.xen", "Worlds/Global/global.pab.xen"),
    ("Worlds/Global/global_s.pak.xen", "Worlds/Global/global_s.pab.xen"),
    ("Worlds/Global/global_f.pak.xen", "Worlds/Global/global_f.pab.xen"),
    ("Worlds/Global/global_g.pak.xen", "Worlds/Global/global_g.pab.xen"),
    ("Worlds/Global/global_i.pak.xen", "Worlds/Global/global_i.pab.xen"),
    ("Worlds/Global/global_net.pak.xen", "Worlds/Global/global_net.pab.xen"),
]

SINGLEPLAYER_PAK_REL = "Pak/singleplayer/singleplayer.pak.xen"

_ID_RE = re.compile(rb"[A-Za-z0-9_\\/-]{3,80}")


def _decode_dxt3_rgba(data: bytes, w: int, h: int) -> bytes:
    """Decode linear DXT3 (BC2, 16 bytes per 4x4 block) to RGBA8."""
    bw = max(1, (w + 3) // 4)
    bh = max(1, (h + 3) // 4)
    out = bytearray(w * h * 4)
    pos = 0
    for by in range(bh):
        for bx in range(bw):
            if pos + 16 > len(data):
                break
            alpha_bits = struct.unpack_from("<Q", data, pos)[0]
            c0, c1, idx = struct.unpack_from("<HHI", data, pos + 8)
            pos += 16

            r0 = ((c0 >> 11) & 31) * 255 // 31
            g0 = ((c0 >> 5) & 63) * 255 // 63
            b0 = (c0 & 31) * 255 // 31
            r1 = ((c1 >> 11) & 31) * 255 // 31
            g1 = ((c1 >> 5) & 63) * 255 // 63
            b1 = (c1 & 31) * 255 // 31

            pal = [
                (r0, g0, b0),
                (r1, g1, b1),
                ((2 * r0 + r1) // 3, (2 * g0 + g1) // 3, (2 * b0 + b1) // 3),
                ((r0 + 2 * r1) // 3, (g0 + 2 * g1) // 3, (b0 + 2 * b1) // 3),
            ]
            for py in range(4):
                yy = by * 4 + py
                if yy >= h:
                    continue
                for px in range(4):
                    xx = bx * 4 + px
                    if xx >= w:
                        continue
                    bit_i = py * 4 + px
                    a4 = (alpha_bits >> (bit_i * 4)) & 0xF
                    a = (a4 << 4) | a4
                    ci = (idx >> (bit_i * 2)) & 3
                    r, g, b = pal[ci]
                    o = (yy * w + xx) * 4
                    out[o] = r
                    out[o + 1] = g
                    out[o + 2] = b
                    out[o + 3] = a
    return bytes(out)


def decode_hud_img_to_image(data: bytes) -> Image.Image:
    """Decode any THAW HUD .img.xen (DXT1, DXT3/FMT_19, DXT5, ARGB8888) to PIL RGBA."""
    hdr = bm.parse_img_xen_header(data)
    w = max(1, hdr["width"])
    h = max(1, hdr["height"])
    fmt = hdr["xenos_format"]
    swap_w = hdr["swap_width"]
    payload = hdr["payload"]

    if fmt == tf.XENON_FMT_ARGB8888:
        bb = 4
        ux, uy = w, h
        base_off = tf.xenos_surface_byte_offset(w, h, bb)
        linear = tf.xenos_untile_units(payload, ux, uy, bb, swap_w=swap_w, source_base_offset=base_off)
        out = bytearray(w * h * 4)
        for i in range(0, min(len(linear), len(out)), 4):
            out[i] = linear[i + 1]
            out[i + 1] = linear[i + 2]
            out[i + 2] = linear[i + 3]
            out[i + 3] = linear[i]
        return Image.frombytes("RGBA", (w, h), bytes(out))

    bb = 16 if fmt in (19, tf.XENON_FMT_DXT5, tf.XENON_FMT_DXN) else 8
    ux = max(1, (w + 3) // 4)
    uy = max(1, (h + 3) // 4)
    base_off = tf.xenos_surface_byte_offset(w, h, bb)
    linear = tf.xenos_untile_units(payload, ux, uy, bb, swap_w=swap_w, source_base_offset=base_off)

    if fmt == 19:  # Xenos DXT3
        rgba = _decode_dxt3_rgba(linear, w, h)
    elif fmt == tf.XENON_FMT_DXT5 or bb == 16:
        rgba = tf.decode_dxt5_rgba(linear, w, h)
    else:
        rgba = c17.decode_dxt1_rgba(linear, w, h)
    return Image.frombytes("RGBA", (w, h), rgba)


def _format_label(fmt: int) -> str:
    if fmt == 19:
        return "DXT3"
    return bm._format_name(fmt)


def _resolve_dbg_names(target_nks: set[int]) -> Dict[int, str]:
    dbg = COMPRESSED_DIR / "Pak" / "dbg.pak.xen"
    out: Dict[int, str] = {}
    if not dbg.is_file():
        return out
    try:
        blob = tf.lzss_decode(dbg.read_bytes())
        for m in _ID_RE.finditer(blob):
            s = m.group(0).decode("ascii", "ignore")
            nk = tf.qbkey_ns(s)
            if nk in target_nks and nk not in out:
                out[nk] = s
    except Exception:
        pass
    return out


def _categorize_hud(name: str, group: str) -> str:
    low = name.lower()
    if low.startswith(("polaroid_", "level_")):
        return "polaroids"
    if any(
        k in low
        for k in (
            "score",
            "special",
            "balance",
            "hud_comp",
            "fakie",
            "switch",
            "nollie",
            "pressure",
            "bike_",
            "watch",
            "time_",
            "hand",
            "hoop",
            "nokia",
            "compass",
            "meter",
            "stats_notch",
            "goal_",
        )
    ):
        return "hud"
    if group == "singleplayer":
        return "hud"
    return "menus"


def _friendly_hud_name(raw_name: str) -> str:
    clean = raw_name.replace("HUD_comp_", "Brújula — ").replace("hud_comp_", "Brújula — ")
    clean = clean.replace("polaroid_", "Polaroid — ")
    parts = [p for p in clean.split("_") if p]
    return " ".join(w[0].upper() + w[1:] if w else "" for w in parts) or raw_name


def _get_source_pak_paths(group: str) -> Tuple[Path, Optional[Path]]:
    """Return vanilla backup (if present) or live paths for reading original HUD sprites."""
    if group == "global":
        bkp_pak = HUD_PAK_BACKUP_DIR / "global.pak.xen"
        bkp_pab = HUD_PAK_BACKUP_DIR / "global.pab.xen"
        if bkp_pak.is_file() and bkp_pab.is_file():
            return bkp_pak, bkp_pab
        return COMPRESSED_DIR / GLOBAL_VARIANTS[0][0], COMPRESSED_DIR / GLOBAL_VARIANTS[0][1]
    bkp_sp = HUD_PAK_BACKUP_DIR / "singleplayer.pak.xen"
    if bkp_sp.is_file():
        return bkp_sp, None
    return COMPRESSED_DIR / SINGLEPLAYER_PAK_REL, None


def _build_hud_catalog(force: bool = False) -> List[Dict[str, Any]]:
    if not force and HUD_CATALOG_CACHE.is_file():
        try:
            cached = json.loads(HUD_CATALOG_CACHE.read_text(encoding="utf-8"))
            if isinstance(cached, dict) and cached.get("version") == 1 and isinstance(cached.get("items"), list):
                return cached["items"]
        except Exception:
            pass

    raw_items: List[Dict[str, Any]] = []
    all_nks: set[int] = set()

    for group in ("global", "singleplayer"):
        pak_p, pab_p = _get_source_pak_paths(group)
        if not pak_p.is_file():
            continue
        pak_b = tf.lzss_decode(pak_p.read_bytes())
        pab_b = tf.lzss_decode(pab_p.read_bytes()) if pab_p and pab_p.is_file() else None
        arc = tf.parse_pak(pak_b, pab_b)
        for e in arc.entries:
            if e.ext_key != IMG_EXT_KEY:
                continue
            try:
                hdr = bm.parse_img_xen_header(e.payload)
            except Exception:
                continue
            all_nks.add(e.name_key)
            raw_items.append({
                "id": f"{group}_0x{e.name_key:08x}",
                "group": group,
                "name_key": f"0x{e.name_key:08x}",
                "width": hdr["width"],
                "height": hdr["height"],
                "xenos_format": hdr["xenos_format"],
                "format": _format_label(hdr["xenos_format"]),
                "payload_size": len(e.payload),
            })

    nk_names = _resolve_dbg_names(all_nks)
    items: List[Dict[str, Any]] = []
    for it in raw_items:
        nk = int(it["name_key"], 16)
        raw_name = nk_names.get(nk, it["name_key"])
        cat = _categorize_hud(raw_name, it["group"])
        it["raw_name"] = raw_name
        it["name"] = _friendly_hud_name(raw_name)
        it["category"] = cat
        items.append(it)

    # Sort: HUD gameplay first, then polaroids, then menus; alphabetically within each
    cat_order = {"hud": 0, "polaroids": 1, "menus": 2}
    items.sort(key=lambda x: (cat_order.get(x["category"], 9), x["name"].lower()))

    HUD_CATALOG_CACHE.parent.mkdir(parents=True, exist_ok=True)
    HUD_CATALOG_CACHE.write_text(json.dumps({"version": 1, "items": items}, indent=2), encoding="utf-8")
    return items


def list_hud_sprites() -> List[Dict[str, Any]]:
    base_items = _build_hud_catalog()
    out: List[Dict[str, Any]] = []
    for it in base_items:
        sid = it["id"]
        src_png = MODS_HUD_SRC_DIR / f"{sid}.png"
        overridden = src_png.is_file()
        out.append({
            **it,
            "overridden": overridden,
            "vanilla_url": f"/api/hud/vanilla/{sid}.png",
            "override_url": f"/api/hud/override/{sid}.png" if overridden else "",
        })
    return out


def _find_sprite_meta(sprite_id: str) -> Optional[Dict[str, Any]]:
    sid = sprite_id.lower()
    for it in _build_hud_catalog():
        if it["id"].lower() == sid:
            return it
    return None


def get_vanilla_hud_png_path(sprite_id: str) -> Optional[Path]:
    meta = _find_sprite_meta(sprite_id)
    if not meta:
        return None
    sid = meta["id"]
    HUD_PNG_CACHE_DIR.mkdir(parents=True, exist_ok=True)
    cached = HUD_PNG_CACHE_DIR / f"{sid}.png"
    if cached.is_file():
        return cached

    # Extract & cache all sprites from this group in one pass so browsing is instantaneous
    group = meta["group"]
    pak_p, pab_p = _get_source_pak_paths(group)
    if not pak_p.is_file():
        return None
    pak_b = tf.lzss_decode(pak_p.read_bytes())
    pab_b = tf.lzss_decode(pab_p.read_bytes()) if pab_p and pab_p.is_file() else None
    arc = tf.parse_pak(pak_b, pab_b)
    for e in arc.entries:
        if e.ext_key != IMG_EXT_KEY:
            continue
        esid = f"{group}_0x{e.name_key:08x}"
        epng = HUD_PNG_CACHE_DIR / f"{esid}.png"
        if epng.is_file():
            continue
        try:
            img = decode_hud_img_to_image(e.payload)
            img.save(epng, format="PNG")
        except Exception:
            pass
    return cached if cached.is_file() else None


def _patch_hud_entry_in_paks(group: str, target_nk: int, new_img_bytes: bytes) -> List[str]:
    """Patch target_nk .img entry across all language variants of global or singleplayer."""
    HUD_PAK_BACKUP_DIR.mkdir(parents=True, exist_ok=True)
    patched: List[str] = []
    toc_updates: List[Tuple[int, int, int]] = []

    if group == "global":
        targets: List[Tuple[str, Optional[str]]] = [(p, b) for p, b in GLOBAL_VARIANTS]
    else:
        targets = [(SINGLEPLAYER_PAK_REL, None)]

    for pak_rel, pab_rel in targets:
        pak_path = COMPRESSED_DIR / pak_rel
        pab_path = (COMPRESSED_DIR / pab_rel) if pab_rel else None
        if not pak_path.is_file():
            continue
        if pab_path and not pab_path.is_file():
            continue

        pak_decomp = tf.lzss_decode(pak_path.read_bytes())
        pab_decomp = tf.lzss_decode(pab_path.read_bytes()) if pab_path else None
        arc = tf.parse_pak(pak_decomp, pab_decomp)

        changed = False
        for e in arc.entries:
            if e.ext_key == IMG_EXT_KEY and e.name_key == target_nk:
                e.payload = new_img_bytes
                changed = True
        if not changed:
            continue

        # Non-destructive backup once
        pak_bkp = HUD_PAK_BACKUP_DIR / Path(pak_rel).name
        if not pak_bkp.is_file():
            shutil.copy2(pak_path, pak_bkp)
        if pab_path and pab_rel:
            pab_bkp = HUD_PAK_BACKUP_DIR / Path(pab_rel).name
            if not pab_bkp.is_file():
                shutil.copy2(pab_path, pab_bkp)

        new_pak_decomp, new_pab_decomp = tf.serialize_pak(arc, repack_align=None)
        new_pak_comp = tf.lzss_encode(new_pak_decomp)
        pak_path.write_bytes(new_pak_comp)
        toc_updates.append((tf.qbkey_ns(pak_rel), len(new_pak_decomp), len(new_pak_comp)))
        patched.append(pak_rel)

        if pab_path and pab_rel and new_pab_decomp is not None:
            new_pab_comp = tf.lzss_encode(new_pab_decomp)
            pab_path.write_bytes(new_pab_comp)
            toc_updates.append((tf.qbkey_ns(pab_rel), len(new_pab_decomp), len(new_pab_comp)))
            patched.append(pab_rel)

    if toc_updates and COMPRESS_TOC_PATH.is_file():
        toc_bkp = HUD_PAK_BACKUP_DIR / "compress.toc.xen"
        if not toc_bkp.is_file():
            shutil.copy2(COMPRESS_TOC_PATH, toc_bkp)
        patched_toc, _ = tf.patch_compress_toc(COMPRESS_TOC_PATH.read_bytes(), toc_updates)
        COMPRESS_TOC_PATH.write_bytes(patched_toc)

    return patched


def _hud_hptex_path(target_nk: int) -> Path:
    return MODS_TEX_DIR / f"0x{target_nk:08x}.hptex"


def _snap_hd_dims(src_w: int, src_h: int, max_dim: int = 2048) -> Tuple[int, int]:
    """Clamp to valid power-of-two / multiple-of-4 dimensions for Xenos .hptex (max 2048)."""
    w = min(max_dim, max(4, (src_w + 3) & ~3))
    h = min(max_dim, max(4, (src_h + 3) & ~3))
    return w, h


def install_hud_override(sprite_id: str, img: Image.Image) -> Dict[str, Any]:
    meta = _find_sprite_meta(sprite_id)
    if not meta:
        raise FileNotFoundError(f"HUD sprite not found: {sprite_id}")

    sid = meta["id"]
    group = meta["group"]
    target_nk = int(meta["name_key"], 16)
    w, h = int(meta["width"]), int(meta["height"])
    orig_fmt = int(meta["xenos_format"])

    # Ensure vanilla PNG preview is cached from original backup before patching
    get_vanilla_hud_png_path(sid)

    hd_rgba = img.convert("RGBA")
    hd_w, hd_h = hd_rgba.size
    use_hd_hptex = (hd_w > w or hd_h > h)

    # Save full-res source PNG for crisp UI preview
    MODS_HUD_SRC_DIR.mkdir(parents=True, exist_ok=True)
    src_png = MODS_HUD_SRC_DIR / f"{sid}.png"
    hd_rgba.save(src_png, format="PNG")

    # 1. Write exact native-dimension .img.xen into PAKs (tagged with HDBD if HD > native)
    base_rgba = hd_rgba if (hd_w, hd_h) == (w, h) else hd_rgba.resize((w, h), Image.Resampling.LANCZOS)
    base_fmt = "dxt1" if orig_fmt == tf.XENON_FMT_DXT1 else "dxt5"
    xen_bytes, info = bm.encode_image_to_img_xen(
        base_rgba,
        width=w,
        height=h,
        fmt=base_fmt,
        hd_tag_csum=(target_nk if use_hd_hptex else 0),
    )

    # 2. If uploaded image is higher resolution than vanilla, also emit HD .hptex for runtime upgrade!
    hptex_path = _hud_hptex_path(target_nk)
    out_w, out_h, out_fmt = w, h, info["format"]
    if use_hd_hptex:
        MODS_TEX_DIR.mkdir(parents=True, exist_ok=True)
        tw, th = _snap_hd_dims(hd_w, hd_h)
        hd_enc = hd_rgba if (hd_w, hd_h) == (tw, th) else hd_rgba.resize((tw, th), Image.Resampling.LANCZOS)
        hres = hptex.encode_image_to_hptex(hd_enc, hptex_path, size=None, flip_v=False, fmt="auto")
        out_w, out_h, out_fmt = hres["width"], hres["height"], hres["format"]
    elif hptex_path.is_file():
        hptex_path.unlink()

    patched_paks = _patch_hud_entry_in_paks(group, target_nk, xen_bytes)
    return {
        "ok": True,
        "id": sid,
        "name": meta["name"],
        "raw_name": meta["raw_name"],
        "width": out_w,
        "height": out_h,
        "format": out_fmt,
        "hd_hptex": str(hptex_path.relative_to(REPO_ROOT)) if use_hd_hptex else "",
        "patched_paks": patched_paks,
        "override_url": f"/api/hud/override/{sid}.png",
    }


def restore_hud_sprite(sprite_id: str) -> Dict[str, Any]:
    meta = _find_sprite_meta(sprite_id)
    if not meta:
        raise FileNotFoundError(f"HUD sprite not found: {sprite_id}")

    sid = meta["id"]
    group = meta["group"]
    target_nk = int(meta["name_key"], 16)
    restored = False

    # Read original vanilla bytes from backup PAK
    pak_p, pab_p = _get_source_pak_paths(group)
    if pak_p.is_file():
        arc = tf.parse_pak(
            tf.lzss_decode(pak_p.read_bytes()),
            tf.lzss_decode(pab_p.read_bytes()) if pab_p and pab_p.is_file() else None,
        )
        orig_payload = next(
            (e.payload for e in arc.entries if e.ext_key == IMG_EXT_KEY and e.name_key == target_nk),
            None,
        )
        if orig_payload is not None:
            _patch_hud_entry_in_paks(group, target_nk, orig_payload)
            restored = True

    for f in (MODS_HUD_SRC_DIR / f"{sid}.png", _hud_hptex_path(target_nk)):
        if f.is_file():
            f.unlink()
            restored = True

    return {"ok": True, "id": sid, "restored": restored}


def restore_all_hud() -> int:
    count = 0
    if MODS_HUD_SRC_DIR.is_dir():
        for p in list(MODS_HUD_SRC_DIR.glob("*.png")):
            meta = _find_sprite_meta(p.stem)
            if meta:
                hp = _hud_hptex_path(int(meta["name_key"], 16))
                if hp.is_file():
                    hp.unlink()
            p.unlink()
            count += 1

    toc_updates: List[Tuple[int, int, int]] = []
    if HUD_PAK_BACKUP_DIR.is_dir():
        all_rels = [r for pair in GLOBAL_VARIANTS for r in pair] + [SINGLEPLAYER_PAK_REL]
        for rel in all_rels:
            bkp = HUD_PAK_BACKUP_DIR / Path(rel).name
            dst = COMPRESSED_DIR / rel
            if bkp.is_file() and dst.parent.is_dir():
                shutil.copy2(bkp, dst)
                comp_b = dst.read_bytes()
                decomp_b = tf.lzss_decode(comp_b)
                toc_updates.append((tf.qbkey_ns(rel), len(decomp_b), len(comp_b)))
                bkp.unlink()

        if toc_updates and COMPRESS_TOC_PATH.is_file():
            patched_toc, _ = tf.patch_compress_toc(COMPRESS_TOC_PATH.read_bytes(), toc_updates)
            COMPRESS_TOC_PATH.write_bytes(patched_toc)
        toc_bkp = HUD_PAK_BACKUP_DIR / "compress.toc.xen"
        if toc_bkp.is_file():
            toc_bkp.unlink()
    return count


def _hud_pack_scope_items(category: str) -> List[Dict[str, Any]]:
    all_items = list_hud_sprites()
    if category in ("hud", "polaroids", "menus"):
        return [it for it in all_items if it["category"] == category]
    return all_items


def export_hud_pack_zip(category: str = "hud") -> Tuple[bytes, str]:
    """Generate a .zip with all vanilla HUD sprites in `category` named `<raw_name>.png`."""
    items = _hud_pack_scope_items(category)
    if not items:
        raise FileNotFoundError(f"Sin sprites HUD en categoría: {category}")

    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        readme = (
            f"THAW Mod Studio — Pack HUD Vanilla (categoría: {category})\n"
            f"Total de sprites requeridos: {len(items)}\n\n"
            "INSTRUCCIONES:\n"
            "1. Editá las imágenes PNG conservando EXACTAMENTE el mismo nombre de archivo (<nombre>.png).\n"
            "2. Comprimí TODAS las imágenes en un archivo .zip.\n"
            "3. Subí el .zip en Mod Studio -> HUD / UI -> Subir Pack HUD (.zip).\n"
            "Nota: Para instalar como pack, deben estar TODOS los sprites de esta categoría con sus nombres exactos.\n"
        )
        zf.writestr("README_PACK.txt", readme)
        for it in items:
            png = get_vanilla_hud_png_path(it["id"])
            if png and png.is_file():
                zf.write(png, arcname=f"{it['raw_name']}.png")
    return buf.getvalue(), f"thaw_hud_pack_{category}.zip"


def install_hud_pack_zip(category: str, zip_bytes: bytes) -> Dict[str, Any]:
    """
    Strictly validate and batch-install a complete HUD texture pack (.zip) for `category`.
    Requires ALL sprites in `category` to be present with exact `<raw_name>.png` filenames.
    """
    items = _hud_pack_scope_items(category)
    if not items:
        raise FileNotFoundError(f"Categoría HUD vacía: {category}")

    expected_by_name = {f"{it['raw_name'].lower()}.png": it for it in items}
    valid_img_exts = {".png", ".jpg", ".jpeg", ".webp"}

    uploaded_files: Dict[str, bytes] = {}
    unknown_files: List[str] = []

    try:
        with zipfile.ZipFile(io.BytesIO(zip_bytes), "r") as zf:
            for info in zf.infolist():
                if info.is_dir():
                    continue
                if "__MACOSX" in info.filename or Path(info.filename).name.startswith("."):
                    continue
                bname = Path(info.filename).name
                ext = Path(bname).suffix.lower()
                if bname.lower() == "readme_pack.txt" or ext == ".txt":
                    continue
                if ext not in valid_img_exts:
                    unknown_files.append(bname)
                    continue
                key = f"{Path(bname).stem.lower()}.png"
                if key not in expected_by_name:
                    unknown_files.append(bname)
                else:
                    uploaded_files[key] = zf.read(info)
    except zipfile.BadZipFile:
        raise ValueError("El archivo subido no es un .zip válido")

    missing = sorted(set(expected_by_name.keys()) - set(uploaded_files.keys()))
    if missing or unknown_files:
        parts = []
        if missing:
            sample = ", ".join(missing[:8])
            more = f" (+{len(missing) - 8} más)" if len(missing) > 8 else ""
            parts.append(f"Faltan {len(missing)} de {len(expected_by_name)} sprites requeridos: {sample}{more}")
        if unknown_files:
            sample_u = ", ".join(unknown_files[:8])
            more_u = f" (+{len(unknown_files) - 8} más)" if len(unknown_files) > 8 else ""
            parts.append(f"Archivos con nombre no reconocido ({len(unknown_files)}): {sample_u}{more_u}")
        raise ValueError("Pack HUD incompleto o con nombres incorrectos. " + " | ".join(parts))

    # Encode all sprites first, grouped by ("global" | "singleplayer") -> {nk: xen_bytes}
    MODS_HUD_SRC_DIR.mkdir(parents=True, exist_ok=True)
    updates_by_group: Dict[str, Dict[int, bytes]] = {"global": {}, "singleplayer": {}}

    for fname, raw in uploaded_files.items():
        meta = expected_by_name[fname]
        sid = meta["id"]
        group = meta["group"]
        nk = int(meta["name_key"], 16)
        w, h = int(meta["width"]), int(meta["height"])
        orig_fmt = int(meta["xenos_format"])

        get_vanilla_hud_png_path(sid)
        hd_rgba = Image.open(io.BytesIO(raw)).convert("RGBA")
        hd_w, hd_h = hd_rgba.size
        use_hd_hptex = (hd_w > w or hd_h > h)
        hd_rgba.save(MODS_HUD_SRC_DIR / f"{sid}.png", format="PNG")

        base_rgba = hd_rgba if (hd_w, hd_h) == (w, h) else hd_rgba.resize((w, h), Image.Resampling.LANCZOS)
        base_fmt = "dxt1" if orig_fmt == tf.XENON_FMT_DXT1 else "dxt5"
        xen_bytes, _ = bm.encode_image_to_img_xen(
            base_rgba,
            width=w,
            height=h,
            fmt=base_fmt,
            hd_tag_csum=(nk if use_hd_hptex else 0),
        )
        updates_by_group[group][nk] = xen_bytes

        hptex_path = _hud_hptex_path(nk)
        if use_hd_hptex:
            MODS_TEX_DIR.mkdir(parents=True, exist_ok=True)
            tw, th = _snap_hd_dims(hd_w, hd_h)
            hd_enc = hd_rgba if (hd_w, hd_h) == (tw, th) else hd_rgba.resize((tw, th), Image.Resampling.LANCZOS)
            hptex.encode_image_to_hptex(hd_enc, hptex_path, size=None, flip_v=False, fmt="auto")
        elif hptex_path.is_file():
            hptex_path.unlink()

    # Batch-patch each affected PAK/PAB ONCE (much faster than per-sprite repacking)
    HUD_PAK_BACKUP_DIR.mkdir(parents=True, exist_ok=True)
    toc_updates: List[Tuple[int, int, int]] = []
    patched_paks: List[str] = []

    for group, nk_map in updates_by_group.items():
        if not nk_map:
            continue
        targets: List[Tuple[str, Optional[str]]] = (
            [(p, b) for p, b in GLOBAL_VARIANTS] if group == "global" else [(SINGLEPLAYER_PAK_REL, None)]
        )
        for pak_rel, pab_rel in targets:
            pak_path = COMPRESSED_DIR / pak_rel
            pab_path = (COMPRESSED_DIR / pab_rel) if pab_rel else None
            if not pak_path.is_file() or (pab_path and not pab_path.is_file()):
                continue
            arc = tf.parse_pak(
                tf.lzss_decode(pak_path.read_bytes()),
                tf.lzss_decode(pab_path.read_bytes()) if pab_path else None,
            )
            changed = False
            for e in arc.entries:
                if e.ext_key == IMG_EXT_KEY and e.name_key in nk_map:
                    e.payload = nk_map[e.name_key]
                    changed = True
            if not changed:
                continue

            pak_bkp = HUD_PAK_BACKUP_DIR / Path(pak_rel).name
            if not pak_bkp.is_file():
                shutil.copy2(pak_path, pak_bkp)
            if pab_path and pab_rel:
                pab_bkp = HUD_PAK_BACKUP_DIR / Path(pab_rel).name
                if not pab_bkp.is_file():
                    shutil.copy2(pab_path, pab_bkp)

            new_pak_decomp, new_pab_decomp = tf.serialize_pak(arc, repack_align=None)
            new_pak_comp = tf.lzss_encode(new_pak_decomp)
            pak_path.write_bytes(new_pak_comp)
            toc_updates.append((tf.qbkey_ns(pak_rel), len(new_pak_decomp), len(new_pak_comp)))
            patched_paks.append(pak_rel)

            if pab_path and pab_rel and new_pab_decomp is not None:
                new_pab_comp = tf.lzss_encode(new_pab_decomp)
                pab_path.write_bytes(new_pab_comp)
                toc_updates.append((tf.qbkey_ns(pab_rel), len(new_pab_decomp), len(new_pab_comp)))
                patched_paks.append(pab_rel)

    if toc_updates and COMPRESS_TOC_PATH.is_file():
        toc_bkp = HUD_PAK_BACKUP_DIR / "compress.toc.xen"
        if not toc_bkp.is_file():
            shutil.copy2(COMPRESS_TOC_PATH, toc_bkp)
        patched_toc, _ = tf.patch_compress_toc(COMPRESS_TOC_PATH.read_bytes(), toc_updates)
        COMPRESS_TOC_PATH.write_bytes(patched_toc)

    return {
        "ok": True,
        "category": category,
        "installed": len(uploaded_files),
        "patched_paks": patched_paks,
    }
