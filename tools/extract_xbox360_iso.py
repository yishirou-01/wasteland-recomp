#!/usr/bin/env python3
"""Pure-Python Xbox 360 ISO (XDVDFS / XISO) extractor with zero external dependencies.

Supports:
  - Redump XGD2 Xbox 360 ISOs (game partition at 0x0FD90000)
  - Stripped XISO images (game partition at 0x00000000)
  - XGD1 (0x18300000) and XGD3 (0x02080000) partition offsets
"""

from __future__ import annotations

import os
import struct
import sys
from pathlib import Path
from typing import Callable

SECTOR_SIZE = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
CANDIDATE_OFFSETS = [
    0x0FD90000,  # Redump XGD2 (THAW Xbox 360)
    0x00000000,  # Stripped XISO
    0x02080000,  # XGD3
    0x18300000,  # XGD1 (Original Xbox)
]


def find_xdvdfs_offset(f) -> int:
    f.seek(0, os.SEEK_END)
    file_size = f.tell()
    for base in CANDIDATE_OFFSETS:
        header_pos = base + 32 * SECTOR_SIZE
        if header_pos + SECTOR_SIZE > file_size:
            continue
        f.seek(header_pos)
        header = f.read(SECTOR_SIZE)
        if header[:20] == MAGIC and header[2048 - 20 : 2048] == MAGIC:
            return base
    raise ValueError(
        "Not a valid Xbox 360 XDVDFS/XISO image (MICROSOFT*XBOX*MEDIA header not found)."
    )


def _walk_dir(f, base: int, sector: int, size: int, rel_prefix: Path, entries: list[tuple[Path, int, int]]) -> None:
    if size == 0:
        return
    f.seek(base + sector * SECTOR_SIZE)
    data = f.read(size)
    stack = [0]
    visited: set[int] = set()
    while stack:
        off = stack.pop()
        if off in visited or off + 14 > len(data):
            continue
        visited.add(off)
        left, right, ent_sector, ent_size, attrs, name_len = struct.unpack_from("<HHIIBB", data, off)
        if left != 0 and left != 0xFFFF:
            stack.append(left * 4)
        if right != 0 and right != 0xFFFF:
            stack.append(right * 4)
        if off + 14 + name_len > len(data):
            continue
        name = data[off + 14 : off + 14 + name_len].decode("latin-1")
        if not name or name in (".", ".."):
            continue
        child_rel = rel_prefix / name
        if attrs & 0x10:  # Directory
            _walk_dir(f, base, ent_sector, ent_size, child_rel, entries)
        else:
            entries.append((child_rel, ent_sector, ent_size))


def extract_iso(
    iso_path: Path,
    out_dir: Path,
    progress_cb: Callable[[int, int, int, int, str], None] | None = None,
) -> tuple[int, int]:
    """Extract all files from an Xbox 360 ISO into out_dir.

    progress_cb(files_done, files_total, bytes_done, bytes_total, current_file)
    Returns (files_extracted, bytes_extracted).
    """
    out_dir.mkdir(parents=True, exist_ok=True)
    with open(iso_path, "rb") as f:
        base = find_xdvdfs_offset(f)
        f.seek(base + 32 * SECTOR_SIZE)
        header = f.read(SECTOR_SIZE)
        root_sector, root_size = struct.unpack_from("<II", header, 20)

        entries: list[tuple[Path, int, int]] = []
        _walk_dir(f, base, root_sector, root_size, Path(), entries)

        total_files = len(entries)
        total_bytes = sum(sz for _, _, sz in entries)
        done_bytes = 0
        buf_size = 4 * 1024 * 1024  # 4 MB chunks for fast sequential I/O

        for idx, (rel_path, ent_sector, ent_size) in enumerate(entries, 1):
            dest = out_dir / rel_path
            dest.parent.mkdir(parents=True, exist_ok=True)
            f.seek(base + ent_sector * SECTOR_SIZE)
            remaining = ent_size
            with open(dest, "wb") as out_f:
                while remaining > 0:
                    chunk = f.read(min(buf_size, remaining))
                    if not chunk:
                        break
                    out_f.write(chunk)
                    remaining -= len(chunk)
                    done_bytes += len(chunk)
            if progress_cb and (idx == total_files or idx % 5 == 0 or ent_size >= 1024 * 1024):
                progress_cb(idx, total_files, done_bytes, total_bytes, str(rel_path))

        return total_files, done_bytes


def main() -> int:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <input.iso> <output_dir>", file=sys.stderr)
        return 1
    iso_path = Path(sys.argv[1])
    out_dir = Path(sys.argv[2])
    if not iso_path.is_file():
        print(f"[ERROR] ISO not found: {iso_path}", file=sys.stderr)
        return 1

    last_pct = -1

    def on_progress(done_f: int, tot_f: int, done_b: int, tot_b: int, cur: str) -> None:
        nonlocal last_pct
        pct = int((done_b * 100) / tot_b) if tot_b else 100
        if pct != last_pct or done_f == tot_f:
            last_pct = pct
            mb_done = done_b / (1024 * 1024)
            mb_tot = tot_b / (1024 * 1024)
            print(f"[EXTRACT] {pct:3d}% ({done_f}/{tot_f} files, {mb_done:.0f}/{mb_tot:.0f} MB) — {cur}", flush=True)

    try:
        files, nbytes = extract_iso(iso_path, out_dir, on_progress)
        print(f"[EXTRACT] Done: {files} files ({nbytes / (1024*1024):.1f} MB) extracted to {out_dir}", flush=True)
        return 0
    except Exception as exc:
        print(f"[ERROR] Extraction failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
