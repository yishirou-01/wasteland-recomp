#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

mkdir -p .diagnostics

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/phase2f_poison.log"
rm -f "$LOG" \
      /mnt/Almacenamiento/juegos/THAW/.diagnostics/g2_dip_comparison.log \
      /mnt/Almacenamiento/juegos/THAW/.diagnostics/g3_table_entry.log \
      /mnt/Almacenamiento/juegos/THAW/.diagnostics/shot_poison_*.png

pkill -9 -x thaw 2>/dev/null || true
sleep 1

STAGE="${1:-2a}"
echo "================================================================================"
echo "PHASE 2F: POISON TEST (STAGE=${STAGE}, POISON_SLOT=1)"
echo "================================================================================"

export HIGHPOLY_ENABLE=1
export HIGHPOLY_PART=shirt
export HIGHPOLY_STAGE="${STAGE}"
export HIGHPOLY_POISON_SLOT=1

./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --highpoly_enable=true \
  --highpoly_part=shirt \
  --highpoly_stage="${STAGE}" \
  --highpoly_poison_slot=true \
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

echo "In gameplay! Exercising skater movement and capturing frames..."
for i in {1..10}; do
  ./scripts/uinput_keys w || true
  sleep 0.3
  ./scripts/uinput_keys space || true
  sleep 0.3
  spectacle -b -n -o ".diagnostics/shot_poison_${i}.png" 2>/dev/null || true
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

# Crop screenshots if dual monitor
for f in .diagnostics/shot_poison_*.png; do
  if [ -f "$f" ]; then
    magick "$f" -crop 1920x1080+1920+0 +repage "${f%.png}_cropped.png" 2>/dev/null && mv -f "${f%.png}_cropped.png" "$f" || true
  fi
done

echo "Phase 2F poison run finished."
