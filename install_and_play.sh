#!/bin/bash
# Tony Hawk's American Wasteland (THAW) — Native Vulkan Port (4K / 120 FPS)
# One-Click Setup & Play Script (Linux x86_64)
#
# What this does automatically:
#   1. Checks build dependencies (shows exact install command if anything is missing)
#   2. Extracts & verifies your Xbox 360 ISO ONCE (GUI picker or CLI argument)
#   3. Builds the patched ReXGlue Native Vulkan SDK locally
#   4. Statically recompiles your default.xex, applies THAW patches, and builds `thaw`
#   5. Launches the game! (Subsequent runs skip steps 1–4 and launch immediately.)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# Launch the graphical Setup & Play window whenever on a desktop (unless --cli is passed)
if [ "${1:-}" != "--cli" ] && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] && \
   [ -f "$SCRIPT_DIR/thaw_launcher.py" ] && \
   python3 -c "import tkinter" >/dev/null 2>&1; then
    exec python3 "$SCRIPT_DIR/thaw_launcher.py"
fi
if [ "${1:-}" = "--cli" ]; then
    shift
fi

SDK_REPO="https://github.com/rexglue/rexglue-sdk.git"
SDK_COMMIT="c94f5ebdcb3c9d1a460ca48e04f9758448f8d518"
SDK_SRC="$SCRIPT_DIR/.sdk_src/rexglue-sdk-src"
SDK_PREFIX="$SCRIPT_DIR/rexglue_sdk/linux-amd64"
THAW_BUILD="$SCRIPT_DIR/thaw_rexglue/build"
THAW_BIN="$THAW_BUILD/thaw"

# -----------------------------------------------------------------------------
# Fast path: already installed & verified -> launch immediately!
# -----------------------------------------------------------------------------
if [ "${1:-}" != "--rebuild" ] && [ -x "$THAW_BIN" ] && \
   [ -f "$SCRIPT_DIR/extracted_iso/.thaw_verified" ] && \
   [ -f "$SDK_PREFIX/lib/librexgpu-nativerd.so" ]; then
    exec "$SCRIPT_DIR/play_thaw_rexglue.sh" "$@"
fi

echo "=================================================================="
echo "  THAW Native Vulkan Port (v1.0.0) — Setup & Play"
echo "  4K · 120 FPS · MSAA · SSAO · Bloom · Ultrawide · Mod Studio"
echo "=================================================================="
echo ""

# -----------------------------------------------------------------------------
# 1. Dependency Check
# -----------------------------------------------------------------------------
missing=()
for cmd in git cmake ninja clang clang++ python3 pkg-config; do
    command -v "$cmd" >/dev/null 2>&1 || missing+=("$cmd")
done

if command -v pkg-config >/dev/null 2>&1; then
    for lib in libavformat libavcodec libswresample libavutil openssl zlib; do
        pkg-config --exists "$lib" 2>/dev/null || missing+=("${lib}-dev")
    done
fi

if [ "${#missing[@]}" -gt 0 ]; then
    echo "[ERROR] Missing required packages / Faltan paquetes necesarios:"
    printf '  - %s\n' "${missing[@]}"
    echo ""
    echo "Install them with / Instalalos con:"
    echo "  Fedora:        sudo dnf install git cmake ninja-build clang python3 pkgconf-pkg-config ffmpeg-free-devel openssl-devel zlib-devel vulkan-loader-devel SDL3-devel p7zip p7zip-plugins"
    echo "  Ubuntu/Debian: sudo apt install git cmake ninja-build clang python3 pkg-config libavformat-dev libavcodec-dev libswresample-dev libavutil-dev libssl-dev zlib1g-dev libvulkan-dev p7zip-full"
    echo "  Arch Linux:    sudo pacman -S git cmake ninja clang python pkgconf ffmpeg openssl zlib vulkan-icd-loader 7zip"
    exit 1
fi

# -----------------------------------------------------------------------------
# 2. One-Time ISO Extraction & Verification
# -----------------------------------------------------------------------------
if [ ! -f "$SCRIPT_DIR/extracted_iso/.thaw_verified" ]; then
    ISO_ARG=""
    if [ -n "${1:-}" ] && [ "${1:-}" != "--rebuild" ] && [ -f "$1" ]; then
        ISO_ARG="$1"
    else
        shopt -s nullglob
        isos=("$SCRIPT_DIR"/*.iso)
        shopt -u nullglob
        if [ "${#isos[@]}" -eq 1 ]; then
            ISO_ARG="${isos[0]}"
        elif [ ! -f "$SCRIPT_DIR/extracted_iso/default.xex" ]; then
            # Offer a native GUI file picker if running on a desktop session
            if [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
                if command -v zenity >/dev/null 2>&1; then
                    ISO_ARG="$(zenity --file-selection --title="Select THAW Xbox 360 ISO (USA, Europe)" --file-filter="Xbox 360 ISO | *.iso *.ISO" 2>/dev/null || true)"
                elif command -v kdialog >/dev/null 2>&1; then
                    ISO_ARG="$(kdialog --getopenfilename "$SCRIPT_DIR" "*.iso *.ISO | Xbox 360 ISO" --title "Select THAW Xbox 360 ISO (USA, Europe)" 2>/dev/null || true)"
                fi
            fi
        fi
    fi

    if [ -n "$ISO_ARG" ]; then
        "$SCRIPT_DIR/setup_game_data.sh" "$ISO_ARG"
    elif [ -f "$SCRIPT_DIR/extracted_iso/default.xex" ]; then
        "$SCRIPT_DIR/setup_game_data.sh" --verify-only
    else
        echo "[ERROR] No ISO selected / No se seleccionó ninguna ISO."
        echo "  Place your THAW Xbox 360 ISO in this folder or run:"
        echo "  ./install_and_play.sh /path/to/THAW.iso"
        exit 1
    fi
fi

# -----------------------------------------------------------------------------
# 3. Build & Install Patched ReXGlue Native Vulkan SDK (once)
# -----------------------------------------------------------------------------
if [ "${1:-}" = "--rebuild" ] || [ ! -f "$SDK_PREFIX/lib/librexgpu-nativerd.so" ] || \
   [ ! -x "$SDK_PREFIX/bin/rexglue" ]; then
    echo ""
    echo "[2/3] Building ReXGlue Native Vulkan SDK (one-time, ~2-4 min)..."
    mkdir -p "$SCRIPT_DIR/.sdk_src"
    if [ ! -d "$SDK_SRC/.git" ]; then
        git clone "$SDK_REPO" "$SDK_SRC"
    fi
    git -C "$SDK_SRC" fetch --quiet origin || true
    git -C "$SDK_SRC" checkout --force "$SDK_COMMIT"
    git -C "$SDK_SRC" reset --hard "$SDK_COMMIT"
    git -C "$SDK_SRC" clean -fd --exclude=build --exclude=out
    git -C "$SDK_SRC" submodule update --init --recursive
    git -C "$SDK_SRC" apply "$SCRIPT_DIR/sdk_patch/thaw-sdk-full.patch"

    cmake -S "$SDK_SRC" -B "$SDK_SRC/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ \
        "-DCMAKE_CXX_FLAGS=-mssse3 -msse4.1 -Wno-nontrivial-memcall -Wno-unused-parameter -Wno-pessimizing-move -Wno-reorder-ctor -Wno-ignored-qualifiers -Wno-bitwise-op-parentheses" \
        -DCMAKE_INSTALL_PREFIX="$SDK_PREFIX"

    cmake --build "$SDK_SRC/build" -j"$(nproc)"
    cmake --install "$SDK_SRC/build" --prefix "$SDK_PREFIX"

    # Stage rexglue CLI and shared plugins into SDK_PREFIX/{bin,lib}/
    mkdir -p "$SDK_PREFIX/bin" "$SDK_PREFIX/lib"
    for cand in "$SDK_SRC/out/linux-amd64/rexgluerd" "$SDK_SRC/out/linux-amd64/rexglue"; do
        if [ -f "$cand" ]; then
            cp -f "$cand" "$SDK_PREFIX/bin/rexglue"
            chmod +x "$SDK_PREFIX/bin/rexglue"
            break
        fi
    done
    for so in librexgpu-nativerd.so librexgpu-xenosrd.so librexruntimerd.so libTracyClientrd.so; do
        if [ -f "$SDK_SRC/out/linux-amd64/$so" ]; then
            cp -f "$SDK_SRC/out/linux-amd64/$so" "$SDK_PREFIX/lib/$so"
        elif [ -f "$SDK_PREFIX/lib64/$so" ]; then
            cp -f "$SDK_PREFIX/lib64/$so" "$SDK_PREFIX/lib/$so"
        fi
    done
fi

# -----------------------------------------------------------------------------
# 4. Recompile default.xex, Patch, & Build THAW (once)
# -----------------------------------------------------------------------------
echo ""
echo "[3/3] Recompiling & building THAW Native Vulkan executable..."

if [ ! -f "$SCRIPT_DIR/thaw_rexglue/generated/default/sources.cmake" ]; then
    "$SDK_PREFIX/bin/rexglue" codegen "$SCRIPT_DIR/thaw_rexglue/thaw_manifest.toml"
fi
python3 "$SCRIPT_DIR/thaw_rexglue/apply_recomp_patches.py" \
    "$SCRIPT_DIR/thaw_rexglue/generated/default"

cmake -S "$SCRIPT_DIR/thaw_rexglue" -B "$THAW_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_CXX_COMPILER=clang++ \
    "-DCMAKE_CXX_FLAGS=-mssse3 -msse4.1" \
    -DCMAKE_PREFIX_PATH="$SDK_PREFIX"

cmake --build "$THAW_BUILD" -j"$(nproc)"

# Symlink runtime plugins next to the executable
for so in "$SDK_PREFIX"/lib/*.so; do
    [ -e "$so" ] && ln -sf "$so" "$THAW_BUILD/$(basename "$so")"
done

echo ""
echo "=================================================================="
echo "  Build complete! Launching THAW..."
echo "  Press F1 in-game for 4K, 120 FPS, MSAA, SSAO, Bloom & Language."
echo "  Run ./thaw_mod_studio.sh anytime for Models, Textures & Music!"
echo "=================================================================="
exec "$SCRIPT_DIR/play_thaw_rexglue.sh"
