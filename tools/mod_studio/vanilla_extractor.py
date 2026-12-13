#!/usr/bin/env python3
"""
tools/mod_studio/vanilla_extractor.py
Scans extracted_iso/data/models/ for THAW vanilla .skin.xen + .tex.xen assets,
extracts 3D meshes (positions, normals, UVs, indices, submesh texture checksums)
and decodes Xenos-tiled textures (DXT1/DXT5/ARGB8888/DXN) to PNGs.
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import struct
import sys
from collections import OrderedDict
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[2]
DATA_ROOT = Path(os.environ["THAW_DATA_DIR"]).resolve() if os.environ.get("THAW_DATA_DIR") else REPO_ROOT
TOOLS_DIR = REPO_ROOT / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import thaw_formats as tf
import compile_r17a as c17
import npc_convert as nc

MODELS_DIR = DATA_ROOT / "extracted_iso" / "data" / "models"
COMPRESSED_DIR = DATA_ROOT / "extracted_iso" / "Compressed"
MODS_NPCS_DIR = DATA_ROOT / "mods" / "npcs"
MODS_TEX_DIR = DATA_ROOT / "mods" / "textures"
MODS_TEX_SRC_DIR = MODS_TEX_DIR / "sources"
CACHE_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_tex"
PAK_CATALOG_CACHE_FILE = DATA_ROOT / ".cache" / "mod_studio" / "pak_catalog_v2.json"

SKIN_EXT_KEY = 0x64112E85
TEX_EXT_KEY = 0x2B0A3095

ZONE_NAMES: Dict[str, str] = {
    "z_ho": "Hollywood",
    "z_bh": "Beverly Hills",
    "z_dt": "Downtown",
    "z_el": "East LA",
    "z_sm": "Santa Monica",
    "z_sr": "Skate Ranch",
    "z_oi": "Oil Rig",
    "z_lv": "Casino",
    "z_sv": "Vans Skatepark",
    "z_sv2": "Vans Skatepark 2",
    "z_dn": "Downhill",
    "z_ja": "Kyoto",
    "z_ma": "Mall",
    "z_ms": "Marseille",
    "z_ch": "Chicago",
    "z_at": "Atlanta",
    "z_sz": "Suburbia",
    "z_ru": "Ruins",
    "z_in": "Industrial",
    "z_bh2": "Beverly Hills 2",
    "z_dt2": "Downtown 2",
    "z_ho2": "Hollywood 2",
    "z_sm2": "Santa Monica 2",
    "z_el2": "East LA 2",
    "z_sr2": "Skate Ranch 2",
}

KNOWN_SKIN_NAMES: List[str] = [
    "Cut_Mindy_Body.skin",
    "Cut_Mindy_Body_Sketch.skin",
    "Cut_Mindy_Head.skin",
    "Cut_Kelly_Body.skin",
    "Cut_Kelly_Head.skin",
    "Cut_Boone_Body.skin",
    "Cut_Boone_Head.skin",
    "Cut_Murphy_Body.skin",
    "Cut_Murphy_Head.skin",
    "Cut_Murphy_FULL.skin",
    "igc_mindy_head.skin",
    "ped_mindy.skin",
    "ped_mindy_head.skin",
    "ped_boone.skin",
    "ped_boone_head.skin",
    "ped_murphy.skin",
    "ped_murphy_head.skin",
    "ped_kelly.skin",
    "ped_kelly_head.skin",
]

# Curated featured NPCs with friendly names, primary .skin.xen paths, and presets
FEATURED_NPCS: List[Dict[str, Any]] = [
    {
        "id": "mindy",
        "name": "Mindy (Completa / Cutscene)",
        "role": "Historia — Hollywood",
        "preset": "mindy",
        "skin_rel": "peds/ped_mindy/ped_mindy_full.skin.xen",
        "extra_skins": [
            "peds/ped_mindy/ped_mindy_xen.skin.xen",
            "peds/ped_mindy/ped_mindy_head_xen.skin.xen",
        ],
        "default_height_in": 67.19,
    },
    {
        "id": "mindy_xen_body",
        "name": "Mindy (Gameplay HD — Cuerpo)",
        "role": "Historia — Hollywood (Xbox 360)",
        "preset": "mindy",
        "skin_rel": "peds/ped_mindy/ped_mindy_xen.skin.xen",
        "extra_skins": [],
        "default_height_in": 67.19,
    },
    {
        "id": "mindy_xen_head",
        "name": "Mindy (Gameplay HD — Cabeza)",
        "role": "Historia — Hollywood (Xbox 360)",
        "preset": "mindy",
        "skin_rel": "peds/ped_mindy/ped_mindy_head_xen.skin.xen",
        "extra_skins": [],
        "default_height_in": 67.19,
    },
    {
        "id": "boone",
        "name": "Boone",
        "role": "Historia — Skate Ranch",
        "preset": "boone",
        "skin_rel": "peds/ped_boone/ped_boone_full.skin.xen",
        "extra_skins": [
            "peds/ped_boone/ped_boone.skin.xen",
            "peds/ped_boone/ped_boone_head.skin.xen",
        ],
        "default_height_in": 71.5,
    },
    {
        "id": "murphy",
        "name": "Murphy",
        "role": "Historia — Skate Ranch",
        "preset": "murphy",
        "skin_rel": "peds/ped_murphy/ped_murphy_full.skin.xen",
        "extra_skins": [
            "peds/ped_murphy/ped_murphy.skin.xen",
            "peds/ped_murphy/ped_murphy_head.skin.xen",
        ],
        "default_height_in": 70.0,
    },
    {
        "id": "kelly",
        "name": "Kelly",
        "role": "Historia — Hollywood",
        "preset": "kelly",
        "skin_rel": "peds/ped_kelly/ped_kelly.skin.xen",
        "extra_skins": [],
        "default_height_in": 68.0,
    },
    {
        "id": "barber",
        "name": "Barber",
        "role": "Tienda — Peluquería",
        "preset": "barber",
        "skin_rel": "peds/ped_barber/ped_barber.skin.xen",
        "extra_skins": [],
        "default_height_in": 70.0,
    },
    {
        "id": "hollywood_skater",
        "name": "Hollywood Skater",
        "role": "NPC — Hollywood",
        "preset": "hollywood_skater",
        "skin_rel": "peds/ped_skater_01/ped_skater_01.skin.xen",
        "extra_skins": [],
        "default_height_in": 70.0,
    },
]

# In-memory cache of scanned catalog, texture locations, and small LRU of parsed PAKs
_CATALOG_CACHE: Optional[List[Dict[str, Any]]] = None
_TEX_INDEX_CACHE: Dict[int, Tuple[Any, ...]] = {}
_PAK_LRU_CACHE: "OrderedDict[str, List[tf.PakEntry]]" = OrderedDict()
_PAK_LRU_MAX = 3


def _read_pak_entries(pak_path: Path) -> List[tf.PakEntry]:
    """Decompress LZSS .pak.xen (and optional .pab.xen) and parse entries, with tiny LRU cache."""
    key = str(pak_path)
    if key in _PAK_LRU_CACHE:
        _PAK_LRU_CACHE.move_to_end(key)
        return _PAK_LRU_CACHE[key]
    raw = tf.lzss_decode(pak_path.read_bytes())
    pab_path = pak_path.with_name(pak_path.name.replace(".pak.xen", ".pab.xen"))
    pab_raw = tf.lzss_decode(pab_path.read_bytes()) if pab_path.is_file() else None
    arc = tf.parse_pak(raw, pab_raw)
    entries = arc.entries
    _PAK_LRU_CACHE[key] = entries
    while len(_PAK_LRU_CACHE) > _PAK_LRU_MAX:
        _PAK_LRU_CACHE.popitem(last=False)
    return entries


def _format_name(fmt: int) -> str:
    return {
        tf.XENON_FMT_ARGB8888: "ARGB8888",
        tf.XENON_FMT_DXT1: "DXT1",
        19: "DXT3",
        tf.XENON_FMT_DXT5: "DXT5",
        tf.XENON_FMT_DXN: "DXN",
    }.get(fmt, f"FMT_{fmt}")


def _decode_argb8888_rgba(linear: bytes, width: int, height: int) -> bytes:
    out = bytearray(width * height * 4)
    n = min(len(linear) // 4, width * height)
    for i in range(n):
        a = linear[i * 4 + 0]
        r = linear[i * 4 + 1]
        g = linear[i * 4 + 2]
        b = linear[i * 4 + 3]
        out[i * 4 + 0] = r
        out[i * 4 + 1] = g
        out[i * 4 + 2] = b
        out[i * 4 + 3] = a
    return bytes(out)


def decode_tex_entry_to_image(entry: tf.TexEntry) -> Image.Image:
    """Decode mip 0 of a Xenos TexEntry into an RGBA PIL Image (no V-flip)."""
    w = max(1, entry.width)
    h = max(1, entry.height)
    fmt = entry.xenos_format
    bb = tf.xenos_block_bytes(fmt) if fmt in (6, 18, 20, 49) else 8

    slices = tf.xenos_mip_slices(w, h, max(1, entry.mips), fmt if fmt in (6, 18, 20, 49) else 18, len(entry.payload))
    mw, mh, moff, msz = slices[0]
    mip0_tiled = entry.payload[moff : moff + msz]

    if fmt == tf.XENON_FMT_ARGB8888:
        ux, uy = mw, mh
        base_off = tf.xenos_surface_byte_offset(mw, mh, 4)
        linear = tf.xenos_untile_units(
            mip0_tiled, ux, uy, 4, swap_w=entry.swap_width, source_base_offset=base_off
        )
        rgba = _decode_argb8888_rgba(linear, mw, mh)
    elif fmt == tf.XENON_FMT_DXT1:
        ux = max(1, (mw + 3) // 4)
        uy = max(1, (mh + 3) // 4)
        base_off = tf.xenos_surface_byte_offset(mw, mh, 8)
        linear = tf.xenos_untile_units(
            mip0_tiled, ux, uy, 8, swap_w=entry.swap_width, source_base_offset=base_off
        )
        rgba = c17.decode_dxt1_rgba(linear, mw, mh)
    elif fmt == tf.XENON_FMT_DXT5:
        ux = max(1, (mw + 3) // 4)
        uy = max(1, (mh + 3) // 4)
        base_off = tf.xenos_surface_byte_offset(mw, mh, 16)
        linear = tf.xenos_untile_units(
            mip0_tiled, ux, uy, 16, swap_w=entry.swap_width, source_base_offset=base_off
        )
        rgba = tf.decode_dxt5_rgba(linear, mw, mh)
    else:
        # Fallback: try DXT5 if 16B/block else DXT1
        ux = max(1, (mw + 3) // 4)
        uy = max(1, (mh + 3) // 4)
        base_off = tf.xenos_surface_byte_offset(mw, mh, bb)
        linear = tf.xenos_untile_units(
            mip0_tiled, ux, uy, bb, swap_w=entry.swap_width, source_base_offset=base_off
        )
        rgba = tf.decode_dxt5_rgba(linear, mw, mh) if bb == 16 else c17.decode_dxt1_rgba(linear, mw, mh)

    return Image.frombytes("RGBA", (mw, mh), rgba)


def get_active_manifest() -> Dict[str, Any]:
    mf = MODS_NPCS_DIR / "manifest.json"
    if not mf.is_file():
        return {"schema_version": 1, "npcs": []}
    try:
        return json.loads(mf.read_text(encoding="utf-8"))
    except Exception:
        return {"schema_version": 1, "npcs": []}


def save_manifest(data: Dict[str, Any]) -> None:
    MODS_NPCS_DIR.mkdir(parents=True, exist_ok=True)
    mf = MODS_NPCS_DIR / "manifest.json"
    mf.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def get_active_texture_overrides() -> Dict[str, Path]:
    """Return map of lowercase hex '0xXXXXXXXX' -> .hptex path in mods/textures/."""
    out: Dict[str, Path] = {}
    if not MODS_TEX_DIR.is_dir():
        return out
    for p in MODS_TEX_DIR.iterdir():
        if not p.is_file() or p.suffix.lower() != ".hptex":
            continue
        stem = p.stem.lower()
        if "0x" in stem:
            hx = stem[stem.rfind("0x") + 2 :]
        elif len(stem) == 8:
            hx = stem
        else:
            continue
        try:
            val = int(hx, 16)
            out[f"0x{val:08x}"] = p
        except ValueError:
            continue
    return out


def _skin_path_to_id(rel_path: str) -> str:
    stem = rel_path.replace("\\", "/")
    if stem.lower().endswith(".skin.xen"):
        stem = stem[: -len(".skin.xen")]
    return stem.replace("/", "__").lower()


def _friendly_name(rel_path: str) -> str:
    base = Path(rel_path).name
    for suf in (".skin.xen", ".skin"):
        if base.lower().endswith(suf):
            base = base[: -len(suf)]
            break
    parts = [p for p in base.replace("-", "_").split("_") if p]
    if parts and parts[0].lower() in ("ped", "skater"):
        parts = parts[1:]
    return " ".join(w.capitalize() for w in parts) or base


def _category_of(rel_path: str) -> str:
    low = rel_path.lower().replace("\\", "/")
    if low.startswith("models/"):
        low = low[len("models/") :]
    top = low.split("/")[0]
    if top in ("peds", "ped_male", "ped_female", "animals"):
        return "peds"
    if top in ("skater_pro", "skater_secret"):
        return "pros"
    if top in ("cutscenes",) or "/igc/" in low or low.startswith("igc_"):
        return "cutscenes"
    return "skater_parts"


_SKIN_ASCII_RE = re.compile(rb"[A-Za-z0-9_\\/-]+\.skin(?:\.xen)?", re.I)


def _extract_skin_names_from_bytes(blob: bytes, nk_to_path: Dict[int, str]) -> None:
    for m in _SKIN_ASCII_RE.finditer(blob):
        s = m.group(0).decode("ascii", "ignore").replace("\\", "/")
        if s.lower().endswith(".xen"):
            s = s[:-4]
        if len(s) < 6 or len(s) > 160:
            continue
        cands = [s]
        if not s.lower().startswith("models/"):
            cands.append("models/" + s)
        for cand in cands:
            nk = tf.qbkey_ns(cand)
            nk_to_path.setdefault(nk, cand)
            bn = Path(cand).name
            nk_to_path.setdefault(tf.qbkey_ns(bn), cand)


def _build_skin_name_map() -> Dict[int, str]:
    nk_to_path: Dict[int, str] = {}
    for nm in KNOWN_SKIN_NAMES:
        nk_to_path[tf.qbkey_ns(nm)] = f"models/cutscenes/{nm}"
        nk_to_path[tf.qbkey_ns(f"models/cutscenes/{nm}")] = f"models/cutscenes/{nm}"
        nk_to_path[tf.qbkey_ns(f"models/peds/igc/{nm}")] = f"models/peds/igc/{nm}"

    qb_pak = COMPRESSED_DIR / "Pak" / "qb.pak.xen"
    qb_pab = COMPRESSED_DIR / "Pak" / "qb.pab.xen"
    for p in (qb_pak, qb_pab):
        if p.is_file():
            try:
                _extract_skin_names_from_bytes(tf.lzss_decode(p.read_bytes()), nk_to_path)
            except Exception as ex:
                print(f"[mod_studio] Warning: failed scanning {p.name} for skin names: {ex}")
    return nk_to_path


def _zone_label(folder_name: str) -> str:
    return ZONE_NAMES.get(folder_name.lower(), folder_name.upper())


def _scan_packed_npcs(loose_nks: set[int], force: bool = False) -> List[Dict[str, Any]]:
    """
    Discover all NPCs/skins packed inside LZSS .pak.xen archives that do not exist
    as loose files in extracted_iso/data/models/. Cached on disk for instant startup.
    """
    if not COMPRESSED_DIR.is_dir():
        return []

    if not force and PAK_CATALOG_CACHE_FILE.is_file():
        try:
            cached = json.loads(PAK_CATALOG_CACHE_FILE.read_text(encoding="utf-8"))
            if isinstance(cached, dict) and cached.get("version") == 2 and isinstance(cached.get("items"), list):
                return cached["items"]
        except Exception:
            pass

    nk_to_path = _build_skin_name_map()

    # Map name_key -> aggregated record
    records: Dict[int, Dict[str, Any]] = {}

    def register_pak_group(pak_paths: List[Path], group_kind: str) -> None:
        for p in pak_paths:
            low_name = p.name.lower()
            if "_text" in low_name or p.stat().st_size > 15_000_000:
                continue
            try:
                raw = tf.lzss_decode(p.read_bytes())
                _extract_skin_names_from_bytes(raw, nk_to_path)
                # Also peek sibling _text.pak.xen if present for cutscene names
                if group_kind == "cutscenes":
                    for tp in p.parent.glob("*_text*.pak.xen"):
                        try:
                            _extract_skin_names_from_bytes(tf.lzss_decode(tp.read_bytes()), nk_to_path)
                        except Exception:
                            pass
                pab = p.with_name(p.name.replace(".pak.xen", ".pab.xen"))
                pab_raw = tf.lzss_decode(pab.read_bytes()) if pab.is_file() else None
                arc = tf.parse_pak(raw, pab_raw)
            except Exception as ex:
                print(f"[mod_studio] Warning: failed scanning {p}: {ex}")
                continue

            pak_rel = str(p.relative_to(COMPRESSED_DIR)).replace("\\", "/")
            if group_kind == "zone_ped":
                loc_label = _zone_label(p.parent.name)
            elif group_kind == "global":
                loc_label = "Global"
            elif group_kind == "igc":
                loc_label = p.parent.name
            else:
                loc_label = p.parent.name

            for idx, e in enumerate(arc.entries):
                if e.ext_key != SKIN_EXT_KEY:
                    continue
                if e.name_key in loose_nks:
                    continue
                rec = records.get(e.name_key)
                if rec is None:
                    records[e.name_key] = {
                        "name_key": e.name_key,
                        "pak_rel": pak_rel,
                        "skin_entry_idx": idx,
                        "group_kind": group_kind,
                        "pak_stem": p.name[:-8] if low_name.endswith(".pak.xen") else p.stem,
                        "locations": [loc_label],
                    }
                else:
                    if loc_label not in rec["locations"]:
                        rec["locations"].append(loc_label)

    register_pak_group(sorted((COMPRESSED_DIR / "Worlds" / "worldZones").glob("*/*ped.pak.xen")), "zone_ped")
    register_pak_group(sorted((COMPRESSED_DIR / "Worlds" / "Global").glob("*.pak.xen")), "global")
    register_pak_group(sorted((COMPRESSED_DIR / "Pak" / "IGC").glob("*/*.pak.xen")), "igc")
    register_pak_group(sorted((COMPRESSED_DIR / "Cutscenes").rglob("*.pak.xen")), "cutscenes")

    out: List[Dict[str, Any]] = []
    for nk, rec in records.items():
        hx = f"0x{nk:08x}"
        resolved = nk_to_path.get(nk)
        gkind = rec["group_kind"]
        locs = rec["locations"]

        if resolved:
            skin_rel = resolved
            friendly = _friendly_name(resolved)
            cat = _category_of(resolved)
            if gkind in ("igc", "cutscenes"):
                cat = "cutscenes"
        elif gkind == "igc":
            stem = rec["pak_stem"]
            skin_rel = f"pak/{rec['pak_rel']}#{stem}"
            friendly = _friendly_name(stem + ".skin")
            if not friendly.lower().startswith("igc"):
                friendly = f"IGC {friendly}"
            cat = "cutscenes"
        elif gkind == "cutscenes":
            skin_rel = f"pak/{rec['pak_rel']}#{hx}"
            friendly = f"Cutscene {locs[0]} ({hx})"
            cat = "cutscenes"
        elif gkind == "global":
            skin_rel = f"pak/{rec['pak_rel']}#{hx}"
            friendly = f"Global Prop/NPC ({hx})"
            cat = "peds"
        else:
            skin_rel = f"pak/{rec['pak_rel']}#{hx}"
            friendly = f"Ped {locs[0]} ({hx})"
            cat = "peds"

        loc_summary = ", ".join(locs[:4]) + (f" +{len(locs) - 4}" if len(locs) > 4 else "")
        if gkind == "zone_ped":
            role = f"PAK Zona: {loc_summary}"
        elif gkind == "igc":
            role = f"PAK IGC / Diálogo ({loc_summary})"
        elif gkind == "cutscenes":
            role = f"PAK Cutscene: {loc_summary}"
        else:
            role = f"PAK Global ({loc_summary})"

        item_id = f"pak_{hx}"
        if resolved:
            slug = _skin_path_to_id(resolved + ".xen")
            item_id = f"pak__{slug}"

        out.append({
            "id": item_id,
            "name": friendly,
            "role": role,
            "category": cat,
            "preset": None,
            "skin_rel": skin_rel,
            "exists": True,
            "default_height_in": 70.0,
            "source_type": "pak",
            "pak_rel": rec["pak_rel"],
            "skin_entry_idx": rec["skin_entry_idx"],
            "skin_name_key": hx,
            "zones": locs,
        })

    # Sort named items alphabetically before unnamed hex items
    out.sort(key=lambda x: (x["name"].startswith(("Ped ", "Cutscene ", "Global ")) and "(0x" in x["name"], x["name"].lower()))

    try:
        PAK_CATALOG_CACHE_FILE.parent.mkdir(parents=True, exist_ok=True)
        PAK_CATALOG_CACHE_FILE.write_text(
            json.dumps({"version": 2, "items": out}, indent=2) + "\n",
            encoding="utf-8",
        )
    except Exception as ex:
        print(f"[mod_studio] Warning: failed writing pak catalog cache: {ex}")

    return out


def build_catalog(force: bool = False) -> List[Dict[str, Any]]:
    global _CATALOG_CACHE
    if _CATALOG_CACHE is None or force:
        items: List[Dict[str, Any]] = []
        featured_skins: set[str] = set()
        loose_nks: set[int] = set()

        # 1. Featured NPCs first
        for feat in FEATURED_NPCS:
            skin_path = MODELS_DIR / feat["skin_rel"]
            if not skin_path.is_file():
                # Fallback: find first .skin.xen in that folder
                folder = skin_path.parent
                if folder.is_dir():
                    cands = sorted(folder.glob("*.skin.xen"))
                    if cands:
                        skin_path = cands[0]
            skin_rel = str(skin_path.relative_to(MODELS_DIR)).replace("\\", "/") if skin_path.is_file() else feat["skin_rel"]
            featured_skins.add(skin_rel.lower())
            if skin_rel.lower().endswith(".xen"):
                loose_nks.add(tf.qbkey_ns("models/" + skin_rel[:-4]))
                loose_nks.add(tf.qbkey_ns(Path(skin_rel).name[:-4]))
            items.append({
                "id": feat["id"],
                "name": feat["name"],
                "role": feat["role"],
                "category": "featured",
                "preset": feat["preset"],
                "skin_rel": skin_rel,
                "exists": skin_path.is_file(),
                "default_height_in": feat["default_height_in"],
                "source_type": "loose",
            })

        # 2. Scan all loose .skin.xen in extracted_iso/data/models/
        if MODELS_DIR.is_dir():
            for p in sorted(MODELS_DIR.rglob("*.skin.xen")):
                rel = str(p.relative_to(MODELS_DIR)).replace("\\", "/")
                if rel.lower().endswith(".xen"):
                    loose_nks.add(tf.qbkey_ns("models/" + rel[:-4]))
                    loose_nks.add(tf.qbkey_ns(p.name[:-4]))
                if rel.lower() in featured_skins:
                    continue
                cat = _category_of(rel)
                items.append({
                    "id": _skin_path_to_id(rel),
                    "name": _friendly_name(rel),
                    "role": rel.split("/")[0],
                    "category": cat,
                    "preset": None,
                    "skin_rel": rel,
                    "exists": True,
                    "default_height_in": 70.0,
                    "source_type": "loose",
                })

        # 3. Scan all packed-only NPCs inside LZSS .pak.xen archives
        seen_ids = {it["id"] for it in items}
        for pit in _scan_packed_npcs(loose_nks, force=force):
            if pit["id"] in seen_ids:
                pit = dict(pit)
                pit["id"] = f"pak_{pit['skin_name_key']}"
            seen_ids.add(pit["id"])
            items.append(pit)

        _CATALOG_CACHE = items

    # Attach live mod status
    manifest = get_active_manifest()
    active_models = {e.get("id"): e for e in manifest.get("npcs", []) if e.get("id")}
    active_tex = get_active_texture_overrides()

    result = []
    for it in _CATALOG_CACHE:
        entry = dict(it)
        entry["has_custom_model"] = it["id"] in active_models
        if entry["has_custom_model"]:
            m = active_models[it["id"]]
            entry["custom_model_info"] = {
                "mesh": m.get("mesh", ""),
                "wpc_dir": m.get("wpc_dir", ""),
                "wpc_name": m.get("wpc_name", ""),
                "submeshes": len(m.get("submesh_textures", [])),
            }
        else:
            entry["custom_model_info"] = None
        entry["total_global_tex_overrides"] = len(active_tex)
        result.append(entry)
    return result


def find_catalog_item(npc_id: str) -> Optional[Dict[str, Any]]:
    for it in build_catalog():
        if it["id"] == npc_id:
            return it
    return None


def _find_tex_xen_for_skin(skin_path: Path) -> Optional[Path]:
    stem = skin_path.name
    if stem.lower().endswith(".skin.xen"):
        cand = skin_path.parent / (stem[: -len(".skin.xen")] + ".tex.xen")
        if cand.is_file():
            return cand
    # Try any .tex.xen in the same folder
    cands = sorted(skin_path.parent.glob("*.tex.xen"))
    return cands[0] if cands else None


def _ensure_cached_vanilla_png(entry: tf.TexEntry) -> Path:
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    out_path = CACHE_DIR / f"0x{entry.csum:08x}.png"
    if not out_path.is_file():
        img = decode_tex_entry_to_image(entry)
        img.save(out_path, format="PNG")
    return out_path


def get_vanilla_texture_png_path(checksum_hex: str) -> Optional[Path]:
    hx = checksum_hex.lower().replace("0x", "")
    csum = int(hx, 16)
    cached = CACHE_DIR / f"0x{csum:08x}.png"
    if cached.is_file():
        return cached
    if csum in _TEX_INDEX_CACHE:
        loc = _TEX_INDEX_CACHE[csum]
        if loc[0] == "loose":
            tex_path = loc[1]
            if tex_path.is_file():
                tx = tf.parse_tex_xen(tex_path.read_bytes())
                for e in tx.entries:
                    if e.csum == csum:
                        return _ensure_cached_vanilla_png(e)
        elif loc[0] == "pak":
            pak_path = COMPRESSED_DIR / loc[1]
            tex_idx = loc[2]
            if pak_path.is_file():
                entries = _read_pak_entries(pak_path)
                if 0 <= tex_idx < len(entries) and entries[tex_idx].ext_key == TEX_EXT_KEY:
                    tx = tf.parse_tex_xen(entries[tex_idx].payload)
                    for e in tx.entries:
                        if e.csum == csum:
                            return _ensure_cached_vanilla_png(e)
    return None


def _unpack_tristrip_to_triangles(indices: List[int], prim_type: int) -> List[int]:
    """Convert Xbox 360 D3DPT_TRIANGLESTRIP (6) or D3DPT_TRIANGLELIST (4) to triangle list."""
    if prim_type == 4:
        return list(indices[: (len(indices) // 3) * 3])
    # Default: triangle strip with degenerate-triangle restart
    tris: List[int] = []
    for i in range(len(indices) - 2):
        a, b, c = indices[i], indices[i + 1], indices[i + 2]
        if a == b or b == c or a == c:
            continue
        if i & 1:
            tris.extend((a, c, b))
        else:
            tris.extend((a, b, c))
    return tris


def extract_vanilla_npc_preview(npc_id: str) -> Dict[str, Any]:
    """
    Parse the vanilla .skin.xen and .tex.xen for npc_id and return:
      - submeshes: [{positions, normals, uvs, indices, tex_checksum, mat_checksum}]
      - textures: [{checksum, width, height, format, mips, overridden, vanilla_url, override_url}]
      - bbox_in / height_in / height_m
    Coordinates are returned in meters (Y-up, +Z front) for Three.js.
    """
    item = find_catalog_item(npc_id)
    if not item:
        raise FileNotFoundError(f"Unknown NPC id: {npc_id}")

    tex_entries_by_csum: Dict[int, tf.TexEntry] = {}

    if item.get("source_type") == "pak":
        pak_rel = item["pak_rel"]
        pak_path = COMPRESSED_DIR / pak_rel
        if not pak_path.is_file():
            raise FileNotFoundError(f"PAK file not found: {pak_path}")
        entries = _read_pak_entries(pak_path)
        skin_idx = int(item["skin_entry_idx"])
        if not (0 <= skin_idx < len(entries)) or entries[skin_idx].ext_key != SKIN_EXT_KEY:
            target_nk = int(item["skin_name_key"], 16)
            skin_idx = next((i for i, e in enumerate(entries) if e.ext_key == SKIN_EXT_KEY and e.name_key == target_nk), -1)
            if skin_idx < 0:
                raise FileNotFoundError(f"Skin {item['skin_name_key']} not found in {pak_rel}")

        sx = tf.parse_skin_xen(entries[skin_idx].payload)

        # Primary texture container in THAW PAKs is immediately before the .skin entry (index - 1)
        needed_tex_csums: set[int] = set()
        for raw_mat in sx.materials:
            if isinstance(raw_mat, (bytes, bytearray)) and len(raw_mat) >= 92:
                t0 = struct.unpack_from(">I", raw_mat, 88)[0]
                if t0:
                    needed_tex_csums.add(t0)

        def _load_pak_tex(t_idx: int) -> None:
            if not (0 <= t_idx < len(entries)) or entries[t_idx].ext_key != TEX_EXT_KEY:
                return
            try:
                tx = tf.parse_tex_xen(entries[t_idx].payload)
                for e in tx.entries:
                    if e.csum not in tex_entries_by_csum:
                        tex_entries_by_csum[e.csum] = e
                        _TEX_INDEX_CACHE[e.csum] = ("pak", pak_rel, t_idx)
                        _ensure_cached_vanilla_png(e)
            except Exception as ex:
                print(f"[mod_studio] Warning: failed to parse packed tex[{t_idx}] in {pak_rel}: {ex}")

        _load_pak_tex(skin_idx - 1)
        # Fallback: if any material texture checksum wasn't in entries[skin_idx - 1], scan other TEX entries in the same PAK
        if needed_tex_csums and not needed_tex_csums.issubset(tex_entries_by_csum.keys()):
            for j, e in enumerate(entries):
                if j == skin_idx - 1 or e.ext_key != TEX_EXT_KEY:
                    continue
                try:
                    tx = tf.parse_tex_xen(e.payload)
                    if any(te.csum in needed_tex_csums for te in tx.entries):
                        for te in tx.entries:
                            if te.csum in needed_tex_csums and te.csum not in tex_entries_by_csum:
                                tex_entries_by_csum[te.csum] = te
                                _TEX_INDEX_CACHE[te.csum] = ("pak", pak_rel, j)
                                _ensure_cached_vanilla_png(te)
                except Exception:
                    continue

        skin_rel_str = item["skin_rel"]
        if "#" not in skin_rel_str and skin_rel_str.lower().endswith(".skin"):
            skin_csum = f"0x{tf.qbkey_ns(Path(skin_rel_str).name):08x}"
        else:
            skin_csum = item["skin_name_key"]
    else:
        skin_path = MODELS_DIR / item["skin_rel"]
        if not skin_path.is_file():
            raise FileNotFoundError(f"Skin file not found: {skin_path}")

        sx = tf.parse_skin_xen(skin_path.read_bytes())
        tex_path = _find_tex_xen_for_skin(skin_path)

        if tex_path and tex_path.is_file():
            try:
                tx = tf.parse_tex_xen(tex_path.read_bytes())
                for e in tx.entries:
                    tex_entries_by_csum[e.csum] = e
                    _TEX_INDEX_CACHE[e.csum] = ("loose", tex_path)
                    _ensure_cached_vanilla_png(e)
            except Exception as ex:
                print(f"[mod_studio] Warning: failed to parse {tex_path}: {ex}")

        # Skin QBKey checksum (useful for non-preset NPCs)
        skin_name_no_xen = skin_path.name[:-4] if skin_path.name.lower().endswith(".xen") else skin_path.name
        skin_csum = f"0x{tf.qbkey_ns(skin_name_no_xen):08x}"

    # Map material checksum -> diffuse pass-0 texture checksum
    mat_to_tex: Dict[int, int] = {}
    mat_list_tex: List[Tuple[int, int]] = []
    for raw_mat in sx.materials:
        if isinstance(raw_mat, (bytes, bytearray)) and len(raw_mat) >= 92:
            m_csum = struct.unpack_from(">I", raw_mat, 0)[0]
            t0_csum = struct.unpack_from(">I", raw_mat, 88)[0]
            mat_to_tex[m_csum] = t0_csum
            mat_list_tex.append((m_csum, t0_csum))

    IN_TO_M = 0.0254
    submeshes_out: List[Dict[str, Any]] = []
    min_y = 1e9
    max_y = -1e9
    total_verts = 0
    total_tris = 0
    used_tex_csums: List[int] = []

    for mi, m in enumerate(sx.meshes):
        positions: List[float] = []
        normals: List[float] = []
        uvs: List[float] = []

        vcnt = sum(len(c.verts) for c in m.chunks)
        stride1 = m.uv_stride
        uv_bytes = m.uv_data

        vi = 0
        for c in m.chunks:
            for v in c.verts:
                px, py, pz = v.pos
                # THAW is Y-up in inches -> convert to meters for Three.js
                positions.extend((round(px * IN_TO_M, 5), round(py * IN_TO_M, 5), round(pz * IN_TO_M, 5)))
                if py < min_y:
                    min_y = py
                if py > max_y:
                    max_y = py
                nx, ny, nz = tf.unpack_dec3n_lsb(v.normal_raw)
                normals.extend((round(nx, 4), round(ny, 4), round(nz, 4)))

                # Stream 1 layout: typically 4 bytes RGBA color + float32 (u, v) at offset 4
                u, v_coord = 0.0, 0.0
                if stride1 >= 12 and (vi * stride1 + 12) <= len(uv_bytes):
                    u, v_coord = struct.unpack_from(">2f", uv_bytes, vi * stride1 + 4)
                elif stride1 >= 8 and (vi * stride1 + 8) <= len(uv_bytes):
                    u, v_coord = struct.unpack_from(">2f", uv_bytes, vi * stride1)
                uvs.extend((round(u, 5), round(v_coord, 5)))
                vi += 1

        prim_type = struct.unpack_from(">I", m.raw_header, 40)[0] if len(m.raw_header) >= 44 else 6
        tri_indices = _unpack_tristrip_to_triangles(m.indices, prim_type)

        # Resolve material / diffuse texture checksum for this submesh
        mat_csum = struct.unpack_from(">I", m.raw_header, 20)[0] if len(m.raw_header) >= 24 else 0
        tex_csum = mat_to_tex.get(mat_csum, 0)
        if tex_csum == 0 and mi < len(mat_list_tex):
            mat_csum, tex_csum = mat_list_tex[mi]
        if tex_csum and tex_csum not in used_tex_csums:
            used_tex_csums.append(tex_csum)

        total_verts += vcnt
        total_tris += len(tri_indices) // 3
        submeshes_out.append({
            "index": mi,
            "mat_checksum": f"0x{mat_csum:08x}",
            "tex_checksum": f"0x{tex_csum:08x}" if tex_csum else "",
            "positions": positions,
            "normals": normals,
            "uvs": uvs,
            "indices": tri_indices,
        })

    # Include any extra textures present in the .tex.xen (even if not referenced by pass 0)
    for csum in tex_entries_by_csum:
        if csum not in used_tex_csums:
            used_tex_csums.append(csum)

    active_overrides = get_active_texture_overrides()
    textures_out: List[Dict[str, Any]] = []
    for csum in used_tex_csums:
        hx = f"0x{csum:08x}"
        e = tex_entries_by_csum.get(csum)
        is_over = hx in active_overrides
        src_png = MODS_TEX_SRC_DIR / f"{hx}.png"
        ov_w, ov_h = 0, 0
        if is_over and src_png.is_file():
            try:
                with Image.open(src_png) as im:
                    ov_w, ov_h = im.size
            except Exception:
                pass
        textures_out.append({
            "checksum": hx,
            "width": e.width if e else 0,
            "height": e.height if e else 0,
            "format": _format_name(e.xenos_format) if e else "UNKNOWN",
            "mips": e.mips if e else 0,
            "has_vanilla_preview": e is not None,
            "vanilla_url": f"/api/texture/vanilla/{hx}.png" if e else "",
            "overridden": is_over,
            "override_url": f"/api/texture/override/{hx}.png" if (is_over and src_png.is_file()) else "",
            "override_width": ov_w,
            "override_height": ov_h,
        })

    height_in = round(max_y - min_y, 2) if max_y > min_y else item["default_height_in"]
    if height_in < 10.0:
        height_in = item["default_height_in"]

    return {
        "id": item["id"],
        "name": item["name"],
        "role": item["role"],
        "preset": item["preset"],
        "skin_rel": item["skin_rel"],
        "skin_checksum": skin_csum,
        "height_in": height_in,
        "height_m": round(height_in * IN_TO_M, 3),
        "min_y_m": round((min_y if min_y < 1e8 else 0.0) * IN_TO_M, 4),
        "total_verts": total_verts,
        "total_tris": total_tris,
        "submeshes": submeshes_out,
        "textures": textures_out,
        "has_custom_model": item["has_custom_model"],
        "custom_model_info": item["custom_model_info"],
    }


def export_vanilla_npc_glb(npc_id: str) -> Tuple[bytes, str]:
    """
    Export any vanilla THAW NPC/ped/skater/prop as a self-contained RIGGED glTF 2.0 binary (.glb)
    with the native 52-bone THAW skeleton, original Neversoft bone weights (JOINTS_0 / WEIGHTS_0),
    embedded PNG textures, normals, UVs, and feet grounded at Y=0 (meters, Y-up).
    Returns (glb_bytes, suggested_filename).
    """
    import glb_to_thaw360 as g2t

    data = extract_vanilla_npc_preview(npc_id)
    y_offset = -(data.get("min_y_m") or 0.0)
    IN_TO_M = 0.0254

    # Load raw .skin.xen for exact per-vertex bone indices & weights
    item = find_catalog_item(npc_id)
    sx = None
    if item:
        try:
            if item.get("source") == "pak":
                entries = _read_pak_entries(COMPRESSED_DIR / item["pak_rel"])
                sx = tf.parse_skin_xen(entries[int(item["skin_entry_idx"])].payload)
            else:
                sx = tf.parse_skin_xen((MODELS_DIR / item["skin_rel"]).read_bytes())
        except Exception:
            sx = None

    thaw_ske = None
    try:
        ske_bytes = g2t.extract_skeleton_from_global_pak(str(REPO_ROOT / "extracted_iso"))
        thaw_ske = g2t.parse_thaw_skeleton(ske_bytes)
    except Exception:
        thaw_ske = None

    use_rig = (sx is not None and thaw_ske is not None and len(sx.meshes) == len(data["submeshes"]))

    bin_buf = bytearray()
    buffer_views: List[Dict[str, Any]] = []
    accessors: List[Dict[str, Any]] = []
    images: List[Dict[str, Any]] = []
    textures: List[Dict[str, Any]] = []
    materials: List[Dict[str, Any]] = []
    primitives: List[Dict[str, Any]] = []

    def _append_bv(raw: bytes, target: Optional[int] = None) -> int:
        while len(bin_buf) % 4 != 0:
            bin_buf.append(0)
        offset = len(bin_buf)
        bin_buf.extend(raw)
        bv: Dict[str, Any] = {
            "buffer": 0,
            "byteOffset": offset,
            "byteLength": len(raw),
        }
        if target is not None:
            bv["target"] = target
        idx = len(buffer_views)
        buffer_views.append(bv)
        return idx

    # Build embedded textures & materials keyed by tex_checksum
    mat_idx_by_tex: Dict[str, int] = {}

    def _get_material_index(tex_csum: str) -> int:
        key = tex_csum.lower() if tex_csum else ""
        if key in mat_idx_by_tex:
            return mat_idx_by_tex[key]

        mat: Dict[str, Any] = {
            "name": f"mat_{key or 'default'}",
            "doubleSided": True,
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "metallicFactor": 0.04,
                "roughnessFactor": 0.72,
            },
        }

        if key:
            png_path = get_vanilla_texture_png_path(key)
            if png_path and png_path.is_file():
                png_bytes = png_path.read_bytes()
                has_alpha = False
                try:
                    with Image.open(png_path) as im:
                        rgba = im.convert("RGBA")
                        has_alpha = rgba.getextrema()[3][0] < 250
                except Exception:
                    pass
                bv_idx = _append_bv(png_bytes)
                img_idx = len(images)
                images.append({
                    "name": key,
                    "bufferView": bv_idx,
                    "mimeType": "image/png",
                })
                tex_idx = len(textures)
                textures.append({
                    "sampler": 0,
                    "source": img_idx,
                })
                mat["pbrMetallicRoughness"]["baseColorTexture"] = {"index": tex_idx}
                if has_alpha:
                    mat["alphaMode"] = "MASK"
                    mat["alphaCutoff"] = 0.15

        m_idx = len(materials)
        materials.append(mat)
        mat_idx_by_tex[key] = m_idx
        return m_idx

    for sm_i, sm in enumerate(data["submeshes"]):
        pos = sm["positions"]
        nrm = sm["normals"]
        uvs = sm["uvs"]
        inds = sm["indices"]
        vcount = len(pos) // 3
        if vcount == 0 or len(inds) == 0:
            continue

        # Shift Y so feet rest at Y = 0
        pos_shifted = list(pos)
        min_xyz = [1e30, 1e30, 1e30]
        max_xyz = [-1e30, -1e30, -1e30]
        for i in range(vcount):
            px = pos_shifted[i * 3 + 0]
            py = pos_shifted[i * 3 + 1] + y_offset
            pz = pos_shifted[i * 3 + 2]
            pos_shifted[i * 3 + 1] = py
            if px < min_xyz[0]: min_xyz[0] = px
            if py < min_xyz[1]: min_xyz[1] = py
            if pz < min_xyz[2]: min_xyz[2] = pz
            if px > max_xyz[0]: max_xyz[0] = px
            if py > max_xyz[1]: max_xyz[1] = py
            if pz > max_xyz[2]: max_xyz[2] = pz

        pos_bv = _append_bv(struct.pack(f"<{len(pos_shifted)}f", *pos_shifted), 34962)
        pos_acc = len(accessors)
        accessors.append({
            "bufferView": pos_bv,
            "componentType": 5126,  # FLOAT
            "count": vcount,
            "type": "VEC3",
            "min": [round(x, 6) for x in min_xyz],
            "max": [round(x, 6) for x in max_xyz],
        })

        nrm_bv = _append_bv(struct.pack(f"<{len(nrm)}f", *nrm), 34962)
        nrm_acc = len(accessors)
        accessors.append({
            "bufferView": nrm_bv,
            "componentType": 5126,
            "count": vcount,
            "type": "VEC3",
        })

        uv_bv = _append_bv(struct.pack(f"<{len(uvs)}f", *uvs), 34962)
        uv_acc = len(accessors)
        accessors.append({
            "bufferView": uv_bv,
            "componentType": 5126,
            "count": vcount,
            "type": "VEC2",
        })

        attrs_dict: Dict[str, int] = {
            "POSITION": pos_acc,
            "NORMAL": nrm_acc,
            "TEXCOORD_0": uv_acc,
        }

        if use_rig:
            joints_flat: List[int] = []
            weights_flat: List[float] = []
            num_b = len(thaw_ske.bones)
            for c in sx.meshes[sm_i].chunks:
                cb = c.bones
                for v in c.verts:
                    w0 = v.w0 / 65535.0
                    w1 = v.w1 / 65535.0
                    w2 = max(0.0, 1.0 - w0 - w1)
                    b0 = int(cb[0]) if 0 <= int(cb[0]) < num_b else 0
                    b1 = int(cb[1]) if 0 <= int(cb[1]) < num_b else 0
                    b2 = int(cb[2]) if 0 <= int(cb[2]) < num_b else 0
                    if w0 + w1 + w2 <= 1e-6:
                        w0, w1, w2 = 1.0, 0.0, 0.0
                    s = w0 + w1 + w2
                    joints_flat.extend((b0, b1, b2, 0))
                    weights_flat.extend((w0 / s, w1 / s, w2 / s, 0.0))
            if len(joints_flat) == vcount * 4:
                j_bv = _append_bv(struct.pack(f"<{len(joints_flat)}H", *joints_flat), 34962)
                j_acc = len(accessors)
                accessors.append({
                    "bufferView": j_bv,
                    "componentType": 5123,  # UNSIGNED_SHORT
                    "count": vcount,
                    "type": "VEC4",
                })
                w_bv = _append_bv(struct.pack(f"<{len(weights_flat)}f", *weights_flat), 34962)
                w_acc = len(accessors)
                accessors.append({
                    "bufferView": w_bv,
                    "componentType": 5126,  # FLOAT
                    "count": vcount,
                    "type": "VEC4",
                })
                attrs_dict["JOINTS_0"] = j_acc
                attrs_dict["WEIGHTS_0"] = w_acc

        ind_bv = _append_bv(struct.pack(f"<{len(inds)}I", *inds), 34963)
        ind_acc = len(accessors)
        accessors.append({
            "bufferView": ind_bv,
            "componentType": 5125,  # UNSIGNED_INT
            "count": len(inds),
            "type": "SCALAR",
        })

        primitives.append({
            "attributes": attrs_dict,
            "indices": ind_acc,
            "material": _get_material_index(sm.get("tex_checksum", "")),
            "mode": 4,  # TRIANGLES
        })

    nodes_out: List[Dict[str, Any]] = [{"name": data["id"], "mesh": 0}]
    scene_nodes = [0]
    skins_out: List[Dict[str, Any]] = []

    if use_rig:
        # Build 52 THAW joint nodes (node indices 1..52) + inverseBindMatrices (translation-only in meters)
        bone_world_m: List[Tuple[float, float, float]] = [
            (b.world_pos[0] * IN_TO_M, b.world_pos[1] * IN_TO_M + y_offset, b.world_pos[2] * IN_TO_M)
            for b in thaw_ske.bones
        ]
        children_by_bone: Dict[int, List[int]] = {}
        root_bones: List[int] = []
        for b in thaw_ske.bones:
            if 0 <= b.parent_index < len(thaw_ske.bones):
                children_by_bone.setdefault(b.parent_index, []).append(b.index)
            else:
                root_bones.append(b.index)

        ibm_floats: List[float] = []
        joint_node_indices: List[int] = []
        for b in thaw_ske.bones:
            n_idx = 1 + b.index
            joint_node_indices.append(n_idx)
            wx, wy, wz = bone_world_m[b.index]
            if 0 <= b.parent_index < len(thaw_ske.bones):
                px, py, pz = bone_world_m[b.parent_index]
                tx, ty, tz = wx - px, wy - py, wz - pz
            else:
                tx, ty, tz = wx, wy, wz
            jnode: Dict[str, Any] = {
                "name": b.name,
                "translation": [round(tx, 6), round(ty, 6), round(tz, 6)],
            }
            kids = children_by_bone.get(b.index)
            if kids:
                jnode["children"] = [1 + k for k in kids]
            nodes_out.append(jnode)
            # Column-major 4x4 inverse bind matrix (translation = -world_pos)
            ibm_floats.extend((
                1.0, 0.0, 0.0, 0.0,
                0.0, 1.0, 0.0, 0.0,
                0.0, 0.0, 1.0, 0.0,
                -wx, -wy, -wz, 1.0,
            ))

        ibm_bv = _append_bv(struct.pack(f"<{len(ibm_floats)}f", *ibm_floats))
        ibm_acc = len(accessors)
        accessors.append({
            "bufferView": ibm_bv,
            "componentType": 5126,
            "count": len(thaw_ske.bones),
            "type": "MAT4",
        })
        nodes_out[0]["skin"] = 0
        skins_out.append({
            "name": "THAW_Skeleton",
            "inverseBindMatrices": ibm_acc,
            "joints": joint_node_indices,
            "skeleton": 1 + (root_bones[0] if root_bones else 0),
        })
        for rb in root_bones:
            scene_nodes.append(1 + rb)

    while len(bin_buf) % 4 != 0:
        bin_buf.append(0)

    gltf: Dict[str, Any] = {
        "asset": {
            "version": "2.0",
            "generator": "THAW Mod Studio Vanilla Exporter (Rigged 52-Bone)",
        },
        "scene": 0,
        "scenes": [{"name": data["name"], "nodes": scene_nodes}],
        "nodes": nodes_out,
        "meshes": [{"name": data["name"], "primitives": primitives}],
        "buffers": [{"byteLength": len(bin_buf)}],
        "bufferViews": buffer_views,
        "accessors": accessors,
        "materials": materials,
    }
    if skins_out:
        gltf["skins"] = skins_out
    if images:
        gltf["images"] = images
        gltf["textures"] = textures
        gltf["samplers"] = [{
            "magFilter": 9729,  # LINEAR
            "minFilter": 9987,  # LINEAR_MIPMAP_LINEAR
            "wrapS": 10497,     # REPEAT
            "wrapT": 10497,     # REPEAT
        }]

    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4 != 0:
        json_bytes += b" "

    total_len = 12 + 8 + len(json_bytes) + 8 + len(bin_buf)
    glb = bytearray()
    glb += struct.pack("<III", 0x46546C67, 2, total_len)  # 'glTF', v2, length
    glb += struct.pack("<II", len(json_bytes), 0x4E4F534A)  # JSON chunk
    glb += json_bytes
    glb += struct.pack("<II", len(bin_buf), 0x004E4942)  # BIN chunk
    glb += bin_buf

    safe_slug = re.sub(r"[^a-zA-Z0-9_-]+", "_", data["id"]).strip("_") or "model"
    return bytes(glb), f"thaw_vanilla_{safe_slug}.glb"
