#!/bin/bash
# Migra los guardados THAW del formato antiguo (carpeta por partida) al formato
# plano (un fichero por partida + hardlink del nombre visible al payload).
#
# Formato nuevo, bajo ~/.local/share/thaw/<XUID>/<TITLE>/00000001/:
#   <payload>                     fichero real con los datos (lo escribe el juego)
#   <nombre contenido>            hardlink al mismo inodo (por lo que consulta el juego)
#   <nombre contenido>.__thumbnail.png
#
# Reglas de seguridad:
#   - Nunca pisa un fichero existente (si el destino existe, no toca nada).
#   - Si la carpeta tiene contenido extra desconocido, lo conserva en
#     <carpeta>.migrating en vez de borrarlo.
#   - Idempotente: las carpetas ya migradas no existen, no se hace nada.
#
# Uso: scripts/migrate_thaw_saves_flat.sh [raíz]   (defecto: ~/.local/share/thaw)
set -euo pipefail

ROOT="${1:-$HOME/.local/share/thaw}"
migrated=0
skipped=0

shopt -s nullglob
for pkgroot in "$ROOT"/*/*/*/; do
  # Solo raíces de contenido con nombre de 8 hex (00000001 = saved games, etc.)
  base="$(basename "$pkgroot")"
  [[ "$base" =~ ^[0-9A-Fa-f]{8}$ ]] || continue
  for dir in "$pkgroot"*/; do
    dir="${dir%/}"
    name="$(basename "$dir")"
    case "$name" in
      *.migrating|*.migrate|*.prev|*.tmp) skipped=$((skipped+1)); continue ;;
    esac
    # Payload: el fichero regular más grande, sin contar miniatura ni auxiliares.
    payload=""
    payload_size=0
    thumb=""
    extras=0
    while IFS= read -r -d '' f; do
      fname="$(basename "$f")"
      if [[ "$fname" == "__thumbnail.png" ]]; then thumb="$f"; continue; fi
      case "$fname" in
        *.thaw-journal|*.tmp|*.prev|*.header) continue ;;
      esac
      size=$(stat -c %s "$f")
      if (( size > payload_size )); then
        [[ -n "$payload" ]] && extras=$((extras+1))
        payload="$f"; payload_size=$size
      else
        extras=$((extras+1))
      fi
    done < <(find "$dir" -maxdepth 1 -type f -print0)
    if [[ -z "$payload" || "$payload_size" -eq 0 ]]; then
      echo "OMITIDA (sin datos): $dir"
      skipped=$((skipped+1))
      continue
    fi
    dest="$pkgroot$(basename "$payload")"
    # La carpeta suele llamarse como su payload: el destino solo está ocupado
    # de verdad si existe y NO es la propia carpeta a migrar.
    if [[ -e "$dest" && "$dest" != "$dir" ]]; then
      echo "OMITIDA (destino existe, no se toca nada): $dir -> $dest"
      skipped=$((skipped+1))
      continue
    fi
    staging="$dir.migrating"
    rm -rf "$staging"
    mv "$dir" "$staging"
    if [[ -e "$dest" ]]; then
      mv "$staging" "$dir"
      echo "OMITIDA (destino apareció al mover, carpeta restaurada): $dir"
      skipped=$((skipped+1))
      continue
    fi
    if ! mv "$staging/$(basename "$payload")" "$dest"; then
      mv "$staging" "$dir"
      echo "FALLO al mover el payload; carpeta restaurada: $dir"
      skipped=$((skipped+1))
      continue
    fi
    if [[ -n "$thumb" && -f "$staging/__thumbnail.png" ]]; then
      mv "$staging/__thumbnail.png" "$pkgroot$name.__thumbnail.png"
    fi
    if [[ -n "$(ls -A "$staging" 2>/dev/null)" ]]; then
      echo "AVISO: contenido extra conservado en $staging"
    else
      rmdir "$staging" 2>/dev/null || rm -rf "$staging"
    fi
    pname="$(basename "$payload")"
    if [[ "$pname" != "$name" ]]; then
      ln "$dest" "$pkgroot$name"
      echo "MIGRADA: $dir -> $dest (+ hardlink '$name', $payload_size bytes)"
    else
      echo "MIGRADA: $dir -> $dest ($payload_size bytes)"
    fi
    migrated=$((migrated+1))
  done
done

echo "Listo: $migrated migrada(s), $skipped omitida(s)."
