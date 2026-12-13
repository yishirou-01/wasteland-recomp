#!/usr/bin/env python3
"""
tools/mod_studio/board_manager.py
Manages THAW skateboard deck graphics and grip tapes (extracted_iso/data/textures/boards/*.img.xen):
  - Lists all 139 vanilla board graphics & grip tapes with friendly brand/model names.
  - Decodes Xenos-tiled .img.xen files to PNG for preview & download.
  - Encodes user PNG/JPG/WebP images into valid Xbox 360 Xenos .img.xen (64x128, 256x512 HD, or 512x1024 Ultra HD).
  - Backs up vanilla .img.xen non-destructively before overwriting so 1-click restore always works.
"""
from __future__ import annotations

import os
import shutil
import struct
import sys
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
import hptex

BOARDS_DIR = DATA_ROOT / "extracted_iso" / "data" / "textures" / "boards"
COMPRESSED_DIR = DATA_ROOT / "extracted_iso" / "Compressed"
COMPRESS_TOC_PATH = DATA_ROOT / "extracted_iso" / "data" / "compress.toc.xen"
BOARDS_BACKUP_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_boards_backup"
BOARDS_PAK_BACKUP_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_boards_paks"
BOARDS_PNG_CACHE_DIR = DATA_ROOT / ".cache" / "mod_studio" / "vanilla_boards_png"
MODS_BOARDS_SRC_DIR = DATA_ROOT / "mods" / "boards" / "sources"
MODS_TEX_DIR = DATA_ROOT / "mods" / "textures"

IMG_EXT_KEY = 0xDAD5E950
HDBD_MAGIC = 0x48444244  # "HDBD" tag in D3DTexture dw[11] for per-board HD .hptex hook

# All .pak.xen archives that bundle textures/boards/*.img entries
BOARD_PAK_RELS: List[str] = [
    "Pak/SkaterParts/skaterparts.pak.xen",
    "Pak/storyselect_assets/storyselect_assets.pak.xen",
    "Pak/z_ho_skateshop_data/z_ho_skateshop_data.pak.xen",
    "Pak/z_bh_skateshop_data/z_bh_skateshop_data.pak.xen",
    "Pak/z_dt_skateshop_data/z_dt_skateshop_data.pak.xen",
    "Pak/z_el_skateshop_data/z_el_skateshop_data.pak.xen",
    "Pak/z_sm_skateshop_data/z_sm_skateshop_data.pak.xen",
]

BRAND_NAMES: Dict[str, str] = {
    "5b": "5boro",
    "ah": "Anti-Hero",
    "al": "Almost",
    "av": "Activision / Neversoft",
    "ba": "Baker",
    "bh": "Birdhouse",
    "bl": "Black Label",
    "dg": "DGK",
    "el": "Element",
    "fi": "Firm",
    "gi": "Girl",
    "hu": "Hurley",
    "mu": "Música / Bandas",
    "os": "Old School",
    "pb": "Plan B",
    "po": "Powell Peralta",
    "rd": "Real / RD",
    "secret": "Secreto",
    "sh": "Shorty's",
    "tape": "Lija (Grip Tape)",
    "wo": "World Industries",
}

DECK_BOTTOM_TEX_CSUM = "0x2bf4827c"
DECK_TOP_TEX_CSUM = "0x0132852a"


def _format_name(fmt: int) -> str:
    return {
        tf.XENON_FMT_ARGB8888: "ARGB8888",
        tf.XENON_FMT_DXT1: "DXT1",
        tf.XENON_FMT_DXT5: "DXT5",
        tf.XENON_FMT_DXN: "DXN",
    }.get(fmt, f"FMT_{fmt}")


def _board_id_from_path(p: Path) -> str:
    name = p.name
    if name.lower().endswith(".img.xen"):
        return name[: -len(".img.xen")].lower()
    return p.stem.lower()


def _parse_board_meta(board_id: str) -> Tuple[str, str, str]:
    """Return (friendly_name, brand_label, kind ['deck'|'grip'])."""
    parts = [x for x in board_id.split("_") if x]
    prefix = parts[0].lower() if parts else ""
    brand = BRAND_NAMES.get(prefix, prefix.upper() if prefix else "Skate")
    kind = "grip" if prefix == "tape" else "deck"
    rest = parts[1:] if len(parts) > 1 else parts
    pretty_rest = " ".join(w.capitalize() for w in rest) if rest else board_id
    if kind == "grip":
        friendly = f"Lija — {pretty_rest}"
    else:
        friendly = f"{brand} — {pretty_rest}"
    return friendly, brand, kind


def parse_img_xen_header(data: bytes) -> Dict[str, Any]:
    if len(data) < 0x54:
        raise ValueError("Invalid .img.xen (too small)")
    ver, csum, w, h, rw, rh = struct.unpack_from(">IIHHHH", data, 0)
    mips, bpp, dxt_flag, dxt_type = struct.unpack_from(">4B", data, 16)
    d3d_off, payload_size, unk1c = struct.unpack_from(">III", data, 20)
    fmt_dw = struct.unpack_from(">I", data, d3d_off + 20)[0]
    xenos_fmt = fmt_dw & 0x3F
    endian = (fmt_dw >> 6) & 0x3
    swap_w = 2 if endian == 1 else (4 if endian == 2 else 0)
    data_start = len(data) - payload_size
    if data_start < 0x54:
        data_start = 0x1000
    return {
        "version": ver,
        "checksum": csum,
        "width": w,
        "height": h,
        "resized_width": rw,
        "resized_height": rh,
        "mips": max(1, mips),
        "bpp": bpp,
        "dxt_type": dxt_type,
        "xenos_format": xenos_fmt,
        "swap_width": swap_w,
        "payload_size": payload_size,
        "payload": data[data_start : data_start + payload_size],
    }


def decode_img_xen_to_image(data: bytes) -> Image.Image:
    hdr = parse_img_xen_header(data)
    w = max(1, hdr["width"])
    h = max(1, hdr["height"])
    fmt = hdr["xenos_format"]
    swap_w = hdr["swap_width"]
    payload = hdr["payload"]
    bb = tf.xenos_block_bytes(fmt) if fmt in (6, 18, 20, 49) else 8

    slices = tf.xenos_mip_slices(w, h, hdr["mips"], fmt if fmt in (6, 18, 20, 49) else 18, len(payload))
    mw, mh, moff, msz = slices[0]
    mip0 = payload[moff : moff + msz]

    ux = max(1, (mw + 3) // 4)
    uy = max(1, (mh + 3) // 4)
    base_off = tf.xenos_surface_byte_offset(mw, mh, bb)
    linear = tf.xenos_untile_units(mip0, ux, uy, bb, swap_w=swap_w, source_base_offset=base_off)

    if fmt == tf.XENON_FMT_DXT5 or bb == 16:
        rgba = tf.decode_dxt5_rgba(linear, mw, mh)
    else:
        rgba = c17.decode_dxt1_rgba(linear, mw, mh)
    return Image.frombytes("RGBA", (mw, mh), rgba)


def encode_image_to_img_xen(
    img: Image.Image,
    width: int = 64,
    height: int = 128,
    fmt: str = "auto",
    hd_tag_csum: int = 0,
) -> Tuple[bytes, Dict[str, Any]]:
    """
    Encode a PIL Image into a standalone Xbox 360 THAW .img.xen (4 KiB aligned header + tiled payload).
    When hd_tag_csum != 0, embeds ("HDBD", hd_tag_csum) in D3DTexture dw[11..12] so the native
    renderer upgrades this specific board to its HD .hptex in mods/textures/ at runtime.
    """
    rgba_img = img.convert("RGBA")
    if rgba_img.size != (width, height):
        rgba_img = rgba_img.resize((width, height), Image.Resampling.LANCZOS)

    if fmt == "auto":
        extrema = rgba_img.getextrema()
        use_dxt5 = extrema[3][0] < 250
    elif fmt == "dxt5":
        use_dxt5 = True
    elif fmt == "dxt1":
        use_dxt5 = False
    else:
        raise ValueError(f"Unsupported format: {fmt}")

    xenos_fmt = tf.XENON_FMT_DXT5 if use_dxt5 else tf.XENON_FMT_DXT1
    bb = tf.xenos_block_bytes(xenos_fmt)
    bpp = 8 if use_dxt5 else 4
    dxt_type = 5 if use_dxt5 else 1

    ux = max(1, (width + 3) // 4)
    uy = max(1, (height + 3) // 4)
    aw = (ux + 31) & ~31
    ah = (uy + 31) & ~31
    payload_size = (aw * ah * bb + 4095) & ~4095

    rgba = rgba_img.tobytes()
    linear = tf.encode_dxt5_rgba(rgba, width, height) if use_dxt5 else c17.encode_dxt1_rgba(rgba, width, height)
    base_off = tf.xenos_surface_byte_offset(width, height, bb)
    tiled = bytearray(
        tf.xenos_tile_units(
            linear, ux, uy, bb, swap_w=2, alloc_size=payload_size, source_base_offset=base_off, wrap_at_end=True
        )
    )
    # Embed ("HDBD", hd_tag_csum) at unused macro-tile padding offset 0x80 (verified unused in both 64x128 DXT1 & DXT5)
    if hd_tag_csum and width == 64 and height == 128 and len(tiled) >= 0x88:
        struct.pack_into(">II", tiled, 0x80, HDBD_MAGIC, hd_tag_csum & 0xFFFFFFFF)

    # Build 4096-byte .img.xen header matching THAW vanilla .img.xen bit-for-bit
    header = bytearray(0x1000)
    struct.pack_into(">IIHHHH", header, 0x00, 0x08200100, 0, width, height, width, height)
    struct.pack_into(">4BIII", header, 0x10, 1, bpp, 0, dxt_type, 0x20, payload_size, 1)

    pitch_tiles = max(1, (ux + 31) // 32)
    w4 = 0x80000002 | (pitch_tiles << 24)
    w5 = 0x00000054 if use_dxt5 else 0x00000052
    w6 = ((height - 1) << 13) | (width - 1)
    w7 = 0x00000D10
    w8 = 0x00000000
    w9 = 0x00000200
    dw11 = HDBD_MAGIC if hd_tag_csum else 0
    dw12 = (hd_tag_csum & 0xFFFFFFFF) if hd_tag_csum else 0

    struct.pack_into(
        ">13I",
        header,
        0x20,
        0x40030001,
        0x00000000,
        0xFFFF0000,
        0xFFFF0000,
        w4,
        w5,
        w6,
        w7,
        w8,
        w9,
        0,
        dw11,
        dw12,
    )

    out_bytes = bytes(header) + bytes(tiled)
    info = {
        "width": width,
        "height": height,
        "format": "DXT5" if use_dxt5 else "DXT1",
        "payload_size": payload_size,
        "file_size": len(out_bytes),
    }
    return out_bytes, info


def _find_board_file(board_id: str) -> Optional[Path]:
    if not BOARDS_DIR.is_dir():
        return None
    target = f"{board_id.lower()}.img.xen"
    for p in BOARDS_DIR.iterdir():
        if p.is_file() and p.name.lower() == target:
            return p
    return None


def _get_vanilla_source_file(board_id: str) -> Optional[Path]:
    """Return the backup vanilla .img.xen if modded, otherwise the live file in BOARDS_DIR."""
    bkp = BOARDS_BACKUP_DIR / f"{board_id.lower()}.img.xen"
    if bkp.is_file():
        return bkp
    return _find_board_file(board_id)


def get_vanilla_board_png_path(board_id: str) -> Optional[Path]:
    bid = board_id.lower()
    BOARDS_PNG_CACHE_DIR.mkdir(parents=True, exist_ok=True)
    cached = BOARDS_PNG_CACHE_DIR / f"{bid}.png"
    if cached.is_file():
        return cached
    src = _get_vanilla_source_file(bid)
    if not src or not src.is_file():
        return None
    img = decode_img_xen_to_image(src.read_bytes())
    img.save(cached, format="PNG")
    return cached


def list_boards() -> List[Dict[str, Any]]:
    if not BOARDS_DIR.is_dir():
        return []
    out: List[Dict[str, Any]] = []
    for p in sorted(BOARDS_DIR.glob("*.img.xen"), key=lambda x: x.name.lower()):
        bid = _board_id_from_path(p)
        friendly, brand, kind = _parse_board_meta(bid)
        vanilla_src = _get_vanilla_source_file(bid) or p
        try:
            vhdr = parse_img_xen_header(vanilla_src.read_bytes())
            vw, vh, vfmt = vhdr["width"], vhdr["height"], _format_name(vhdr["xenos_format"])
        except Exception:
            vw, vh, vfmt = 64, 128, "DXT1"

        src_png = MODS_BOARDS_SRC_DIR / f"{bid}.png"
        bkp = BOARDS_BACKUP_DIR / f"{bid}.img.xen"
        overridden = src_png.is_file() or bkp.is_file()
        ov_w, ov_h = 0, 0
        if overridden:
            if src_png.is_file():
                try:
                    with Image.open(src_png) as im:
                        ov_w, ov_h = im.size
                except Exception:
                    pass
            if not ov_w:
                try:
                    lhdr = parse_img_xen_header(p.read_bytes())
                    ov_w, ov_h = lhdr["width"], lhdr["height"]
                except Exception:
                    pass

        out.append({
            "id": bid,
            "filename": p.name,
            "name": friendly,
            "brand": brand,
            "kind": kind,  # "deck" or "grip"
            "width": vw,
            "height": vh,
            "format": vfmt,
            "overridden": overridden,
            "vanilla_url": f"/api/boards/vanilla/{bid}.png",
            "override_url": f"/api/boards/override/{bid}.png" if src_png.is_file() else "",
            "override_width": ov_w,
            "override_height": ov_h,
        })
    return out


def _patch_board_in_paks(board_id: str, new_img_bytes: bytes) -> List[str]:
    """
    Update textures/boards/<board_id>.img inside any Story Select / Skate Shop .pak.xen
    that contains it, backing up the original .pak.xen and compress.toc.xen first.
    Returns list of patched pak relative paths.
    """
    target_nk = tf.qbkey_ns(f"textures/boards/{board_id.lower()}.img")
    patched_paks: List[str] = []
    toc_updates: List[Tuple[int, int, int]] = []

    for pak_rel in BOARD_PAK_RELS:
        pak_path = COMPRESSED_DIR / pak_rel
        if not pak_path.is_file():
            continue
        raw_comp = pak_path.read_bytes()
        raw_decomp = tf.lzss_decode(raw_comp)
        arc = tf.parse_pak(raw_decomp, None)

        changed = False
        same_size = True
        for e in arc.entries:
            if e.ext_key == IMG_EXT_KEY and e.name_key == target_nk:
                if len(e.payload) != len(new_img_bytes):
                    same_size = False
                e.payload = new_img_bytes
                changed = True
        if not changed:
            continue

        # Backup original .pak.xen once before modifying
        BOARDS_PAK_BACKUP_DIR.mkdir(parents=True, exist_ok=True)
        pak_bkp = BOARDS_PAK_BACKUP_DIR / Path(pak_rel).name
        if not pak_bkp.is_file():
            shutil.copy2(pak_path, pak_bkp)

        # Preserve exact original PAK layout when payload size is unchanged; otherwise align 4096B
        new_decomp, _ = tf.serialize_pak(arc, repack_align=(None if same_size else 4096))
        new_comp = tf.lzss_encode(new_decomp)
        pak_path.write_bytes(new_comp)

        toc_csum = tf.qbkey_ns(pak_rel)
        toc_updates.append((toc_csum, len(new_decomp), len(new_comp)))
        patched_paks.append(pak_rel)

    if toc_updates and COMPRESS_TOC_PATH.is_file():
        BOARDS_PAK_BACKUP_DIR.mkdir(parents=True, exist_ok=True)
        toc_bkp = BOARDS_PAK_BACKUP_DIR / "compress.toc.xen"
        if not toc_bkp.is_file():
            shutil.copy2(COMPRESS_TOC_PATH, toc_bkp)
        patched_toc, _ = tf.patch_compress_toc(COMPRESS_TOC_PATH.read_bytes(), toc_updates)
        COMPRESS_TOC_PATH.write_bytes(patched_toc)

    return patched_paks


def _board_hd_csum(board_id: str) -> int:
    return tf.qbkey_ns(f"textures/boards/{board_id.lower()}.img")


def _board_hptex_path(board_id: str) -> Path:
    return MODS_TEX_DIR / f"0x{_board_hd_csum(board_id):08x}.hptex"


def install_board_override(
    board_id: str,
    img: Image.Image,
    width: int = 512,
    height: int = 1024,
    fmt: str = "auto",
) -> Dict[str, Any]:
    bid = board_id.lower()
    live_path = _find_board_file(bid)
    if not live_path:
        raise FileNotFoundError(f"Board not found: {board_id}")

    # Non-destructive backup of original vanilla .img.xen (only once)
    BOARDS_BACKUP_DIR.mkdir(parents=True, exist_ok=True)
    bkp_path = BOARDS_BACKUP_DIR / f"{bid}.img.xen"
    if not bkp_path.is_file():
        shutil.copy2(live_path, bkp_path)

    # Ensure vanilla PNG preview is cached from backup before overwriting
    get_vanilla_board_png_path(bid)

    # Save full-res source PNG for UI preview & status tracking
    MODS_BOARDS_SRC_DIR.mkdir(parents=True, exist_ok=True)
    src_png = MODS_BOARDS_SRC_DIR / f"{bid}.png"
    hd_rgba = img.convert("RGBA")
    if hd_rgba.size != (width, height):
        hd_rgba = hd_rgba.resize((width, height), Image.Resampling.LANCZOS)
    hd_rgba.save(src_png, format="PNG")

    # Determine vanilla .img.xen format (DXT1=12288B or DXT5=20480B) so PAK offsets stay 100% intact
    vhdr = parse_img_xen_header(bkp_path.read_bytes())
    base_fmt = "dxt5" if vhdr["xenos_format"] == tf.XENON_FMT_DXT5 else "dxt1"
    use_hd_hptex = width > 64 or height > 128
    hd_csum = _board_hd_csum(bid)

    # 1. Always write exact native 64x128 .img.xen (with HDBD tag if HD enabled) to loose + PAKs
    xen_bytes, info = encode_image_to_img_xen(
        hd_rgba,
        width=64,
        height=128,
        fmt=base_fmt,
        hd_tag_csum=(hd_csum if use_hd_hptex else 0),
    )
    live_path.write_bytes(xen_bytes)
    patched_paks = _patch_board_in_paks(bid, xen_bytes)

    # 2. If HD resolution requested (>64x128), also write HD .hptex in mods/textures/0x<csum>.hptex!
    hptex_path = _board_hptex_path(bid)
    out_fmt = info["format"]
    if use_hd_hptex:
        MODS_TEX_DIR.mkdir(parents=True, exist_ok=True)
        hres = hptex.encode_image_to_hptex(hd_rgba, hptex_path, size=None, flip_v=False, fmt=fmt)
        out_fmt = hres["format"]
    elif hptex_path.is_file():
        hptex_path.unlink()

    return {
        "ok": True,
        "id": bid,
        "filename": live_path.name,
        "width": width,
        "height": height,
        "format": out_fmt,
        "file_size": info["file_size"],
        "hd_hptex": str(hptex_path.relative_to(REPO_ROOT)) if use_hd_hptex else "",
        "patched_paks": patched_paks,
        "override_url": f"/api/boards/override/{bid}.png",
    }


def restore_board(board_id: str) -> Dict[str, Any]:
    bid = board_id.lower()
    live_path = _find_board_file(bid)
    bkp_path = BOARDS_BACKUP_DIR / f"{bid}.img.xen"
    restored = False
    if bkp_path.is_file() and live_path:
        orig_bytes = bkp_path.read_bytes()
        live_path.write_bytes(orig_bytes)
        _patch_board_in_paks(bid, orig_bytes)
        bkp_path.unlink()
        restored = True
    src_png = MODS_BOARDS_SRC_DIR / f"{bid}.png"
    if src_png.is_file():
        src_png.unlink()
        restored = True
    hptex_path = _board_hptex_path(bid)
    if hptex_path.is_file():
        hptex_path.unlink()
        restored = True
    return {"ok": True, "id": bid, "restored": restored}


def restore_all_boards() -> int:
    count = 0
    if BOARDS_BACKUP_DIR.is_dir():
        for bkp in list(BOARDS_BACKUP_DIR.glob("*.img.xen")):
            bid = _board_id_from_path(bkp)
            live_path = _find_board_file(bid)
            if live_path:
                shutil.copy2(bkp, live_path)
            hp = _board_hptex_path(bid)
            if hp.is_file():
                hp.unlink()
            bkp.unlink()
            count += 1
    if BOARDS_PAK_BACKUP_DIR.is_dir():
        for pak_rel in BOARD_PAK_RELS:
            pak_bkp = BOARDS_PAK_BACKUP_DIR / Path(pak_rel).name
            pak_dst = COMPRESSED_DIR / pak_rel
            if pak_bkp.is_file() and pak_dst.parent.is_dir():
                shutil.copy2(pak_bkp, pak_dst)
                pak_bkp.unlink()
        toc_bkp = BOARDS_PAK_BACKUP_DIR / "compress.toc.xen"
        if toc_bkp.is_file():
            shutil.copy2(toc_bkp, COMPRESS_TOC_PATH)
            toc_bkp.unlink()
    if MODS_BOARDS_SRC_DIR.is_dir():
        for p in list(MODS_BOARDS_SRC_DIR.glob("*.png")):
            p.unlink()
    return count
