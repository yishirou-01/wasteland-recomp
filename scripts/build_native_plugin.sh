#!/bin/bash
# Build and stage the rexgpu-native scaffold plugin.
#
# The plugin sources live in the SDK tree because they reuse its Vulkan
# provider/presenter and command processor objects. The patch that adds them is
# sdk_patch/0005-native-plugin.patch; this script assumes the tree already has
# it applied (as the working .sdk_src clone does).

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK_SRC="$ROOT/.sdk_src/rexglue-sdk-src"
SDK_LIB="$ROOT/rexglue_sdk/linux-amd64/lib"
BUILD_DIR="$ROOT/thaw_rexglue/build"

ninja -C "$SDK_SRC/build" rexruntime rexgpu-native rexgpu-xenos

cp "$SDK_SRC/out/linux-amd64/librexruntimerd.so" "$SDK_LIB/"
cp "$SDK_SRC/out/linux-amd64/librexgpu-nativerd.so" "$SDK_LIB/"
cp "$SDK_SRC/out/linux-amd64/librexgpu-xenosrd.so" "$SDK_LIB/"
cp "$SDK_SRC/include/rex/graphics/native_renderer.h" "$SDK_LIB/../include/rex/graphics/"
cp "$SDK_SRC/include/rex/system/native_interface.h" "$SDK_LIB/../include/rex/system/"
ln -sf "$SDK_LIB/librexgpu-nativerd.so" "$BUILD_DIR/librexgpu-nativerd.so"

echo "rexgpu-native staged:"
ls -lh "$SDK_LIB/librexgpu-nativerd.so" "$BUILD_DIR/librexgpu-nativerd.so"
echo
echo "Run the scaffold (black guest output + SDK overlay):"
echo "  THAW_NATIVE_SUPPRESS_DRAWS=1 ./play_thaw_rexglue.sh --gpu_plugin=native --thaw_fps_overlay=true"
echo "Run as a safety passthrough (still Xenos draws/swap):"
echo "  THAW_NATIVE_PASSTHROUGH_SWAP=1 ./play_thaw_rexglue.sh --gpu_plugin=native"
