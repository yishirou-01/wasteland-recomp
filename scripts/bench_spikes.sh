#!/usr/bin/env bash
# Runs the recorded Hollywood route with the command-processor wait trace and
# prints the spike summary for the new log next to the pre-fix baseline.
#
# Usage: scripts/bench_spikes.sh [tag] [log]
#   tag  label used for the log name (default: after)
#   log  log path (default: .diagnostics/spikes_<tag>.log)
#
# The run needs the game window and the recorded input; it is the same route
# used for the 11 Nov measurements (~4 min). Requires /dev/dri and /dev/uinput,
# so it has to run from the desktop session, not from a headless shell.
set -euo pipefail
cd /mnt/Almacenamiento/juegos/THAW

TAG="${1:-after}"
REC="${THAW_REC:-/mnt/Almacenamiento/juegos/THAW/.diagnostics/hollywood_keys.rec}"
LOG="${2:-/mnt/Almacenamiento/juegos/THAW/.diagnostics/spikes_${TAG}.log}"
BASELINE="${THAW_BASELINE_LOG:-/mnt/Almacenamiento/juegos/THAW/.diagnostics/replay_opt4.log}"

if [[ ! -s "$REC" ]]; then
  echo "missing input recording: $REC" >&2
  exit 1
fi

echo "== THAW spike benchmark: $TAG =="
echo "recording: $REC"
echo "log:       $LOG"
if [[ -f "$BASELINE" ]]; then
  echo "baseline:  $BASELINE"
fi
echo

# The trace is opt-in so normal play keeps the old logging cost.
export THAW_CP_WAIT_LOG=1
scripts/replay_hollywood_keys.sh "$REC" "$LOG"

echo
if [[ -f "$BASELINE" ]]; then
  python3 scripts/summarize_spikes.py "$BASELINE" "$LOG"
else
  python3 scripts/summarize_spikes.py "$LOG"
fi
