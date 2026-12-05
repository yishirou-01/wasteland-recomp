#!/usr/bin/env python3
"""Package a prebuilt ReXGlue Native Vulkan SDK archive for GitHub Releases.

100% copyright-safe: packages ONLY the open-source BSD-3-Clause ReXGlue SDK
binaries, headers, CMake config, LICENSE, and .sdk_version fingerprint.
Never touches game assets or recompiled game code.

Supports:
  - linux-amd64   -> rexglue-sdk-linux-amd64.tar.xz  (+ .sha256)
  - windows-amd64 -> rexglue-sdk-windows-amd64.zip   (+ .sha256)
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SDK_COMMIT = "c94f5ebdcb3c9d1a460ca48e04f9758448f8d518"
PATCH_PATH = ROOT / "sdk_patch" / "thaw-sdk-full.patch"


def compute_sdk_fingerprint() -> str:
    """Deterministic fingerprint of SDK commit + thaw-sdk-full.patch."""
    patch_hash = "nopatch"
    if PATCH_PATH.is_file():
        patch_hash = hashlib.sha256(PATCH_PATH.read_bytes()).hexdigest()[:12]
    return f"{SDK_COMMIT[:12]}-{patch_hash}"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def strip_linux_binaries(stage_dir: Path) -> None:
    if not shutil.which("strip"):
        return
    for p in stage_dir.rglob("*"):
        if not p.is_file() or p.is_symlink():
            continue
        if p.suffix == ".so" or ".so." in p.name:
            subprocess.run(["strip", "--strip-unneeded", str(p)], check=False)
        elif p.parent.name == "bin":
            subprocess.run(["strip", "--strip-debug", str(p)], check=False)


def main() -> int:
    ap = argparse.ArgumentParser(description="Package prebuilt ReXGlue SDK for GitHub Releases")
    ap.add_argument("--platform", default="linux-amd64", choices=["linux-amd64", "windows-amd64"])
    ap.add_argument("--sdk-dir", required=True, type=Path, help="Installed SDK prefix directory")
    ap.add_argument("--sdk-src", type=Path, default=None, help="ReXGlue SDK source tree (for LICENSE + thirdparty licenses)")
    ap.add_argument("--license", type=Path, default=None, help="Path to ReXGlue BSD-3-Clause LICENSE file")
    ap.add_argument("--out-dir", type=Path, default=ROOT / "dist", help="Output directory")
    ap.add_argument("--strip", action="store_true", help="Strip debug symbols from Linux binaries")
    args = ap.parse_args()

    sdk_dir = args.sdk_dir.resolve()
    if not sdk_dir.is_dir():
        print(f"ERROR: SDK directory not found: {sdk_dir}", file=sys.stderr)
        return 1

    sdk_src = args.sdk_src.resolve() if args.sdk_src else (ROOT / ".sdk_src" / "rexglue-sdk-src")
    fingerprint = compute_sdk_fingerprint()
    args.out_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="rexglue_sdk_pkg_") as tmp:
        stage = Path(tmp) / args.platform
        shutil.copytree(sdk_dir, stage, symlinks=True)

        # Write deterministic SDK version fingerprint
        (stage / ".sdk_version").write_text(f"{fingerprint}\n", encoding="utf-8")

        # Include BSD 3-Clause LICENSE (required by ReXGlue / Xenia license)
        lic_src = args.license
        if lic_src is None and (sdk_src / "LICENSE").is_file():
            lic_src = sdk_src / "LICENSE"
        if lic_src and lic_src.is_file():
            shutil.copy2(lic_src, stage / "LICENSE")
        else:
            print("WARNING: ReXGlue LICENSE file not found — include it before distributing!", file=sys.stderr)

        # Collect all third-party submodule licenses (BSD, MIT, Apache-2.0, Zlib, LGPL-2.1)
        tp_root = sdk_src / "thirdparty"
        bundled_count = 0
        if tp_root.is_dir():
            lic_out = stage / "LICENSES"
            for dep in sorted(tp_root.iterdir()):
                if not dep.is_dir():
                    continue
                for cand in sorted(dep.iterdir()):
                    if cand.is_file() and cand.name.upper().startswith(("LICENSE", "COPYING")):
                        dest_dir = lic_out / dep.name
                        dest_dir.mkdir(parents=True, exist_ok=True)
                        shutil.copy2(cand, dest_dir / cand.name)
                        bundled_count += 1
            print(f"[package_sdk] Bundled {bundled_count} third-party license file(s) into LICENSES/")

        # Write source & rebuild notice (satisfies LGPL-2.1 & BSD-3-Clause Clause 2)
        (stage / "SOURCE_NOTICE.txt").write_text(
            "Wasteland Recomp — Prebuilt ReXGlue Native Vulkan SDK\n"
            "======================================================\n\n"
            "This archive contains ONLY open-source SDK binaries, headers, and CMake\n"
            "configuration built from ReXGlue SDK (BSD 3-Clause) and its open-source\n"
            "third-party libraries. It contains NO copyrighted game assets or game code.\n\n"
            f"Upstream SDK repo:   https://github.com/rexglue/rexglue-sdk\n"
            f"Upstream SDK commit: {SDK_COMMIT}\n"
            f"SDK fingerprint:     {fingerprint}\n"
            "Applied patch:       sdk_patch/thaw-sdk-full.patch\n"
            "Project repository:  https://github.com/yishirou-01/wasteland-recomp\n\n"
            "To rebuild/relink this SDK from source at any time, run thaw_launcher.py\n"
            "with 'Build SDK from source' enabled, or follow the GitHub Actions workflow\n"
            ".github/workflows/build-sdk-release.yml.\n",
            encoding="utf-8",
        )

        if args.strip and args.platform.startswith("linux"):
            print("[package_sdk] Stripping debug symbols...")
            strip_linux_binaries(stage)

        if args.platform.startswith("windows"):
            archive = args.out_dir / f"rexglue-sdk-{args.platform}.zip"
            print(f"[package_sdk] Creating {archive} ...")
            with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
                for item in sorted(stage.rglob("*")):
                    if item.is_file():
                        zf.write(item, item.relative_to(stage).as_posix())
        else:
            archive = args.out_dir / f"rexglue-sdk-{args.platform}.tar.xz"
            print(f"[package_sdk] Creating {archive} ...")
            with tarfile.open(archive, "w:xz", preset=6) as tf:
                for item in sorted(stage.iterdir()):
                    tf.add(item, arcname=item.name)

    digest = sha256_file(archive)
    sha_path = archive.with_suffix(archive.suffix + ".sha256")
    sha_path.write_text(f"{digest}  {archive.name}\n", encoding="utf-8")
    size_mb = archive.stat().st_size / (1024 * 1024)
    print(f"[package_sdk] Done: {archive.name} ({size_mb:.1f} MB) | sha256={digest[:16]}... | fp={fingerprint}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
