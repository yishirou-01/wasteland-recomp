#!/bin/bash
# Drive the skater around Hollywood for a while with the native renderer and
# collect the pass accounting, so passes that only appear in other zones (night,
# reflections, thicker geometry) are caught instead of degrading silently.
set -uo pipefail
cd /mnt/Almacenamiento/juegos/THAW

LOG="$PWD/.diagnostics/sweep_zones.log"
rm -f "$LOG" "$PWD"/.diagnostics/sweep_zone_*.png

./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --thaw_fps_log=true \
  --log_file="$LOG" --log_level=info &
GAME_PID=$!

sleep 8
for step in enter space space space; do
  ./scripts/uinput_keys "$step" >/dev/null 2>&1
  sleep 2
done
# Skip the comic intro and confirm the skater.
for i in $(seq 1 3); do ./scripts/uinput_keys space >/dev/null 2>&1; sleep 2; done
./scripts/uinput_keys enter >/dev/null 2>&1
sleep 20
for i in $(seq 1 10); do ./scripts/uinput_keys space >/dev/null 2>&1; sleep 1; done
sleep 4

zone=0
for round in $(seq 1 4); do
  # Skate forward for a while, turning now and then.
  for i in $(seq 1 14); do ./scripts/uinput_keys w >/dev/null 2>&1; done
  for i in $(seq 1 2); do ./scripts/uinput_keys d >/dev/null 2>&1; done
  for i in $(seq 1 10); do ./scripts/uinput_keys w >/dev/null 2>&1; done
  ./scripts/uinput_keys space >/dev/null 2>&1
  sleep 2
  for i in $(seq 1 8); do ./scripts/uinput_keys w >/dev/null 2>&1; done
  for i in $(seq 1 2); do ./scripts/uinput_keys a >/dev/null 2>&1; done
  zone=$((zone + 1))
  spectacle -b -n -o ".diagnostics/sweep_zone_${zone}.png" >/dev/null 2>&1 || true
  echo "zone ${zone} sampled"
done

kill -TERM "$GAME_PID" 2>/dev/null || true
wait "$GAME_PID" 2>/dev/null || true
echo "=== fps samples:"
grep -a "THAW-FPS" "$LOG" | tail -6
echo "=== unowned passes:"
grep -a "UNOWNED" "$LOG" | head -10
echo -n "count: "; grep -ac "UNOWNED" "$LOG"
echo "=== pass set:"
grep -a "NATIVE3D\] pass 0x" "$LOG" | tail -8 | sed 's/.*pass/pass/' | cut -c1-150
echo "=== errors:"
grep -ac "VUID\|ERROR\|error:" "$LOG"
