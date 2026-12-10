#!/usr/bin/env python3
"""inject_shake.py — stream the car's motion-sensor data to sensord on QNX (UDP 47002).

Signed horizontal acceleration in g, 100 Hz, 20 samples per packet (5 packets/s),
sent in real time. Three kinds of input:

  built-in      a simple synthetic earthquake: road noise, weak P-wave, strong S-wave
  --event KIND  one event from the generator the AI was trained with (qs_synth.c):
                quake pothole speed_bump rough_road rail_joints braking door_slam
  --replay CSV  a recorded file: a real earthquake from OpenEEW
                (tools/ai/data/openeew/*.csv, scaled with --peak) or a "t_s,g" file

Examples (WSL2 host):
    tools/inject_shake.py                         # quiet 2 s, P at 2 s, S at 5 s, peak 0.3 g
    tools/inject_shake.py --s-at 16 --peak 0.4    # S-wave 16 s from now
    tools/inject_shake.py --event pothole --amp 0.4        # the AI should say "road"
    tools/inject_shake.py --event speed_bump --amp 0.3
    tools/inject_shake.py --replay tools/ai/data/openeew/oaxaca2020_015.csv --peak 0.3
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
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qs_wire as w  # noqa: E402
from inject_alerts import qnx_host, cached_offset_ms  # noqa: E402

RATE = 100
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def builtin_record(a, duration):
    """Simple synthetic earthquake (signed): sums of sines with random phases."""
    rnd = random.Random(a.seed)
    p_tones = [(rnd.uniform(4, 10), rnd.uniform(0, 6.28)) for _ in range(6)]
    s_tones = [(rnd.uniform(0.5, 4), rnd.uniform(0, 6.28)) for _ in range(10)]
    out = []
    for i in range(int(duration * RATE)):
        t = i / RATE
        g = rnd.gauss(0, 0.004)                              # road noise
        if a.quiet is None:
            if a.p_at <= t:                                  # P-wave: weak, higher frequency
                e = min(1, (t - a.p_at) / 0.5) * (1 if t < a.s_at else math.exp(-(t - a.s_at) / 3))
                g += 0.1 * a.peak * e * sum(math.sin(2 * math.pi * f * t + ph) for f, ph in p_tones) / 3
            if t >= a.s_at:                                  # S-wave: strong, slower, decaying
                dt = t - a.s_at
                env = min(1, dt / 1.5) ** 2 * math.exp(-max(0, dt - a.strong) / 4.0)
                g += a.peak * env * sum(math.sin(2 * math.pi * f * t + ph) for f, ph in s_tones) / 4.5
        out.append(g)
    return out


def event_record(a):
    """One event from the training generator (build/host/synth_event)."""
    exe = os.path.join(ROOT, 'build', 'host', 'synth_event')
    if not os.path.exists(exe):
        subprocess.run(['make', '-s', '-C', os.path.join(ROOT, 'tools', 'ai'), 'synth'], check=True)
    total = a.lead + (a.duration or 25)
    txt = subprocess.run([exe, a.event, str(a.amp), str(a.seed), str(a.lead), str(total)],
                         check=True, capture_output=True, text=True).stdout
    print(txt.splitlines()[0])
    return [float(l.split(',')[1]) for l in txt.splitlines() if l and l[0] != '#']


def replay_record(a):
    """A CSV file: OpenEEW 't_s,x,y,z' in gal (scaled to --peak g) or 't_s,g'."""
    t, x, gal = [], [], False
    with open(a.replay) as f:
        for line in f:
            if line.startswith('#'):
                if 'OpenEEW' in line:
                    print(line.strip())
                continue
            p = line.strip().split(',')
            if len(p) >= 2:
                gal = len(p) > 2
                t.append(float(p[0]))
                x.append(float(p[1 + a.axis]) if gal else float(p[1]))
    if gal:                                                  # OpenEEW: gal, remove offset
        pre = [v for tt, v in zip(t, x) if tt < 0] or x
        m = sum(pre) / len(pre)
        x = [(v - m) / 981.0 for v in x]
    peak_i = max(range(len(x)), key=lambda i: abs(x[i]))
    t_from = t[peak_i] - a.before if a.before is not None else t[0]
    t_from = max(t[0], t_from)
    out, j, tt = [], 0, t_from
    t_to = t_from + (a.duration or (t[-1] - t_from))
    while tt < min(t_to, t[-1]):                             # linear resample to 100 Hz
        while j < len(t) - 2 and t[j + 1] < tt:
            j += 1
        fr = (tt - t[j]) / (t[j + 1] - t[j]) if t[j + 1] > t[j] else 0
        out.append((1 - fr) * x[j] + fr * x[j + 1])
        tt += 1 / RATE
    if a.peak_set:
        k = a.peak / max(abs(v) for v in out)
        out = [v * k for v in out]
    print(f'replay {os.path.basename(a.replay)}: {len(out) / RATE:.0f} s, peak {max(abs(v) for v in out):.3f} g'
          f', strongest moment at {t[peak_i] - t_from:.0f} s')
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--host')
    ap.add_argument('--port', type=int, default=w.PORT_SHAKE)
    ap.add_argument('--source', type=int, default=w.SRC_OWN_IMU)
    ap.add_argument('--p-at', type=float, default=2.0)
    ap.add_argument('--s-at', type=float, default=5.0)
    ap.add_argument('--peak', type=float, default=None, help='peak, g (built-in: 0.3; replay: rescale to this)')
    ap.add_argument('--strong', type=float, default=10.0, help='seconds of full-strength shaking')
    ap.add_argument('--duration', type=float, default=None, help='seconds to send')
    ap.add_argument('--quiet', type=float, default=None, help='send only road noise for N seconds')
    ap.add_argument('--event', help='quake pothole speed_bump rough_road rail_joints braking door_slam')
    ap.add_argument('--amp', type=float, default=0.3, help='--event amplitude, g')
    ap.add_argument('--lead', type=float, default=5.0, help='--event: seconds of driving before it')
    ap.add_argument('--replay', help='CSV file to replay')
    ap.add_argument('--axis', type=int, default=0, help='--replay OpenEEW axis: 0=x 1=y')
    ap.add_argument('--before', type=float, default=25.0, help='--replay: start this long before the peak')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--freeze-at', type=float, default=None, help='stop sending at this time (stale test)')
    ap.add_argument('--no-sync', action='store_true')
    a = ap.parse_args()
    a.peak_set = a.peak is not None
    if a.peak is None:
        a.peak = 0.3

    host = a.host or qnx_host()
    if not host:
        sys.exit('Cannot find the QNX address. Use --host <ip>.')
    offset = 0 if a.no_sync else cached_offset_ms()

    if a.replay:
        rec = replay_record(a)
        what = 'replay'
    elif a.event:
        rec = event_record(a)
        what = f'{a.event} at {a.lead:.0f} s'
    else:
        duration = a.quiet if a.quiet is not None else (a.duration or a.s_at + a.strong + 20)
        rec = builtin_record(a, duration)
        what = 'road noise' if a.quiet is not None else f'P at {a.p_at:.0f} s, S at {a.s_at:.0f} s, peak {a.peak} g'

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    n = w.SHAKE_SAMPLES
    seq = int((time.time() - 1.7e9) * 10)  # fits 32 bits, keeps increasing across runs
    print(f'shaking -> {host}:{a.port}, source {a.source}, {len(rec) / RATE:.0f} s, {what}')
    start = time.time()
    last_shown = -1
    for k in range(len(rec) // n):
        t0 = k * n / RATE
        if a.freeze_at is not None and t0 >= a.freeze_at:
            print(f'{t0:5.1f} s  sensor FROZEN (no more packets)')
            break
        samples = rec[k * n:(k + 1) * n]
        seq += 1
        sock.sendto(w.pack_shake(source=a.source, rate_hz=RATE, seq=seq,
                                 t0_ms=w.now_ms(offset), samples=samples), (host, a.port))
        if int(t0) != last_shown:
            last_shown = int(t0)
            print(f'{t0:5.1f} s  peak {max(abs(s) for s in samples):.3f} g')
        sleep = start + (k + 1) * n / RATE - time.time()
        if sleep > 0:
            time.sleep(sleep)


if __name__ == '__main__':
    main()
