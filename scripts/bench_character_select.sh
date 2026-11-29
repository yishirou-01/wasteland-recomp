#!/bin/bash
# Benchmark script for Tony Hawk's American Wasteland (THAW)
# Records 60s frame times via MangoHud CSV into docs/perf/

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REXGLUE_BUILD="$SCRIPT_DIR/thaw_rexglue/build"
REXGLUE_SDK_LIB="$SCRIPT_DIR/rexglue_sdk/linux-amd64/lib"
GAME_DATA="$SCRIPT_DIR/extracted_iso"
DOCS_PERF="$SCRIPT_DIR/docs/perf"

mkdir -p "$DOCS_PERF"

export LD_LIBRARY_PATH="$REXGLUE_BUILD:$REXGLUE_SDK_LIB:$LD_LIBRARY_PATH"
export MANGOHUD=1
# MangoHud configuration:
# - Log 60 seconds of frame times
# - Output folder: docs/perf
# - Toggle with F2 or Shift_R+F2
# - If autostart_log is preferred, set MANGOHUD_AUTOSTART=1
if [ "$MANGOHUD_AUTOSTART" = "1" ]; then
    AUTO_PARAM="autostart_log=1,"
else
    AUTO_PARAM=""
fi

export MANGOHUD_CONFIG="no_display,${AUTO_PARAM}fps,frametime,cpu_stats,gpu_stats,core_load,output_folder=$DOCS_PERF,toggle_logging=F2,log_duration=60"

echo "=========================================================="
echo "Iniciando THAW con MangoHud Benchmark activado"
echo "Destino CSV: $DOCS_PERF"
echo "Duración del benchmark: 60 segundos"
echo "----------------------------------------------------------"
echo "Instrucciones:"
echo "1. El juego arrancará. Salta intros con Barra Espaciadora / Enter."
echo "2. En el Menú Principal, elige 'Modo Historia' -> 'Nueva Partida'."
echo "3. En la pantalla con los 5 patinadores (junto al autobús), pulsa [F2]."
echo "4. MangoHud grabará exactamente 60 segundos y se cerrará automáticamente."
echo "=========================================================="

cd "$REXGLUE_BUILD"

# Launch thread CPU monitor in background
THREAD_OUTPUT="${1:-$DOCS_PERF/threads_optimized.md}"
python3 "$SCRIPT_DIR/scripts/record_threads.py" 60 "$THREAD_OUTPUT" &
MONITOR_PID=$!

mangohud "$REXGLUE_BUILD/thaw" \
    --game_data_root="$GAME_DATA" \
    --gpu_plugin=xenos \
    --mnk_mode=true \
    "$@"

wait $MONITOR_PID 2>/dev/null

echo "Juego terminado. Analizando último CSV capturado..."
python3 "$SCRIPT_DIR/scripts/analyze_mangohud.py"
