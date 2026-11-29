#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_new_game.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_new_game.png"
rm -f "$LOG" "$SHOT"

echo "Starting game in background with Xenos (reference)..."
./play_thaw_rexglue.sh --gpu_plugin=xenos --thaw_skip_intro=true --log_file="$LOG" --log_level=info &
GAME_PID=$!

sleep 8
echo "Enter (Story Mode)..."
./scripts/uinput_keys enter
sleep 2

echo "Enter (Start New Story Mode)..."
./scripts/uinput_keys enter
sleep 2

echo "Enter (Difficulty Easy)..."
./scripts/uinput_keys enter

sleep 12
echo "Taking screenshot..."
spectacle -b -n -o "$SHOT" || true

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
