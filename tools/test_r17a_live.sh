#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/tools/out/livetest_r17a.log"
STDOUT_LOG="/mnt/Almacenamiento/juegos/THAW/tools/out/livetest_r17a_stdout.log"
SHOT_GAMEPLAY="/mnt/Almacenamiento/juegos/THAW/tools/out/mindy_r17a_gameplay.png"
SHOT_DIALOGUE="/mnt/Almacenamiento/juegos/THAW/tools/out/mindy_r17a_dialogue.png"

rm -f "$LOG" "$STDOUT_LOG" "$SHOT_GAMEPLAY" "$SHOT_DIALOGUE"

pkill -x thaw || true
sleep 1

echo "Starting THAW ReXGlue with native GPU plugin..."
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --log_file="$LOG" \
  --log_level=info > "$STDOUT_LOG" 2>&1 &
GAME_PID=$!

echo "Game PID: $GAME_PID. Waiting 8s for title screen / main menu..."
sleep 8

echo "Navigating menus: Title -> Main Menu -> Story Mode -> Load Game..."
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

echo "Selecting save slot & confirming load..."
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys space
sleep 2
./scripts/uinput_keys space

echo "Waiting 15s for Hollywood world to stream and load..."
sleep 15

# Dismiss any popup/banner
./scripts/uinput_keys space || true
sleep 2

echo "Capturing Mindy gameplay screenshot..."
spectacle -b -n -o "$SHOT_GAMEPLAY" || true

# If dual monitor, crop right monitor
if [ -f "$SHOT_GAMEPLAY" ]; then
  magick "$SHOT_GAMEPLAY" -crop 1920x1080+1920+0 +repage "${SHOT_GAMEPLAY%.png}_right.png" 2>/dev/null || true
fi

echo "Moving towards Mindy and interacting (E / Space / Talk)..."
# In THAW, talk to NPC is usually Space or Enter or E
for i in $(seq 1 3); do
  ./scripts/uinput_keys w
  sleep 1
done
./scripts/uinput_keys space || true
sleep 2
./scripts/uinput_keys enter || true
sleep 3

echo "Capturing Mindy dialogue screenshot..."
spectacle -b -n -o "$SHOT_DIALOGUE" || true
if [ -f "$SHOT_DIALOGUE" ]; then
  magick "$SHOT_DIALOGUE" -crop 1920x1080+1920+0 +repage "${SHOT_DIALOGUE%.png}_right.png" 2>/dev/null || true
fi

echo "Stopping game..."
kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "Live test completed successfully."
