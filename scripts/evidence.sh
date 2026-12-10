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
echo "== fleet study (W2): peer warnings from other QuakeStop cars, on QNX"
{
    ssh "$QNX_TARGET_HOST" "cd '$D/bin' && ./qs_sim -F -r ../assets/maps/city.route -n $RUNS -S $SEED"
    echo; echo "Same blind-zone study on the Bay Bridge route (mostly bridge: a car on a long bridge"
    echo "crawls and stops in lane by rule R3, so most stops there count as a bad place):"
    ssh "$QNX_TARGET_HOST" "cd '$D/bin' && ./qs_sim -F -r ../assets/maps/baybridge.route -n $RUNS -S $SEED" | sed -n '/^2)/,$p'
} | tee "$OUT/fleet_study.txt"
ssh "$QNX_TARGET_HOST" "uname -a" > "$OUT/platform.txt"
echo "Results in $OUT/ (summary_*.txt, results_*.csv, fleet_study.txt, platform.txt)"
