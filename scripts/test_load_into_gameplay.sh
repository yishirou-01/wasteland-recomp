#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_into_gameplay.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_gameplay_ok.png"
rm -f "$LOG" "$SHOT"

./play_thaw_rexglue.sh \
  --gpu_plugin=xenos \
  --thaw_skip_intro=true \
  --log_file="$LOG" \
  --log_level=info &
GAME_PID=$!

sleep 8
./scripts/uinput_keys enter   # Main menu
sleep 2
./scripts/uinput_keys space   # Story Mode
sleep 3
./scripts/uinput_keys s       # Down to Load Game Progress
sleep 1
./scripts/uinput_keys space   # Enter Load
sleep 2
./scripts/uinput_keys s       # Down to Yes
sleep 1
./scripts/uinput_keys space   # Confirm Yes
sleep 3
./scripts/uinput_keys space   # Select first save slot
sleep 2
./scripts/uinput_keys space   # Confirm OK on "Load Successful"
sleep 2
./scripts/uinput_keys space   # Select "Continue Story Mode"
echo "Loading world..."
sleep 15

# Press space/enter to dismiss mission banner/dialog if any
./scripts/uinput_keys space || true
sleep 2

spectacle -b -n -o "$SHOT" || true

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Done."
