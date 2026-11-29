#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

mkdir -p .diagnostics

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/phase2f_vanilla.log"
rm -f "$LOG" \
      /mnt/Almacenamiento/juegos/THAW/.diagnostics/g2_dip_vanilla.log \
      /mnt/Almacenamiento/juegos/THAW/.diagnostics/g3_table_vanilla.log

pkill -9 -x thaw 2>/dev/null || true
sleep 1

echo "================================================================================"
echo "PHASE 2F: VANILLA DIP & TABLE LOG (ENABLE=0)"
echo "================================================================================"

export HIGHPOLY_ENABLE=0
export HIGHPOLY_PART=shirt
export HIGHPOLY_STAGE=2a

./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --highpoly_enable=false \
  --highpoly_part=shirt \
  --highpoly_log_draws=true \
  --log_file="$LOG" \
  --log_level=info &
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

echo "In gameplay! Exercising skater movement..."
for i in {1..8}; do
  ./scripts/uinput_keys w || true
  sleep 0.3
  ./scripts/uinput_keys space || true
  sleep 0.3
  ./scripts/uinput_keys a || true
  sleep 0.3
  ./scripts/uinput_keys d || true
  sleep 0.3
done

echo "Waiting 5s..."
sleep 5

echo "Stopping game..."
kill -TERM $GAME_PID || true
wait $GAME_PID 2>/dev/null || true
trap - EXIT

# Save copy of g2 and g3 logs as vanilla
if [ -f .diagnostics/g2_dip_comparison.log ]; then
  mv -f .diagnostics/g2_dip_comparison.log .diagnostics/g2_dip_vanilla.log
fi
if [ -f .diagnostics/g3_table_entry.log ]; then
  mv -f .diagnostics/g3_table_entry.log .diagnostics/g3_table_vanilla.log
fi

echo "Phase 2F vanilla run finished."
