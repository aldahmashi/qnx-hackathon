#!/usr/bin/env bash
# Run the QuakeStop evidence campaign ON THE QNX TARGET and copy the results
# back to evidence/ in the repo.
# Usage: scripts/evidence.sh [runs]      (default 500 scenarios per route)
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh >/dev/null

RUNS="${1:-500}"
SEED=20261210
OUT=evidence
mkdir -p "$OUT"
D="$QNX_TARGET_DIR"

for ROUTE in city baybridge; do
    echo "== $ROUTE: $RUNS scenarios x 3 policies on QNX (seed $SEED)"
    ssh "$QNX_TARGET_HOST" "cd '$D/bin' && ./qs_sim -r ../assets/maps/$ROUTE.route -n $RUNS -S $SEED -o /tmp/qs_$ROUTE.csv" \
        | tee "$OUT/summary_$ROUTE.txt"
    scp -q "$QNX_TARGET_HOST:/tmp/qs_$ROUTE.csv" "$OUT/results_$ROUTE.csv"
done
ssh "$QNX_TARGET_HOST" "uname -a" > "$OUT/platform.txt"
echo "Results in $OUT/ (summary_*.txt, results_*.csv, platform.txt)"
