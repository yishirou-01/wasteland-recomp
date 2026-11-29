#!/usr/bin/env bash
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

REC_FILE="${1:-/mnt/Almacenamiento/juegos/THAW/.diagnostics/hollywood_keys.rec}"
LOG_FILE="/mnt/Almacenamiento/juegos/THAW/.diagnostics/record_keys.log"
REPLAY_SRC="/mnt/Almacenamiento/juegos/THAW/scripts/uinput_replay.c"
REPLAY_BIN="/mnt/Almacenamiento/juegos/THAW/scripts/uinput_replay"

mkdir -p "$(dirname "$REC_FILE")"

if [[ ! -x "$REPLAY_BIN" || "$REPLAY_SRC" -nt "$REPLAY_BIN" ]]; then
  gcc -O2 -Wall "$REPLAY_SRC" -o "$REPLAY_BIN"
fi

if [[ -s "$REC_FILE" ]]; then
  cp "$REC_FILE" "${REC_FILE}.bak.$(date +%Y%m%d_%H%M%S)"
fi

pkill -x thaw || true
sleep 0.5

START_MONO_MS="$("$REPLAY_BIN" --mono-ms)"
export THAW_RECORD_KEYS="$REC_FILE"
export THAW_RECORD_START_MS="$START_MONO_MS"

echo "================================================================="
echo " Grabacion de teclas activa -> $REC_FILE"
echo " Juega hasta completar la mision de Mindy y entrar a Hollywood."
echo " Cuando termines, cierra la ventana del juego (o Ctrl+C)."
echo "================================================================="

set +e
./play_thaw_rexglue.sh \
  --gpu_plugin=native \
  --thaw_skip_intro=true \
  --thaw_fps_overlay=true \
  --thaw_fps_log=true \
  --log_file="$LOG_FILE" \
  --log_level=info
RC=$?
set -e

if [[ -s "$REC_FILE" ]]; then
  EVENTS="$(grep -vc '^#' "$REC_FILE" || true)"
  LAST_MS="$(awk '!/^#/ && NF>=1 {last=$1} END {print (last=="" ? 0 : last)}' "$REC_FILE")"
  echo "Grabacion guardada en: $REC_FILE ($EVENTS eventos, duracion ~${LAST_MS}ms)"
else
  echo "No se grabaron eventos en $REC_FILE (codigo salida $RC)."
fi
