#!/bin/bash
# Menu-only FPS probe: start the game, sit at the title/menu, report FPS.
# Usage: probe_menu.sh <tag> [extra game args...]
set -uo pipefail
cd "$(dirname "$0")/.."
TAG="${1:?tag required}"
shift || true
LOG="$PWD/.diagnostics/menu_${TAG}.log"
rm -f "$LOG"
./play_thaw_rexglue.sh --thaw_skip_intro=true --thaw_fps_overlay=true --thaw_fps_log=true \
  --log_file="$LOG" --log_level=info "$@" &
GAME_PID=$!
sleep 12
./scripts/uinput_keys enter >/dev/null 2>&1
sleep 16
kill -TERM "$GAME_PID" 2>/dev/null || true
wait "$GAME_PID" 2>/dev/null || true
echo "=== $TAG ==="
grep "THAW-FPS" "$LOG" | tail -8
