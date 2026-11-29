#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

PLUGIN="${1:-native}"
LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/profile_${PLUGIN}.log"
PERF_DATA="/mnt/Almacenamiento/juegos/THAW/.diagnostics/profile_${PLUGIN}.perf.data"
rm -f "$LOG" "$PERF_DATA"

echo "Starting game with plugin=${PLUGIN} for profiling..."
./play_thaw_rexglue.sh \
  --gpu_plugin="${PLUGIN}" \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --thaw_fps_log=true \
  --log_file="$LOG" \
  --log_level=info &
GAME_PID=$!

sleep 8
./scripts/uinput_keys enter
sleep 2
./scripts/uinput_keys space
sleep 3
./scripts/uinput_keys space
sleep 3
./scripts/uinput_keys space
sleep 4
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys enter
sleep 22
./scripts/uinput_keys space
sleep 3
for i in $(seq 1 8); do
  ./scripts/uinput_keys space
  sleep 1.5
done
for i in $(seq 1 4); do
  ./scripts/uinput_keys enter
  sleep 1.5
done
sleep 3

echo "Starting perf recording for 5 seconds on PID $GAME_PID..."
perf record -F 200 -p "$GAME_PID" -g -o "$PERF_DATA" -- sleep 5

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done profiling."
