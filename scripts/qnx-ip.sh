#!/usr/bin/env bash
# Print the running QNX VM's IP address, and warn if ~/.ssh/config points elsewhere.
set -euo pipefail
cd "$(dirname "$0")/.."
source scripts/env.sh >/dev/null
cd "$QNX_IMAGE_DIR"
ip=$(mkqnximage --getip 2>/dev/null | grep -Eo '([0-9]{1,3}\.){3}[0-9]{1,3}' | head -1 || true)
if [ -z "$ip" ]; then
    ip=$(virsh -c qemu:///system net-dhcp-leases default 2>/dev/null \
         | grep -Eo '([0-9]{1,3}\.){3}[0-9]{1,3}' | tail -1 || true)
fi
if [ -z "$ip" ]; then
    echo "Could not find the QNX IP. Is QNX running? (scripts/qnx-start.sh)" >&2
    exit 1
fi
echo "$ip"

configured=$(ssh -G qnx 2>/dev/null | awk '/^hostname /{print $2}')
if [ -n "$configured" ] && [ "$configured" != "qnx" ] && [ "$configured" != "$ip" ]; then
    echo "Note: ~/.ssh/config 'Host qnx' uses $configured; update HostName to $ip" >&2
fi
