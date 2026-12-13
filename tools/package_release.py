#!/usr/bin/env python3
"""Package Wasteland Recomp portable Linux x86_64 release artifacts:
  1. WastelandRecomp-<version>-linux-x86_64.tar.zst (+ .sha256) with atomic ./install.sh
  2. WastelandRecomp-<version>-linux-x86_64.AppImage (+ .sha256) for 1-click Steam Deck / Linux use

Both packages include a bundled standalone Python 3.12 (with tkinter, Pillow, NumPy)
so neither the Launcher nor THAW Mod Studio require ANY host Python packages.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT_FILES = [
    "thaw_launcher.py",
    "play_thaw_rexglue.sh",
    "thaw_mod_studio.sh",
    "setup_game_data.sh",
    "gamecontrollerdb.txt",
    "LICENSE",
    "THIRD_PARTY_NOTICES.md",
    "README.md",
]

EXECUTABLE_SCRIPTS = {
    "thaw_launcher.py",
    "play_thaw_rexglue.sh",
    "thaw_mod_studio.sh",
    "setup_game_data.sh",
    "install.sh",
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def make_square_icon(src_png: Path, dst_png: Path, size: int = 256) -> None:
    """Create a square 256x256 PNG icon (required by AppImage / desktop entries)."""
    dst_png.parent.mkdir(parents=True, exist_ok=True)
    try:
        from PIL import Image

        im = Image.open(src_png).convert("RGBA")
        im.thumbnail((size - 16, size - 16), Image.Resampling.LANCZOS)
        canvas = Image.new("RGBA", (size, size), (14, 12, 21, 255))
        x = (size - im.width) // 2
        y = (size - im.height) // 2
        canvas.paste(im, (x, y), im)
        canvas.save(dst_png, format="PNG")
    except Exception:
        shutil.copy2(src_png, dst_png)


def copy_clean_tree(src: Path, dst: Path, exclude_names: set[str]) -> None:
    def _ignore(_dir: str, names: list[str]) -> set[str]:
        return {n for n in names if n in exclude_names or n.endswith(".pyc")}

    shutil.copytree(src, dst, ignore=_ignore, symlinks=True, dirs_exist_ok=True)


def stage_release_tree(repo_root: Path, stage: Path, version: str, python_dir: Path | None) -> None:
    stage.mkdir(parents=True, exist_ok=True)

    for rel in ROOT_FILES:
        src = repo_root / rel
        if src.is_file():
            dst = stage / rel
            shutil.copy2(src, dst)
            if rel in EXECUTABLE_SCRIPTS:
                dst.chmod(0o755)

    copy_clean_tree(repo_root / "sdk_patch", stage / "sdk_patch", {"__pycache__"})
    copy_clean_tree(repo_root / "tools", stage / "tools", {"__pycache__", ".pytest_cache"})
    copy_clean_tree(repo_root / "thaw_rexglue", stage / "thaw_rexglue", {"build", "generated", "__pycache__"})

    # Packaging support files (installer, wrapper, icon)
    install_sh = repo_root / "packaging" / "install.sh"
    wrapper_sh = repo_root / "packaging" / "wasteland-recomp-run"
    logo_src = repo_root / "tools" / "mod_studio" / "static" / "assets" / "logo-wasteland.png"

    shutil.copy2(install_sh, stage / "install.sh")
    (stage / "install.sh").chmod(0o755)

    (stage / "install").mkdir(parents=True, exist_ok=True)
    shutil.copy2(wrapper_sh, stage / "install" / "wasteland-recomp-run")
    (stage / "install" / "wasteland-recomp-run").chmod(0o755)
    if logo_src.is_file():
        make_square_icon(logo_src, stage / "install" / "icon.png", size=256)

    # Optional bundled standalone Python (tkinter + Pillow + NumPy)
    if python_dir and python_dir.is_dir():
        print(f"[package_release] Bundling standalone Python from {python_dir} ...")
        shutil.copytree(python_dir, stage / "python", symlinks=True, dirs_exist_ok=True)

    # VERSION + FILES.sha256 (verified by install.sh before copying to ~/.local/opt)
    (stage / "VERSION").write_text(f"{version}\n", encoding="utf-8")

    manifest_lines: list[str] = []
    for p in sorted(stage.rglob("*")):
        if not p.is_file() or p.is_symlink():
            continue
        rel = p.relative_to(stage).as_posix()
        if rel == "FILES.sha256":
            continue
        manifest_lines.append(f"{sha256_file(p)}  {rel}")
    (stage / "FILES.sha256").write_text("\n".join(manifest_lines) + "\n", encoding="utf-8")


def build_tar_zst(stage: Path, out_dir: Path, version: str) -> Path:
    archive_name = f"WastelandRecomp-{version}-linux-x86_64.tar.zst"
    archive_path = out_dir / archive_name
    folder_name = f"WastelandRecomp-{version}"
    subprocess.run(
        [
            "tar", "-c",
            "--transform", f"s,^\\.,{folder_name},",
            "-I", "zstd -19 -T0",
            "-C", str(stage),
            "-f", str(archive_path),
            ".",
        ],
        check=True,
    )
    digest = sha256_file(archive_path)
    Path(f"{archive_path}.sha256").write_text(f"{digest}  {archive_name}\n", encoding="utf-8")
    size_mb = archive_path.stat().st_size / (1024 * 1024)
    print(f"[package_release] Built {archive_name} ({size_mb:.1f} MB) sha256={digest[:16]}...")
    return archive_path


def build_appimage(stage: Path, out_dir: Path, version: str, appimagetool: Path) -> Path:
    # Follow AppImageHub naming convention: omit 'linux' (e.g. WastelandRecomp-1.1.1-x86_64.AppImage)
    appimage_name = f"WastelandRecomp-{version}-x86_64.AppImage"
    appimage_path = out_dir / appimage_name

    with tempfile.TemporaryDirectory(prefix="wr_appdir_") as tmp:
        appdir = Path(tmp) / "WastelandRecomp.AppDir"
        app_target = appdir / "usr" / "share" / "wasteland-recomp"
        shutil.copytree(stage, app_target, symlinks=True)

        # AppRun delegates directly to our portable wrapper
        apprun = appdir / "AppRun"
        apprun.write_text(
            "#!/usr/bin/env bash\n"
            'export APPDIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"\n'
            'exec "$APPDIR/usr/share/wasteland-recomp/install/wasteland-recomp-run" "$@"\n',
            encoding="utf-8",
        )
        apprun.chmod(0o755)

        # Top-level .desktop and icon required by appimagetool
        (appdir / "wasteland-recomp.desktop").write_text(
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Wasteland Recomp\n"
            "Comment=Native Vulkan port & Mod Studio for Tony Hawk's American Wasteland (Xbox 360)\n"
            "Exec=wasteland-recomp-run\n"
            "Icon=wasteland-recomp\n"
            "Categories=Game;\n"
            "Terminal=false\n",
            encoding="utf-8",
        )
        icon_src = app_target / "install" / "icon.png"
        if icon_src.is_file():
            shutil.copy2(icon_src, appdir / "wasteland-recomp.png")
            shutil.copy2(icon_src, appdir / ".DirIcon")

        env = os.environ.copy()
        env["ARCH"] = "x86_64"
        subprocess.run(
            [str(appimagetool), "--appimage-extract-and-run", str(appdir), str(appimage_path)],
            env=env,
            check=True,
        )

    appimage_path.chmod(0o755)
    digest = sha256_file(appimage_path)
    Path(f"{appimage_path}.sha256").write_text(f"{digest}  {appimage_name}\n", encoding="utf-8")
    size_mb = appimage_path.stat().st_size / (1024 * 1024)
    print(f"[package_release] Built {appimage_name} ({size_mb:.1f} MB) sha256={digest[:16]}...")
    return appimage_path


def main() -> int:
    ap = argparse.ArgumentParser(description="Package Wasteland Recomp portable .tar.zst & .AppImage.")
    ap.add_argument("--version", required=True, help="Release version (e.g. 1.1.0)")
    ap.add_argument("--python-dir", type=Path, default=None, help="Path to standalone Python install to bundle")
    ap.add_argument("--appimagetool", type=Path, default=None, help="Path to appimagetool-x86_64.AppImage")
    ap.add_argument("--out-dir", type=Path, default=Path("dist"))
    args = ap.parse_args()

    repo_root = Path(__file__).resolve().parents[1]
    version = args.version.lstrip("v")
    args.out_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="wr_rel_stage_") as tmp:
        stage = Path(tmp) / "release"
        stage_release_tree(repo_root, stage, version, args.python_dir)
        build_tar_zst(stage, args.out_dir, version)
        if args.appimagetool and args.appimagetool.is_file():
            build_appimage(stage, args.out_dir, version, args.appimagetool)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
