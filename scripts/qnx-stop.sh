#!/usr/bin/env bash
# Stop the running QNX VM.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cd "$QNX_IMAGE_DIR"
mkqnximage --stop
