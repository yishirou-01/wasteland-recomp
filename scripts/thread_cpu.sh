#!/bin/bash
# Sample per-thread CPU time of the running game for N seconds.
set -uo pipefail
PID=$(pgrep -f "thaw_rexglue/build/thaw" | head -1)
[ -z "$PID" ] && { echo "no game"; exit 1; }
DUR=${1:-5}
cpu_ticks() { sed 's/.*) //' "$1" | awk '{print $12+$13}'; }
TMP=$(mktemp)
for t in /proc/$PID/task/*; do
  tid=$(basename "$t")
  name=$(tr -d '\n' < "$t/comm" 2>/dev/null)
  st=$(cpu_ticks "$t/stat" 2>/dev/null)
  echo "$tid|$name|$st" >> "$TMP"
done
sleep "$DUR"
echo "thread                 cpu%   (over ${DUR}s)"
while IFS='|' read -r tid name old; do
  [ -d "/proc/$PID/task/$tid" ] || continue
  st=$(cpu_ticks "/proc/$PID/task/$tid/stat" 2>/dev/null)
  delta=$(( st - old ))
  pct=$(awk -v d="$delta" -v s="$DUR" 'BEGIN{printf "%.1f", d/100.0/s}')
  printf "%-22s %6s\n" "$name" "$pct"
done < "$TMP" | sort -k2 -nr | head -12
rm -f "$TMP"
