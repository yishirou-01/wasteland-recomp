#!/bin/bash
# Load the most recent save and measure gameplay FPS.
# Usage: bench_load_play.sh <tag> [extra game args...]
set -uo pipefail
cd "$(dirname "$0")/.."

TAG="${1:?tag required}"
shift || true
LOG="$PWD/.diagnostics/bench_${TAG}.log"
SHOT="$PWD/.diagnostics/bench_${TAG}.png"
rm -f "$LOG" "$SHOT"

./play_thaw_rexglue.sh \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --thaw_fps_log=true \
  --log_file="$LOG" \
  --log_level=info \
  "$@" &
GAME_PID=$!

sleep 9
./scripts/uinput_keys enter   # title -> main menu
sleep 2
./scripts/uinput_keys space   # main menu -> story mode
sleep 3
./scripts/uinput_keys s       # down to Load Game Progress
sleep 1
./scripts/uinput_keys space   # enter load
sleep 2
./scripts/uinput_keys s       # down to Yes
sleep 1
./scripts/uinput_keys space   # confirm yes
sleep 3
./scripts/uinput_keys space   # select first save slot
sleep 2
./scripts/uinput_keys space   # confirm load

echo "loading (20s)..."
sleep 20
echo "menu/mission banner 6s..."
sleep 6
SHOT1="${SHOT%.png}_a.png"
spectacle -b -n -o "$SHOT1" 2>/dev/null || true
echo "free skate 14s..."
./scripts/uinput_keys space >/dev/null 2>&1
sleep 2
./scripts/uinput_keys enter >/dev/null 2>&1
sleep 2
./scripts/uinput_keys skate >/dev/null 2>&1
sleep 10
SHOT2="${SHOT%.png}_b.png"
spectacle -b -n -o "$SHOT2" 2>/dev/null || true

kill -TERM "$GAME_PID" 2>/dev/null || true
wait "$GAME_PID" 2>/dev/null || true
echo "=== FPS tail ==="
grep "THAW-FPS" "$LOG" | tail -20
