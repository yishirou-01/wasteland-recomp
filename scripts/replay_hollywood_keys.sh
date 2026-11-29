#!/usr/bin/env bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

REC_FILE="${1:-/mnt/Almacenamiento/juegos/THAW/.diagnostics/hollywood_keys.rec}"
LOG_FILE="${2:-/mnt/Almacenamiento/juegos/THAW/.diagnostics/replay_keys.log}"
STAY_OPEN="${THAW_REPLAY_STAY:-0}"
POST_WAIT_SEC="${THAW_REPLAY_POST_SEC:-3}"
REPLAY_SRC="/mnt/Almacenamiento/juegos/THAW/scripts/uinput_replay.c"
REPLAY_BIN="/mnt/Almacenamiento/juegos/THAW/scripts/uinput_replay"

if [[ ! -s "$REC_FILE" ]]; then
  echo "Recording file not found or empty: $REC_FILE" >&2
  exit 1
fi

if [[ ! -x "$REPLAY_BIN" || "$REPLAY_SRC" -nt "$REPLAY_BIN" ]]; then
  gcc -O2 -Wall "$REPLAY_SRC" -o "$REPLAY_BIN"
fi

pkill -x thaw || true
sleep 1

REPLAY_PID=""
THAW_PID=""

START_MONO_MS="$("$REPLAY_BIN" --mono-ms)"
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --thaw_fps_log=true \
  --log_file="$LOG_FILE" \
  --log_level=info &
THAW_PID=$!

cleanup() {
  if [[ -n "$REPLAY_PID" ]]; then kill "$REPLAY_PID" 2>/dev/null || true; fi
  if [[ "$STAY_OPEN" != "1" && -n "$THAW_PID" ]]; then
    kill "$THAW_PID" 2>/dev/null || true
  fi
}
trap cleanup EXIT

"$REPLAY_BIN" "$REC_FILE" "$START_MONO_MS" &
REPLAY_PID=$!

wait "$REPLAY_PID" || true
sleep "$POST_WAIT_SEC"

if [[ "$STAY_OPEN" == "1" ]]; then
  wait "$THAW_PID" || true
else
  kill "$THAW_PID" 2>/dev/null || true
  wait "$THAW_PID" 2>/dev/null || true
fi
