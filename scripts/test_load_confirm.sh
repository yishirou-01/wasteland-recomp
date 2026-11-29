#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_confirm.log"
SHOT1="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_step1.png"
SHOT2="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_step2.png"
SHOT3="/mnt/Almacenamiento/juegos/THAW/.diagnostics/test_load_step3.png"

rm -f "$LOG" "$SHOT1" "$SHOT2" "$SHOT3"

./play_thaw_rexglue.sh \
  --gpu_plugin=xenos \
  --thaw_skip_intro=true \
  --log_file="$LOG" \
  --log_level=info &
GAME_PID=$!

sleep 8
./scripts/uinput_keys enter
sleep 2
./scripts/uinput_keys space
sleep 3
./scripts/uinput_keys s
sleep 1
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys s
sleep 1
./scripts/uinput_keys space
sleep 3

# Now on slot list:
spectacle -b -n -o "$SHOT1" || true

# Press Accept on first slot:
./scripts/uinput_keys space
sleep 2
spectacle -b -n -o "$SHOT2" || true

# If there's a prompt (e.g. Yes/No), down to Yes or accept:
./scripts/uinput_keys space
sleep 8
spectacle -b -n -o "$SHOT3" || true

kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Finished."
