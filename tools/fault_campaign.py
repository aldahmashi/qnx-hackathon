#!/usr/bin/env python3
"""fault_campaign.py — inject faults during real QuakeStop stops on QNX, many times.

Each run: restart QuakeStop with the car at 700 m, 60 km/h on the Bay Bridge
route; send an earthquake warning (S-wave in 8 s) and shaking from 7 s on;
at a random moment 0.3-10 s after the warning inject ONE fault through
/dev/quakestop/ctl; wait until the car is held (HOLD); record where it
stopped, and superd's detection and restart times from the QNX log.

    tools/fault_campaign.py -n 50                  # 50 runs per fault (about 1 h)
    tools/fault_campaign.py -n 3 --faults kill_smrmd
Writes evidence/fault_campaign.txt and evidence/fault_campaign.csv.

Without faults the car stops at ~864.5 m. The bridge's no-stop zone starts at
870 m (30 m margin before the deck at 900 m); the overpass zone is behind.
"""
import argparse
import csv
import os
import random
import re
import statistics
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FAULTS = {
    'none':          None,
    'kill_smrmd':    'kill smrmd',      # decision core crashes
    'freeze_vehicled': 'stop vehicled', # car controller hangs (SIGSTOP)
    'kill_vehicled': 'kill vehicled',   # car controller crashes
    'kill_aid':      'kill aid',        # the AI crashes
    'kill_alertd':   'kill alertd',     # warning gateway crashes
}
ZONE_START = 870.0          # bridge no-stop zone (route metres)


def ssh(cmd, timeout=15):
    r = subprocess.run(['ssh', '-o', 'BatchMode=yes', 'qnx', cmd], capture_output=True, text=True, timeout=timeout)
    return r.stdout


def status(full=False):
    try:
        out = ssh('cat /dev/quakestop/status', timeout=5)
    except subprocess.TimeoutExpired:
        out = ''
    if full:
        return out
    st = re.search(r'^state\s+(\S+)', out, re.M)
    pos = re.search(r'^car\s+pos\s+([-\d.]+) m, speed ([-\d.]+)', out, re.M)
    return (st.group(1) if st else '?', float(pos.group(1)) if pos else float('nan'),
            float(pos.group(2)) if pos else float('nan'))


def one_run(fault, rng):
    subprocess.run([os.path.join(ROOT, 'scripts', 'qs-restart.sh'), 'baybridge.route', '700', '60'],
                   capture_output=True, timeout=60)
    time.sleep(1.0)
    # fresh QNX clock offset for every run (the VM clock jumps after a host pause)
    try:
        os.remove(os.path.join(HERE, '.qnx_offset'))
    except OSError:
        pass
    sys.path.insert(0, HERE)
    import inject_alerts
    inject_alerts.cached_offset_ms()
    py = sys.executable
    t0 = time.time()
    al = subprocess.Popen([py, os.path.join(HERE, 'inject_alerts.py'), 'valid', '--eta', '8'],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    sh = subprocess.Popen([py, os.path.join(HERE, 'inject_shake.py'), '--s-at', '7', '--peak', '0.3'],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t_fault = rng.uniform(0.3, 10.0) if FAULTS[fault] else None
    fault_state = ''
    if t_fault is not None:
        time.sleep(max(0.0, t0 + t_fault - time.time()))
        fault_state = status()[0]
        ssh(f'echo "{FAULTS[fault]}" > /dev/quakestop/ctl')
    state, pos, v = '?', float('nan'), float('nan')
    while time.time() - t0 < 45:
        state, pos, v = status()
        if state in ('HOLD', 'LEAVE_READY', 'RESUME'):
            break
        time.sleep(0.5)
    t_hold = time.time() - t0
    al.wait(); sh.kill()
    log = ssh("grep -E 'RESTART|FROZEN|TIMING|-> HOLD|-> STOPPING|PLAN|cannot|paused|blaming|REJECT' /tmp/qs.log")
    restarted = re.findall(r'RESTART (\S+) \(', log)
    paused = [int(x) for x in re.findall(r'whole system paused for (\d+) ms', log)]
    rejects = re.findall(r'REJECT from \S+: ([a-z /]+) \(', log)
    spawn = [int(x) for x in re.findall(r'RESTART \S+ \([^)]*\), restart #\d+, spawn took (\d+) us', log)]
    frozen = [int(x) for x in re.findall(r'FROZEN \(no heartbeat for (\d+) ms\)', log)
              if int(x) < 600000]   # superd before 15 Dec could log a wrapped value (2^64-2)
    timing = [int(x) for x in re.findall(r'first safety command sent: (\d+) us', log)]
    return {
        'fault': fault, 't_fault_s': round(t_fault, 2) if t_fault is not None else '',
        'state_at_fault': fault_state, 'final_state': state,
        'held': state in ('HOLD', 'LEAVE_READY', 'RESUME'),
        'stop_m': round(pos, 1), 'safe': state in ('HOLD', 'LEAVE_READY', 'RESUME') and pos < ZONE_START,
        't_hold_s': round(t_hold, 1), 'restarts': len(spawn),
        'spawn_us': spawn[0] if spawn else '', 'frozen_detect_ms': frozen[0] if frozen else '',
        'warn_to_cmd_us': timing[0] if timing else '',
        'restarted': ' '.join(restarted), 'vm_pause_ms': max(paused) if paused else '',
        'rejected': ' '.join(r.strip() for r in rejects),
    }


def summary(rows, faults):
    lines = ['QuakeStop fault campaign on QNX 8.0 (Bay Bridge route, car at 700 m, 60 km/h)',
             'Each run: warning (S-wave in 8 s) + shaking from 7 s; one fault through /dev/quakestop/ctl',
             'at a random moment 0.3-10 s after the warning. Safe = held, before the bridge no-stop zone (870 m).',
             '']
    hdr = f"{'fault':<17}{'runs':>5}{'held':>7}{'safe':>7}{'stop m (min-max)':>20}{'restart ms (median/max)':>26}{'freeze found ms':>17}"
    lines += [hdr, '-' * len(hdr)]
    for f in faults:
        rs = [r for r in rows if r['fault'] == f]
        if not rs:
            continue
        held = sum(r['held'] for r in rs)
        safe = sum(r['safe'] for r in rs)
        stops = [r['stop_m'] for r in rs if r['held']]
        sp = [r['spawn_us'] / 1000 for r in rs if r['spawn_us'] != '']
        fr = [r['frozen_detect_ms'] for r in rs if r['frozen_detect_ms'] != '']
        rng_txt = f"{min(stops):.1f}-{max(stops):.1f}" if stops else '-'
        sp_txt = f"{statistics.median(sp):.2f} / {max(sp):.2f}" if sp else '-'
        fr_txt = f"{statistics.median(fr):.0f}-{max(fr):.0f}" if fr else '-'
        lines.append(f"{f:<17}{len(rs):>5}{held:>7}{safe:>7}{rng_txt:>20}{sp_txt:>26}{fr_txt:>17}")
    lines += ['', 'Fault moment: state of the car when the fault was injected (per fault):']
    for f in faults:
        rs = [r for r in rows if r['fault'] == f and r['state_at_fault']]
        if rs:
            cnt = {}
            for r in rs:
                cnt[r['state_at_fault']] = cnt.get(r['state_at_fault'], 0) + 1
            lines.append(f"  {f:<17} " + ', '.join(f'{k} {v}' for k, v in sorted(cnt.items())))
    lines += ['', 'Processes restarted (all runs of a fault together):']
    for f in faults:
        cnt = {}
        for r in rows:
            if r['fault'] == f:
                for n in r['restarted'].split():
                    cnt[n] = cnt.get(n, 0) + 1
        lines.append(f"  {f:<17} " + (', '.join(f'{k} {v}' for k, v in sorted(cnt.items())) or 'none'))
    paused = [r for r in rows if r['vm_pause_ms'] != '']
    lines.append(f"Runs where superd saw the whole VM paused (host load, not a QuakeStop fault): {len(paused)}"
                 + (f" (longest {max(r['vm_pause_ms'] for r in paused)} ms)" if paused else ''))
    rej = [r for r in rows if r['rejected']]
    lines.append(f"Runs with a rejected warning: {len(rej)}")
    bad = [r for r in rows if not r['safe']]
    lines += ['', f'Runs not safe: {len(bad)}']
    for r in bad:
        lines.append(f"  {r}")
    return '\n'.join(lines) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('-n', type=int, default=50, help='runs per fault')
    ap.add_argument('--faults', default='none,kill_smrmd,freeze_vehicled,kill_aid',
                    help='comma list of: ' + ', '.join(FAULTS))
    ap.add_argument('--seed', type=int, default=20261211)
    ap.add_argument('--out', default=os.path.join(ROOT, 'evidence', 'fault_campaign'))
    a = ap.parse_args()
    faults = a.faults.split(',')
    for f in faults:
        if f not in FAULTS:
            sys.exit(f'unknown fault {f}')
    rng = random.Random(a.seed)
    rows = []
    plan = [f for _ in range(a.n) for f in faults]        # interleaved: drift hits every fault alike
    for k, f in enumerate(plan):
        r = one_run(f, rng)
        rows.append(r)
        print(f"[{k + 1}/{len(plan)}] {f:<16} fault at {r['t_fault_s'] or '-':>5} s ({r['state_at_fault'] or '-':<8}) "
              f"-> {r['final_state']:<11} at {r['stop_m']:7.1f} m  restart {r['spawn_us'] or '-'} us "
              f"{'' if r['safe'] else ' NOT SAFE'}", flush=True)
        with open(a.out + '.csv', 'w', newline='') as fh:
            w = csv.DictWriter(fh, fieldnames=list(rows[0]))
            w.writeheader()
            w.writerows(rows)
    text = summary(rows, faults)
    open(a.out + '.txt', 'w').write(text)
    print('\n' + text)


if __name__ == '__main__':
    main()
