#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/phase2d_run.log"
rm -f "$LOG" /mnt/Almacenamiento/juegos/THAW/.diagnostics/d2_numeric_gate.json /mnt/Almacenamiento/juegos/THAW/.diagnostics/i2_i3_pass_analysis.log
pkill -x thaw || true
sleep 1

STAGE="${1:-2a}"
HP_ENABLE="${THAW_HP_ENABLE:-true}"
echo "Starting THAW with highpoly enable=${HP_ENABLE} stage=${STAGE}..."

./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --highpoly_enable="${HP_ENABLE}" \
  --highpoly_part=shirt \
  --highpoly_stage="${STAGE}" \
  --highpoly_log_draws=true \
  --log_file="$LOG" \
  --log_level="${THAW_LOG_LEVEL:-info}" \
  "${@:2}" &
GAME_PID=$!

cleanup() {
  if kill -0 $GAME_PID 2>/dev/null; then
    kill -TERM $GAME_PID 2>/dev/null || true
  fi
}
trap cleanup EXIT

echo "Waiting 8s for boot..."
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

# Dismiss any mission banners/dialogs
./scripts/uinput_keys space || true
sleep 2

echo "In gameplay! Exercising skater movement and tricks..."
for i in {1..8}; do
  ./scripts/uinput_keys w || true
  sleep 0.5
  ./scripts/uinput_keys space || true
  sleep 0.5
  ./scripts/uinput_keys a || true
  sleep 0.5
  ./scripts/uinput_keys d || true
  sleep 0.5
done

echo "Waiting for frame capture..."
sleep 5

echo "Stopping game..."
kill -TERM $GAME_PID || true
wait $GAME_PID 2>/dev/null || true
trap - EXIT

echo "Phase 2D test run finished."
