#!/usr/bin/env bash
# Build and deploy the native plugin together with the runtime library.
# Adding Vulkan function pointers to VulkanDevice::Functions changes the ABI of
# librexruntimerd.so, so the game must load the rebuilt runtime too.
set -euo pipefail
cd "$(dirname "$0")/.."
ninja -C .sdk_src/rexglue-sdk-src/build rexgpu-native rexgpu-xenos
cp .sdk_src/rexglue-sdk-src/out/linux-amd64/librexgpu-nativerd.so rexglue_sdk/linux-amd64/lib/
cp .sdk_src/rexglue-sdk-src/out/linux-amd64/librexgpu-xenosrd.so rexglue_sdk/linux-amd64/lib/
cp .sdk_src/rexglue-sdk-src/out/linux-amd64/librexruntimerd.so rexglue_sdk/linux-amd64/lib/
ln -sfn "$PWD/rexglue_sdk/linux-amd64/lib/librexgpu-nativerd.so" thaw_rexglue/build/librexgpu-nativerd.so
echo "native plugin + runtime deployed"
