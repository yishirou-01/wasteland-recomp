#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

mkdir -p .diagnostics

LOG_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/livetest_stability_10min.log"
SHOT_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/shot_stability_10min.png"

echo "================================================================================"
echo "STEP 2C: 10-MINUTE GAMEPLAY STABILITY TEST (HIGHPOLY_STAGE=2c)"
echo "================================================================================"

rm -f "$LOG_FILE" "$SHOT_FILE"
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

echo "Navigating menus to load Hollywood Story Mode save..."
./scripts/uinput_keys enter
sleep 2
./scripts/uinput_keys space
sleep 3
./scripts/uinput_keys s
sleep 1
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys s
sleep 1
./scripts/uinput_keys space
sleep 3
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys space

echo "Waiting 15s for Hollywood to load and stabilize..."
sleep 15

echo "Starting 10-minute active gameplay loop (600 seconds)..."
START_TIME=$(date +%s)
END_TIME=$((START_TIME + 600))
ITER=0

while [ $(date +%s) -lt $END_TIME ]; do
  if ! kill -0 "$PID" 2>/dev/null; then
    echo "ERROR: THAW process died prematurely at iteration $ITER!"
    exit 1
  fi

  ITER=$((ITER + 1))
  # Alternating inputs: forward, ollie, turn left, turn right
  case $((ITER % 4)) in
    0) ./scripts/uinput_keys w 2>/dev/null || true ;;
    1) ./scripts/uinput_keys space 2>/dev/null || true ;;
    2) ./scripts/uinput_keys a 2>/dev/null || true ;;
    3) ./scripts/uinput_keys d 2>/dev/null || true ;;
  esac

  ELAPSED=$(( $(date +%s) - START_TIME ))
  if [ $((ITER % 10)) -eq 0 ]; then
    echo "  [Stability Progress] Elapsed: ${ELAPSED}s / 600s | THAW PID $PID alive | Iteration $ITER"
  fi

  sleep 2
done

echo "10 minutes of active gameplay completed successfully! Capturing final verification screenshot..."
spectacle -b -n -o "$SHOT_FILE" || true
if [ -f "$SHOT_FILE" ]; then
  magick "$SHOT_FILE" -crop 1920x1080+1920+0 +repage "${SHOT_FILE%.png}_cropped.png" 2>/dev/null && mv -f "${SHOT_FILE%.png}_cropped.png" "$SHOT_FILE" || true
fi

echo "Gracefully terminating process $PID..."
kill -TERM "$PID" 2>/dev/null || true
wait "$PID" 2>/dev/null || true
sleep 1

echo "=== FINAL STABILITY VERIFICATION ==="
echo "Total duration: $(( $(date +%s) - START_TIME )) seconds."
if [ -f .diagnostics/highpoly_live.log ]; then
  echo "Highpoly Live Replacements (last 10 entries):"
  tail -n 10 .diagnostics/highpoly_live.log
fi

echo "Done 10-minute stability evaluation."
