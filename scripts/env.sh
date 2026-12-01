# Load the QNX SDP 8.0 tools into this terminal.
# Usage (from the repo root):   source scripts/env.sh
#
# Override if your setup differs:
#   QNX_SDP          path to SDP 8.0           (default: ~/qnx800)
#   QNX_TARGET_HOST  how to ssh to the target  (default: "qnx" alias from ~/.ssh/config,
#                                               or e.g. qnxuser@192.168.122.146)
#   QNX_TARGET_DIR   where programs go on QNX  (default: /data/home/qnxuser/qnx-hackathon)

if [ -n "${BASH_SOURCE[0]}" ] && [ "${BASH_SOURCE[0]}" = "$0" ]; then
    echo "Run this with 'source scripts/env.sh', not './scripts/env.sh'." >&2
    exit 1
fi

export QNX_SDP="${QNX_SDP:-$HOME/qnx800}"
if [ ! -f "$QNX_SDP/qnxsdp-env.sh" ]; then
    echo "QNX SDP not found at $QNX_SDP (set QNX_SDP=/path/to/qnx800)" >&2
    return 1
fi
. "$QNX_SDP/qnxsdp-env.sh" >/dev/null

export QNX_IMAGE_DIR="${QNX_IMAGE_DIR:-$QNX_SDP/images/qemu/qemu}"
export QNX_TARGET_HOST="${QNX_TARGET_HOST:-qnx}"
export QNX_TARGET_DIR="${QNX_TARGET_DIR:-/data/home/qnxuser/qnx-hackathon}"

echo "QNX tools loaded from $QNX_SDP | target: $QNX_TARGET_HOST:$QNX_TARGET_DIR"
