#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

mkdir -p .diagnostics

LOG_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/livetest_2c_authored.log"
SHOT_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/shot_2c_authored.png"
TORSO_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/torso_2c_authored.png"

echo "================================================================================"
echo "STEP 2C: TESTING AUTHORED GLB HIGH-DENSITY MESH INJECTION"
echo "================================================================================"

rm -f "$LOG_FILE" "$SHOT_FILE" "$TORSO_FILE" .diagnostics/highpoly_live.log
pkill -9 -x thaw 2>/dev/null || true
sleep 1

echo ">>> Launching THAW with HIGHPOLY_ENABLE=1 HIGHPOLY_PART=shirt HIGHPOLY_STAGE=2c..."
HIGHPOLY_ENABLE=1 HIGHPOLY_PART="shirt" HIGHPOLY_STAGE="2c" \
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --log_file="$LOG_FILE" \
  --log_level=info &
PID=$!

echo "Waiting 8s for title screen..."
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

echo "Waiting 15s for Hollywood to load and stabilize..."
sleep 15

echo "Exercising skater movement and jumping..."
./scripts/uinput_keys space 2>/dev/null || true
sleep 1
./scripts/uinput_keys w 2>/dev/null || true
sleep 1
./scripts/uinput_keys space 2>/dev/null || true
sleep 2

echo "Capturing screenshot..."
spectacle -b -n -o "$SHOT_FILE" || true

# Crop right screen if dual monitor
if [ -f "$SHOT_FILE" ]; then
  magick "$SHOT_FILE" -crop 1920x1080+1920+0 +repage "${SHOT_FILE%.png}_cropped.png" 2>/dev/null && mv -f "${SHOT_FILE%.png}_cropped.png" "$SHOT_FILE" || true
  # Crop torso
  magick "$SHOT_FILE" -crop 600x600+660+240 +repage "$TORSO_FILE" || true
  echo "Torso crop generated at $TORSO_FILE"
fi

echo "Terminating process $PID..."
kill -TERM "$PID" 2>/dev/null || true
wait "$PID" 2>/dev/null || true
sleep 1

echo "=== VERIFYING REPLACEMENT LOGS ==="
if [ -f .diagnostics/highpoly_live.log ]; then
  cat .diagnostics/highpoly_live.log | tail -n 20
else
  echo "WARNING: highpoly_live.log not found!"
fi

echo "Done Step 2c test."
