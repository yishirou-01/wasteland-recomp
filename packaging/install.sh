#!/usr/bin/env bash
# Wasteland Recomp — Atomic user-space installer for Steam Deck (Desktop Mode) & Linux desktops.
#
# Zero sudo, zero steamos-readonly changes, zero system packages required.
# Run from the unpacked release archive:
#
#   ./install.sh              install (or update to) this version
#   ./install.sh --rollback   switch back to the previously installed version
#   ./install.sh --uninstall  remove the program (keeps game data, saves, build, and mods)
#   ./install.sh --help
#
# Layout:
#   ~/.local/opt/wasteland-recomp/
#     <version>/               versioned program files (read-only safe)
#     current -> <version>     flipped atomically (ln + mv -T)
#     .rollback-target         previous version kept for --rollback
#     bin/wasteland-recomp-run wrapper invoked by .desktop entries & Steam
#     sdk/                     shared prebuilt ReXGlue Native Vulkan SDK
#     toolchain/               shared portable C++23 toolchain (auto-downloaded if host lacks compiler)
#
#   ~/.local/share/wasteland-recomp/
#     extracted_iso/           your extracted Xbox 360 disc data (never deleted by installer)
#     build/                   your locally recompiled `thaw` executable + bundled .so libs
#     mods/                    your Mod Studio characters, decks, textures, skaters & music
#     thaw_config.toml         your F1 menu settings
set -euo pipefail

ROOT="${THAW_INSTALL_ROOT:-$HOME/.local/opt/wasteland-recomp}"
BIN="$ROOT/bin"
CURRENT="$ROOT/current"
ROLLBACK_RECORD="$ROOT/.rollback-target"
APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
USER_DATA="${THAW_DATA_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/wasteland-recomp}"
MARK=".wr-installed"
MARK_HEAD="wasteland-recomp-installed v1"
RELEASE_RE='^[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.]+)*$'
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ENTRIES=(wasteland-recomp.desktop)

die() {
  echo "install: $*" >&2
  if [ ! -t 1 ] && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
    if command -v kdialog >/dev/null 2>&1; then
      kdialog --title "Wasteland Recomp Installer" --error "$*" || true
    elif command -v zenity >/dev/null 2>&1; then
      zenity --error --title="Wasteland Recomp Installer" --text="$*" || true
    fi
  fi
  exit 1
}
note() { echo "install: $*"; }
human() { awk -v b="$1" 'BEGIN{ if (b>1073741824) printf "%.1f GiB", b/1073741824; else printf "%.0f MiB", b/1048576 }'; }
usage() { sed -n '2,/^set -/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; }
resolve() { readlink -f "$1" 2>/dev/null || true; }
free_bytes() { df --output=avail -B1 "$1" | tail -1 | tr -d ' '; }

write_mark() {
  printf '%s\nversion=%s\n' "$MARK_HEAD" "$2" > "$1/$MARK.new"
  mv -f "$1/$MARK.new" "$1/$MARK"
}

ours() {
  local d="$1" name
  name="$(basename "$d")"
  [ -d "$d" ] && [ ! -L "$d" ] && [ -f "$d/$MARK" ] && [ ! -L "$d/$MARK" ] || return 1
  case "$name" in current|bin|sdk|toolchain|.*) return 1 ;; esac
  [[ "$name" =~ $RELEASE_RE ]] || return 1
  [ "$(sed -n 1p "$d/$MARK")" = "$MARK_HEAD" ] && [ "$(sed -n 2p "$d/$MARK")" = "version=$name" ]
}

point_current() {
  [ ! -e "$CURRENT" ] || [ -L "$CURRENT" ] || die "$CURRENT exists and is not a symlink; refusing to replace it"
  ln -sfn "$1" "$CURRENT.new"
  mv -Tf "$CURRENT.new" "$CURRENT"
  [ "$(resolve "$CURRENT")" = "$(readlink -f "$1")" ] || die "current does not resolve to $1 after swap"
}

install_support() {
  local src="$1"
  [ -f "$src/install/wasteland-recomp-run" ] || return 1
  mkdir -p "$BIN"
  install -m 0755 "$src/install/wasteland-recomp-run" "$BIN/wasteland-recomp-run.new"
  mv -f "$BIN/wasteland-recomp-run.new" "$BIN/wasteland-recomp-run"
  if [ -f "$src/install/icon.png" ]; then
    install -m 0644 "$src/install/icon.png" "$ROOT/icon.png"
  fi
}

write_entries() {
  mkdir -p "$APPS"
  local icon="$ROOT/icon.png"
  [ -f "$icon" ] || icon="applications-games"
  cat > "$APPS/wasteland-recomp.desktop.new" <<DESKTOP
[Desktop Entry]
Type=Application
Version=1.1
Name=Wasteland Recomp
Comment=Native Vulkan port & Mod Studio for Tony Hawk's American Wasteland (Xbox 360)
Exec=$BIN/wasteland-recomp-run smart
Path=$ROOT/current
Icon=$icon
Terminal=false
Categories=Game;
Keywords=Wasteland Recomp;Tony Hawk;THAW;American Wasteland;skate;native;
PrefersNonDefaultGPU=false
SingleMainWindow=true
DESKTOP
  chmod 0644 "$APPS/wasteland-recomp.desktop.new"
  mv -f "$APPS/wasteland-recomp.desktop.new" "$APPS/wasteland-recomp.desktop"
  if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$APPS" || true
  fi
}

prune_old() {
  [ "${THAW_NO_PRUNE:-0}" != 1 ] || return 0
  local keep_cur="$1" keep_prev="" now d
  [ -f "$ROLLBACK_RECORD" ] && keep_prev="$(cat "$ROLLBACK_RECORD")"
  now="$(resolve "$CURRENT")"
  for d in "$ROOT"/*/; do
    d="${d%/}"
    ours "$d" || continue
    [ "$(readlink -f "$d")" = "$(readlink -f "$keep_cur")" ] && continue
    [ -n "$now" ] && [ "$(readlink -f "$d")" = "$now" ] && continue
    [ -n "$keep_prev" ] && [ "$(readlink -f "$d")" = "$keep_prev" ] && continue
    note "removing superseded version $(basename "$d")"
    rm -rf "$d"
  done
}

cmd_install() {
  [ -f "$HERE/thaw_launcher.py" ] && [ -f "$HERE/VERSION" ] && [ -f "$HERE/FILES.sha256" ] ||
    die "$HERE does not look like an unpacked Wasteland Recomp archive (thaw_launcher.py, VERSION, FILES.sha256 expected)"
  [ -f "$HERE/install/wasteland-recomp-run" ] || die "archive is missing install/wasteland-recomp-run"

  local version dest size need free
  version="$(tr -d '[:space:]' < "$HERE/VERSION")"
  [[ "$version" =~ ^[0-9A-Za-z.+_-]{1,64}$ ]] || die "VERSION '$version' is not a safe identifier"
  case "$version" in .|..|current|bin|sdk|toolchain) die "VERSION '$version' collides with a reserved name" ;; esac
  dest="$ROOT/$version"

  note "Wasteland Recomp $version -> $ROOT"
  (cd "$HERE" && sha256sum --quiet -c FILES.sha256) >/dev/null 2>&1 ||
    die "FILES.sha256 check failed — the archive is damaged or incompletely extracted; unpack it again"

  mkdir -p "$ROOT" "$USER_DATA"
  if [ -d "$dest" ]; then
    [ -e "$dest/$MARK" ] || die "$dest exists and was not created by this installer; refusing to overwrite"
    if cmp -s "$HERE/FILES.sha256" "$dest/FILES.sha256"; then
      note "$version is already installed; refreshing wrapper and desktop entry"
    else
      die "$version is already installed with different contents; remove $dest first if replacing"
    fi
  else
    size="$(du -sb --apparent-size "$HERE" | cut -f1)"
    need=$(( size + ${THAW_MIN_FREE_MB:-256} * 1048576 ))
    free="$(free_bytes "$ROOT")"
    [[ "$free" =~ ^[0-9]+$ ]] || die "could not read free space on $ROOT"
    if [ "$free" -lt "$need" ]; then
      die "not enough disk space: $(human "$need") needed, $(human "$free") free on $ROOT"
    fi
    local tmp="$ROOT/.install-$version.partial"
    rm -rf "$tmp"
    mkdir -p "$tmp"
    if ! cp -a "$HERE/." "$tmp/"; then
      rm -rf "$tmp"
      die "copy failed (disk full?). Nothing was changed"
    fi
    write_mark "$tmp" "$version"
    mv -T "$tmp" "$dest"
  fi

  local previous
  previous="$(resolve "$CURRENT")"
  if [ -n "$previous" ] && [ "$previous" != "$(readlink -f "$dest")" ] && [ -d "$previous" ]; then
    printf '%s\n' "$previous" > "$ROLLBACK_RECORD"
    note "previous version kept for rollback: $previous"
  fi

  install_support "$dest"
  point_current "$dest"
  write_entries
  prune_old "$dest"

  echo
  note "installed Wasteland Recomp $version!"
  note "  program     $dest (current -> $version)"
  note "  your data   $USER_DATA (game ISO, compiled thaw, mods, saves — never removed)"
  [ -f "$ROLLBACK_RECORD" ] && note "  rollback    ./install.sh --rollback"
  echo
  note "Open 'Wasteland Recomp' from your application menu to set up your Xbox 360 ISO."
  note "Steam Deck: in Desktop Mode, Steam > Games > Add a Non-Steam Game, tick 'Wasteland Recomp'."

  # If double-clicked from a file manager (no TTY), show clear confirmation and offer to open the launcher.
  if [ ! -t 1 ] && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
    local gui_msg="Wasteland Recomp $version was installed successfully!\n\nYou can launch it anytime from your application menu (or add it to Steam as a Non-Steam Game).\n\nOpen Wasteland Recomp now?"
    if command -v kdialog >/dev/null 2>&1; then
      if kdialog --title "Wasteland Recomp $version" --yesno "$gui_msg"; then
        nohup "$BIN/wasteland-recomp-run" launcher >/dev/null 2>&1 &
      fi
    elif command -v zenity >/dev/null 2>&1; then
      if zenity --question --title="Wasteland Recomp $version" --text="$gui_msg"; then
        nohup "$BIN/wasteland-recomp-run" launcher >/dev/null 2>&1 &
      fi
    else
      nohup "$BIN/wasteland-recomp-run" launcher >/dev/null 2>&1 &
    fi
  fi
}

cmd_rollback() {
  [ -f "$ROLLBACK_RECORD" ] || die "no previous version recorded at $ROLLBACK_RECORD"
  local target now
  target="$(cat "$ROLLBACK_RECORD")"
  [ -d "$target" ] || die "previous version $target is no longer on disk"
  now="$(resolve "$CURRENT")"
  [ "$(readlink -f "$target")" != "$now" ] || die "current already points to $target"
  point_current "$target"
  [ -z "$now" ] || printf '%s\n' "$now" > "$ROLLBACK_RECORD"
  install_support "$target" || true
  write_entries
  note "rolled back: current -> $target"
}

cmd_uninstall() {
  note "removing Wasteland Recomp program from $ROOT"
  for f in "${ENTRIES[@]}"; do
    if [ -f "$APPS/$f" ] && grep -q "^Exec=$BIN/wasteland-recomp-run " "$APPS/$f"; then
      rm -f "$APPS/$f"
    fi
  done
  if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$APPS" || true
  fi
  for d in "$ROOT"/*/; do
    d="${d%/}"
    ours "$d" && { note "removing $(basename "$d")"; rm -rf "$d"; }
  done
  [ -L "$CURRENT" ] && [ ! -e "$CURRENT" ] && rm -f "$CURRENT"
  rm -f "$ROOT/icon.png"
  if [ ! -e "$CURRENT" ]; then
    rm -f "$BIN/wasteland-recomp-run" "$ROLLBACK_RECORD"
    rmdir "$BIN" 2>/dev/null || true
  fi
  echo
  note "uninstalled. Kept untouched:"
  note "  $USER_DATA  (extracted ISO, compiled thaw, saves, mods)"
  note "  $ROOT/sdk & $ROOT/toolchain (if downloaded; delete $ROOT manually to remove everything)"
}

case "${1:-install}" in
  install|--install) cmd_install ;;
  --rollback|rollback) cmd_rollback ;;
  --uninstall|uninstall) cmd_uninstall ;;
  -h|--help|help) usage ;;
  *) usage >&2; exit 2 ;;
esac
