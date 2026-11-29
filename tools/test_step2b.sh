#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

mkdir -p .diagnostics

LOG_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/livetest_2b_4x.log"
SHOT_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/shot_2b_4x.png"
TORSO_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/torso_2b_4x.png"

echo "================================================================================"
echo "STEP 2B: TESTING SUBDIVIDED MESH (4X) REPLACEMENT"
echo "================================================================================"

rm -f "$LOG_FILE" "$SHOT_FILE" "$TORSO_FILE" .diagnostics/highpoly_live.log
pkill -9 -x thaw 2>/dev/null || true
sleep 1

echo ">>> Launching THAW with HIGHPOLY_ENABLE=1 HIGHPOLY_PART=shirt HIGHPOLY_STAGE=2b HIGHPOLY_SUBDIV=4x..."
HIGHPOLY_ENABLE=1 HIGHPOLY_PART="shirt" HIGHPOLY_STAGE="2b" HIGHPOLY_SUBDIV="4x" \
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --log_file="$LOG_FILE" \
  --log_level=info &
PID=$!

echo "Waiting 8s for main menu..."
sleep 8

echo "Navigating to Story Mode..."
./scripts/uinput_keys enter
sleep 2

echo "Loading Story Mode save..."
./scripts/uinput_keys w_enter

echo "Waiting 15s for Hollywood to load and stabilize..."
sleep 15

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

echo "Done Step 2b test."
