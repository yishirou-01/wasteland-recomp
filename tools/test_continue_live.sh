#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/tools/out/livetest_r17a_continue.log"
SHOT_HOLLYWOOD="/mnt/Almacenamiento/juegos/THAW/tools/out/mindy_r17a_hollywood.png"

rm -f "$LOG" "$SHOT_HOLLYWOOD"
pkill -x thaw || true
sleep 1

echo "Launching THAW ReXGlue with native GPU plugin..."
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --log_file="$LOG" \
  --log_level=info &
GAME_PID=$!

echo "Waiting 8s for main menu..."
sleep 8

echo "Selecting Story Mode (Enter)..."
./scripts/uinput_keys enter
sleep 2

echo "Selecting Continue Story Mode (W + Enter)..."
./scripts/uinput_keys w_enter

echo "Waiting 15s for Hollywood world to load..."
sleep 15

# Dismiss any mission banners
./scripts/uinput_keys space || true
sleep 2

echo "Capturing Hollywood gameplay screenshot..."
spectacle -b -n -o "$SHOT_HOLLYWOOD" || true
if [ -f "$SHOT_HOLLYWOOD" ]; then
  magick "$SHOT_HOLLYWOOD" -crop 1920x1080+1920+0 +repage "${SHOT_HOLLYWOOD%.png}_right.png" 2>/dev/null || true
fi

echo "Stopping game..."
kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
