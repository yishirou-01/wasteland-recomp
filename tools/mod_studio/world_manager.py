#!/usr/bin/env python3
"""
tools/mod_studio/world_manager.py
Manages THAW World & Vehicle textures from Compressed/Worlds/worldZones/*/*.pak.xen.
Overrides use native runtime mods/textures/0x<csum>.hptex (supports HD/2K/4K without repacking PAKs).
Supports both single-texture replacement and strict full-pack .zip upload/download per zone.
"""
from __future__ import annotations

import io
import json
import os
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
import hptex
import vanilla_extractor as ve

WORLD_ZONES_DIR = DATA_ROOT / "extracted_iso" / "Compressed" / "Worlds" / "worldZones"
WORLD_PNG_CACHE_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_world_png"
WORLD_CATALOG_CACHE = DATA_ROOT / ".cache" / "mod_studio" / "world_zones_v1.json"
MODS_TEX_DIR = ve.MODS_TEX_DIR
MODS_TEX_SRC_DIR = ve.MODS_TEX_SRC_DIR

TEX_WORLD_EXT = 0x8BFA5E8E
TEX_MODEL_EXT = 0x2B0A3095

ZONE_DEFS: List[Tuple[str, str, str]] = [
    ("vehicles", "Autos y Vehículos (Todas las zonas)", "vehicles"),
    ("Z_HO", "Hollywood", "world"),
    ("Z_BH", "Beverly Hills", "world"),
    ("Z_DT", "Downtown", "world"),
    ("z_el", "East LA", "world"),
    ("Z_SM", "Santa Monica", "world"),
    ("z_sr", "Skate Ranch", "world"),
    ("z_sv", "Vans Skatepark", "world"),
    ("z_lv", "Casino", "world"),
    ("z_oi", "Oil Rig", "world"),
    ("Z_Bus", "Autobús (Bus)", "vehicles"),
    ("Z_CH", "Chicago", "world"),
    ("z_ma", "Mall", "world"),
    ("z_ja", "Kyoto", "world"),
    ("z_sz", "Santa Cruz", "world"),
    ("z_at", "Atlanta / Ruins", "world"),
    ("z_dn", "Minneapolis", "world"),
    ("z_mainmenu", "Menú Principal", "world"),
]

VEHICLE_SOURCE_ZONES = ("Z_HO", "Z_BH", "Z_DT", "z_el", "Z_SM", "z_sr", "Z_Bus", "z_at", "z_dn", "z_ma", "z_sz")

# In-memory cache: zone_id -> {csum_int: TexEntry}
_ZONE_TEX_ENTRIES: Dict[str, Dict[int, Any]] = {}
# In-memory metadata cache: zone_id -> list of texture dicts
_ZONE_META_CACHE: Dict[str, List[Dict[str, Any]]] = {}


def _find_zone_pak(zone_folder: str) -> Optional[Path]:
    zd = WORLD_ZONES_DIR / zone_folder
    if not zd.is_dir():
        return None
    cands = [
        p for p in sorted(zd.glob("*.pak.xen"))
        if "_net" not in p.name.lower() and "ped" not in p.name.lower() and not p.name.endswith(".orig")
    ]
    return cands[0] if cands else None


def _load_zone_entries(zone_id: str) -> Dict[int, Any]:
    if zone_id in _ZONE_TEX_ENTRIES:
        return _ZONE_TEX_ENTRIES[zone_id]

    entries_by_csum: Dict[int, Any] = {}
    if zone_id == "vehicles":
        for zf in VEHICLE_SOURCE_ZONES:
            pak = _find_zone_pak(zf)
            if not pak:
                continue
            try:
                arc = tf.parse_pak(tf.lzss_decode(pak.read_bytes()), None)
                target_exts = (TEX_WORLD_EXT, TEX_MODEL_EXT) if zf == "Z_Bus" else (TEX_MODEL_EXT,)
                for e in arc.entries:
                    if e.ext_key not in target_exts:
                        continue
                    tx = tf.parse_tex_xen(e.payload)
                    for te in tx.entries:
                        if te.csum not in entries_by_csum:
                            entries_by_csum[te.csum] = (te, "vehicle")
            except Exception:
                continue
    else:
        pak = _find_zone_pak(zone_id)
        if pak:
            try:
                arc = tf.parse_pak(tf.lzss_decode(pak.read_bytes()), None)
                for e in arc.entries:
                    if e.ext_key not in (TEX_WORLD_EXT, TEX_MODEL_EXT):
                        continue
                    kind = "vehicle" if (e.ext_key == TEX_MODEL_EXT or zone_id == "Z_Bus") else "world"
                    tx = tf.parse_tex_xen(e.payload)
                    for te in tx.entries:
                        if te.csum not in entries_by_csum:
                            entries_by_csum[te.csum] = (te, kind)
            except Exception:
                pass

    _ZONE_TEX_ENTRIES[zone_id] = entries_by_csum
    return entries_by_csum


def _get_zone_static_meta(zone_id: str) -> List[Dict[str, Any]]:
    if zone_id in _ZONE_META_CACHE:
        return _ZONE_META_CACHE[zone_id]

    entries = _load_zone_entries(zone_id)
    out: List[Dict[str, Any]] = []
    for csum, (te, kind) in entries.items():
        hx = f"0x{csum:08x}"
        out.append({
            "checksum": hx,
            "filename": f"{hx}.png",
            "width": te.width,
            "height": te.height,
            "format": ve._format_name(te.xenos_format),
            "mips": te.mips,
            "kind": kind,
        })
    # Sort: vehicles first, then largest textures first (more visually important), then checksum
    out.sort(key=lambda x: (0 if x["kind"] == "vehicle" else 1, -(x["width"] * x["height"]), x["checksum"]))
    _ZONE_META_CACHE[zone_id] = out
    return out


def list_zones() -> List[Dict[str, Any]]:
    cached_counts: Dict[str, int] = {}
    if WORLD_CATALOG_CACHE.is_file():
        try:
            data = json.loads(WORLD_CATALOG_CACHE.read_text(encoding="utf-8"))
            if isinstance(data, dict) and data.get("version") == 1:
                cached_counts = data.get("counts", {})
        except Exception:
            pass

    active_overrides = ve.get_active_texture_overrides()
    zones_out: List[Dict[str, Any]] = []
    dirty_cache = False

    for zid, label, kind in ZONE_DEFS:
        if zid != "vehicles" and not _find_zone_pak(zid):
            continue
        if zid in cached_counts:
            total = cached_counts[zid]
        else:
            total = len(_get_zone_static_meta(zid))
            cached_counts[zid] = total
            dirty_cache = True
        modded_cnt = 0
        if zid in _ZONE_META_CACHE:
            modded_cnt = sum(1 for t in _ZONE_META_CACHE[zid] if t["checksum"] in active_overrides)
        zones_out.append({
            "id": zid,
            "name": label,
            "kind": kind,
            "count": total,
            "modded": modded_cnt,
        })

    if dirty_cache:
        WORLD_CATALOG_CACHE.parent.mkdir(parents=True, exist_ok=True)
        WORLD_CATALOG_CACHE.write_text(
            json.dumps({"version": 1, "counts": cached_counts}, indent=2),
            encoding="utf-8",
        )
    return zones_out


def list_zone_textures(zone_id: str) -> Dict[str, Any]:
    meta_list = _get_zone_static_meta(zone_id)
    active_overrides = ve.get_active_texture_overrides()
    items: List[Dict[str, Any]] = []
    modded_cnt = 0
    for m in meta_list:
        hx = m["checksum"]
        is_over = hx in active_overrides
        if is_over:
            modded_cnt += 1
        src_png = MODS_TEX_SRC_DIR / f"{hx}.png"
        items.append({
            **m,
            "overridden": is_over,
            "vanilla_url": f"/api/world/vanilla/{zone_id}/{hx}.png",
            "override_url": f"/api/texture/override/{hx}.png" if (is_over and src_png.is_file()) else "",
        })
    label = next((name for zid, name, _ in ZONE_DEFS if zid == zone_id), zone_id)
    return {
        "zone_id": zone_id,
        "zone_name": label,
        "count": len(items),
        "modded": modded_cnt,
        "items": items,
    }


def get_vanilla_world_png_path(zone_id: str, csum_hex: str) -> Optional[Path]:
    hx = csum_hex.lower()
    if not hx.startswith("0x"):
        hx = "0x" + hx
    try:
        csum = int(hx[2:], 16)
    except ValueError:
        return None
    hx = f"0x{csum:08x}"

    WORLD_PNG_CACHE_DIR.mkdir(parents=True, exist_ok=True)
    cached = WORLD_PNG_CACHE_DIR / f"{hx}.png"
    if cached.is_file():
        return cached

    entries = _load_zone_entries(zone_id)
    pair = entries.get(csum)
    if not pair:
        return None
    te, _kind = pair
    img = ve.decode_tex_entry_to_image(te)
    img.save(cached, format="PNG")
    return cached


def export_zone_pack_zip(zone_id: str) -> Tuple[bytes, str]:
    """Generate a .zip containing all vanilla textures of zone_id with exact required filenames."""
    meta_list = _get_zone_static_meta(zone_id)
    if not meta_list:
        raise FileNotFoundError(f"Zona sin texturas: {zone_id}")

    label = next((name for zid, name, _ in ZONE_DEFS if zid == zone_id), zone_id)
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        readme = (
            f"THAW Mod Studio — Pack de Texturas Vanilla ({label} / {zone_id})\n"
            f"Total de texturas requeridas: {len(meta_list)}\n\n"
            "INSTRUCCIONES:\n"
            "1. Editá o reescalá (HD/2K/4K) las imágenes PNG conservando EXACTAMENTE el mismo nombre de archivo (0xXXXXXXXX.png).\n"
            "2. Comprimí TODAS las imágenes en un archivo .zip.\n"
            "3. Subí el .zip en Mod Studio -> Mundo / Autos -> Subir Pack (.zip).\n"
            "Nota: Para instalar como pack, deben estar TODAS las texturas de esta zona con sus nombres exactos.\n"
        )
        zf.writestr("README_PACK.txt", readme)
        for m in meta_list:
            png_path = get_vanilla_world_png_path(zone_id, m["checksum"])
            if png_path and png_path.is_file():
                zf.write(png_path, arcname=m["filename"])
    return buf.getvalue(), f"thaw_pack_{zone_id.lower()}.zip"


def install_world_pack_zip(zone_id: str, zip_bytes: bytes) -> Dict[str, Any]:
    """
    Strictly validate and install a complete World/Vehicle texture pack (.zip).
    Requires ALL textures of zone_id to be present with exact filenames (0xXXXXXXXX.png).
    """
    meta_list = _get_zone_static_meta(zone_id)
    if not meta_list:
        raise FileNotFoundError(f"Zona desconocida: {zone_id}")

    expected_by_name = {m["filename"].lower(): m["checksum"] for m in meta_list}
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
            parts.append(f"Faltan {len(missing)} de {len(expected_by_name)} texturas requeridas: {sample}{more}")
        if unknown_files:
            sample_u = ", ".join(unknown_files[:8])
            more_u = f" (+{len(unknown_files) - 8} más)" if len(unknown_files) > 8 else ""
            parts.append(f"Archivos con nombre no reconocido ({len(unknown_files)}): {sample_u}{more_u}")
        raise ValueError("Pack incompleto o con nombres incorrectos. " + " | ".join(parts))

    MODS_TEX_DIR.mkdir(parents=True, exist_ok=True)
    MODS_TEX_SRC_DIR.mkdir(parents=True, exist_ok=True)

    installed = 0
    for fname, raw in uploaded_files.items():
        csum = expected_by_name[fname]
        img = Image.open(io.BytesIO(raw)).convert("RGBA")
        img.save(MODS_TEX_SRC_DIR / f"{csum}.png", format="PNG")
        hptex.encode_image_to_hptex(img, MODS_TEX_DIR / f"{csum}.hptex", size=None, flip_v=False, fmt="auto")
        installed += 1

    return {
        "ok": True,
        "zone_id": zone_id,
        "installed": installed,
    }


def restore_zone_textures(zone_id: str) -> int:
    meta_list = _get_zone_static_meta(zone_id)
    removed = 0
    for m in meta_list:
        csum = m["checksum"]
        hit = False
        for f in (MODS_TEX_DIR / f"{csum}.hptex", MODS_TEX_SRC_DIR / f"{csum}.png"):
            if f.is_file():
                f.unlink()
                hit = True
        if hit:
            removed += 1
    return removed
