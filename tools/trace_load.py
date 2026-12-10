#!/usr/bin/env python3
"""CPU share per process and CPU from a traceprinter text file.

Usage: trace_load.py trace.txt pids.txt [process-name ...]

For each CPU, the time between two THRUNNING events belongs to the thread that
started running at the first one. It prints, per CPU, which share of the traced
time went to each named process (default: cpuhog and the QuakeStop daemons).
Used to show that the CPU hog really kept every CPU busy during
evidence/trace_warning_hog.kev."""
import re
import sys
from collections import defaultdict

text, pidfile = sys.argv[1], sys.argv[2]
want = sys.argv[3:] or ['cpuhog', 'superd', 'vehicled', 'smrmd', 'alertd', 'sensord', 'telemd', 'aid']

names = {}                                  # pid -> short process name
for line in open(pidfile):
    parts = line.split()
    if len(parts) >= 2 and parts[-1].isdigit():
        names[int(parts[-1])] = parts[0].rsplit('/', 1)[-1]

ev = re.compile(r'^t:0x([0-9a-f]+) CPU:(\d+) THREAD\s+:THRUNNING\s+pid:(\d+)')
created = re.compile(r'^\s+pid:(\d+)')
cname = re.compile(r'^\s+name:(\S+)')
cps = 1.0
last = {}                                   # cpu -> (t, pid)
busy = defaultdict(lambda: defaultdict(int))
first_t = last_t = None
pending_pid = None
for line in open(text, errors='replace'):
    if 'TRACE_CYCLES_PER_SEC' in line:
        cps = float(line.split()[-1])
        continue
    m = created.match(line)
    if m:
        pending_pid = int(m.group(1))
        continue
    m = cname.match(line)
    if m and pending_pid:
        names[pending_pid] = m.group(1).rsplit('/', 1)[-1]
        pending_pid = None
        continue
    m = ev.match(line)
    if not m:
        continue
    t, cpu, pid = int(m.group(1), 16), int(m.group(2)), int(m.group(3))
    first_t = t if first_t is None else first_t
    last_t = t
    if cpu in last:
        t0, p0 = last[cpu]
        busy[cpu][p0] += t - t0
    last[cpu] = (t, pid)

span = (last_t - first_t) if first_t is not None else 0
if not span:
    sys.exit('no THRUNNING events found')
print(f'CPU time per process over the whole trace ({span / cps:.2f} s), from THRUNNING events')
print('cpu  ' + ''.join(f'{n:>9}' for n in want))
for cpu in sorted(busy):
    row = defaultdict(int)
    for pid, cyc in busy[cpu].items():
        row[names.get(pid, '?')] += cyc
    print(f'{cpu:>3}  ' + ''.join(f'{100.0 * row[n] / span:>8.1f}%' for n in want))
