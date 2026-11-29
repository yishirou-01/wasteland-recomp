#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

mkdir -p .diagnostics

LOG_OFF="/mnt/Almacenamiento/juegos/THAW/.diagnostics/livetest_off.log"
LOG_ON="/mnt/Almacenamiento/juegos/THAW/.diagnostics/livetest_on.log"
SHOT_OFF="/mnt/Almacenamiento/juegos/THAW/.diagnostics/shot_2a_off.png"
SHOT_ON="/mnt/Almacenamiento/juegos/THAW/.diagnostics/shot_2a_on.png"
DIFF_IMG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/diff_2a_ab.png"

echo "================================================================================"
echo "STEP 2A: A/B TESTING (MALLA VANILLA: OFF vs ON)"
echo "================================================================================"

# Function to run game and capture
run_capture() {
  local mode="$1" # 0 or 1
  local log_file="$2"
  local shot_file="$3"

  rm -f "$log_file" "$shot_file"
  pkill -9 -x thaw 2>/dev/null || true
  sleep 1

  echo ">>> [Mode HIGHPOLY_ENABLE=$mode] Launching THAW..."
  HIGHPOLY_ENABLE="$mode" HIGHPOLY_PART="shirt" HIGHPOLY_STAGE="2a" \
  ./play_thaw_rexglue.sh \
    --gpu_plugin=native \
    --thaw_skip_intro=true \
    --thaw_fps_overlay=true \
    --log_file="$log_file" \
    --log_level=info &
  local pid=$!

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
  spectacle -b -n -o "$shot_file" || true

  # Crop right screen if dual monitor
  if [ -f "$shot_file" ]; then
    magick "$shot_file" -crop 1920x1080+1920+0 +repage "${shot_file%.png}_cropped.png" 2>/dev/null && mv -f "${shot_file%.png}_cropped.png" "$shot_file" || true
  fi

  echo "Terminating process $pid..."
  kill -TERM "$pid" 2>/dev/null || true
  wait "$pid" 2>/dev/null || true
  sleep 1
}

echo "=== RUN 1: VANILLA REFERENCE (HIGHPOLY_ENABLE=0) ==="
run_capture 0 "$LOG_OFF" "$SHOT_OFF"

echo "=== RUN 2: NEW PIPELINE VANILLA (HIGHPOLY_ENABLE=1) ==="
run_capture 1 "$LOG_ON" "$SHOT_ON"

echo "=== VERIFYING REPLACEMENT LOGS ==="
if [ -f .diagnostics/highpoly_live.log ]; then
  cat .diagnostics/highpoly_live.log | tail -n 20
fi

echo "=== COMPUTING PIXEL DIFFERENCE ==="
if [ -f "$SHOT_OFF" ] && [ -f "$SHOT_ON" ]; then
  # Compute absolute error count and PSNR
  diff_ae=$(magick compare -metric AE "$SHOT_OFF" "$SHOT_ON" "$DIFF_IMG" 2>&1 || true)
  echo "Absolute Error Count: $diff_ae"

  # Crop skater torso for visual inspection
  magick "$SHOT_OFF" -crop 600x600+660+240 +repage ".diagnostics/torso_2a_off.png" || true
  magick "$SHOT_ON"  -crop 600x600+660+240 +repage ".diagnostics/torso_2a_on.png" || true
  magick "$DIFF_IMG" -crop 600x600+660+240 +repage ".diagnostics/torso_2a_diff.png" || true
  echo "Torso crops generated in .diagnostics/"
else
  echo "ERROR: Missing screenshots!"
fi

echo "Done Step 2a A/B evaluation."
