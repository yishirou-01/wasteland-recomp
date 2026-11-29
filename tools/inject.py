#!/usr/bin/env python3
"""
Atomic Staging -> extracted_iso Injector (Ronda 7) with persisted targets.json
census, dynamic TOC1 patching, automatic .orig backups, post-write SHA-256
verification, auto-rollback on any failure, --restore --dry-run verification,
and surgical per-PAK restore.

Scope flags:
  --zones none|ho|all        Zone ped PAKs (default: all)
  --igc                      Include igc_mindy.pak.xen
  --missions                 Include 3 Hollywood mission-success PAKs (Category B fix)
  --cutscenes none|ho|all    Include cutscene PAKs (ho=HO_1C/HO_2/HO_3, all=10 PAKs)
  --include-loose            ONLY the 3 loose HD (_xen) files (SD & _full untouched!)
  --restore --dry-run        Verify & list restore plan vs targets.json vanilla hashes (no writes)
  --restore-pak LABEL        Surgical restore of 1 PAK from .orig + recompute TOC
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import shutil
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS_DIR))
import thaw_formats as tf

MANIFEST_PATH = TOOLS_DIR / "out" / "manifest.json"
TARGETS_PATH = TOOLS_DIR / "targets.json"
STAGING_DIR = TOOLS_DIR / "out" / "staging"
ISO_ROOT = Path("/mnt/Almacenamiento/juegos/THAW/extracted_iso")


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_targets(targets_path: Path) -> Optional[dict]:
    if targets_path.is_file():
        return json.loads(targets_path.read_text(encoding="utf-8"))
    return None


def select_paks(
    manifest: dict,
    zones: str,
    igc: bool,
    missions: bool,
    cutscenes: str,
    targets: Optional[dict] = None,
) -> List[dict]:
    paks: Dict[str, dict] = manifest["paks"]
    selected: List[dict] = []
    if targets is not None:
        allowed_groups = set()
        if zones == "all":
            allowed_groups.add("zone_ped")
        if igc:
            allowed_groups.add("igc")
        if missions:
            allowed_groups.add("mission")
        if cutscenes in ("ho", "all"):
            allowed_groups.add("cutscene_ho")
        if cutscenes == "all":
            allowed_groups.add("cutscene_rest")
        for t in targets["paks"]:
            lbl = t["label"]
            grp = t["group"]
            if grp in allowed_groups or (zones == "ho" and lbl == "z_hoped"):
                selected.append(paks[lbl])
        return selected

    if zones == "ho":
        selected.append(paks["z_hoped"])
    elif zones == "all":
        for k in ("z_hoped", "z_bhped", "z_smped", "z_srped"):
            selected.append(paks[k])
    if igc:
        selected.append(paks["igc_mindy"])
    if missions:
        for k in ("m_zhochinese_success", "m_zhogaps16_success", "m_zhogaps4_success"):
            selected.append(paks[k])
    if cutscenes in ("ho", "all"):
        for k in ("ho_1c_main", "ho_2_main", "ho_3_main"):
            selected.append(paks[k])
    if cutscenes == "all":
        for k in ("bh_4_main", "bh_11_main", "sr_5_main", "sr_6_main", "sr_8_main", "sr_13_main", "vp_7_main"):
            selected.append(paks[k])
    return selected


def build_combined_toc(manifest: dict, active_paks: List[dict]) -> Tuple[Path, str, List[dict]]:
    """
    Dynamically build compress.toc.xen from compress.toc.xen.orig patching
    EXACTLY the active_paks currently on disk (or being applied).
    """
    toc_dst = ISO_ROOT / "data/compress.toc.xen"
    toc_orig_path = toc_dst.with_name(toc_dst.name + ".orig")
    orig_bytes = (toc_orig_path if toc_orig_path.is_file() else toc_dst).read_bytes()

    updates = [
        (int(rep["toc_csum"], 16), rep["new_decomp_size"], rep["new_comp_size"])
        for rep in active_paks
    ]
    patched_bytes, log = tf.patch_compress_toc(orig_bytes, updates)
    out_toc = STAGING_DIR / "compress_dynamic.toc.xen"
    out_toc.parent.mkdir(parents=True, exist_ok=True)
    out_toc.write_bytes(patched_bytes)
    return out_toc, hashlib.sha256(patched_bytes).hexdigest(), log


def loose_hd_entries(manifest: dict, targets: Optional[dict] = None) -> List[Tuple[str, Path, Path, str]]:
    assets = manifest["compiled_assets"]
    if targets is not None:
        return [
            (
                item["label"],
                Path(assets[item["compiled_asset"]]["path"]),
                ISO_ROOT / item["iso_rel_path"],
                assets[item["compiled_asset"]]["sha256"],
            )
            for item in targets["loose_hd"]
        ]
    loose_dir = ISO_ROOT / "data/models/peds/ped_mindy"
    # R5.1 restriction: ONLY loose HD (_xen) files; SD & _full remain 100% vanilla!
    return [
        ("loose:ped_mindy_xen.skin", Path(assets["ped_mindy.skin.xen"]["path"]), loose_dir / "ped_mindy_xen.skin.xen", assets["ped_mindy.skin.xen"]["sha256"]),
        ("loose:ped_mindy_xen.tex", Path(assets["ped_mindy.tex.xen"]["path"]), loose_dir / "ped_mindy_xen.tex.xen", assets["ped_mindy.tex.xen"]["sha256"]),
        ("loose:ped_mindy_head_xen.skin", Path(assets["ped_mindy_head.skin.xen"]["path"]), loose_dir / "ped_mindy_head_xen.skin.xen", assets["ped_mindy_head.skin.xen"]["sha256"]),
    ]


def vanilla_sha_lookup(targets: Optional[dict], manifest: Optional[dict]) -> Dict[str, str]:
    """Map iso_rel_path -> expected vanilla SHA-256 from targets.json (or manifest fallback)."""
    out: Dict[str, str] = {}
    if targets is not None:
        for p in targets.get("paks", []):
            out[p["iso_rel_path"]] = p["vanilla_comp_sha256"]
        for l in targets.get("loose_hd", []):
            out[l["iso_rel_path"]] = l["vanilla_sha256"]
        toc = targets.get("compress_toc")
        if toc:
            out[toc["iso_rel_path"]] = toc["vanilla_sha256"]
    elif manifest is not None:
        for rep in manifest.get("paks", {}).values():
            out[rep["iso_rel_path"]] = rep["old_comp_sha256"]
        if "compress_toc_orig_sha256" in manifest:
            out["data/compress.toc.xen"] = manifest["compress_toc_orig_sha256"]
    return out


def detect_currently_applied_paks(manifest: dict) -> List[dict]:
    """Inspect extracted_iso/ to find which manifest PAKs currently match their staged sha256."""
    active: List[dict] = []
    for rep in manifest["paks"].values():
        dst = ISO_ROOT / rep["iso_rel_path"]
        if dst.is_file() and sha256_file(dst) == rep["new_comp_sha256"]:
            active.append(rep)
    return active


def append_manifest_log(mpath: Path, manifest: dict, record: dict) -> None:
    manifest.setdefault("injection_history", []).append(record)
    mpath.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Atomic THAW Xbox 360 staging injector (Ronda 7)")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--apply", action="store_true")
    action.add_argument("--restore", action="store_true")
    action.add_argument("--restore-pak", metavar="LABEL", help="Surgically restore 1 PAK from .orig + recompute consistent TOC")
    parser.add_argument("--dry-run", action="store_true", help="Preview apply or restore (with --restore) without modifying any file")
    parser.add_argument("--zones", choices=("none", "ho", "all"), default="all")
    parser.add_argument("--igc", action="store_true")
    parser.add_argument("--missions", action="store_true")
    parser.add_argument("--cutscenes", choices=("none", "ho", "all"), default="none")
    parser.add_argument("--include-loose", action="store_true")
    parser.add_argument("--manifest", default=str(MANIFEST_PATH))
    parser.add_argument("--targets", default=str(TARGETS_PATH))
    args = parser.parse_args()

    if not args.apply and not args.restore and not args.restore_pak:
        args.dry_run = True

    targets = load_targets(Path(args.targets))
    mpath = Path(args.manifest)
    manifest = json.loads(mpath.read_text(encoding="utf-8"))
    ts = datetime.datetime.now(datetime.timezone.utc).isoformat()

    # Surgical single-PAK restore (restores PAK + updates TOC for all remaining applied PAKs!)
    if args.restore_pak:
        lbl = args.restore_pak
        if lbl not in manifest["paks"]:
            print(f"ERROR: Unknown PAK label {lbl!r}", file=sys.stderr)
            return 1
        rep = manifest["paks"][lbl]
        dst = ISO_ROOT / rep["iso_rel_path"]
        bak = dst.with_name(dst.name + ".orig")
        if args.dry_run:
            vmap = vanilla_sha_lookup(targets, manifest)
            bak_sha = sha256_file(bak) if bak.is_file() else None
            exp_v = vmap.get(rep["iso_rel_path"])
            print(f"=== DRY-RUN RESTORE-PAK ({lbl}) ===")
            print(f"  [{lbl:32s}] bak={'OK' if bak_sha else 'MISSING'} sha={bak_sha} vanilla_match={bak_sha == exp_v}")
            if not bak_sha or (exp_v and bak_sha != exp_v):
                return 1
            return 0
        if bak.is_file():
            shutil.copy2(bak, dst)
            assert sha256_file(dst) == sha256_file(bak)
            print(f"  [RESTORED] {lbl} <- {bak.name}")
        remaining = detect_currently_applied_paks(manifest)
        toc_dst = ISO_ROOT / "data/compress.toc.xen"
        toc_src, toc_sha, _ = build_combined_toc(manifest, remaining)
        shutil.copy2(toc_src, toc_dst)
        assert sha256_file(toc_dst) == toc_sha
        print(f"  [UPDATED]  compress.toc.xen synced to {len(remaining)} remaining active PAK(s)")
        append_manifest_log(mpath, manifest, {"timestamp_utc": ts, "action": "restore_pak", "label": lbl, "remaining_paks": [r["label"] for r in remaining]})
        return 0

    selected_paks = select_paks(manifest, args.zones, args.igc, args.missions, args.cutscenes, targets=targets)

    # Restore mode (supports --restore --dry-run without modifying any files!)
    if args.restore:
        restore_items: List[Tuple[str, str, Path]] = [
            (r["label"], r["iso_rel_path"], ISO_ROOT / r["iso_rel_path"]) for r in selected_paks
        ]
        if args.include_loose:
            for lbl, _, dst, _ in loose_hd_entries(manifest, targets=targets):
                restore_items.append((lbl, str(dst.relative_to(ISO_ROOT)), dst))

        selected_labels = {r["label"] for r in selected_paks}
        remaining_after = [r for r in detect_currently_applied_paks(manifest) if r["label"] not in selected_labels]
        toc_rel = "data/compress.toc.xen"
        toc_dst = ISO_ROOT / toc_rel
        toc_bak = toc_dst.with_name(toc_dst.name + ".orig")

        if args.dry_run:
            vmap = vanilla_sha_lookup(targets, manifest)
            all_items = list(restore_items)
            all_items.append((
                "compress.toc.xen (full vanilla)" if not remaining_after else f"compress.toc.xen ({len(remaining_after)} rem)",
                toc_rel,
                toc_dst,
            ))
            print(f"=== DRY-RUN RESTORE ({len(all_items)} files — NO files will be modified) ===")
            mismatches = 0
            for idx, (lbl, rel, dst) in enumerate(all_items, 1):
                bak = dst.with_name(dst.name + ".orig")
                exp_v = vmap.get(rel)
                if rel == toc_rel and remaining_after:
                    print(f"  {idx:2d}. [{lbl:32s}] {rel} -> dynamic TOC sync ({len(remaining_after)} remaining)")
                    continue
                if not bak.is_file():
                    print(f"  {idx:2d}. [{lbl:32s}] ERROR: missing backup {bak.name}")
                    mismatches += 1
                    continue
                bak_sha = sha256_file(bak)
                ok = (exp_v is None) or (bak_sha == exp_v)
                if not ok:
                    mismatches += 1
                status = "MATCH" if ok else f"MISMATCH (expected {exp_v})"
                print(f"  {idx:2d}. [{lbl:32s}] sha256={bak_sha}  vanilla_census={status}  ({bak.stat().st_size:,d} B)")
            if mismatches:
                print(f"ERROR: {mismatches} restore target(s) failed vanilla census check!", file=sys.stderr)
                return 1
            print(f"  [OK] DRY-RUN RESTORE verified {len(all_items)}/{len(all_items)} targets == vanilla census SHA-256 (0 files touched).")
            return 0

        print(f"=== RESTORE ({len(restore_items)} targets + TOC sync) ===")
        for lbl, _, dst in restore_items:
            bak = dst.with_name(dst.name + ".orig")
            if bak.is_file():
                shutil.copy2(bak, dst)
                assert sha256_file(dst) == sha256_file(bak)
                print(f"  [RESTORED] {lbl:32s} <- {bak.name}")
        remaining = detect_currently_applied_paks(manifest)
        if not remaining and toc_bak.is_file():
            shutil.copy2(toc_bak, toc_dst)
            assert sha256_file(toc_dst) == sha256_file(toc_bak)
            print("  [RESTORED] compress.toc.xen <- compress.toc.xen.orig (100% vanilla)")
        else:
            toc_src, toc_sha, _ = build_combined_toc(manifest, remaining)
            shutil.copy2(toc_src, toc_dst)
            assert sha256_file(toc_dst) == toc_sha
            print(f"  [UPDATED]  compress.toc.xen synced to {len(remaining)} remaining active PAK(s)")
        append_manifest_log(mpath, manifest, {"timestamp_utc": ts, "action": "restore", "remaining_paks": [r["label"] for r in remaining]})
        return 0

    # When applying, merge with any ALREADY-applied PAKs so TOC stays 100% consistent across incremental steps!
    if args.apply or args.dry_run:
        already = detect_currently_applied_paks(manifest)
        by_lbl = {r["label"]: r for r in already}
        for r in selected_paks:
            by_lbl[r["label"]] = r
        toc_paks = list(by_lbl.values())
        toc_src, toc_sha, toc_log = build_combined_toc(manifest, toc_paks)

        plan: List[Tuple[str, Path, Path, str]] = [
            (r["label"], Path(r["staged_path"]), ISO_ROOT / r["iso_rel_path"], r["new_comp_sha256"])
            for r in selected_paks
        ]
        plan.append((f"compress.toc.xen ({len(toc_paks)} paks)", toc_src, ISO_ROOT / "data/compress.toc.xen", toc_sha))
        if args.include_loose:
            plan.extend(loose_hd_entries(manifest, targets=targets))

        if args.dry_run:
            print(f"=== DRY-RUN ({len(plan)} targets, TOC covers {len(toc_paks)} active PAKs) ===")
            for lbl, src, dst, exp_sha in plan:
                bak = dst.with_name(dst.name + ".orig")
                print(f"  [{lbl:32s}] sha_ok={sha256_file(src)==exp_sha} bak={'EXISTS' if bak.is_file() else 'will_create'} ({src.stat().st_size:,d} B)")
            return 0

        print(f"=== ATOMIC APPLY ({len(plan)} targets, TOC covers {len(toc_paks)} active PAKs) ===")
        for lbl, src, dst, exp_sha in plan:
            if not src.is_file() or not dst.is_file():
                print(f"ERROR: Missing src={src} or dst={dst}", file=sys.stderr)
                return 1
            if sha256_file(src) != exp_sha:
                print(f"ERROR: Staged sha256 mismatch for {src}", file=sys.stderr)
                return 1

        # Create ALL .orig backups BEFORE writing anything
        for lbl, _, dst, _ in plan:
            bak = dst.with_name(dst.name + ".orig")
            if not bak.is_file():
                shutil.copy2(dst, bak)
                assert sha256_file(dst) == sha256_file(bak)
                print(f"  [BACKUP]   {bak.name} ({bak.stat().st_size:,d} B)")
            else:
                print(f"  [KEEPBAK]  {bak.name} (preserved)")

        applied_files = []
        try:
            for lbl, src, dst, exp_sha in plan:
                shutil.copy2(src, dst)
            for lbl, src, dst, exp_sha in plan:
                disk_sha = sha256_file(dst)
                if disk_sha != exp_sha:
                    raise RuntimeError(f"Post-write SHA-256 mismatch for {dst}")
                print(f"  [VERIFIED] {lbl:32s} -> {dst.name} ({dst.stat().st_size:,d} B, sha256={disk_sha[:16]}...)")
                applied_files.append({"label": lbl, "dst": str(dst), "sha256": disk_sha, "bytes": dst.stat().st_size})
        except Exception as ex:
            print(f"ERROR during apply: {ex} — ROLLING BACK!", file=sys.stderr)
            for lbl, _, dst, _ in plan:
                bak = dst.with_name(dst.name + ".orig")
                if bak.is_file():
                    shutil.copy2(bak, dst)
            return 1

        append_manifest_log(mpath, manifest, {
            "timestamp_utc": ts,
            "action": "apply",
            "toc_active_paks": sorted(r["label"] for r in toc_paks),
            "files": applied_files,
        })
        print(f"  [OK] Atomic apply + SHA-256 verification succeeded ({len(applied_files)} files, {len(toc_paks)} active PAKs in TOC).")
        return 0

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
