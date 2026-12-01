#!/usr/bin/env bash
# Start the QNX 8.0 VM in this terminal (QEMU console). Log in as qnxuser / qnxuser.
# Stop it with Ctrl+A then X, or scripts/qnx-stop.sh from another terminal.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh
cd "$QNX_IMAGE_DIR"
exec mkqnximage --run
