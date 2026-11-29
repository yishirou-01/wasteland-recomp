#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_no_hud.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_no_hud.png"
rm -f "$LOG" "$SHOT" "${SHOT%.png}_right.png"

echo "Starting game with rexgpu-native and THAW_NATIVE3D_NO_HUD=1..."
THAW_NATIVE_LIVE=1 \
THAW_NATIVE_INFRAME_POOL=1 \
THAW_NATIVE3D_FRAME=1 \
THAW_NATIVE_PASSTHROUGH_SWAP=1 \
THAW_NATIVE_NO_GAMEPLAY_FALLBACK=1 \
THAW_NATIVE_INFRAME_PASS=all \
THAW_NATIVE_CAPTURE_ON_PASS=0x84 \
THAW_LOG_TARGET_GROUPS=1 \
THAW_NATIVE3D_NO_HUD=1 \
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --log_file="$LOG" \
  --log_level=info &
GAME_PID=$!

sleep 8
echo "Step 1: Enter (Title -> Main Menu)..."
./scripts/uinput_keys enter
sleep 2

echo "Step 2: Space (Main Menu -> Story Mode)..."
./scripts/uinput_keys space
sleep 3

echo "Step 3: Space (Story Options -> Start New Story Mode)..."
./scripts/uinput_keys space
sleep 3

echo "Step 4: Space (Difficulty Normal -> Begin Game)..."
./scripts/uinput_keys space
sleep 4

echo "Step 5: Skip comic intro..."
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys enter

echo "Waiting 25s for comic and Hollywood gameplay to load..."
sleep 25

echo "Taking screenshot (Live Skater Select with NO HUD)..."
spectacle -b -n -o "$SHOT" || true
magick "$SHOT" -crop 1920x1080+1920+0 +repage "${SHOT%.png}_right.png" || true

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
