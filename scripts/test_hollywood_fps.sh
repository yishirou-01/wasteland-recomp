#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

PLUGIN="${1:-native}"
LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/hollywood_${PLUGIN}.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/hollywood_${PLUGIN}.png"
rm -f "$LOG" "$SHOT" "${SHOT%.png}_right.png"

echo "Starting game with plugin=${PLUGIN} at 2x..."
./play_thaw_rexglue.sh \
  --gpu_plugin="${PLUGIN}" \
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

echo "Waiting 22s for skater select..."
sleep 22

echo "Step 6: Confirm skater selection with Space..."
./scripts/uinput_keys space
sleep 3

echo "Step 7: Advance Mindy dialogue into free skating..."
for i in $(seq 1 8); do
  ./scripts/uinput_keys space
  sleep 1.5
done
for i in $(seq 1 4); do
  ./scripts/uinput_keys enter
  sleep 1.5
done
sleep 4

echo "Taking screenshot of Hollywood gameplay..."
spectacle -b -n -o "$SHOT" || true
if [ -f "$SHOT" ]; then
  magick "$SHOT" -crop 1920x1080+1920+0 +repage "${SHOT%.png}_right.png" || true
fi

echo "Logging 6 seconds in Hollywood..."
sleep 6

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done for plugin ${PLUGIN}."
