#!/bin/bash
# Tony Hawk's American Wasteland (THAW) - ReXGlue Native Vulkan Port Launcher

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DATA_DIR="${THAW_DATA_DIR:-$SCRIPT_DIR}"
export THAW_DATA_DIR="$DATA_DIR"
export THAW_ROOT="$DATA_DIR"

if [ "$DATA_DIR" != "$SCRIPT_DIR" ]; then
    REXGLUE_BUILD="$DATA_DIR/build"
else
    REXGLUE_BUILD="$SCRIPT_DIR/thaw_rexglue/build"
fi

if [ -n "${THAW_INSTALL_ROOT:-}" ]; then
    REXGLUE_SDK_LIB="$THAW_INSTALL_ROOT/sdk/linux-amd64/lib"
else
    REXGLUE_SDK_LIB="$SCRIPT_DIR/rexglue_sdk/linux-amd64/lib"
fi
GAME_DATA="$DATA_DIR/extracted_iso"

export LD_LIBRARY_PATH="$REXGLUE_BUILD:$REXGLUE_SDK_LIB${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

# One-time verification of extracted_iso/ (never requires the .iso after extraction).
if [ ! -f "$GAME_DATA/.thaw_verified" ]; then
    if [ ! -f "$GAME_DATA/default.xex" ]; then
        echo "[THAW] Missing extracted_iso/default.xex!" >&2
        echo "       Run ./setup_game_data.sh <path/to/THAW.iso> once to extract and verify your copy." >&2
        echo "       Ejecutá ./setup_game_data.sh <ruta/a/THAW.iso> una vez para extraer y verificar tu copia." >&2
        exit 1
    fi
    if [ -x "$SCRIPT_DIR/setup_game_data.sh" ]; then
        "$SCRIPT_DIR/setup_game_data.sh" --verify-only || exit 1
    fi
fi

# The native plugin is staged next to the executable by the loader convention.
if [ -e "$REXGLUE_SDK_LIB/librexgpu-nativerd.so" ] && [ ! -e "$REXGLUE_BUILD/librexgpu-nativerd.so" ]; then
    ln -sf "$REXGLUE_SDK_LIB/librexgpu-nativerd.so" "$REXGLUE_BUILD/librexgpu-nativerd.so"
fi

# Sincronizar modelo custom de Mindy (Plug & Play desde mods/mindy/)
if [ -f "$SCRIPT_DIR/tools/sync_mindy.py" ]; then
    python3 "$SCRIPT_DIR/tools/sync_mindy.py" --quiet || true
fi

cd "$REXGLUE_BUILD"

# Parse command line arguments
export THAW_NATIVE_RENDERER="${THAW_NATIVE_RENDERER:-1}"
plugin_args=(--gpu_plugin="${THAW_GPU_PLUGIN:-native}")
have_window_width=0
have_window_height=0
have_fullscreen=0
have_present_effect=0
fsr_enabled="${THAW_FSR:-0}"
fsr_args=()
forward_args=()

for arg in "$@"; do
    case "$arg" in
        --xenos|--legacy-xenos)
            export THAW_NATIVE_RENDERER=0
            plugin_args=(--gpu_plugin=xenos)
            ;;
        --fsr|--fsr=true|--fsr=1|--enable-fsr)
            fsr_enabled=1
            ;;
        --no-fsr|--fsr=false|--fsr=0|--disable-fsr)
            fsr_enabled=0
            ;;
        --cas)
            fsr_enabled=2
            ;;
        --present_effect=*)
            have_present_effect=1
            forward_args+=("$arg")
            ;;
        --gpu_plugin=*)
            plugin_args=("$arg")
            if [ "$arg" = "--gpu_plugin=xenos" ]; then
                export THAW_NATIVE_RENDERER=0
            fi
            ;;
        --window_width=*)
            have_window_width=1
            forward_args+=("$arg")
            ;;
        --window_height=*)
            have_window_height=1
            forward_args+=("$arg")
            ;;
        --fullscreen=*)
            have_fullscreen=1
            forward_args+=("$arg")
            ;;
        --help|-h)
            echo "Tony Hawk's American Wasteland (THAW) - ReXGlue Vulkan Launcher"
            echo ""
            echo "Uso: ./play_thaw_rexglue.sh [opciones]"
            echo ""
            echo "Opciones gráficas y de reescalado:"
            echo "  --fsr                        Activa AMD FidelityFX Super Resolution 1.0 (EASU + RCAS)"
            echo "  --no-fsr                     Desactiva FSR (usa filtrado bilineal estándar)"
            echo "  --cas                        Activa AMD Contrast Adaptive Sharpening"
            echo "  --present_effect=EFECTO      Efecto manual: bilinear, fsr, cas"
            echo "  --gpu_plugin=native|xenos    Plugin de renderizado (por defecto: native)"
            echo "  --xenos                      Usa el renderer emulado Xenos (desactiva modo nativo)"
            echo ""
            echo "Ventana y pantalla:"
            echo "  --window_width=NUM           Ancho de ventana (por defecto: 1920)"
            echo "  --window_height=NUM          Alto de ventana (por defecto: 1080)"
            echo "  --fullscreen=true|false      Modo pantalla completa"
            echo ""
            echo "Variables de entorno opcionales:"
            echo "  THAW_FSR=1                   Activa FSR por defecto"
            echo "  THAW_GPU_PLUGIN=xenos        Selecciona plugin GPU por defecto"
            exit 0
            ;;
        *)
            forward_args+=("$arg")
            ;;
    esac
done

if [ "$have_present_effect" -eq 0 ]; then
    if [ "$fsr_enabled" -eq 1 ]; then
        fsr_args=(--present_effect=fsr)
    elif [ "$fsr_enabled" -eq 2 ]; then
        fsr_args=(--present_effect=cas)
    fi
fi

# Default window size when not specified on CLI.
# Do NOT force --fullscreen=false here: CLI flags override thaw_config.toml,
# which would erase the user's saved Fullscreen setting from the F1 menu.
window_args=()
if [ "$have_window_width" -eq 0 ]; then window_args+=(--window_width=1920); fi
if [ "$have_window_height" -eq 0 ]; then window_args+=(--window_height=1080); fi

exec "$REXGLUE_BUILD/thaw" \
    --game_data_root="$GAME_DATA" \
    "${plugin_args[@]}" \
    "${fsr_args[@]}" \
    "${window_args[@]}" \
    --mnk_mode=true \
    "${forward_args[@]}"
