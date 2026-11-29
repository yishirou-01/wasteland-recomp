#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

STEP="${1:-A1_vanilla}"
STAGE="${2:-2a}"
NUM_CAPTURES="${3:-35}"

mkdir -p .diagnostics

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/${STEP}.log"
rm -f "$LOG" \
      /mnt/Almacenamiento/juegos/THAW/.diagnostics/shot_${STEP}_*.png \
      /mnt/Almacenamiento/juegos/THAW/.diagnostics/${STEP}_summary.json

pkill -9 -x thaw 2>/dev/null || true
sleep 1

ARGS=(
  --gpu_plugin=native
  --thaw_skip_intro=true
  --highpoly_part=shirt
  --highpoly_stage="${STAGE}"
  --highpoly_log_draws=true
  --log_file="$LOG"
  --log_level=info
)

case "$STEP" in
  A1_vanilla)
    ARGS+=(
      --highpoly_enable=false
    )
    export HIGHPOLY_ENABLE=0
    ;;
  A2_mask000)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_submesh_mask=0
      --highpoly_poison_slot=false
    )
    export HIGHPOLY_ENABLE=1
    ;;
  A2_mask001)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_submesh_mask=1
      --highpoly_poison_slot=false
    )
    export HIGHPOLY_ENABLE=1
    ;;
  A2_mask010)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_submesh_mask=2
      --highpoly_poison_slot=false
    )
    export HIGHPOLY_ENABLE=1
    ;;
  A2_mask100)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_submesh_mask=4
      --highpoly_poison_slot=false
    )
    export HIGHPOLY_ENABLE=1
    ;;
  A2_mask111)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_submesh_mask=7
      --highpoly_poison_slot=false
    )
    export HIGHPOLY_ENABLE=1
    ;;
  A3_proj_off)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_submesh_mask=7
      --thaw_projected_triangles=false
      --highpoly_poison_slot=false
    )
    export HIGHPOLY_ENABLE=1
    ;;
  A3_proj_on)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_submesh_mask=7
      --thaw_projected_triangles=true
      --highpoly_poison_slot=false
    )
    export HIGHPOLY_ENABLE=1
    ;;
  *)
    echo "Unknown step: $STEP"
    exit 1
    ;;
esac

echo "================================================================================"
echo "PHASE 2G TEST: ${STEP} (Stage ${STAGE}, captures=${NUM_CAPTURES})"
echo "Args: ${ARGS[*]}"
echo "================================================================================"

./play_thaw_rexglue.sh "${ARGS[@]}" &
GAME_PID=$!

cleanup() {
  pkill -TERM -x thaw 2>/dev/null || true
  if kill -0 $GAME_PID 2>/dev/null; then
    kill -TERM $GAME_PID 2>/dev/null || true
  fi
}
trap cleanup EXIT

echo "Waiting 8s for boot..."
sleep 8

echo "Step 1: Enter (Title -> Main Menu)..."
./scripts/uinput_keys enter || true
sleep 2

echo "Step 2: Space (Main Menu -> Story Mode)..."
./scripts/uinput_keys space || true
sleep 3

echo "Step 3: Down to Load Game Progress..."
./scripts/uinput_keys s || true
sleep 1

echo "Step 4: Space (Enter Load Game Progress)..."
./scripts/uinput_keys space || true
sleep 2

echo "Step 5: S (Down to Yes)..."
./scripts/uinput_keys s || true
sleep 1

echo "Step 6: Space (Confirm Yes)..."
./scripts/uinput_keys space || true
sleep 3

echo "Step 7: Space (Select first save slot)..."
./scripts/uinput_keys space || true
sleep 2

echo "Step 8: Space (Confirm load)..."
./scripts/uinput_keys space || true

echo "Waiting 15s for Hollywood to load..."
sleep 15

# Dismiss any mission banners/dialogs
./scripts/uinput_keys space || true
sleep 2

echo "In gameplay! Exercising skater movement and capturing ${NUM_CAPTURES} consecutive frames..."
KEYS=(w space a s d space)
for i in $(seq 1 $NUM_CAPTURES); do
  K="${KEYS[$(( (i - 1) % ${#KEYS[@]} ))]}"
  ./scripts/uinput_keys "$K" 2>/dev/null || true
  sleep 0.15
  spectacle -b -n -o ".diagnostics/shot_${STEP}_${i}.png" 2>/dev/null || true
  sleep 0.15
done

echo "Waiting 2s..."
sleep 2

echo "Stopping game..."
pkill -TERM -x thaw 2>/dev/null || true
kill -TERM $GAME_PID 2>/dev/null || true
wait $GAME_PID 2>/dev/null || true
sleep 1
trap - EXIT

# Crop screenshots if dual monitor (1920x1080+1920+0)
for f in .diagnostics/shot_${STEP}_*.png; do
  if [ -f "$f" ]; then
    magick "$f" -crop 1920x1080+1920+0 +repage "${f%.png}_cropped.png" 2>/dev/null && mv -f "${f%.png}_cropped.png" "$f" || true
  fi
done

echo "Evaluating artifact detection..."
python3 tools/detect_geometry_artifact.py \
  ".diagnostics/shot_${STEP}_*.png" \
  ".diagnostics/${STEP}_summary.json"

echo "Phase 2G test ${STEP} finished."
