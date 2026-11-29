#!/bin/bash
# Tony Hawk's American Wasteland (THAW) — One-Time ISO Extractor & Verifier
# Extracts the Xbox 360 ISO into extracted_iso/ and verifies default.xex ONCE.
# After verification succeeds, the .iso file is no longer needed.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
GAME_DATA="$SCRIPT_DIR/extracted_iso"
MARKER="$GAME_DATA/.thaw_verified"
EXPECTED_XEX_SHA256="83f1f335eaf616a1df08f678b5bde6e8044baec9fbbe5d1533fbda6279bbb549"

usage() {
    cat <<EOF
THAW — Game Data Setup & One-Time Verification
Usage / Uso:
  ./setup_game_data.sh <path/to/THAW.iso>   Extract ISO and verify once / Extraer ISO y verificar una vez
  ./setup_game_data.sh --verify-only        Verify existing extracted_iso/ once / Verificar extracted_iso/ existente

Required copy / Copia requerida:
  Tony Hawk's American Wasteland (USA, Europe) (En,Fr,De,Es,It)
  Title ID: 415607D4
  default.xex SHA-256: $EXPECTED_XEX_SHA256
EOF
}

verify_extracted() {
    local xex="$GAME_DATA/default.xex"
    if [ ! -f "$xex" ]; then
        echo "[ERROR] Missing $xex" >&2
        echo "        Falta $xex. Extraé tu copia de la ISO primero." >&2
        return 1
    fi
    if [ ! -d "$GAME_DATA/Data" ] && [ ! -d "$GAME_DATA/data" ]; then
        echo "[ERROR] Missing Data/ folder inside $GAME_DATA" >&2
        echo "        Falta la carpeta Data/ dentro de $GAME_DATA." >&2
        return 1
    fi

    echo "[THAW] Verifying default.xex SHA-256..."
    local actual
    actual="$(sha256sum "$xex" | awk '{print $1}')"
    if [ "$actual" != "$EXPECTED_XEX_SHA256" ]; then
        echo "[ERROR] default.xex hash mismatch! / El hash de default.xex no coincide." >&2
        echo "  Expected / Esperado: $EXPECTED_XEX_SHA256" >&2
        echo "  Actual   / Obtenido: $actual" >&2
        echo "  Required ISO: Tony Hawk's American Wasteland (USA, Europe) (En,Fr,De,Es,It) [415607D4]" >&2
        rm -f "$MARKER"
        return 1
    fi

    printf 'sha256=%s\nverified_at=%s\n' "$actual" "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "$MARKER"
    echo "[OK] Verification passed! / ¡Verificación exitosa!"
    echo "     Game data in extracted_iso/ is valid. You can now safely remove or archive the .iso file."
    echo "     Los datos en extracted_iso/ son válidos. Ya podés borrar o archivar la .iso si querés."
    return 0
}

if [ "${1:-}" = "--help" ] || [ "${1:-}" = "-h" ]; then
    usage
    exit 0
fi

if [ "${1:-}" = "--verify-only" ]; then
    verify_extracted
    exit $?
fi

ISO_PATH="${1:-}"
if [ -z "$ISO_PATH" ]; then
    # Auto-detect a single .iso in SCRIPT_DIR
    shopt -s nullglob
    isos=("$SCRIPT_DIR"/*.iso)
    shopt -u nullglob
    if [ "${#isos[@]}" -eq 1 ]; then
        ISO_PATH="${isos[0]}"
    elif [ -f "$GAME_DATA/default.xex" ]; then
        echo "[THAW] No ISO specified; verifying existing extracted_iso/..."
        verify_extracted
        exit $?
    else
        usage
        exit 1
    fi
fi

if [ ! -f "$ISO_PATH" ]; then
    echo "[ERROR] ISO file not found: $ISO_PATH" >&2
    exit 1
fi

echo "[THAW] Extracting Xbox 360 ISO (XDVDFS) into $GAME_DATA ..."
mkdir -p "$GAME_DATA"
rm -rf "$GAME_DATA/AUDIO_TS" "$GAME_DATA/VIDEO_TS"

if [ -f "$SCRIPT_DIR/tools/extract_xbox360_iso.py" ]; then
    python3 "$SCRIPT_DIR/tools/extract_xbox360_iso.py" "$ISO_PATH" "$GAME_DATA"
elif command -v extract-xiso >/dev/null 2>&1; then
    extract-xiso -d "$GAME_DATA" "$ISO_PATH"
else
    echo "[ERROR] Missing tools/extract_xbox360_iso.py and extract-xiso." >&2
    exit 1
fi

verify_extracted
