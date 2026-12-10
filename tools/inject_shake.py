#!/usr/bin/env python3
"""inject_shake.py — stream shaking data to sensord on QNX (UDP 47002).

A synthetic earthquake record: quiet road noise, a weak P-wave, then strong
S-wave shaking that decays. 100 Hz samples, 20 per packet (5 packets/s),
sent in real time.

Examples (WSL2 host):
    tools/inject_shake.py                         # quiet 2 s, P at 2 s, S at 5 s, peak 0.3 g
    tools/inject_shake.py --s-at 16 --peak 0.4    # S-wave 16 s from now
    tools/inject_shake.py --quiet 20              # only road noise for 20 s
    tools/inject_shake.py --freeze-at 6           # sensor stops sending at 6 s (stale test)
    tools/inject_shake.py --source 2              # as a roadside station

Times are seconds from start.
"""
import argparse
import math
import os
import random
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qs_wire as w  # noqa: E402
from inject_alerts import qnx_host, cached_offset_ms  # noqa: E402

RATE = 100


def accel_at(t, a):
    """Acceleration magnitude in g at time t (s) for the synthetic record."""
    g = abs(random.gauss(0, 0.003))                      # road noise
    if a.quiet is None:
        if a.p_at <= t < a.s_at:                         # P-wave: weak, high frequency
            g += 0.03 * abs(math.sin(2 * math.pi * 6 * t)) * min(1, (t - a.p_at) / 0.5)
        if t >= a.s_at:                                  # S-wave: strong, decaying
            dt = t - a.s_at
            env = min(1, dt / 1.0) * math.exp(-max(0, dt - a.strong) / 4.0)
            g += a.peak * env * abs(math.sin(2 * math.pi * 1.5 * t)) * (0.7 + 0.3 * random.random())
    return g


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--host')
    ap.add_argument('--port', type=int, default=w.PORT_SHAKE)
    ap.add_argument('--source', type=int, default=w.SRC_OWN_IMU)
    ap.add_argument('--p-at', type=float, default=2.0)
    ap.add_argument('--s-at', type=float, default=5.0)
    ap.add_argument('--peak', type=float, default=0.3, help='S-wave peak, g')
    ap.add_argument('--strong', type=float, default=10.0, help='seconds of full-strength shaking')
    ap.add_argument('--duration', type=float, default=None, help='total seconds (default: until it has decayed)')
    ap.add_argument('--quiet', type=float, default=None, help='send only road noise for N seconds')
    ap.add_argument('--freeze-at', type=float, default=None, help='stop sending at this time (stale test)')
    ap.add_argument('--no-sync', action='store_true')
    a = ap.parse_args()

    host = a.host or qnx_host()
    if not host:
        sys.exit('Cannot find the QNX address. Use --host <ip>.')
    offset = 0 if a.no_sync else cached_offset_ms()
    duration = a.quiet if a.quiet is not None else (a.duration or a.s_at + a.strong + 20)

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    n = w.SHAKE_SAMPLES
    seq = int((time.time() - 1.7e9) * 10)  # fits 32 bits, keeps increasing across runs
    start = time.time()
    print(f'shaking -> {host}:{a.port}, source {a.source}, {duration:.0f} s'
          + ('' if a.quiet is not None else f', P at {a.p_at:.0f} s, S at {a.s_at:.0f} s, peak {a.peak} g'))
    k = 0
    last_shown = -1
    while True:
        t0 = k * n / RATE
        if t0 >= duration:
            break
        if a.freeze_at is not None and t0 >= a.freeze_at:
            print(f'{t0:5.1f} s  sensor FROZEN (no more packets)')
            break
        samples = [accel_at(t0 + i / RATE, a) for i in range(n)]
        seq += 1
        sock.sendto(w.pack_shake(source=a.source, rate_hz=RATE, seq=seq,
                                 t0_ms=w.now_ms(offset), samples=samples), (host, a.port))
        if int(t0) != last_shown:
            last_shown = int(t0)
            print(f'{t0:5.1f} s  peak {max(samples):.3f} g')
        k += 1
        sleep = start + k * n / RATE - time.time()
        if sleep > 0:
            time.sleep(sleep)


if __name__ == '__main__':
    main()
