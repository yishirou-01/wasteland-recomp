#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_skaters_native.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_skaters_native.png"
rm -f "$LOG" "$SHOT" "${SHOT%.png}_right.png"

echo "Starting game in background with rexgpu-native..."
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --thaw_fps_log=true \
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

echo "Waiting 20s for skater select screen to appear..."
sleep 20

echo "Taking screenshot of Skater Selection screen..."
spectacle -b -n -o "$SHOT" || true
if [ -f "$SHOT" ]; then
  magick "$SHOT" -crop 1920x1080+1920+0 +repage "${SHOT%.png}_right.png" || true
fi

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
