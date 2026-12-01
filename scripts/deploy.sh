#!/usr/bin/env bash
# Copy built programs (and assets/, if present) to the QNX target.
# Usage: scripts/deploy.sh [arch]     (default arch: x86_64)
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh >/dev/null

ARCH="${1:-x86_64}"
BIN_DIR="build/$ARCH/bin"
if [ -z "$(ls -A "$BIN_DIR" 2>/dev/null)" ]; then
    echo "Nothing to deploy in $BIN_DIR. Run 'make' first." >&2
    exit 1
fi

echo "Deploying to $QNX_TARGET_HOST:$QNX_TARGET_DIR"
ssh "$QNX_TARGET_HOST" "mkdir -p '$QNX_TARGET_DIR/bin' '$QNX_TARGET_DIR/assets'"
scp -q "$BIN_DIR"/* "$QNX_TARGET_HOST:$QNX_TARGET_DIR/bin/"
if [ -d assets ] && [ -n "$(ls -A assets 2>/dev/null)" ]; then
    scp -q -r assets/* "$QNX_TARGET_HOST:$QNX_TARGET_DIR/assets/"
fi
ssh "$QNX_TARGET_HOST" "chmod +x '$QNX_TARGET_DIR'/bin/*; ls -l '$QNX_TARGET_DIR/bin'"
