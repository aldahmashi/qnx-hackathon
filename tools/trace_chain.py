#!/usr/bin/env python3
"""trace_chain.py — follow a warning through QNX message passing in a kernel trace.

Reads `traceprinter` text output and a pid map ("name pid" lines). Uses the
kernel's COMM events (SND_MESSAGE / REC_MESSAGE / REPLY_MESSAGE, which name
the server process) plus THRUNNING (which thread runs on each CPU) to show:

    io-sock -> alertd   (UDP packet delivered: on QNX the network stack is a
                         message-passing server too)
    alertd  -> smrmd    (accepted warning, QS_MSG_ALERT)
    smrmd   -> vehicled (first driving command, QS_MSG_CMD)

    tools/trace_chain.py evidence/trace_warning.txt evidence/trace_pids.txt
"""
import re
import sys

text, pidfile = sys.argv[1], sys.argv[2]
name_of = {}
for line in open(pidfile):
    parts = line.split()
    if len(parts) >= 2 and parts[1].isdigit():
        name_of[int(parts[1])] = parts[0].lstrip('./').split('/')[-1]
pid_of = {v: k for k, v in name_of.items()}
for need in ('alertd', 'smrmd', 'vehicled'):
    if need not in pid_of:
        sys.exit(f'{need} is not in {pidfile}')

cps, cur, ev = None, {}, []
pat = re.compile(r't:0x([0-9a-f]+) CPU:(\d+) (\w+)\s*:(\S+)\s*(.*)')
for line in open(text, errors='replace'):
    if 'TRACE_CYCLES_PER_SEC' in line:
        cps = int(line.split('::')[1])
        continue
    m = pat.match(line)
    if not m:
        continue
    t, cpu, cls, kind, rest = int(m.group(1), 16), int(m.group(2)), m.group(3), m.group(4), m.group(5)
    p = re.search(r'pid:(\d+)', rest)
    if cls == 'THREAD' and kind == 'THRUNNING' and p:
        cur[cpu] = int(p.group(1))
    elif cls == 'COMM' and kind in ('SND_MESSAGE', 'REC_MESSAGE', 'REPLY_MESSAGE') and p:
        ev.append((t, cpu, cur.get(cpu), kind, int(p.group(1))))

def nm(pid):
    return name_of.get(pid, f'pid {pid}')

# 1. alertd -> smrmd: SND_MESSAGE made by alertd to smrmd's pid
i0 = next((i for i, e in enumerate(ev) if e[3] == 'SND_MESSAGE' and e[2] == pid_of['alertd']
           and e[4] == pid_of['smrmd']), None)
if i0 is None or not cps:
    sys.exit('no alertd -> smrmd message in this trace (did a warning arrive while tracing?)')
t0 = ev[i0][0]
us = lambda t: (t - t0) / cps * 1e6

# the UDP packet: io-sock's last reply to alertd before t0 (alertd's recvfrom returning)
pkt = None
if 'io-sock' in pid_of:
    pkt = next((e for e in reversed(ev[:i0]) if e[3] == 'REPLY_MESSAGE' and e[2] == pid_of['io-sock']
                and e[4] == pid_of['alertd']), None)

print('Warning path through QNX message passing (kernel trace, t = 0: alertd sends the warning to smrmd)')
rows = []
if pkt:
    rows.append((pkt[0], pkt[1], 'io-sock -> alertd: UDP packet delivered (the network stack is a QNX server too)'))
rows.append((t0, ev[i0][1], 'alertd -> smrmd: MsgSend(accepted warning)'))
got_smr = next((e for e in ev[i0:] if e[3] == 'REC_MESSAGE' and e[4] == pid_of['smrmd']), None)
if got_smr:
    rows.append((got_smr[0], got_smr[1], 'smrmd receives it (MsgReceive returns)'))
cmd = next((e for e in ev[i0:] if e[3] == 'SND_MESSAGE' and e[2] == pid_of['smrmd']
            and e[4] == pid_of['vehicled']), None)
if cmd:
    rows.append((cmd[0], cmd[1], 'smrmd -> vehicled: MsgSend(first command: hazards on, slow down)'))
    got_veh = next((e for e in ev if e[0] >= cmd[0] and e[3] == 'REC_MESSAGE' and e[4] == pid_of['vehicled']), None)
    if got_veh:
        rows.append((got_veh[0], got_veh[1], 'vehicled receives the command'))
for t, cpu, what in sorted(rows):
    print(f'{us(t):9.1f} us  cpu {cpu}  {what}')
if pkt and cmd:
    print(f'=> network packet to driving command: {us(cmd[0]) - us(pkt[0]):.1f} us')
