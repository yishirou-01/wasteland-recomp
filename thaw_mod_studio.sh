#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
PORT="${THAW_STUDIO_PORT:-8765}"
PYTHON_BIN="${THAW_PYTHON:-python3}"
pkill -f "tools/mod_studio/server.py --port ${PORT}" 2>/dev/null || true
sleep 0.2
echo "Iniciando THAW Mod Studio en http://127.0.0.1:${PORT} ..."
exec "$PYTHON_BIN" tools/mod_studio/server.py --port "${PORT}"
