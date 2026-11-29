#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_skaters.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_skaters.png"
rm -f "$LOG" "$SHOT"

echo "Starting game in background with Xenos (reference)..."
./play_thaw_rexglue.sh --gpu_plugin=xenos --thaw_skip_intro=true --log_file="$LOG" --log_level=info &
GAME_PID=$!

sleep 8
echo "Step 1: Enter (Title -> Main Menu)..."
./scripts/uinput_keys enter
sleep 2

echo "Step 2: Space (Main Menu -> Story Mode)..."
./scripts/uinput_keys space
sleep 3

echo "Step 3: Space (Story Options -> Start New Story Mode)..."
./scripts/uinput_keys space
sleep 3

echo "Step 4: Space (Difficulty Normal -> Begin Game)..."
./scripts/uinput_keys space
sleep 4

echo "Step 5: Skip comic intro (Space)..."
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys enter
sleep 6

echo "Taking screenshot..."
spectacle -b -n -o "$SHOT" || true

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
