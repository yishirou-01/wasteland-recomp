#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_gameplay.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_gameplay.png"

rm -f "$LOG" "$SHOT"

echo "Starting game in background..."
./play_thaw_rexglue.sh --gpu_plugin=xenos --thaw_skip_intro=true --log_file="$LOG" --log_level=info &
GAME_PID=$!

echo "Waiting 8s for main menu..."
sleep 8

echo "Selecting Story Mode (Enter)..."
./scripts/uinput_keys enter

echo "Waiting 3s on Story Mode submenu..."
sleep 3

echo "Selecting Continue Story Mode (Enter)..."
./scripts/uinput_keys enter

echo "Waiting 12s for game to load..."
sleep 12

echo "Taking screenshot..."
spectacle -b -n -o "$SHOT" || true

echo "Closing game PID $GAME_PID..."
kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
