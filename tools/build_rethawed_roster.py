#!/usr/bin/env python3
"""
tools/build_rethawed_roster.py

CLI wrapper around tools/mod_studio/skater_manager.py to manage independent
reTHAWed custom skaters inside mods/skaters/.

Usage:
  python3 tools/build_rethawed_roster.py           # sync mods/skaters/ into game PAKs
  python3 tools/build_rethawed_roster.py list      # list discovered skaters in mods/skaters/
  python3 tools/build_rethawed_roster.py restore   # restore 100% vanilla skater roster
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
STUDIO_DIR = TOOLS_DIR / "mod_studio"
for _p in (str(TOOLS_DIR), str(STUDIO_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import skater_manager as sm


def main() -> int:
    ap = argparse.ArgumentParser(description="Sync reTHAWed custom skaters from mods/skaters/ into THAW.")
    ap.add_argument("command", nargs="?", default="sync", choices=["sync", "list", "restore"])
    ap.add_argument("--skaters-dir", default=str(sm.MODS_SKATERS_DIR), help="Folder containing reTHAWed skater mods")
    ap.add_argument("--vanilla-iso", default="", help="Optional fallback path to clean vanilla extracted_iso")
    args = ap.parse_args()

    skaters_dir = Path(args.skaters_dir)
    fallback_iso = Path(args.vanilla_iso) if args.vanilla_iso else None

    if args.command == "list":
        skaters = sm.discover_skaters(skaters_dir)
        print(f"[SKATERS] Found {len(skaters)} custom skater(s) in {skaters_dir}:")
        for sk in skaters:
            portrait = Path(sk["portrait_path"]).name if sk["portrait_path"] else "fallback"
            print(
                f"  - {sk['display_name']:34s} author={sk['author'] or '-':14s} "
                f"crc=0x{sk['name_crc']:08x} portrait={portrait}"
            )
        return 0

    if args.command == "restore":
        res = sm.restore_vanilla(fallback_vanilla_iso=fallback_iso)
        print(f"[SKATERS] Restored 100% vanilla skater roster ({res['toc_synced']} compress.toc entries synced).")
        return 0

    res = sm.sync_roster(skaters_root=skaters_dir, fallback_vanilla_iso=fallback_iso)
    if res["vanilla_mode"]:
        print(f"[SKATERS] 0 custom skaters in {skaters_dir} -> restored 100% vanilla roster.")
    else:
        print(f"[SKATERS] Synced {res['count']} custom skater(s) into THAW (HScrollingMenu + {res['added_icons']} portraits, {res['toc_synced']} compress.toc entries):")
        for sk in res["skaters"]:
            print(f"  - {sk['display_name']:34s} crc=0x{sk['name_crc']:08x} icon=0x{sk['icon_crc']:08x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
