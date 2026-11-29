#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_slots.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_slots.png"
rm -f "$LOG" "$SHOT"

echo "Starting game in background..."
./play_thaw_rexglue.sh --gpu_plugin=xenos --thaw_skip_intro=true --log_file="$LOG" --log_level=info &
GAME_PID=$!

sleep 8
echo "Enter (Story Mode)..."
./scripts/uinput_keys enter
sleep 2

echo "Down (select Load Game Progress)..."
./scripts/uinput_keys down_enter

sleep 4
echo "Taking screenshot..."
spectacle -b -n -o "$SHOT" || true

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
