#!/usr/bin/env python3
"""Package a self-contained portable Linux x86_64 C++23 toolchain + sysroot.

Built on Ubuntu 22.04 (glibc 2.35) with Clang 20, LLD 20, CMake, Ninja,
libstdc++-13, glibc/linux headers, FFmpeg, OpenSSL, and zlib so Wasteland
Recomp can locally recompile and build `thaw` on SteamOS (Steam Deck) and
any Linux x86_64 distro WITHOUT sudo, steamos-readonly disable, or system
development packages.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import stat
import subprocess
import tarfile
import tempfile
from pathlib import Path

# Core system libraries that MUST come from the host OS at runtime (never bundle).
HOST_ONLY_SO_PREFIXES = (
    "linux-vdso.so",
    "ld-linux-x86-64.so",
    "libc.so.",
    "libm.so.",
    "libdl.so.",
    "librt.so.",
    "libpthread.so.",
    "libresolv.so.",
    "libutil.so.",
    "libanl.so.",
    "libnsl.so.",
    "libstdc++.so.",
    "libgcc_s.so.",
    "libvulkan.so.",
    "libGL",
    "libEGL",
    "libdrm.so.",
    "libwayland-",
    "libX11",
    "libxcb",
)


def is_host_only_lib(name: str) -> bool:
    return any(name.startswith(p) for p in HOST_ONLY_SO_PREFIXES)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def copy_entry(src: Path, dst: Path) -> None:
    """Copy a file or symlink preserving symlink targets where appropriate."""
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() or dst.is_symlink():
        if dst.is_dir() and not dst.is_symlink():
            shutil.rmtree(dst)
        else:
            dst.unlink()
    if src.is_symlink():
        target = os.readlink(src)
        os.symlink(target, dst)
    elif src.is_dir():
        shutil.copytree(src, dst, symlinks=True, dirs_exist_ok=True)
    else:
        shutil.copy2(src, dst)


def collect_ldd_deps(binary: Path) -> list[tuple[str, Path]]:
    """Return [(soname, resolved_path), ...] from ldd."""
    res = subprocess.run(["ldd", str(binary)], capture_output=True, text=True, check=False)
    deps: list[tuple[str, Path]] = []
    for line in res.stdout.splitlines():
        line = line.strip()
        if "=>" in line:
            parts = line.split("=>", 1)
            soname = parts[0].strip()
            rhs = parts[1].strip().split()[0]
            if rhs.startswith("/") and Path(rhs).exists():
                deps.append((soname, Path(rhs)))
    return deps


def patchelf_rpath(path: Path, rpath: str) -> None:
    if path.is_symlink() or not path.is_file():
        return
    subprocess.run(["patchelf", "--set-rpath", rpath, str(path)], check=False, stderr=subprocess.DEVNULL)


def copy_lib_with_symlinks(lib_dir: Path, pattern: str, dst_dir: Path) -> list[Path]:
    copied: list[Path] = []
    for p in sorted(lib_dir.glob(pattern)):
        dst = dst_dir / p.name
        if p.is_symlink():
            target = os.readlink(p)
            # Rewrite absolute /lib/x86_64-linux-gnu/X or /usr/lib/x86_64-linux-gnu/X
            # symlinks to relative paths so the sysroot works on non-Debian distros (SteamOS/Arch/Fedora).
            for prefix in ("/lib/x86_64-linux-gnu/", "/usr/lib/x86_64-linux-gnu/"):
                if target.startswith(prefix):
                    rel_name = target[len(prefix):]
                    if dst_dir.name == "x86_64-linux-gnu":
                        target = rel_name
                    else:
                        target = f"../../../x86_64-linux-gnu/{rel_name}"
                    break
            dst.parent.mkdir(parents=True, exist_ok=True)
            if dst.exists() or dst.is_symlink():
                dst.unlink()
            os.symlink(target, dst)
        else:
            copy_entry(p, dst)
        copied.append(dst)
    return copied


def build_toolchain_tree(stage: Path, llvm_ver: int, gcc_ver: int) -> None:
    bin_dir = stage / "bin"
    lib_dir = stage / "lib"
    share_dir = stage / "share"
    sysroot = stage / "sysroot"
    sr_usr = sysroot / "usr"
    sr_inc = sr_usr / "include"
    sr_lib = sr_usr / "lib" / "x86_64-linux-gnu"
    sr_gcc = sr_usr / "lib" / "gcc" / "x86_64-linux-gnu" / str(gcc_ver)
    runtime_libs = stage / "runtime_libs"

    for d in (bin_dir, lib_dir, share_dir, sr_inc, sr_lib, sr_gcc, runtime_libs):
        d.mkdir(parents=True, exist_ok=True)

    # Ubuntu 22.04 usrmerge symlinks inside sysroot
    for link_name in ("lib", "lib64"):
        lp = sysroot / link_name
        if not lp.exists() and not lp.is_symlink():
            os.symlink(f"usr/{link_name}", lp)
    (sr_usr / "lib64").mkdir(parents=True, exist_ok=True)
    ld_so = Path("/lib64/ld-linux-x86-64.so.2")
    if ld_so.exists():
        copy_entry(ld_so.resolve(), sr_usr / "lib64" / "ld-linux-x86-64.so.2")

    # 1. CMake + Ninja
    cmake_bin = Path(shutil.which("cmake") or "/usr/bin/cmake").resolve()
    ninja_bin = Path(shutil.which("ninja") or "/usr/bin/ninja").resolve()
    shutil.copy2(cmake_bin, bin_dir / "cmake")
    shutil.copy2(ninja_bin, bin_dir / "ninja")

    cmake_share_root = cmake_bin.parent.parent / "share"
    for cm_dir in sorted(cmake_share_root.glob("cmake-*")):
        if cm_dir.is_dir():
            shutil.copytree(cm_dir, share_dir / cm_dir.name, symlinks=True, dirs_exist_ok=True)

    # 2. Clang + LLD (from /usr/lib/llvm-<ver>)
    llvm_root = Path(f"/usr/lib/llvm-{llvm_ver}")
    clang_real = (llvm_root / "bin" / "clang").resolve()
    lld_real = (llvm_root / "bin" / "lld").resolve()
    shutil.copy2(clang_real, bin_dir / "clang")
    os.symlink("clang", bin_dir / "clang++")
    os.symlink("clang", bin_dir / f"clang-{llvm_ver}")
    os.symlink("clang", bin_dir / f"clang++-{llvm_ver}")
    shutil.copy2(lld_real, bin_dir / "lld")
    os.symlink("lld", bin_dir / "ld.lld")

    # Clang resource dir (built-in headers like stddef.h, immintrin.h, etc.)
    clang_res_src = llvm_root / "lib" / "clang"
    if clang_res_src.is_dir():
        shutil.copytree(clang_res_src, lib_dir / "clang", symlinks=True, dirs_exist_ok=True)

    # Copy shared libraries needed by clang, lld, cmake, ninja (non-glibc)
    host_tools = [bin_dir / "clang", bin_dir / "lld", bin_dir / "cmake", bin_dir / "ninja"]
    seen_tool_libs: set[str] = set()
    queue_bins = list(host_tools)
    while queue_bins:
        cur = queue_bins.pop(0)
        for soname, resolved in collect_ldd_deps(cur):
            if is_host_only_lib(soname) or soname in seen_tool_libs:
                continue
            seen_tool_libs.add(soname)
            dst = lib_dir / soname
            shutil.copy2(resolved, dst)
            queue_bins.append(dst)

    for tool_bin in host_tools:
        patchelf_rpath(tool_bin, "$ORIGIN/../lib")
    for so in lib_dir.glob("*.so*"):
        patchelf_rpath(so, "$ORIGIN")

    # 3. Sysroot headers (glibc, linux-api-headers, C++13, FFmpeg, OpenSSL, zlib)
    host_inc = Path("/usr/include")
    include_items = [
        # Core C / POSIX / glibc / Linux kernel headers
        "x86_64-linux-gnu",
        "linux",
        "asm-generic",
        "arpa",
        "net",
        "netinet",
        "rpc",
        "scsi",
        "sys",
        # C++ standard library
        f"c++/{gcc_ver}",
        # External C libs required by THAW
        "libavformat",
        "libavcodec",
        "libswresample",
        "libavutil",
        "openssl",
    ]
    for item in include_items:
        src = host_inc / item
        if src.exists():
            copy_entry(src, sr_inc / item)

    # Copy top-level .h files from /usr/include (features.h, stdio.h, stdlib.h, zlib.h, zconf.h, etc.)
    for hdr in host_inc.glob("*.h"):
        copy_entry(hdr, sr_inc / hdr.name)

    # 4. Sysroot libraries: glibc CRT, libstdc++, libgcc, FFmpeg, OpenSSL, zlib
    # Check BOTH /lib/x86_64-linux-gnu and /usr/lib/x86_64-linux-gnu because Ubuntu 22.04
    # Docker images are not always usrmerged (libgcc_s.so.1, libc.so.6 live in /lib/...).
    host_lib_dirs = [Path("/lib/x86_64-linux-gnu"), Path("/usr/lib/x86_64-linux-gnu")]
    host_lib = Path("/usr/lib/x86_64-linux-gnu")
    lib_patterns = [
        "crt*.o",
        "Scrt*.o",
        "rcrt*.o",
        "Mcrt*.o",
        "ld-linux-x86-64.so*",
        "libc.so*",
        "libc_nonshared.a",
        "libm.so*",
        "libm.a",
        "libmvec.so*",
        "libdl.so*",
        "libdl.a",
        "libpthread.so*",
        "libpthread.a",
        "librt.so*",
        "librt.a",
        "libutil.so*",
        "libutil.a",
        "libresolv.so*",
        "libresolv.a",
        "libstdc++.so*",
        "libgcc_s.so*",
        "libavformat.so*",
        "libavcodec.so*",
        "libswresample.so*",
        "libavutil.so*",
        "libcrypto.so*",
        "libssl.so*",
        "libz.so*",
    ]
    for hdir in host_lib_dirs:
        if hdir.is_dir():
            for pat in lib_patterns:
                copy_lib_with_symlinks(hdir, pat, sr_lib)

    # GCC 13 CRT, shared linker scripts (libgcc_s.so, libstdc++.so) & static helpers
    host_gcc = Path(f"/usr/lib/gcc/x86_64-linux-gnu/{gcc_ver}")
    for pat in (
        "crt*.o",
        "libgcc.a",
        "libgcc_eh.a",
        "libgcc_s.so*",
        "libstdc++.so*",
        "libstdc++.a",
        "libstdc++fs.a",
        "libsupc++.a",
        "libatomic.so*",
        "libatomic.a",
    ):
        copy_lib_with_symlinks(host_gcc, pat, sr_gcc)

    # Sanity-check that libgcc_s.so.1 & libgcc_s.so are present in sysroot
    if not (sr_lib / "libgcc_s.so.1").exists():
        raise RuntimeError("libgcc_s.so.1 not found in /lib/x86_64-linux-gnu or /usr/lib/x86_64-linux-gnu")
    if not (sr_gcc / "libgcc_s.so").exists() and not (sr_lib / "libgcc_s.so").exists():
        os.symlink("libgcc_s.so.1", sr_lib / "libgcc_s.so")

    # Collect transitive shared library deps of FFmpeg + OpenSSL + zlib for both linking & runtime_libs
    direct_runtime_targets = [
        "libavformat.so",
        "libavcodec.so",
        "libswresample.so",
        "libavutil.so",
        "libcrypto.so",
        "libz.so",
    ]
    seen_rt: set[str] = set()
    rt_queue: list[Path] = []
    for base in direct_runtime_targets:
        cand = host_lib / base
        if cand.exists():
            real = cand.resolve()
            # Copy actual versioned file into runtime_libs under its SONAME
            soname = subprocess.run(
                ["patchelf", "--print-soname", str(real)],
                capture_output=True, text=True, check=False,
            ).stdout.strip() or real.name
            if soname not in seen_rt:
                seen_rt.add(soname)
                dst_rt = runtime_libs / soname
                shutil.copy2(real, dst_rt)
                rt_queue.append(dst_rt)
                # Ensure link-time copy also exists in sysroot
                if not (sr_lib / soname).exists():
                    shutil.copy2(real, sr_lib / soname)

    while rt_queue:
        cur = rt_queue.pop(0)
        for soname, resolved in collect_ldd_deps(cur):
            if is_host_only_lib(soname) or soname in seen_rt:
                continue
            seen_rt.add(soname)
            dst_rt = runtime_libs / soname
            shutil.copy2(resolved, dst_rt)
            rt_queue.append(dst_rt)
            if not (sr_lib / soname).exists():
                shutil.copy2(resolved, sr_lib / soname)

    for so in runtime_libs.glob("*.so*"):
        patchelf_rpath(so, "$ORIGIN")

    # 5. Pkg-config files for FFmpeg, OpenSSL, zlib (rewritten with portable ${pcfiledir})
    pc_dst = sr_lib / "pkgconfig"
    pc_dst.mkdir(parents=True, exist_ok=True)
    host_pc = host_lib / "pkgconfig"
    for pc_name in ("libavformat.pc", "libavcodec.pc", "libswresample.pc", "libavutil.pc", "openssl.pc", "libssl.pc", "libcrypto.pc", "zlib.pc"):
        src_pc = host_pc / pc_name
        if not src_pc.is_file():
            continue
        lines = src_pc.read_text(encoding="utf-8", errors="replace").splitlines()
        out_lines = []
        for line in lines:
            if line.startswith("prefix="):
                out_lines.append("prefix=${pcfiledir}/../../..")
            elif line.startswith("exec_prefix="):
                out_lines.append("exec_prefix=${prefix}")
            elif line.startswith("libdir="):
                out_lines.append("libdir=${pcfiledir}/..")
            elif line.startswith("includedir="):
                out_lines.append("includedir=${prefix}/include")
            else:
                out_lines.append(line)
        (pc_dst / pc_name).write_text("\n".join(out_lines) + "\n", encoding="utf-8")

    # Copy real pkg-config binary + wrapper that pins PKG_CONFIG_LIBDIR to our sysroot
    pkgconf_real = Path(shutil.which("pkg-config") or "/usr/bin/pkg-config").resolve()
    shutil.copy2(pkgconf_real, bin_dir / "pkg-config.real")
    for soname, resolved in collect_ldd_deps(bin_dir / "pkg-config.real"):
        if is_host_only_lib(soname) or (lib_dir / soname).exists():
            continue
        shutil.copy2(resolved, lib_dir / soname)
        patchelf_rpath(lib_dir / soname, "$ORIGIN")
    patchelf_rpath(bin_dir / "pkg-config.real", "$ORIGIN/../lib")

    pkgconf_wrapper = bin_dir / "pkg-config"
    pkgconf_wrapper.write_text(
        "#!/bin/sh\n"
        'DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"\n'
        'export PKG_CONFIG_LIBDIR="$DIR/../sysroot/usr/lib/x86_64-linux-gnu/pkgconfig"\n'
        'export PKG_CONFIG_PATH=""\n'
        'exec "$DIR/pkg-config.real" "$@"\n',
        encoding="utf-8",
    )
    pkgconf_wrapper.chmod(0o755)

    # 6. CMake toolchain file for zero-host-dependency builds
    (stage / "toolchain.cmake").write_text(
        f'''# Wasteland Recomp Portable Linux x86_64 C++23 Toolchain (Ubuntu 22.04 / glibc 2.35)
get_filename_component(_WR_TC_ROOT "${{CMAKE_CURRENT_LIST_FILE}}" DIRECTORY)

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER "${{_WR_TC_ROOT}}/bin/clang")
set(CMAKE_CXX_COMPILER "${{_WR_TC_ROOT}}/bin/clang++")
set(CMAKE_MAKE_PROGRAM "${{_WR_TC_ROOT}}/bin/ninja" CACHE FILEPATH "" FORCE)
set(PKG_CONFIG_EXECUTABLE "${{_WR_TC_ROOT}}/bin/pkg-config" CACHE FILEPATH "" FORCE)

set(CMAKE_SYSROOT "${{_WR_TC_ROOT}}/sysroot")
set(_WR_COMMON_FLAGS "--sysroot=${{_WR_TC_ROOT}}/sysroot --gcc-toolchain=${{_WR_TC_ROOT}}/sysroot/usr -resource-dir=${{_WR_TC_ROOT}}/lib/clang/{llvm_ver}")

set(CMAKE_C_FLAGS_INIT "${{_WR_COMMON_FLAGS}}")
set(CMAKE_CXX_FLAGS_INIT "${{_WR_COMMON_FLAGS}}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld -Wl,--allow-shlib-undefined")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_BUILD_RPATH "$ORIGIN" CACHE STRING "" FORCE)
set(CMAKE_BUILD_RPATH_USE_ORIGIN TRUE CACHE BOOL "" FORCE)

set(OPENSSL_ROOT_DIR "${{_WR_TC_ROOT}}/sysroot/usr" CACHE PATH "" FORCE)
set(ZLIB_ROOT "${{_WR_TC_ROOT}}/sysroot/usr" CACHE PATH "" FORCE)
set(CMAKE_FIND_ROOT_PATH "${{_WR_TC_ROOT}}/sysroot/usr")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
''',
        encoding="utf-8",
    )

    # 7. Version & notices
    (stage / "TOOLCHAIN_INFO.txt").write_text(
        f"Wasteland Recomp Portable Toolchain (linux-amd64)\n"
        f"Base: Ubuntu 22.04 (glibc 2.35)\n"
        f"Compiler: Clang {llvm_ver} + LLD {llvm_ver} + libstdc++-{gcc_ver}\n"
        f"Included libraries: glibc headers, linux-api-headers, FFmpeg, OpenSSL, zlib\n",
        encoding="utf-8",
    )


def run_smoke_test(stage: Path) -> None:
    """Verify the portable toolchain compiles & links C++23 + features.h + FFmpeg + OpenSSL + zlib."""
    with tempfile.TemporaryDirectory(prefix="wr_tc_smoke_") as tmp:
        src_dir = Path(tmp) / "src"
        bld_dir = Path(tmp) / "build"
        src_dir.mkdir()
        (src_dir / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.25)\n"
            "project(smoke LANGUAGES CXX)\n"
            "set(CMAKE_CXX_STANDARD 23)\n"
            "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
            "find_package(PkgConfig REQUIRED)\n"
            "pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libswresample libavutil)\n"
            "find_package(OpenSSL REQUIRED)\n"
            "find_package(ZLIB REQUIRED)\n"
            "add_executable(smoke main.cpp)\n"
            "target_link_libraries(smoke PRIVATE PkgConfig::FFMPEG OpenSSL::Crypto ZLIB::ZLIB dl pthread rt)\n",
            encoding="utf-8",
        )
        (src_dir / "main.cpp").write_text(
            "#include <expected>\n"
            "#include <features.h>\n"
            "#include <iostream>\n"
            "#include <openssl/sha.h>\n"
            "#include <zlib.h>\n"
            'extern "C" {\n'
            "#include <libavformat/avformat.h>\n"
            "}\n"
            "std::expected<int, int> ok() { return 42; }\n"
            "int main() {\n"
            "  unsigned char digest[SHA_DIGEST_LENGTH]{};\n"
            '  SHA1(reinterpret_cast<const unsigned char*>("thaw"), 4, digest);\n'
            "  std::cout << ok().value() << ' ' << zlibVersion() << ' ' << avformat_version() << '\\n';\n"
            "  return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        env = os.environ.copy()
        env["PATH"] = f"{stage / 'bin'}:/usr/bin:/bin"
        subprocess.run(
            [
                str(stage / "bin" / "cmake"),
                "-S", str(src_dir),
                "-B", str(bld_dir),
                "-G", "Ninja",
                f"-DCMAKE_TOOLCHAIN_FILE={stage / 'toolchain.cmake'}",
            ],
            env=env,
            check=True,
        )
        subprocess.run([str(stage / "bin" / "cmake"), "--build", str(bld_dir)], env=env, check=True)
        # Copy runtime_libs next to smoke binary and run it
        for so in (stage / "runtime_libs").glob("*.so*"):
            shutil.copy2(so, bld_dir / so.name)
        out = subprocess.run([str(bld_dir / "smoke")], capture_output=True, text=True, check=True)
        print(f"[package_toolchain] Smoke test PASSED: {out.stdout.strip()}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Package portable Linux x86_64 C++23 toolchain for Wasteland Recomp.")
    ap.add_argument("--out-dir", type=Path, default=Path("dist"))
    ap.add_argument("--llvm-version", type=int, default=20)
    ap.add_argument("--gcc-version", type=int, default=13)
    ap.add_argument("--skip-smoke-test", action="store_true")
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    archive_path = args.out_dir / "wasteland-toolchain-linux-amd64.tar.xz"

    with tempfile.TemporaryDirectory(prefix="wr_tc_stage_") as tmp:
        stage = Path(tmp) / "toolchain"
        stage.mkdir()
        print("[package_toolchain] Staging portable Clang/CMake/Ninja/sysroot...")
        build_toolchain_tree(stage, args.llvm_version, args.gcc_version)
        if not args.skip_smoke_test:
            run_smoke_test(stage)

        print(f"[package_toolchain] Compressing {archive_path} ...")
        with tarfile.open(archive_path, "w:xz", preset=6) as tf:
            for item in sorted(stage.iterdir()):
                tf.add(item, arcname=item.name)

    digest = sha256_file(archive_path)
    sha_path = Path(f"{archive_path}.sha256")
    sha_path.write_text(f"{digest}  {archive_path.name}\n", encoding="utf-8")
    size_mb = archive_path.stat().st_size / (1024 * 1024)
    print(f"[package_toolchain] Built {archive_path.name} ({size_mb:.1f} MB) sha256={digest[:16]}...")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
