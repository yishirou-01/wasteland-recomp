#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_direct.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_direct.png"
rm -f "$LOG" "$SHOT"

echo "Starting game with rexgpu-xenos (reference load)..."
./play_thaw_rexglue.sh \
  --gpu_plugin=xenos \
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

echo "Step 3: Down to Load Game Progress..."
./scripts/uinput_keys s
sleep 1

echo "Step 4: Space (Enter Load Game Progress)..."
./scripts/uinput_keys space
sleep 2

echo "Step 5: S (Down to Yes)..."
./scripts/uinput_keys s
sleep 1

echo "Step 6: Space (Confirm Yes)..."
./scripts/uinput_keys space
sleep 3

echo "Taking intermediate screenshot of save slots..."
spectacle -b -n -o "$SHOT" || true
magick "$SHOT" -crop 1920x1080+1920+0 +repage "${SHOT%.png}_right.png" || true

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
