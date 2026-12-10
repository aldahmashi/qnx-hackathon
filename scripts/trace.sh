#!/usr/bin/env bash
# Record a QNX kernel trace (tracelogger) while a warning goes through QuakeStop,
# copy it to evidence/ and show the alertd -> smrmd -> vehicled message path.
# QuakeStop must be running on the target (superd). tracelogger needs root:
# the script runs it with sudo on the target (password: see docs/SETUP_NOTES.md).
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh >/dev/null
OUT=evidence; mkdir -p "$OUT"
# tracelogger and a full process list (other users' processes, e.g. io-sock) need root:
ssh -t "$QNX_TARGET_HOST" "sudo sh -c 'tracelogger -s 4 -f /tmp/qs_trace.kev >/dev/null 2>&1 & pidin -F \"%n %a\" > /tmp/qs_pids.txt'"
scp -q "$QNX_TARGET_HOST:/tmp/qs_pids.txt" "$OUT/trace_pids_all.txt"
grep -E 'io-sock|superd|vehicled|smrmd|alertd|sensord|telemd' "$OUT/trace_pids_all.txt" | sort -u > "$OUT/trace_pids.txt"
sleep 1
tools/inject_alerts.py valid --eta 10
sleep 5
scp -q "$QNX_TARGET_HOST:/tmp/qs_trace.kev" "$OUT/trace_warning.kev"
traceprinter -f "$OUT/trace_warning.kev" > "$OUT/trace_warning.txt"
tools/trace_chain.py "$OUT/trace_warning.txt" "$OUT/trace_pids.txt" | tee "$OUT/trace_chain.txt"
echo "Trace: $OUT/trace_warning.kev (open in Momentics System Profiler), text: $OUT/trace_warning.txt"
