#!/usr/bin/env bash
# Run a deployed program on the QNX target.
# Usage: scripts/run.sh <app> [args...]
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh >/dev/null

APP="${1:?Usage: scripts/run.sh <app> [args...]}"
shift
ARGS=""
for a in "$@"; do ARGS+=" $(printf '%q' "$a")"; done
ssh -t "$QNX_TARGET_HOST" "cd '$QNX_TARGET_DIR' && ./bin/$APP$ARGS"
