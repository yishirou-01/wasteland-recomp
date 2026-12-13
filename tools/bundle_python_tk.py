#!/usr/bin/env python3
"""Bundle a relocatable Python 3.10 + dynamic Tcl/Tk + Pillow + NumPy runtime from Ubuntu 22.04.

Why not python-build-standalone?
  python-build-standalone statically links libX11 into libpython, which crashes
  with `append_pending_request: Assertion !xcb_xlib_unknown_seq_number failed`
  when Tkinter triggers system libXcursor/libX11 on Ubuntu/Fedora/AppImageHub.

Using Ubuntu 22.04's system Python 3.10 + dynamic libtk8.6.so links dynamically
against the host's libX11.so.6 / libxcb.so.1 (glibc 2.35 floor), eliminating
the XCB crash completely on every Linux distro and SteamOS.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

# Libraries that MUST come from the host OS at runtime (glibc + X11/XCB/display stack).
HOST_ONLY_PREFIXES = (
    "linux-vdso.so",
    "ld-linux-x86-64.so",
    "libc.so.",
    "libm.so.",
    "libdl.so.",
    "librt.so.",
    "libpthread.so.",
    "libresolv.so.",
    "libutil.so.",
    "libstdc++.so.",
    "libgcc_s.so.",
    "libX11",
    "libxcb",
    "libXau",
    "libXdmcp",
    "libXext",
    "libXrender",
    "libXcursor",
    "libXfixes",
    "libXi",
    "libXrandr",
    "libGL",
    "libEGL",
    "libdrm",
    "libwayland",
    "libvulkan",
    "libfontconfig",
    "libfreetype",
)


def is_host_only(soname: str) -> bool:
    return any(soname.startswith(p) for p in HOST_ONLY_PREFIXES)


def collect_ldd(path: Path) -> list[tuple[str, Path]]:
    res = subprocess.run(["ldd", str(path)], capture_output=True, text=True, check=False)
    out: list[tuple[str, Path]] = []
    for line in res.stdout.splitlines():
        line = line.strip()
        if "=>" in line:
            soname, rhs = line.split("=>", 1)
            soname = soname.strip()
            target = rhs.strip().split()[0]
            if target.startswith("/") and Path(target).exists():
                out.append((soname, Path(target)))
    return out


def patchelf_rpath(path: Path, rpath: str) -> None:
    if path.is_symlink() or not path.is_file():
        return
    subprocess.run(["patchelf", "--set-rpath", rpath, str(path)], check=False, stderr=subprocess.DEVNULL)


def main() -> int:
    ap = argparse.ArgumentParser(description="Bundle relocatable Python + dynamic Tkinter + Pillow + NumPy.")
    ap.add_argument("--out-dir", type=Path, required=True)
    args = ap.parse_args()

    py_ver = f"{sys.version_info.major}.{sys.version_info.minor}"
    out = args.out_dir.resolve()
    if out.exists():
        shutil.rmtree(out)

    bin_dir = out / "bin"
    lib_dir = out / "lib"
    stdlib_dst = lib_dir / f"python{py_ver}"
    # Debian/Ubuntu system Python reads third-party packages from `dist-packages`
    site_dst = stdlib_dst / "dist-packages"
    for d in (bin_dir, lib_dir, stdlib_dst, site_dst):
        d.mkdir(parents=True, exist_ok=True)
    site_link = stdlib_dst / "site-packages"
    if not site_link.exists() and not site_link.is_symlink():
        os.symlink("dist-packages", site_link)

    # 1. Copy python executable
    py_src = Path(sys.executable).resolve()
    py_dst = bin_dir / f"python{py_ver}"
    shutil.copy2(py_src, py_dst)
    os.symlink(f"python{py_ver}", bin_dir / "python3")
    os.symlink(f"python{py_ver}", bin_dir / "python")

    # 2. Copy Python stdlib (excluding tests, idlelib, __pycache__)
    stdlib_src = Path(f"/usr/lib/python{py_ver}")
    skip_dirs = {"test", "tests", "idlelib", "ensurepip", "distutils", "venv", "lib2to3", "turtledemo", "__pycache__"}

    def _ignore(_dir: str, names: list[str]) -> set[str]:
        return {n for n in names if n in skip_dirs or n.endswith(".pyc")}

    shutil.copytree(stdlib_src, stdlib_dst, ignore=_ignore, symlinks=True, dirs_exist_ok=True)

    # 3. Copy Tcl/Tk runtime scripts (tcl8.6, tk8.6)
    tcltk_root = Path("/usr/share/tcltk")
    for sub in ("tcl8.6", "tk8.6"):
        src_sub = tcltk_root / sub
        if src_sub.is_dir():
            shutil.copytree(src_sub, lib_dir / sub, symlinks=True, dirs_exist_ok=True)

    # 4. Install Pillow, NumPy & certifi (Mozilla CA bundle for cross-distro SSL on SteamOS/Arch/Fedora)
    subprocess.run(
        [
            str(py_src), "-m", "pip", "install",
            "--no-cache-dir",
            "--target", str(site_dst),
            "pillow", "numpy", "certifi",
        ],
        check=True,
    )
    # Strip pip metadata/tests inside site-packages
    for p in list(site_dst.rglob("__pycache__")):
        shutil.rmtree(p, ignore_errors=True)
    for p in list(site_dst.glob("numpy/**/tests")):
        shutil.rmtree(p, ignore_errors=True)

    # 5. Collect all non-host shared libraries needed by python, lib-dynload/*.so (incl. _tkinter)
    scan_targets: list[Path] = [py_dst]
    dynload = stdlib_dst / "lib-dynload"
    if dynload.is_dir():
        scan_targets.extend(sorted(dynload.glob("*.so")))

    seen: set[str] = set()
    queue: list[Path] = list(scan_targets)
    while queue:
        cur = queue.pop(0)
        for soname, resolved in collect_ldd(cur):
            if is_host_only(soname) or soname in seen:
                continue
            seen.add(soname)
            dst_so = lib_dir / soname
            shutil.copy2(resolved, dst_so)
            queue.append(dst_so)

    # 6. Set portable $ORIGIN RPATHs
    patchelf_rpath(py_dst, "$ORIGIN/../lib")
    for so in lib_dir.glob("*.so*"):
        patchelf_rpath(so, "$ORIGIN")
    if dynload.is_dir():
        for so in dynload.glob("*.so"):
            patchelf_rpath(so, "$ORIGIN/../..")

    print(f"[bundle_python_tk] Bundled Python {py_ver} + dynamic Tcl/Tk + Pillow + NumPy in {out}")
    print(f"[bundle_python_tk] Bundled shared libs ({len(seen)}): {', '.join(sorted(seen))}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
