#!/bin/bash
# Sums up the last play session from the game's log: frame rate and memory.
# Needs a file named "perf_log" next to saintsrow.exe (touch dist/perf_log).
#   scripts/mac/perf_summary.sh            last session
#   scripts/mac/perf_summary.sh all        every session in dist/logs
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LOGS="$ROOT/dist/logs"
LOG="$(ls -t "$LOGS"/saintsrow_sdk_*.log 2>/dev/null | head -1)"
[ -n "$LOG" ] || { echo "No log in $LOGS"; exit 1; }
if [ "${1:-}" = "all" ]; then DATA="$(ls -tr "$LOGS"/saintsrow_sdk_*.log | while IFS= read -r f; do cat "$f"; done)"
else DATA="$(cat "$LOG")"; fi
echo "$DATA" | grep -h "Draw resolution\|Anti-aliasing\|Picture:\|Shadows:\|Texture cache limits" | sed 's/.*\] //' | sort -u
echo "$DATA" | grep -o "FPS cap: [a-z0-9]*" | tail -1 | sed 's/^/Ended with /'
echo "$DATA" | grep -o "PERF fps [0-9.]*" | awk '$3>0{print $3}' | sort -n | awk '{a[++n]=$1; s+=$1} END{ if(!n){print "No frame rate samples (is perf_log present?)"; exit}
  printf "Frame rate: %d samples of 2 s | average %.1f | median %.1f | slowest 10%% under %.1f | fastest %.1f\n", n, s/n, a[int(n/2)+1], a[int(n/10)+1], a[n] }'
echo "$DATA" | grep -o "working set [0-9]* MiB.*system available [0-9]* MiB" | awk '{ws=$3; av=$(NF-1); if(ws>mw)mw=ws; if(n==0||av<ma)ma=av; n++} END{ if(n) printf "Memory: game up to %d MiB | system free dropped to %d MiB\n", mw, ma }'
