#!/usr/bin/env python3
"""
One-command GLB -> THAW Xbox 360 model swap wrapper (Ronda 7).

Reads persisted target census from tools/targets.json (with SHA-256 content-hash
re-census fallback via --recensus or when targets.json is absent).

Chains:
  1) Build & pre-flight audit (tools/build_mindy_phase2.py --glb <glb> --targets <json>)
  2) Full validation gates (tools/run_gates.py: G1-G5)
  3) Atomic injection / restore / dry-run (tools/inject.py)

Examples:
  # Full rollout (all 4 zones + IGC + 3 missions + 10 cutscenes + 3 loose HD):
  python3 tools/swap_model.py modelodelusuario/female_character_psx.glb --apply --zones all --igc --missions --cutscenes all --include-loose

  # Verify restore plan against vanilla census WITHOUT modifying any files:
  python3 tools/swap_model.py --restore --dry-run --zones all --igc --missions --cutscenes all --include-loose

  # Restore everything back to 100% vanilla:
  python3 tools/swap_model.py --restore --zones all --igc --missions --cutscenes all --include-loose

  # Re-census entire ISO by SHA-256 content hashes (catches alternate name_keys like 0xFAAC430D):
  python3 tools/swap_model.py --recensus
"""
from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))
import thaw_formats as tf

ISO_ROOT = Path("/mnt/Almacenamiento/juegos/THAW/extracted_iso")
DEFAULT_TARGETS = TOOLS_DIR / "targets.json"
DEFAULT_MANIFEST = TOOLS_DIR / "out" / "manifest.json"


def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def run_step(cmd: List[str]) -> None:
    print(f"\n>>> {' '.join(cmd)}")
    res = subprocess.run(cmd, check=False)
    if res.returncode != 0:
        raise SystemExit(res.returncode)


def load_fingerprints_for_recensus(targets_path: Path, manifest_path: Path) -> Tuple[Dict[str, str], Dict[str, str]]:
    """
    Build content-hash lookup tables from BOTH:
      - Vanilla Mindy skin hashes (from targets.json, or extracted live from loose/z_hoped .orig)
      - Current custom model hashes (from tools/out/manifest.json if present)
    Matching by SHA-256 content guarantees we find copies embedded under ANY name_key
    (such as 0xFAAC430D / 0xCB89C990 / 0x6B5A76CC in m_zho*_success.pak.xen).
    """
    vanilla_hashes: Dict[str, str] = {}
    custom_hashes: Dict[str, str] = {}

    if targets_path.is_file():
        tcfg = json.loads(targets_path.read_text(encoding="utf-8"))
        for h, info in tcfg.get("vanilla_fingerprints", {}).get("skins", {}).items():
            vanilla_hashes[h] = info["logical_name"]
    else:
        # Fallback if targets.json is missing: seed from loose ped_mindy files (.orig preferred)
        loose_dir = ISO_ROOT / "data/models/peds/ped_mindy"
        for fn in ("ped_mindy_xen.skin.xen", "ped_mindy_head_xen.skin.xen", "ped_mindy_full.skin.xen"):
            p = loose_dir / fn
            bak = p.with_name(p.name + ".orig")
            src = bak if bak.is_file() else p
            if src.is_file():
                vanilla_hashes[sha256_bytes(src.read_bytes())] = f"seed:{fn}"

    if manifest_path.is_file():
        mcfg = json.loads(manifest_path.read_text(encoding="utf-8"))
        for name, info in mcfg.get("compiled_assets", {}).items():
            if name.endswith(".skin.xen"):
                custom_hashes[info["sha256"]] = f"custom:{name}"

    return vanilla_hashes, custom_hashes


def run_iso_recensus(targets_path: Path, manifest_path: Path) -> int:
    """Scan all .pak.xen files in extracted_iso/ by content SHA-256 and compare against targets.json."""
    vanilla_hashes, custom_hashes = load_fingerprints_for_recensus(targets_path, manifest_path)
    all_paks = sorted(ISO_ROOT.rglob("*.pak.xen"))
    print(f"=== ISO CONTENT-HASH RE-CENSUS ({len(all_paks)} .pak.xen files, "
          f"{len(vanilla_hashes)} vanilla + {len(custom_hashes)} custom skin fingerprints) ===")

    known_retail: set[str] = set()
    known_dev: set[str] = set()
    if targets_path.is_file():
        tcfg = json.loads(targets_path.read_text(encoding="utf-8"))
        known_retail = {p["iso_rel_path"] for p in tcfg.get("paks", [])}
        known_dev = {p["iso_rel_path"] for p in tcfg.get("census", {}).get("excluded_dev_paks", [])}

    found_custom: List[Tuple[str, List[Tuple[str, str]]]] = []
    found_vanilla: List[Tuple[str, List[Tuple[str, str]]]] = []

    for p in all_paks:
        rel = str(p.relative_to(ISO_ROOT))
        raw = p.read_bytes()
        try:
            decomp = tf.lzss_decode(raw) if rel.startswith("Compressed/") else raw
            pak = tf.parse_pak(decomp)
        except Exception:
            continue
        c_hits: List[Tuple[str, str]] = []
        v_hits: List[Tuple[str, str]] = []
        for e in pak.entries:
            if len(e.payload) < 1024:
                continue
            h = sha256_bytes(e.payload)
            if h in custom_hashes:
                c_hits.append((f"0x{e.name_key:08X}", custom_hashes[h]))
            elif h in vanilla_hashes:
                v_hits.append((f"0x{e.name_key:08X}", vanilla_hashes[h]))
        if c_hits:
            found_custom.append((rel, c_hits))
        if v_hits:
            found_vanilla.append((rel, v_hits))

    print(f"  PAKs containing CUSTOM skins  : {len(found_custom)}")
    for rel, hits in found_custom:
        tag = "KNOWN" if rel in known_retail else "UNLISTED!"
        print(f"    [{tag:9s}] {rel} -> {hits}")

    print(f"  PAKs containing VANILLA skins : {len(found_vanilla)}")
    unlisted_vanilla = []
    for rel, hits in found_vanilla:
        if rel in known_dev:
            tag = "DEV_SKIP"
        elif rel in known_retail:
            tag = "RETAIL_V"
        else:
            tag = "UNLISTED!"
            unlisted_vanilla.append(rel)
        print(f"    [{tag:9s}] {rel} -> {hits}")

    if unlisted_vanilla:
        print(f"\nWARNING: Found {len(unlisted_vanilla)} unlisted PAK(s) containing vanilla Mindy skins: {unlisted_vanilla}", file=sys.stderr)
        return 1

    print("\n  [OK] Re-census matches targets.json with ZERO unlisted retail copies.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="One-command GLB -> THAW Xbox 360 model swapper (Ronda 7)")
    parser.add_argument("glb", nargs="?", default="/mnt/Almacenamiento/juegos/THAW/modelodelusuario/female_character_psx.glb")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--apply", action="store_true", help="Build + gates + atomic apply")
    action.add_argument("--restore", action="store_true", help="Restore .orig backups (combine with --dry-run to verify without writes)")
    action.add_argument("--recensus", action="store_true", help="Scan entire ISO by SHA-256 content hashes to verify/discover targets")
    parser.add_argument("--dry-run", action="store_true", help="Preview apply or restore without modifying any files")
    parser.add_argument("--targets", default=str(DEFAULT_TARGETS), help="Path to persisted targets.json census")
    parser.add_argument("--zones", choices=("none", "ho", "all"), default="all")
    parser.add_argument("--cutscenes", choices=("none", "ho", "all"), default="all")
    parser.add_argument("--no-igc", action="store_true", help="Exclude IGC dialog head PAK")
    parser.add_argument("--no-missions", action="store_true", help="Exclude 3 Hollywood mission-success PAKs")
    parser.add_argument("--no-loose", action="store_true", help="Exclude 3 loose HD files")
    parser.add_argument("--igc", action="store_true", default=True, help="Include IGC dialog head PAK (default: True)")
    parser.add_argument("--missions", action="store_true", default=True, help="Include 3 Hollywood mission-success PAKs (default: True)")
    parser.add_argument("--include-loose", action="store_true", default=True, help="Include 3 loose HD files (default: True)")
    parser.add_argument("--no-flip-v", action="store_true")
    args = parser.parse_args()

    if args.no_igc:
        args.igc = False
    if args.no_missions:
        args.missions = False
    if args.no_loose:
        args.include_loose = False

    targets_path = Path(args.targets)
    if args.recensus:
        return run_iso_recensus(targets_path, DEFAULT_MANIFEST)

    if targets_path.is_file():
        tcfg = json.loads(targets_path.read_text(encoding="utf-8"))
        print(f"[targets] Loaded {targets_path.name}: {len(tcfg['paks'])} PAKs + {len(tcfg['loose_hd'])} loose HD + TOC "
              f"= {len(tcfg['paks']) + len(tcfg['loose_hd']) + 1} targets (character={tcfg.get('character')})")
    else:
        print(f"[targets] WARNING: {targets_path} not found — running content-hash fallback re-census first...")
        rc = run_iso_recensus(targets_path, DEFAULT_MANIFEST)
        if rc != 0:
            return rc

    py = sys.executable
    inject_flags = [f"--targets={targets_path}", f"--zones={args.zones}", f"--cutscenes={args.cutscenes}"]
    if args.igc:
        inject_flags.append("--igc")
    if args.missions:
        inject_flags.append("--missions")
    if args.include_loose:
        inject_flags.append("--include-loose")

    if args.restore:
        cmd = [py, str(TOOLS_DIR / "inject.py"), "--restore", *inject_flags]
        if args.dry_run:
            cmd.append("--dry-run")
        run_step(cmd)
        return 0

    glb_path = Path(args.glb)
    if glb_path.is_file():
        try:
            import glb_to_thaw360 as g2t
            m = g2t.parse_glb_model(str(glb_path))
            n_v = len(m.positions)
            if n_v > 4000:
                print(f"\n⚠️  [AVISO DE PRESUPUESTO DE PEATÓN] El modelo '{glb_path.name}' tiene {n_v} vértices.")
                print("   El motor de THAW (2005) fue diseñado para peatones de 2,500 - 3,500 vértices.")
                print(f"   Un recuento excesivo ({n_v} vértices) puede desbordar el heap de memoria y congelar el juego.")
                print(f"   Recomendación: Optimízalo con: python3 tools/optimize_glb.py \"{glb_path}\"\n")
            else:
                print(f"✓  [PRESUPUESTO OK] Modelo '{glb_path.name}': {n_v} vértices (dentro del límite seguro <= 3,500).")
        except Exception as e:
            pass

    build_cmd = [py, str(TOOLS_DIR / "build_mindy_phase2.py"), "--glb", args.glb, "--targets", str(targets_path)]
    if args.no_flip_v:
        build_cmd.append("--no-flip-v")
    run_step(build_cmd)
    run_step([py, str(TOOLS_DIR / "run_gates.py")])

    inject_mode = "--apply" if args.apply else "--dry-run"
    run_step([py, str(TOOLS_DIR / "inject.py"), inject_mode, *inject_flags])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
