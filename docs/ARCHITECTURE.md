# Architecture: QuakeStop

Full design and reasoning: [QUAKESTOP_DESIGN.md](QUAKESTOP_DESIGN.md). This page is the engineering map: what runs where, who talks to whom, and the contracts between parts.

## Layers

```
┌─────────────────────────── Host: WSL2 Ubuntu (Python) ───────────────────────────┐
│ tools/inject_alerts.py   tools/inject_shake.py   tools/dashboard.py  scripts/evidence.sh │
│        │ UDP :47001             │ UDP :47002            ▲ UDP :47010 (JSON lines) │
└────────┼────────────────────────┼───────────────────────┼─────────────────────────┘
         ▼                        ▼                       │
┌─────────────────────────── Target: QNX 8.0 on QEMU ─────┼─────────────────────────┐
│  alertd ──MsgSend──┐   sensord ──MsgSend──┬──► aid      │                          │
│                    ▼                      ▼      │ MsgSend                         │
│                  smrmd  ◄─────────────────┴──────┘      │                          │
│     (100 Hz timer pulse, libquakestop)                  │                          │
│                    │ MsgSend (only path to the car)     │                          │
│                    ▼                                    │                          │
│                 vehicled ──writes──►  /qs_state  ──reads──► telemd (/dev/quakestop)│
│                                    (shared memory)                                 │
│  superd: spawns all, restarts on exit, watches heartbeats in /qs_state             │
│  qs_sim: batch simulator (same libquakestop), used by `make evidence`              │
└────────────────────────────────────────────────────────────────────────────────────┘
```

## Processes

| Process | Priority (SCHED_FIFO) | Responsibility | Receives from | Sends to |
|---|---|---|---|---|
| `superd` | 62 | Create `/qs_state` and `/qs_ai` (pids for `/ctl`), spawn in order, restart on child exit (crash-loop back-off), freeze detection via heartbeats. If started with sudo: starts `telemd`, hands the shared memory to the user, grants only the memory-lock ability, drops root | child exits (`waitpid`), `/qs_state` | stdout log |
| `vehicled` | 60 | Car + follower physics, braking limits, **200 ms timeout rule**, the only actor on speed | `smrmd` (MsgSend `QS_MSG_CMD`) | `/qs_state` |
| `smrmd` | 55 | Decision core: state machine, stop-place rules, voting. Runs a tick at once when a warning arrives. Logs only after the command is sent | `alertd`, `sensord`, `aid`, timer pulse | `vehicled`, `/qs_state` |
| `alertd` | 50 | UDP warnings → F1 checks (source, fresh, new, sensible) → accepted alerts; senders 100–199 are peer cars (peer vote only) | UDP :47001 | `smrmd` |
| `sensord` | 45 | Shaking samples → level, stale detection; own-IMU samples → `/qs_ai` + pulse to `aid` (never blocks) | UDP :47002 | `smrmd`, `/qs_ai`, `aid` (pulse at prio 10) |
| `aid` | 10 | AI: quake vs road (15 features → 16 → 1 network, weights as C arrays), smoothed 2 s rule, keep-alive every 0.5 s. `smrmd` uses the plain rule if `aid` is silent for 3 s. On a confirmed quake it sends a peer warning to the fleet | pulse + `/qs_ai` | `smrmd` (QS_MSG_AI), `/qs_ai` status, UDP :47011 (fleet) |
| `telemd` | 20 | `/qs_state` → JSON lines for the dashboard (20 Hz); resource manager `/dev/quakestop/status` and `/dev/quakestop/ctl` (fault injection, starts `cpuhog`) (registers as root, then drops to the user) | `/qs_state` (read-only) | UDP :47010 to host |
| `qs_sim` | n/a | Batch evidence runs, faster than real time (random scenarios from a fixed seed, 3 policies) | route file | summary + CSV |

## Contracts (all in `common/quakestop.h`)

| Contract | Kind | Notes |
|---|---|---|
| `struct qs_alert` | UDP wire format, packed, 80 bytes | Python: `tools/qs_wire.py` (`<IHBBIIQQddfffI16s`) |
| `struct qs_shake` | UDP wire format, packed | Shaking sample batch from replay/phone relay |
| `QS_MSG_*` + message structs | QNX message passing | First field is always `uint16_t type` (QNX convention) |
| `struct qs_shared` | Shared memory `/qs_state` | Seqlock (`seq` odd while writing); heartbeat counter per process |
| Channel names | `name_attach()` | `quakestop/smrmd`, `quakestop/vehicled` |
| Resource manager | `/dev/quakestop/status` (read) | `ctl` (fault commands) planned |

**Rule:** change `common/quakestop.h` only with both teammates' agreement, and bump `QS_PROTO_VERSION`.

## Code layout

| Path | What | Built by |
|---|---|---|
| `common/libquakestop/` | Plain C, **no QNX calls**: `qs_core.c` (state machine, voting, stop planner R1–R11), `qs_route.c`, `qs_vehicle.c` | Compiled into each app that sets `USE_LIBQS := 1`; also built with host `gcc` for unit tests |
| `apps/<name>/` | One QNX program each | `make` (qcc) |
| `tools/test_lib/` | Host unit tests for `libquakestop` | `make -C tools/test_lib` (gcc) |
| `tools/*.py` | `qs_wire.py`, `inject_alerts.py`, `inject_shake.py`, `dashboard.py`, `trace_chain.py` | Python 3 on WSL2 |
| `scripts/evidence.sh`, `scripts/trace.sh` | Evidence campaign and kernel trace on the target | `make evidence`, run directly |
| `assets/maps/` | `.route` text files, deployed to the target | `make deploy` |

## Failure handling

| Fault | Detection | Recovery |
|---|---|---|
| A process crashes | `superd` polls `waitpid(WNOHANG)` every 10 ms | Respawn (~1–3 ms); `smrmd` reloads its decision, `vehicled` its car state and last command from `/qs_state`. Dies again within 1 s → retry after 500 ms |
| A process hangs | Heartbeat in `/qs_state` stops for > 50 ms (alertd 250, sensord 300, telemd 1000, aid 10000) | `superd` sends SIGKILL and respawns it once it is gone; it never blocks waiting for the exit |
| `smrmd` silent | `vehicled` gets no command for 200 ms | Brake at 2.0 m/s², hazards on, never accelerate |
| Bad warning | `alertd` F1 checks | Reject and log the reason |
| Frozen sensor | `sensord` sees identical samples, or no packet for 500 ms | Marked stale; never votes |
| CPU overload | Priorities + pinning (safety on CPU 0, `aid` CPU 1, `telemd` CPU 2) | Tested with `cpuhog` on all 8 CPUs at priority 12: stop unchanged, warning path 119 µs in the kernel trace. `aid` starves (lowest priority), `smrmd` uses the plain rule |
| A daemon is taken over | `procmgr_ability` lockdown at start-up | It cannot spawn, fork, setuid, map physical memory, attach interrupts, reboot or set the clock: the abilities are denied and locked |

## QNX features used
See the "QNX technologies used" table in the README.
