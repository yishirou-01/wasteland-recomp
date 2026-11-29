#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

mkdir -p /mnt/Almacenamiento/juegos/THAW/.diagnostics
DUMP="/mnt/Almacenamiento/juegos/THAW/.diagnostics/task_c_bone_dump.txt"
LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/task_c_run.log"
rm -f "$DUMP" "$LOG"
pkill -x thaw || true
sleep 1

echo "Starting game in background..."
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --highpoly_log_draws=true \
  --log_file="$LOG" \
  --log_level=info &
GAME_PID=$!

cleanup() {
  if kill -0 $GAME_PID 2>/dev/null; then
    kill $GAME_PID 2>/dev/null || true
  fi
}
trap cleanup EXIT

echo "Waiting for boot..."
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

echo "In gameplay! Waiting 15s for live gameplay chunk capture..."
sleep 15

echo "Done! Stopping game..."
kill $GAME_PID || true
wait $GAME_PID 2>/dev/null || true
trap - EXIT

if [ -f "$DUMP" ]; then
  echo "SUCCESS: $DUMP created ($(wc -l < "$DUMP") lines)"
else
  echo "WARNING: $DUMP was not created!"
fi
