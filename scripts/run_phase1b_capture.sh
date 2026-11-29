#!/bin/bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="/mnt/Almacenamiento/juegos/THAW/.diagnostics/phase1b_run.log"
SHOT="/mnt/Almacenamiento/juegos/THAW/.diagnostics/gameplay_hollywood.png"

echo "=== PHASE 1B LIVE GAMEPLAY CAPTURE ==="
rm -f "$LOG" "$SHOT" \
      .diagnostics/t1_*.log .diagnostics/t2_*.log .diagnostics/t4_*.log .diagnostics/t5_*.log \
      .diagnostics/live_bone_matrices* .diagnostics/char_vs.bin .diagnostics/live_character_draws_frame2800.txt \
      .diagnostics/live_chunks_dump.jsonl .diagnostics/t_d_ring_buffer_edges.log

pkill -x thaw || true
sleep 1

echo "1. Launching THAW ReXGlue with native GPU plugin..."
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --log_file="$LOG" \
  --log_level=info &
GAME_PID=$!

echo "2. Waiting 8s for main menu..."
sleep 8

echo "3. Navigating menu: Story Mode (enter)..."
./scripts/uinput_keys enter
sleep 2

echo "4. Continuing save game: (w_enter)..."
./scripts/uinput_keys w_enter

echo "5. Waiting 16s for Hollywood world to load..."
sleep 16

echo "6. Dismissing banners and moving skater..."
./scripts/uinput_keys space || true
sleep 2
./scripts/uinput_keys skate || true
sleep 2
./scripts/uinput_keys skate || true
sleep 2

echo "7. Capturing active gameplay screenshot..."
spectacle -b -n -o "$SHOT" || true
if [ -f "$SHOT" ]; then
  magick "$SHOT" -crop 1920x1080+1920+0 +repage "${SHOT%.png}_right.png" 2>/dev/null || true
  echo "Screenshot saved to $SHOT"
fi

echo "8. Letting game run for active census and delta captures (10s)..."
./scripts/uinput_keys skate || true
sleep 5
./scripts/uinput_keys skate || true
sleep 5

echo "9. Gracefully stopping game..."
kill -TERM "$GAME_PID" || true
wait "$GAME_PID" 2>/dev/null || true
echo "=== CAPTURE RUN COMPLETE ==="
