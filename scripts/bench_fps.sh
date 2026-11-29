#!/bin/bash
# Benchmark de fluidez: juega normalmente (menú de selección de personaje, mapa,
# zonas donde notes ~30 fps) y al terminar pulsa Ctrl+C.
#
# Genera un log con, cada 2 s:
#   fps real (fotogramas presentados), intervalo p50/p99,
#   tiempo bloqueado presentando, y tiempo esperando a la GPU por fotograma.
set -u
cd "$(dirname "$0")/.."
STAMP=$(date +%H%M%S)
LOG="/tmp/thaw-bench-$STAMP.log"

echo "Log: $LOG"
echo "Juega en las escenas que quieras medir y pulsa Ctrl+C al terminar."
echo

exec ./play_thaw_rexglue.sh --log_level=info --log_file="$LOG" --thaw_fps_log=true
