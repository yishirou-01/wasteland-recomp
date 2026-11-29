#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

STEP="${1:-B0}"
STAGE="${2:-2c}"
DURATION="${3:-180}" # 3 minutes of gameplay (180s)

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/bisection_${STEP}.log"
JSONL="/mnt/Almacenamiento/juegos/THAW/.diagnostics/black_frames.jsonl"
rm -f "$LOG"

# Terminate any lingering instances
pkill -x thaw || true
sleep 1

# Base configuration
ARGS=(
  --gpu_plugin=native
  --thaw_skip_intro=true
  --black_frame_detector=true
  --black_frame_threshold=0.02
  --log_file="$LOG"
)

case "$STEP" in
  B0)
    # B0: highpoly_enable=false, minimal logging (warn, log_draws=false)
    ARGS+=(
      --highpoly_enable=false
      --highpoly_log_draws=false
      --log_level=warn
    )
    export HIGHPOLY_ENABLE=0
    ;;
  B1)
    # B1: highpoly_enable=false, verbose logging identical to flicker session
    ARGS+=(
      --highpoly_enable=false
      --highpoly_log_draws=true
      --log_level=info
    )
    export HIGHPOLY_ENABLE=0
    ;;
  B2)
    # B2: enable=true, minimal logging
    ARGS+=(
      --highpoly_enable=true
      --highpoly_part=shirt
      --highpoly_stage="${STAGE}"
      --highpoly_log_draws=false
      --highpoly_color_only=false
      --highpoly_reuse_passes=true
      --highpoly_slots=4
      --highpoly_arena_range=system
      --highpoly_redirect_table=true
      --log_level=warn
    )
    export HIGHPOLY_ENABLE=1
    export HIGHPOLY_PART=shirt
    export HIGHPOLY_STAGE="${STAGE}"
    export HIGHPOLY_COLOR_ONLY=0
    export HIGHPOLY_REUSE_PASSES=1
    export HIGHPOLY_SLOTS=4
    export HIGHPOLY_ARENA_RANGE=system
    export HIGHPOLY_REDIRECT_TABLE=1
    ;;
  B3)
    # B3: enable=true, color pass only, shadow 100% vanilla
    ARGS+=(
      --highpoly_enable=true
      --highpoly_part=shirt
      --highpoly_stage="${STAGE}"
      --highpoly_log_draws=false
      --highpoly_color_only=true
      --highpoly_reuse_passes=true
      --highpoly_slots=4
      --highpoly_arena_range=system
      --highpoly_redirect_table=true
      --log_level=warn
    )
    export HIGHPOLY_ENABLE=1
    export HIGHPOLY_PART=shirt
    export HIGHPOLY_STAGE="${STAGE}"
    export HIGHPOLY_COLOR_ONLY=1
    export HIGHPOLY_REUSE_PASSES=1
    export HIGHPOLY_SLOTS=4
    export HIGHPOLY_ARENA_RANGE=system
    export HIGHPOLY_REDIRECT_TABLE=1
    ;;
  B4)
    # B4: enable=true, both passes, no reuse (re-skin each draw)
    ARGS+=(
      --highpoly_enable=true
      --highpoly_part=shirt
      --highpoly_stage="${STAGE}"
      --highpoly_log_draws=false
      --highpoly_color_only=false
      --highpoly_reuse_passes=false
      --highpoly_slots=4
      --highpoly_arena_range=system
      --highpoly_redirect_table=true
      --log_level=warn
    )
    export HIGHPOLY_ENABLE=1
    export HIGHPOLY_PART=shirt
    export HIGHPOLY_STAGE="${STAGE}"
    export HIGHPOLY_COLOR_ONLY=0
    export HIGHPOLY_REUSE_PASSES=0
    export HIGHPOLY_SLOTS=4
    export HIGHPOLY_ARENA_RANGE=system
    export HIGHPOLY_REDIRECT_TABLE=1
    ;;
  B5)
    # B5: enable=true, 16 slots ring
    ARGS+=(
      --highpoly_enable=true
      --highpoly_part=shirt
      --highpoly_stage="${STAGE}"
      --highpoly_log_draws=false
      --highpoly_color_only=false
      --highpoly_reuse_passes=true
      --highpoly_slots=16
      --highpoly_arena_range=system
      --highpoly_redirect_table=true
      --log_level=warn
    )
    export HIGHPOLY_ENABLE=1
    export HIGHPOLY_PART=shirt
    export HIGHPOLY_STAGE="${STAGE}"
    export HIGHPOLY_COLOR_ONLY=0
    export HIGHPOLY_REUSE_PASSES=1
    export HIGHPOLY_SLOTS=16
    export HIGHPOLY_ARENA_RANGE=system
    export HIGHPOLY_REDIRECT_TABLE=1
    ;;
  B6)
    # B6: enable=true, arena in 0xB1xxxxxx physical range
    ARGS+=(
      --highpoly_enable=true
      --highpoly_part=shirt
      --highpoly_stage="${STAGE}"
      --highpoly_log_draws=false
      --highpoly_color_only=false
      --highpoly_reuse_passes=true
      --highpoly_slots=4
      --highpoly_arena_range=vanilla
      --highpoly_redirect_table=true
      --log_level=warn
    )
    export HIGHPOLY_ENABLE=1
    export HIGHPOLY_PART=shirt
    export HIGHPOLY_STAGE="${STAGE}"
    export HIGHPOLY_COLOR_ONLY=0
    export HIGHPOLY_REUSE_PASSES=1
    export HIGHPOLY_SLOTS=4
    export HIGHPOLY_ARENA_RANGE=vanilla
    export HIGHPOLY_REDIRECT_TABLE=1
    ;;
  B7)
    # B7: enable=true, in-place table without redirection
    ARGS+=(
      --highpoly_enable=true
      --highpoly_part=shirt
      --highpoly_stage="${STAGE}"
      --highpoly_log_draws=false
      --highpoly_color_only=false
      --highpoly_reuse_passes=true
      --highpoly_slots=4
      --highpoly_arena_range=system
      --highpoly_redirect_table=false
      --log_level=warn
    )
    export HIGHPOLY_ENABLE=1
    export HIGHPOLY_PART=shirt
    export HIGHPOLY_STAGE="${STAGE}"
    export HIGHPOLY_COLOR_ONLY=0
    export HIGHPOLY_REUSE_PASSES=1
    export HIGHPOLY_SLOTS=4
    export HIGHPOLY_ARENA_RANGE=system
    export HIGHPOLY_REDIRECT_TABLE=0
    ;;
  *)
    echo "Unknown step $STEP"
    exit 1
    ;;
esac

echo "=========================================================="
echo "Starting Bisection Run: Step ${STEP} (stage=${STAGE}, duration=${DURATION}s)"
echo "Args: ${ARGS[*]}"
echo "=========================================================="

# Track JSONL line offset before run
PREV_JSONL_LINES=0
if [ -f "$JSONL" ]; then
  PREV_JSONL_LINES=$(wc -l < "$JSONL")
fi

./play_thaw_rexglue.sh "${ARGS[@]}" &
GAME_PID=$!

cleanup() {
  if kill -0 $GAME_PID 2>/dev/null; then
    kill -TERM $GAME_PID 2>/dev/null || true
  fi
}
trap cleanup EXIT

echo "Waiting 8s for boot..."
sleep 8

echo "Navigating menus to load Hollywood save..."
./scripts/uinput_keys enter || true
sleep 2
./scripts/uinput_keys space || true
sleep 3
./scripts/uinput_keys s || true
sleep 1
./scripts/uinput_keys space || true
sleep 2
./scripts/uinput_keys s || true
sleep 1
./scripts/uinput_keys space || true
sleep 3
./scripts/uinput_keys space || true
sleep 2
./scripts/uinput_keys space || true

echo "Waiting 15s for Hollywood to load..."
sleep 15
./scripts/uinput_keys space || true
sleep 2

echo "In gameplay! Running for ${DURATION}s with active skater input..."
START_TIME=$(date +%s)
END_TIME=$((START_TIME + DURATION))

KEYS=(w a s d space)
KEY_IDX=0

while [ $(date +%s) -lt $END_TIME ]; do
  K="${KEYS[$KEY_IDX]}"
  ./scripts/uinput_keys "$K" 2>/dev/null || true
  KEY_IDX=$(( (KEY_IDX + 1) % ${#KEYS[@]} ))
  sleep 0.4
done

ACTUAL_DURATION=$(( $(date +%s) - START_TIME ))
echo "Gameplay period completed: ${ACTUAL_DURATION}s."

echo "Stopping game..."
kill -TERM $GAME_PID || true
wait $GAME_PID 2>/dev/null || true
trap - EXIT

# Count new black frames from JSONL
NEW_JSONL_LINES=0
if [ -f "$JSONL" ]; then
  CURR_LINES=$(wc -l < "$JSONL")
  NEW_JSONL_LINES=$(( CURR_LINES - PREV_JSONL_LINES ))
fi

BLACK_COUNT=$(grep -c "\[BLACK-FRAME\] Frame" "$LOG" 2>/dev/null || true)
if [ "$NEW_JSONL_LINES" -gt "$BLACK_COUNT" ]; then
  BLACK_COUNT="$NEW_JSONL_LINES"
fi

RATE_PER_MIN="0.00"
if [ "$ACTUAL_DURATION" -gt 0 ]; then
  RATE_PER_MIN=$(awk -v cnt="$BLACK_COUNT" -v dur="$ACTUAL_DURATION" 'BEGIN { printf "%.2f", (cnt * 60.0) / dur }')
fi

echo "=========================================================="
echo "RESULT FOR STEP ${STEP}:"
echo "  Duration: ${ACTUAL_DURATION}s"
echo "  Black Frames Detected: ${BLACK_COUNT}"
echo "  Rate: ${RATE_PER_MIN} black_frames/min"
echo "=========================================================="

echo "{\"step\":\"${STEP}\",\"duration_s\":${ACTUAL_DURATION},\"black_frames\":${BLACK_COUNT},\"rate_per_min\":${RATE_PER_MIN}}" >> .diagnostics/bisection_results.jsonl
