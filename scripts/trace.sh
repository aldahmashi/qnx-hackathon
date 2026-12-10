#!/usr/bin/env bash
# Record a QNX kernel trace (tracelogger) while a warning goes through QuakeStop,
# copy it to evidence/ and show the alertd -> smrmd -> vehicled message path.
#
#   scripts/trace.sh          normal run      -> evidence/trace_warning.* , trace_chain.txt
#   scripts/trace.sh --hog    the same while cpuhog keeps all CPUs 100 % busy at
#                             priority 12        -> evidence/trace_warning_hog.* , trace_chain_hog.txt
#
# QuakeStop must be running on the target (superd). tracelogger needs root:
# the script runs it with sudo on the target (password: see docs/SETUP_NOTES.md;
# without a terminal it is read from standard input).
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh >/dev/null
OUT=evidence; mkdir -p "$OUT"
HOG=0; SUF=""
[ "${1:-}" = "--hog" ] && { HOG=1; SUF="_hog"; }

# Under the hog, ssh (priority 10) is starved, so do everything that needs ssh
# first: measure the QNX clock offset now (cached 60 s by inject_alerts.py).
python3 -c "import sys; sys.path.insert(0, 'tools'); import inject_alerts as a; a.cached_offset_ms()"

# tracelogger runs at priority 50 (above the hog) so it keeps logging. In --hog
# mode the hog starts 1 s later and runs 10 s. A full process list (other users'
# processes, e.g. io-sock) also needs root.
REMOTE="on -p 50 tracelogger -s 6 -f /tmp/qs_trace.kev >/dev/null 2>&1 & pidin -F \"%n %a\" > /tmp/qs_pids.txt"
[ $HOG = 1 ] && REMOTE="$REMOTE; echo \"hog 10 1\" > /dev/quakestop/ctl"
if [ -t 0 ]; then ssh -t "$QNX_TARGET_HOST" "sudo sh -c '$REMOTE'"
else ssh "$QNX_TARGET_HOST" "sudo -S -p '' sh -c '$REMOTE'"; fi
scp -q "$QNX_TARGET_HOST:/tmp/qs_pids.txt" "$OUT/trace_pids_all$SUF.txt"
grep -E 'io-sock|superd|vehicled|smrmd|alertd|sensord|telemd|bin\/aid' "$OUT/trace_pids_all$SUF.txt" | sort -u > "$OUT/trace_pids$SUF.txt"

sleep $((1 + 2 * HOG))                 # --hog: the hog is busy on every CPU by now
tools/inject_alerts.py valid --eta 10
sleep $((5 + 5 * HOG))                 # trace done; --hog: wait for the hog to end
scp -q "$QNX_TARGET_HOST:/tmp/qs_trace.kev" "$OUT/trace_warning$SUF.kev"
traceprinter -f "$OUT/trace_warning$SUF.kev" > "$OUT/trace_warning$SUF.txt"
{
  [ $HOG = 1 ] && echo "Recorded while cpuhog kept all CPUs busy (8 threads, priority 12, one per CPU)."
  tools/trace_chain.py "$OUT/trace_warning$SUF.txt" "$OUT/trace_pids$SUF.txt"
  if [ $HOG = 1 ]; then
    echo; echo "The hog started about 1 s into the 6 s trace, so ~83 % means every CPU was fully busy from then on."
    tools/trace_load.py "$OUT/trace_warning$SUF.txt" "$OUT/trace_pids$SUF.txt"
  fi
} | tee "$OUT/trace_chain$SUF.txt"
echo "Trace: $OUT/trace_warning$SUF.kev (open in Momentics System Profiler), text: $OUT/trace_warning$SUF.txt"
