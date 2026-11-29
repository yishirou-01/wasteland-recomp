#!/bin/bash
# Measure the comic-book intro cutscene: start a new game and let the intro play
# (no skipping) while sampling the FPS log.
set -uo pipefail
cd /mnt/Almacenamiento/juegos/THAW
PLUGIN="${1:-native}"
TAG="${2:-$PLUGIN}"
LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/cutscene_${TAG}.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/cutscene_${TAG}.png"
rm -f "$LOG" "$SHOT"
./play_thaw_rexglue.sh \
  --gpu_plugin="${PLUGIN}" \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --thaw_fps_log=true \
  --log_file="$LOG" --log_level=info &
GAME_PID=$!
sleep 8
./scripts/uinput_keys enter >/dev/null 2>&1; sleep 2
./scripts/uinput_keys space >/dev/null 2>&1; sleep 3
./scripts/uinput_keys space >/dev/null 2>&1; sleep 3
./scripts/uinput_keys space >/dev/null 2>&1; sleep 4
# The comic intro starts here; sample it. Two spare Enters advance the pages.
for i in $(seq 1 5); do
  sleep 6
  ./scripts/uinput_keys enter >/dev/null 2>&1
done
spectacle -b -n -o "$SHOT" >/dev/null 2>&1 || true
sleep 2
kill -TERM "$GAME_PID" 2>/dev/null || true
wait "$GAME_PID" 2>/dev/null || true
echo "=== cutscene ($TAG) ==="
grep "THAW-FPS" "$LOG" | sed -n '1,20p'
