#!/usr/bin/env python3
"""
tools/mod_studio/music_manager.py
Manages custom soundtrack files in mods/music/ for THAW (up to 449 custom tracks / 512 total).
"""
from __future__ import annotations

import json
import os
import re
import subprocess
from pathlib import Path
from typing import Any
from urllib.parse import quote

STUDIO_DIR = Path(__file__).resolve().parent
REPO_ROOT = STUDIO_DIR.parents[1]
DATA_ROOT = Path(os.environ["THAW_DATA_DIR"]).resolve() if os.environ.get("THAW_DATA_DIR") else REPO_ROOT
MODS_MUSIC_DIR = DATA_ROOT / "mods" / "music"
SLOTS_TOML_PATH = MODS_MUSIC_DIR / "slots.toml"

VANILLA_TRACK_COUNT = 63
MAX_TOTAL_TRACKS = 512
MAX_CUSTOM_SLOTS = MAX_TOTAL_TRACKS - VANILLA_TRACK_COUNT  # 449

SUPPORTED_EXTS = {".mp3", ".ogg", ".flac", ".wav", ".m4a", ".opus"}

MIME_BY_EXT = {
    ".mp3": "audio/mpeg",
    ".ogg": "audio/ogg",
    ".flac": "audio/flac",
    ".wav": "audio/wav",
    ".m4a": "audio/mp4",
    ".opus": "audio/opus",
}

# In-memory metadata cache keyed by (abs_path, mtime_ns, size)
_META_CACHE: dict[tuple[str, int, int], dict[str, Any]] = {}

_SLOT_LINE_RE = re.compile(r'^\s*slot_(\d+)\s*=\s*"(.*)"\s*$')


def _parse_slots_toml() -> dict[str, int]:
    """Return mapping of filename -> slot_idx from mods/music/slots.toml."""
    mapping: dict[str, int] = {}
    if not SLOTS_TOML_PATH.is_file():
        return mapping
    try:
        for line in SLOTS_TOML_PATH.read_text(encoding="utf-8", errors="replace").splitlines():
            m = _SLOT_LINE_RE.match(line)
            if not m:
                continue
            idx = int(m.group(1))
            fname = m.group(2).strip()
            if fname and 0 <= idx < MAX_CUSTOM_SLOTS:
                mapping[fname] = idx
    except Exception:
        pass
    return mapping


def compact_slots_toml() -> dict[str, int]:
    """
    Auto-compact mods/music/slots.toml: preserve order of existing files on disk,
    drop deleted entries, and append new files densely from slot_00..slot_(N-1).
    """
    MODS_MUSIC_DIR.mkdir(parents=True, exist_ok=True)
    disk_files = sorted(
        (p.name for p in MODS_MUSIC_DIR.iterdir() if p.is_file() and p.suffix.lower() in SUPPORTED_EXTS),
        key=lambda s: s.lower(),
    )
    disk_set = set(disk_files)

    old_map = _parse_slots_toml()
    ordered_old = sorted(old_map.items(), key=lambda kv: kv[1])

    compacted: list[str] = []
    seen: set[str] = set()
    for fname, _old_idx in ordered_old:
        if fname in disk_set and fname not in seen:
            compacted.append(fname)
            seen.add(fname)
    for fname in disk_files:
        if fname not in seen and len(compacted) < MAX_CUSTOM_SLOTS:
            compacted.append(fname)
            seen.add(fname)

    new_map = {fname: idx for idx, fname in enumerate(compacted)}
    if new_map != old_map or not SLOTS_TOML_PATH.is_file():
        lines = [
            "# THAW Native Soundtrack Mod - Auto-Compacted Slot Assignment",
            "# Slots 00..448 correspond to native custom track IDs (up to 512 total tracks)",
            "[slots]",
        ]
        for idx, fname in enumerate(compacted):
            key = f"slot_{idx:02d}" if idx < 100 else f"slot_{idx:03d}"
            lines.append(f'{key} = "{fname}"')
        SLOTS_TOML_PATH.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return new_map


def _fallback_artist_title(stem: str) -> tuple[str, str]:
    """Match thaw_audio_loader.cpp fallback: split 'Artist - Title' if present."""
    if " - " in stem:
        artist, title = stem.split(" - ", 1)
        artist = artist.strip()
        title = title.strip()
        if artist and title:
            return artist, title
    return "Custom Track", stem.strip() or "Untitled"


def _format_duration(seconds: float | None) -> str:
    if seconds is None or seconds <= 0:
        return "--:--"
    total = int(round(seconds))
    mins, secs = divmod(total, 60)
    return f"{mins}:{secs:02d}"


def _probe_audio_meta(path: Path) -> dict[str, Any]:
    st = path.stat()
    key = (str(path), st.st_mtime_ns, st.st_size)
    cached = _META_CACHE.get(key)
    if cached is not None:
        return cached

    artist, title = _fallback_artist_title(path.stem)
    duration: float | None = None
    bitrate_kbps: int | None = None

    try:
        proc = subprocess.run(
            [
                "ffprobe",
                "-v", "quiet",
                "-print_format", "json",
                "-show_format",
                str(path),
            ],
            capture_output=True,
            text=True,
            timeout=3,
        )
        if proc.returncode == 0 and proc.stdout:
            info = json.loads(proc.stdout)
            fmt = info.get("format") or {}
            if fmt.get("duration"):
                try:
                    duration = float(fmt["duration"])
                except ValueError:
                    pass
            if fmt.get("bit_rate"):
                try:
                    bitrate_kbps = int(round(int(fmt["bit_rate"]) / 1000))
                except ValueError:
                    pass
            tags = fmt.get("tags") or {}
            lower_tags = {k.lower(): str(v).strip() for k, v in tags.items() if v}
            if lower_tags.get("artist"):
                artist = lower_tags["artist"]
            if lower_tags.get("title"):
                title = lower_tags["title"]
    except Exception:
        pass

    meta = {
        "artist": artist,
        "title": title,
        "duration_sec": round(duration, 2) if duration is not None else None,
        "duration_str": _format_duration(duration),
        "bitrate_kbps": bitrate_kbps,
        "size_bytes": st.st_size,
        "size_mb": round(st.st_size / (1024 * 1024), 2),
        "ext": path.suffix.lower().lstrip("."),
    }
    _META_CACHE[key] = meta
    return meta


def sanitize_filename(filename: str) -> str:
    """Keep UTF-8 letters/accents/spaces/parens, strip path separators and control chars."""
    name = os.path.basename(filename.replace("\\", "/")).strip()
    name = re.sub(r'[\x00-\x1f\x7f<>:"|?*]', "", name)
    name = name.lstrip(".")
    if not name:
        raise ValueError("Nombre de archivo inválido")
    ext = Path(name).suffix.lower()
    if ext not in SUPPORTED_EXTS:
        allowed = ", ".join(sorted(SUPPORTED_EXTS))
        raise ValueError(f"Formato no soportado ({ext or 'sin extensión'}). Permitidos: {allowed}")
    return name


def get_track_file_path(filename: str) -> Path | None:
    """Resolve a track filename safely inside mods/music/."""
    if not filename or "/" in filename or "\\" in filename or ".." in filename:
        return None
    target = (MODS_MUSIC_DIR / filename).resolve()
    root = MODS_MUSIC_DIR.resolve()
    if target.parent != root or not target.is_file():
        return None
    if target.suffix.lower() not in SUPPORTED_EXTS:
        return None
    return target


def get_mime_type(path: Path) -> str:
    return MIME_BY_EXT.get(path.suffix.lower(), "application/octet-stream")


def list_tracks() -> dict[str, Any]:
    MODS_MUSIC_DIR.mkdir(parents=True, exist_ok=True)
    slots_map = compact_slots_toml()

    tracks: list[dict[str, Any]] = []
    total_bytes = 0

    for entry in sorted(MODS_MUSIC_DIR.iterdir(), key=lambda p: p.name.lower()):
        if not entry.is_file():
            continue
        if entry.suffix.lower() not in SUPPORTED_EXTS:
            continue
        meta = _probe_audio_meta(entry)
        total_bytes += meta["size_bytes"]
        slot_idx = slots_map.get(entry.name)
        tracks.append({
            "filename": entry.name,
            "slot": slot_idx,
            "slot_label": f"#{slot_idx + 1:03d}" if slot_idx is not None else "Nuevo",
            "artist": meta["artist"],
            "title": meta["title"],
            "duration_sec": meta["duration_sec"],
            "duration_str": meta["duration_str"],
            "bitrate_kbps": meta["bitrate_kbps"],
            "size_bytes": meta["size_bytes"],
            "size_mb": meta["size_mb"],
            "ext": meta["ext"],
            "audio_url": f"/api/music/file/{quote(entry.name)}",
        })

    # Sort: assigned slots first (ascending), then new unassigned tracks alphabetically
    tracks.sort(key=lambda t: (0 if t["slot"] is not None else 1, t["slot"] if t["slot"] is not None else 999999, t["filename"].lower()))

    return {
        "tracks": tracks,
        "count": len(tracks),
        "vanilla_tracks": VANILLA_TRACK_COUNT,
        "max_custom_slots": MAX_CUSTOM_SLOTS,
        "max_total_tracks": MAX_TOTAL_TRACKS,
        "total_size_mb": round(total_bytes / (1024 * 1024), 1),
        "music_dir": str(MODS_MUSIC_DIR),
    }


def upload_track(filename: str, raw_bytes: bytes) -> dict[str, Any]:
    if not raw_bytes:
        raise ValueError("El archivo de audio está vacío")
    safe_name = sanitize_filename(filename)
    MODS_MUSIC_DIR.mkdir(parents=True, exist_ok=True)

    dst = MODS_MUSIC_DIR / safe_name
    existing_count = sum(
        1 for p in MODS_MUSIC_DIR.iterdir()
        if p.is_file() and p.suffix.lower() in SUPPORTED_EXTS and p.name != safe_name
    )
    if existing_count >= MAX_CUSTOM_SLOTS:
        raise ValueError(f"Límite máximo alcanzado ({MAX_CUSTOM_SLOTS} canciones custom)")

    tmp = MODS_MUSIC_DIR / f".{safe_name}.uploading"
    tmp.write_bytes(raw_bytes)
    os.replace(tmp, dst)

    meta = _probe_audio_meta(dst)
    slots_map = compact_slots_toml()
    slot_idx = slots_map.get(safe_name)
    return {
        "ok": True,
        "filename": safe_name,
        "slot": slot_idx,
        "slot_label": f"#{slot_idx + 1:03d}" if slot_idx is not None else "Nuevo",
        "artist": meta["artist"],
        "title": meta["title"],
        "duration_str": meta["duration_str"],
        "size_mb": meta["size_mb"],
        "ext": meta["ext"],
        "audio_url": f"/api/music/file/{quote(safe_name)}",
    }


def delete_track(filename: str) -> dict[str, Any]:
    target = get_track_file_path(filename)
    if target is None:
        raise FileNotFoundError(f"Canción no encontrada: {filename}")
    target.unlink()
    compact_slots_toml()
    return {"ok": True, "filename": filename}
