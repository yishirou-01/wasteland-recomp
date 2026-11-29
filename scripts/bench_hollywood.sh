#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/bench_hollywood_native.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/bench_hollywood_native.png"
rm -f "$LOG" "$SHOT" "${SHOT%.png}_right.png"

echo "Starting game in background with rexgpu-native at 2x..."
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

echo "Step 7: Space (Select first save slot)..."
./scripts/uinput_keys space
sleep 2

echo "Step 8: Space (Confirm load)..."
./scripts/uinput_keys space

echo "Waiting 15s for Hollywood to load..."
sleep 15

echo "Taking screenshot of Hollywood gameplay..."
spectacle -b -n -o "$SHOT" || true
if [ -f "$SHOT" ]; then
  magick "$SHOT" -crop 1920x1080+1920+0 +repage "${SHOT%.png}_right.png" || true
fi

echo "Recording 10 seconds of gameplay FPS..."
sleep 10

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
