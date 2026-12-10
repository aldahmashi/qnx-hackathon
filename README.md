# QuakeStop

> A real-time safety layer for self-driving cars: when an earthquake warning arrives, it slows the car without causing a crash from behind, and stops it **away from bridges, tunnels, overpasses and junctions**. Runs on QNX 8.0.
> *QNX Global Hackathon 2026, category: Automotive & Mobility*

**Demo video:** _link_ · **Devpost:** _link_

---

## What it does

When a strong earthquake hits, a car has a few seconds to act, and **where it stops decides whether the people inside survive**. Collapsed viaducts, fallen bridge decks and rockfall at tunnel mouths have killed people in vehicles in Oakland (1989), Kobe (1995) and Hualien (2024). National early-warning networks can give seconds of notice, but cars do not act on those warnings by themselves.

QuakeStop is a safety layer that sits between the driving system and the car's speed control. When a warning arrives it:

1. **Checks the warning** (approved sender, not stale, not a replay, plausible values) and turns on the hazard lights within one control tick.
2. **Slows gently** at a rate the car behind can match, and never speeds up.
3. **Picks where to stop**, using a map of the road. It never stops on or under a bridge or overpass, in a tunnel or its mouth, or near a junction. On a bridge it drives off only if there is time and no shaking yet; otherwise it crawls and stops. In a tunnel it continues to the exit and goes 100 m past the mouth.
4. **Stops only when 2 of 3 sources agree** (official warning, roadside station, the car's own motion sensor). A single unconfirmed warning gives a slow-down, then cancels itself.
5. **Holds** the car (parking brake, doors unlocked) until the shaking ends, then crawls on.

The decision core keeps working when parts of the software fail: a crashed or frozen process is restarted within milliseconds and continues from where it stopped, and the car brakes safely by itself if commands stop arriving.

## Why it matters

Robotaxis now carry passengers in earthquake cities such as San Francisco, Los Angeles and Tokyo. In recent city-wide failures, robotaxis froze where they were, some on elevated roads. Police earthquake driving rules (California, Japan) already say what to do: slow down, avoid bridges and overpasses, pull over, set the parking brake. QuakeStop turns those rules into an automatic, verifiable behaviour. This is safety-critical, time-critical software, the kind of work QNX is built for.

## How it works

```
 host (WSL2)                      QNX 8.0 (QEMU)
 ───────────                      ───────────────────────────────────────────────────────────
 inject_alerts.py ──UDP 47001──▶  alertd   (prio 50)  checks warnings ──MsgSend──┐
 inject_shake.py  ──UDP 47002──▶  sensord  (prio 45)  shaking level  ──MsgSend──┤
                                                                                ▼
                                  smrmd    (prio 55)  decision core, 100 Hz timer pulse
                                     │   state machine · 2-of-3 voting · stop-place planner
                                     └──MsgSend(command)──▶ vehicled (prio 60) car + follower
                                                              (safe braking if no command for 200 ms)
                                  /qs_state  shared memory: decision + car state (crash recovery)
                                  superd   (prio 62)  starts, restarts crashed or frozen daemons
 dashboard.py ◀──UDP 47010─────  telemd   (prio 8)   telemetry + /dev/quakestop/status
```

| Process | Role |
|---|---|
| `alertd` | UDP warning gateway. Rejects bad size/magic, unapproved senders, stale (> 2 s), replayed and implausible warnings. Forwards accepted ones to `smrmd`. |
| `sensord` | Shaking data (the car's own sensor or a roadside station) → level none/weak/strong. Frozen or silent sensors are marked stale and never vote. |
| `smrmd` | The decision core. Runs the state machine NORMAL → WARN → STOPPING → HOLD → LEAVE_READY → RESUME (or CANCEL) every 10 ms and on every warning. Saves its state to shared memory every tick. |
| `vehicled` | Car and following-car model (Intelligent Driver Model, 1 s reaction delay). Obeys the command's speed and braking limit. If no command arrives for 200 ms it brakes at 2 m/s² with hazards on. |
| `superd` | Supervisor. Restarts a crashed daemon at once and a frozen one (no heartbeat for 50 ms) after killing it. |
| `telemd` | Telemetry to the host dashboard and a QNX resource manager: `cat /dev/quakestop/status`. |
| `qs_sim` | Evidence campaign: the same decision code in hundreds of random scenarios, faster than real time. |

The decision logic (`common/libquakestop/`) is plain C with no QNX calls, so the exact same code runs in the QNX daemons, in `qs_sim` and in the host unit tests. More detail: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/QUAKESTOP_DESIGN.md](docs/QUAKESTOP_DESIGN.md).

## QNX technologies used

| QNX feature | Where | Why |
|---|---|---|
| Message passing: `name_attach` / `name_open`, `MsgSend` / `MsgReceive` / `MsgReply` | `alertd`, `sensord` → `smrmd` → `vehicled` | The only path from a warning to the car. Synchronous, with the car state returned in the reply. Kernel trace: **network packet to driving command in 55 µs** (`evidence/trace_chain.txt`). |
| Priority inheritance | `vehicled` serving `smrmd` | A server runs at its client's priority while serving it (seen live: `vehicled` at 55 while handling `smrmd`'s command). |
| Pulses + `timer_create` (`SIGEV_PULSE_INIT`) | `common/qs_qnx.h` `qs_start_tick()` | 100 Hz control and physics ticks. The pulse carries the daemon's own priority, so a tick never runs at a lower priority. |
| `SCHED_FIFO` priorities | every daemon (`-P`) | superd 62 > vehicled 60 > smrmd 55 > alertd 50 > sensord 45 > telemd 8. Safety work always runs before logging and telemetry. |
| POSIX shared memory (`shm_open`, `mmap`) with a seqlock | `/qs_state`, `common/qs_qnx.h` | `smrmd` saves its decision and `vehicled` the car state every tick; after a restart both continue mid-manoeuvre. |
| Process supervision: `posix_spawn`, `waitpid`, heartbeats, `clock_nanosleep` | `superd` | Crash → restart in ~1–3 ms; frozen → detected after 50 ms, killed, restarted. Crash loops back off. |
| Resource manager (`iofunc` / `dispatch`, `resmgr_attach`) | `telemd`: `/dev/quakestop/status` | Live state, votes, alert counters and process health readable with `cat` on the target. |
| Least privilege | `superd`, `telemd` | Root is used only to register the `/dev` path; then `setuid` to the normal user. All safety daemons run as `qnxuser`; `/qs_state` is handed to that user with mode 0660. |
| `io-sock` network stack (a message-passing server) | UDP in `alertd`, `sensord`, `telemd` | Visible in the kernel trace as the `io-sock → alertd` reply that delivers the packet. |
| Kernel event tracing: `tracelogger`, `traceprinter` | `scripts/trace.sh`, `tools/trace_chain.py` | Proves the warning path and its timing from kernel timestamps; `.kev` file opens in Momentics System Profiler. |

## Evidence

`make evidence` runs `qs_sim` **on the QNX target**: 500 random scenarios × 3 policies per route, with the same seed so anyone can reproduce the numbers. Each scenario draws a start position, speed (40–90 km/h), following gap (1–3 s), warning time (2–20 s, or no warning at all in 15% of runs) and whether a roadside station confirms. The three policies are:

- **stop-in-lane:** what stalled robotaxis did
- **pull-over:** stop at the nearest kerb or shoulder, ignoring structures
- **QuakeStop:** all rules

"Bad place" means stopped on or under a bridge or overpass, in a tunnel or within 100 m of its mouth, or within 30 m of a junction.

**Synthetic city route** (junction every 250 m, overpasses, a short bridge, a viaduct, a tunnel):

| Car's position when the warning came | runs | stop-in-lane | pull-over | **QuakeStop** |
|---|---|---|---|---|
| on road, more than 150 m from a structure | 401 | 27.2% | 20.4% | **0.5%** |
| on road, less than 150 m before a structure | 67 | 68.7% | 71.6% | **20.9%** |
| on a bridge | 24 | 83.3% | 58.3% | **45.8%** |
| in a tunnel or under an overpass | 8 | 37.5% | 25.0% | **0.0%** |
| **all** | 500 | 35.6% | 29.2% | **5.4%** |

**Bay Bridge corridor** (approximate lengths, about 70% bridge):

| Car's position when the warning came | runs | stop-in-lane | pull-over | **QuakeStop** |
|---|---|---|---|---|
| on road, more than 150 m from a structure | 55 | 23.6% | 32.7% | **0.0%** |
| on road, less than 150 m before a structure | 39 | 79.5% | 76.9% | **46.2%** |
| on a bridge | 396 | 98.2% | 96.7% | **95.5%** |
| in a tunnel or under an overpass | 10 | 90.0% | 90.0% | **0.0%** |

- **No rear-end collisions** in any of the 3,000 runs; braking never exceeded 3.5 m/s².
- The remaining QuakeStop "bad places" are physically unavoidable with follower-safe braking: the car was already on a long bridge with no time to drive off (the rule then says crawl and stop), or too close and too fast to stop before the structure without risking the car behind.
- Trade-off, stated honestly: QuakeStop often rolls on to a safer place, so it is at rest before the strong shaking in fewer runs than stop-in-lane (city: 14% against 36%). It is still slow by then: the design caps speed at 30 km/h in WARN and 10 km/h on a bridge with no time to drive off.
- 1,500 runs (6.7 hours of simulated driving) take about 0.1 s on the QNX VM.

Full outputs: [evidence/](evidence/) (`summary_*.txt`, `results_*.csv` per run, kernel trace).

**Live fault tests on QNX** (logs in the terminal; repeatable with `slay`):

| Fault | Result |
|---|---|
| `smrmd` killed (`SIGKILL`) while braking for a bridge | restarted in 1–1.5 ms, recovered STOPPING and its stop target from `/qs_state`, car stopped at 866.6 m (no-stop zone starts at 870 m) |
| `vehicled` frozen (`SIGSTOP`) at 20.8 km/h | detected after 51–59 ms, killed and restarted from `/qs_state`, smooth stop, follower gap stayed above 4 m |
| fake, stale, replayed, garbage warnings | all rejected and counted (`/dev/quakestop/status`), valid ones accepted |

---

## Build and run

Tested on **QNX SDP 8.0** with the official **QEMU x86_64 quick start image**, built from Ubuntu 24.04 (WSL2) with `qcc`. Environment setup: [docs/SETUP_NOTES.md](docs/SETUP_NOTES.md).

```bash
scripts/qnx-start.sh           # terminal 1: start QNX (login qnxuser / qnxuser)

source scripts/env.sh          # terminal 2: load qcc from SDP 8.0
make                           # build all programs -> build/x86_64/bin/
make test                      # host unit tests of the decision logic (12 scenarios)
make deploy                    # copy programs and maps to the target

# Start QuakeStop on QNX (sudo only to register /dev/quakestop; root is dropped at once)
ssh -t qnx 'cd qnx-hackathon/bin && sudo ./superd -b . -r ../assets/maps/baybridge.route -p 700'

tools/dashboard.py -r assets/maps/baybridge.route   # terminal 3, then open http://localhost:8080
tools/inject_alerts.py valid --eta 10               # an earthquake warning, S-wave in 10 s
tools/inject_shake.py --s-at 1                      # the car's own sensor feels the shaking
tools/inject_alerts.py all                          # fake / stale / replay / garbage tests
ssh qnx cat /dev/quakestop/status                   # live state from the resource manager
ssh qnx slay -s KILL smrmd                          # fault test: superd restarts it

make evidence                  # evidence campaign on QNX -> evidence/
scripts/trace.sh               # kernel trace of a warning -> evidence/trace_chain.txt
```

The QNX VM clock drifts from the host clock (no time sync on the image); the injectors measure the offset over ssh and stamp warnings in QNX time.

## Repository layout

```
apps/            QNX programs: alertd, sensord, smrmd, vehicled, superd, telemd, qs_sim
common/          quakestop.h (wire + message formats, shared memory), qs_qnx.h (QNX helpers)
common/libquakestop/  decision core, stop-place planner, route, vehicle model (plain C)
assets/maps/     routes: baybridge.route (approximate), city.route (synthetic)
tools/           injectors, dashboard, trace analyser, host unit tests (test_lib/)
scripts/         env, start/stop QNX, deploy, run, evidence, trace
evidence/        campaign results and kernel trace
docs/            design, architecture, plan, setup notes
```

## Limits

- The car, the car behind and the road are simulated. QuakeStop controls a model car in real time on QNX, not a real vehicle.
- The Bay Bridge route uses rounded public lengths, not survey data, and the city route is synthetic. An OpenStreetMap export is planned.
- Shaking input is synthetic (a P-wave then a strong S-wave); replay of recorded earthquakes is planned.
- Warnings are authenticated by an approved-sender list, freshness and replay checks; message signatures are not implemented yet (field reserved).

## Team
- **Nasser (aldahmashi):** AI, tools, video
- **Haithm:** engineering

## License
[MIT](LICENSE). Third-party components and their licences are listed in [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).
