#!/usr/bin/env python3
"""inject_alerts.py — send test earthquake warnings to alertd on QNX.

Examples (run on the WSL2 host):
    tools/inject_alerts.py valid                 # one good warning, S-wave in 15 s
    tools/inject_alerts.py valid --eta 8 --intensity 6
    tools/inject_alerts.py cancel --event 1      # official cancel of event 1
    tools/inject_alerts.py stale                 # issued 5 s ago   -> REJECT stale
    tools/inject_alerts.py replay                # same seq twice   -> 2nd is REJECT replay
    tools/inject_alerts.py fake                  # unapproved sender -> REJECT
    tools/inject_alerts.py garbage               # wrong magic      -> REJECT
    tools/inject_alerts.py all                   # every case, in order
    tools/inject_alerts.py peer                  # another QuakeStop car (id 101) felt a quake

The QNX address is found from `ssh -G qnx` unless --host is given.
The QNX VM clock drifts from the host clock (no time sync on the VM), so the
injector measures the offset over ssh before sending (cached for 3 s in
tools/.qnx_offset). Use --offset-ms N to set it by hand, --no-sync to skip.
"""
import argparse
import os
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qs_wire as w  # noqa: E402

SEQ_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '.inject_seq')
OFFSET_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '.qnx_offset')


def qnx_host():
    try:
        out = subprocess.run(['ssh', '-G', 'qnx'], capture_output=True, text=True, timeout=5).stdout
        for line in out.splitlines():
            if line.startswith('hostname '):
                return line.split()[1]
    except (OSError, subprocess.TimeoutExpired):
        pass
    return None


def measure_offset_ms():
    """QNX clock minus host clock, in ms (QNX has no `date`; use its python3)."""
    t0 = time.time()
    out = subprocess.run(['ssh', 'qnx', 'python3 -c "import time;print(time.time())"'],
                         capture_output=True, text=True, timeout=10).stdout
    t1 = time.time()
    return int((float(out.strip()) - (t0 + t1) / 2) * 1000)


def cached_offset_ms():
    """Measured offset, re-measured if the cached value is older than 3 s.
    (The WSL2 and QEMU clocks jump against each other by ~1.2 s several times a
    minute, and alertd rejects warnings older than 2 s, so a long cache fails.)"""
    try:
        t, off = open(OFFSET_FILE).read().split()
        if 0 <= time.time() - float(t) < 3:
            return int(off)
    except (OSError, ValueError):
        pass
    off = measure_offset_ms()
    open(OFFSET_FILE, 'w').write(f'{time.time()} {off}')
    return off


def next_seq():
    """Sequence numbers must keep increasing across runs (alertd remembers them)."""
    try:
        seq = int(open(SEQ_FILE).read().strip()) + 1
    except (OSError, ValueError):
        seq = int(time.time())          # start high so a fresh file still works
    open(SEQ_FILE, 'w').write(str(seq))
    return seq


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('case', choices=['valid', 'cancel', 'stale', 'replay', 'fake', 'garbage', 'all', 'peer'])
    ap.add_argument('--host', help='QNX IP address (default: from ssh config "qnx")')
    ap.add_argument('--port', type=int, default=w.PORT_ALERT)
    ap.add_argument('--event', type=int, default=1, help='event id')
    ap.add_argument('--eta', type=float, default=15.0, help='seconds until S-wave arrives')
    ap.add_argument('--intensity', type=float, default=5.5, help='predicted intensity 0..7')
    ap.add_argument('--mag', type=float, default=7.0, help='magnitude')
    ap.add_argument('--source', type=int, default=w.SRC_OFFICIAL)
    ap.add_argument('--offset-ms', type=int, default=None, help='QNX clock minus host clock (default: measure)')
    ap.add_argument('--no-sync', action='store_true', help='assume the clocks agree (offset 0)')
    a = ap.parse_args()

    host = a.host or qnx_host()
    if not host:
        sys.exit('Cannot find the QNX address. Use --host <ip> (see scripts/qnx-ip.sh).')
    if a.offset_ms is None:
        a.offset_ms = 0 if a.no_sync else cached_offset_ms()
    print(f'QNX clock offset: {a.offset_ms:+d} ms')

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def send(label, pkt):
        sock.sendto(pkt, (host, a.port))
        print(f'sent {label:8s} -> {host}:{a.port} ({len(pkt)} bytes)')

    def alert(**kw):
        now = w.now_ms(a.offset_ms)
        args = dict(source_id=a.source, seq=next_seq(), event_id=a.event,
                    issued_ms=now, origin_ms=now - 2000,          # detected 2 s after origin
                    magnitude=a.mag, pred_intensity=a.intensity,
                    s_arrival_ms=int(a.eta * 1000) + 2000)
        args.update(kw)
        return w.pack_alert(**args)

    cases = ['stale', 'replay', 'fake', 'garbage', 'valid'] if a.case == 'all' else [a.case]
    for c in cases:
        if c == 'valid':
            send('valid', alert())
        elif c == 'cancel':
            send('cancel', alert(cancel=True))
        elif c == 'stale':
            old = w.now_ms(a.offset_ms) - 5000
            send('stale', alert(issued_ms=old, origin_ms=old - 2000))
        elif c == 'replay':
            pkt = alert(event_id=a.event + 100, pred_intensity=3.0)   # low intensity: no stop
            send('replay#1', pkt)
            time.sleep(0.2)
            send('replay#2', pkt)
        elif c == 'fake':
            send('fake', alert(source_id=999))
        elif c == 'peer':
            # like aid's peer warning: the car felt it just now, measured intensity, no ETA
            now = w.now_ms(a.offset_ms)
            send('peer', alert(source_id=101 if a.source == w.SRC_OFFICIAL else a.source,
                               issued_ms=now, origin_ms=now - 2300, magnitude=0.0,
                               s_arrival_ms=0))
        elif c == 'garbage':
            send('garbage', b'\x00' * w.ALERT.size)
        time.sleep(0.3)


if __name__ == '__main__':
    main()
