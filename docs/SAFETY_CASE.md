# QuakeStop safety case

This is a structured argument that QuakeStop does what it claims, with every claim tied to a test and to a file in `evidence/` that anyone can regenerate. It borrows the shape of an ISO 26262 / ISO 21448 safety case (hazards → safety goals → mechanisms → verification), but it is **not** a certified safety case: the car is simulated, timings come from a QNX 8.0 VM under QEMU, and nothing here has been assessed by a third party.

## 1. Item

QuakeStop is a safety layer between an automated driving system and the car's speed control. On an earthquake warning, or strong shaking, it slows the car, chooses where to stop (never on or under a bridge or overpass, in a tunnel or its mouth, or near a junction) and holds it. It consists of seven QNX processes (`superd`, `vehicled`, `smrmd`, `alertd`, `sensord`, `aid`, `telemd`) and the shared decision library `libquakestop`, which runs unchanged in the daemons, in the evidence simulator `qs_sim` and in the host unit tests.

Out of scope: real brakes and steering, real sensors, the driving system itself, and cyber-security beyond the warning checks and process hardening described below.

## 2. Hazards

| ID | Hazard | Example |
|---|---|---|
| H1 | The car stops on or under a structure that can fail in strong shaking | Stopped on a viaduct or under an overpass (Kobe 1995, Oakland 1989) |
| H2 | The car stops in a tunnel or at its mouth | Rockfall at tunnel portals (Hualien 2024) |
| H3 | The car drives onto or along a damaged bridge | Driving into the fallen Bay Bridge deck section (1989) |
| H4 | The car brakes harder than the car behind can follow | Rear-end collision caused by the safety manoeuvre itself |
| H5 | The car stops for no earthquake | Fake or wrong warning; road vibration taken for an earthquake |
| H6 | The car does not react to a real earthquake | Warning lost, shaking missed, AI wrongly says "road" |
| H7 | The decision software fails during the manoeuvre | A process crashes or hangs while the car is braking |
| H8 | Other software takes the CPU from the safety path | Infotainment, logging or the AI itself delays braking |
| H9 | A compromised process misuses the system | A process taken over through the network starts programs or touches hardware |
| H10 | The car stops near a junction | Blocks emergency traffic, crash risk with cross traffic |

## 3. Safety goals

| Goal | Covers | Statement |
|---|---|---|
| SG1 | H1, H2, H10 | Never choose a stop place inside a no-stop zone if a reachable allowed place exists |
| SG2 | H3 | Never stop on a bridge deck; drive off it, and once it shakes do so at a speed that can stop before a gap (20 km/h) |
| SG3 | H4 | Never brake harder than the follower can match (2.0 m/s², 3.5 m/s² only with > 2 s gap); never speed up |
| SG4 | H5 | No full stop on a single unconfirmed source (2 of 3 votes, or very strong own shaking) |
| SG5 | H6 | React to a valid warning within one control tick; react to strong shaking without any warning |
| SG6 | H7 | A failed process must not leave the car uncontrolled; recover and continue the manoeuvre |
| SG7 | H8 | The safety path keeps its timing whatever lower-priority software does |
| SG8 | H9 | A taken-over daemon cannot start programs, change identity or touch hardware |

## 4. Mechanisms and evidence

| Goal | Mechanism | Where | Verification | Result |
|---|---|---|---|---|
| SG1 | Stop-place planner, rules R2–R7, no-stop zones from the route map | `common/libquakestop/qs_core.c` `plan_stop()` | Unit tests S2, S5, S8; `qs_sim` 500 random scenarios × 3 policies per route on QNX | City route: bad-place stops 35.6% (stop-in-lane) → **0.2%**; from plain road 27.2% → **0.2%**; in a tunnel or under an overpass 37.5% → **0.0%** (`evidence/summary_city.txt`) |
| SG2 | Rules R8 + R8b: in a no-stop zone keep speed (never faster) and stop after it; on a shaking deck, or about to reach one, slow at ≤ 2 m/s² to 20 km/h and roll off (`on_shaking_bridge()`, `QS_BRIDGE_SHAKE_MPS`). Basis: USGS ("stop, but carefully"; "DO NOT stop on or under a bridge"), FHWA/Caltrans joint and seat failures, 1989 Bay Bridge gap death. 20 km/h is our engineering choice; Japan's NEXCO advises stopping on the shoulder, so sources differ | `qs_core.c` | Unit tests S3, S4, S4b, S4c; `qs_sim` R8 vs R8b on QNX; live run on QNX | Bay Bridge: 396/396 bridge runs drive off and stop clear; fastest on a shaking deck 10 s in: 90 km/h (R8) → **22 km/h** (R8b); never stopped on the deck (`evidence/r8b_bridge_compare.txt`, `evidence/live_bridge_r8b.txt`) |
| SG3 | Allowed deceleration from the follower gap; target speed never above the current speed | `allowed_decel()`, `qs_core_tick()` | Unit test "never speeds up"; `qs_sim` rear-end and max-decel columns | **0.0% rear-end** in 3,000 simulated stops; max 3.50 m/s² (`evidence/summary_*.txt`) |
| SG4 | F1 warning checks (approved sender, fresh, no replay, plausible); 2-of-3 voting; on-board AI gates the own-sensor vote; a peer car is never the official vote | `alertd.c`, `qs_core.c`, `aid.c` | `inject_alerts.py all`; unit tests S7, AI1–AI5, P1–P3; AI whole-event test | Fake, stale, replayed and garbage warnings all rejected; a single warning only slows the car, then cancels; road events with a stop vote: 79–99% → **0.0–1.2%** (`evidence/ai_report.txt`) |
| SG5 | `smrmd` runs a control tick as soon as a warning arrives; blind-zone rule on strong own shaking | `smrmd.c`, `qs_core.c` | Kernel trace; unit test S6; AI test on real records | Network packet → driving command **55 µs** (`evidence/trace_chain.txt`); **36/36** real OpenEEW records confirmed (`evidence/ai_report.txt`) |
| SG6 | `superd` supervision (exit + heartbeat), state in `/qs_state` reloaded after restart, `vehicled` 200 ms command timeout (brake 2.0 m/s², hazards on); `superd` never blocks on a dying process and blames the stalled server, not its waiting client; every `MsgSend` has a kernel timeout (`TimerTimeout`) | `superd.c`, `smrmd.c`, `vehicled.c` | Automated fault campaign: faults injected at random moments during a real stop on QNX | See §5 (`evidence/fault_campaign.txt`) |
| SG7 | `SCHED_FIFO` priorities (safety 45–62, telemetry 20, AI 10); safety daemons pinned to CPU 0; `mlockall`; AI fed by a fixed-priority pulse, never waited on | `common/qs_qnx.h`, all daemons | `cpuhog` (8 busy threads, priority 12, one per CPU) during a quake stop; kernel trace under the hog | Stop unchanged (864.4 m vs 864.5 m); packet → driving command **119 µs** with every CPU busy (`evidence/trace_chain_hog.txt`); the AI starves by design and the plain rule takes over |
| SG8 | `procmgr_ability` deny + lock (26–28 abilities: spawn, fork, setuid, I/O, interrupts, physical memory, reboot, clock, path space, tracing, …); root dropped after start-up; `/dev/quakestop/ctl` writable by the owner only and never reaching `superd` or `telemd` | `qs_lockdown()`, `superd.c`, `telemd.c` | Start-up log of every daemon | "abilities locked down (28 denied, no spawn/fork)" for every safety daemon (`/tmp/qs.log`, `slog2info`) |

## 5. Failure modes per process

| Process | Failure mode | Detected by | Reaction | Verified |
|---|---|---|---|---|
| `smrmd` (decision) | crash | `superd`: child exit | restart; reload decision + plan from `/qs_state`; `vehicled` brakes on its own after 200 ms meanwhile | fault campaign `kill_smrmd` |
| `smrmd` | hang | `superd`: heartbeat > 50 ms | SIGKILL, restart as above | same mechanism as `freeze_vehicled` (fault campaign) |
| `vehicled` (car) | hang | `superd`: heartbeat > 50 ms, or `smrmd` stuck waiting for it | SIGKILL, restart, reload car state and last command; `smrmd` stops waiting after 20 ms (`TimerTimeout`) and is not restarted | fault campaign `freeze_vehicled` |
| `vehicled` | crash | `superd`: child exit | restart, reload car state | fault campaign `kill_vehicled` (10 runs) |
| `alertd` (warnings) | crash | `superd`: child exit | restart; the current stage continues (state lives in `smrmd`) | fault campaign `kill_alertd` (10 runs) |
| `sensord` (shaking) | sensor frozen or silent | `sensord`: identical samples or no packet for 500 ms | data marked stale, never votes | unit test; live log "STALE" |
| `aid` (AI) | crash, hang or starved | `smrmd`: no AI message for 3 s; `superd`: heartbeat > 10 s | plain strong-shaking rule; restart | fault campaign `kill_aid`; `cpuhog` test |
| `telemd` | crash | `superd` | restart; no effect on the car (it only reads `/qs_state`) | not tested separately; `/ctl` refuses to kill `telemd` |
| `superd` | starved or descheduled | its own late wake-up (> 30 ms) | treated as a whole-system pause: no daemon is blamed | live log "whole system paused" |
| any daemon | taken over | — (prevention) | abilities denied and locked at start-up | start-up log |

**Fault campaign result** (`tools/fault_campaign.py -n 50`, `evidence/fault_campaign.txt`): 220 runs on QNX, each with one fault injected at a random moment during a real Bay Bridge stop (42–43 of every 50 during WARN, the rest during STOPPING).

| Fault | Runs | Safe stop | Only the faulty process restarted | Restart (median / max) | Freeze detected |
|---|---|---|---|---|---|
Re-run on 15 Dec with rules R8/R8b:

| Fault | Runs | Safe stop | Only the faulty process restarted | Restart (median / max) | Freeze detected |
|---|---|---|---|---|---|
| none | 50 | 50 | (no restarts) | – | – |
| `kill smrmd` | 50 | 50 | 47/50 (3 also restarted vehicled) | 1.69 / 41.82 ms | – |
| `stop vehicled` (freeze) | 50 | 50 | 49/50 (1 also restarted smrmd) | 1.68 / 63.41 ms | median 55 ms |
| `kill aid` | 50 | 50 | 47/50 (3 also restarted vehicled or smrmd) | 1.77 / 86.77 ms | – |
| `kill vehicled` | 10 | 10 | 10/10 | 1.45 / 2.23 ms | – |
| `kill alertd` | 10 | 10 | 10/10 | 1.82 / 3.65 ms | – |

The laptop was busy during this run (builds and simulations in parallel): superd saw the whole VM paused in 24 runs (longest 1.75 s). 6 of the 7 runs with an extra restart had such a pause, and the restart times are about twice the 11 Dec ones (0.8–1.2 ms median). Every run still stopped safely. The run also showed a logging bug, now fixed: after blaming a stalled server, superd could print its heartbeat age as a wrapped number (2^64−2 ms); the action taken was correct.

11 Dec run, for comparison: 219/220 safe; the other was interrupted when the laptop entered Windows Modern Standby, and the same case held safely 3/3 when repeated. An earlier campaign before two fixes found that a frozen `vehicled` also got `smrmd` restarted; see the notes in `evidence/fault_campaign.txt`.

## 6. Test plan (T5)

Honest note: the first results existed before this plan was written down (the evidence campaign and the AI tests ran on 10 Dec). The plan below records the tests, seeds and pass criteria as they are run now; nothing was tuned on the final evidence after it was produced, except the AI retraining described in the README (generator changes, not the test records).

| Test | How | Seed / size | Pass criterion | Status |
|---|---|---|---|---|
| Unit tests | `make test` (host, same `libquakestop`) | fixed scenarios S1–S8, AI1–AI5, P1–P3 | all pass | **pass** |
| Policy campaign | `make evidence` → `qs_sim` on QNX | seed 20261210, 500 scenarios × 3 policies × 2 routes | QuakeStop bad-place rate below both baselines on every route; 0 rear-end | **pass** (city 0.2% vs 29.2/35.6%; Bay Bridge 0.0% vs 88.0/88.4%) |
| Fleet study | `qs_sim -F` on QNX | seed 20261210, 500 blind-zone scenarios | peer warnings never cause a stop alone; speed at shaking lower than without | **pass** (65 → 49 km/h at 0.1 cars/km²; `evidence/fleet_study.txt`) |
| Warning checks | `inject_alerts.py all` | 5 cases | every bad warning rejected and counted; valid accepted | **pass** |
| AI | `tools/ai` report; real records | synthetic seeds 1–3; 36 real records | real quakes confirmed; road stop votes ≤ 2% per event kind | **pass** (36/36; ≤ 1.2%) |
| Warning timing | `scripts/trace.sh`, `--hog` | one traced warning each | first driving command ≤ 25 ms after the packet | **pass** (55 µs; 119 µs under full CPU load) |
| Fault campaign | `tools/fault_campaign.py -n 50` | seed 20261211; 50 runs per fault, faults at random moments | every run held, before the no-stop zone | **pass** (15 Dec: 220/220; 11 Dec: 219/220, the other interrupted by host standby, 3/3 when repeated) |
| Overload | `echo "hog 25 2" > /dev/quakestop/ctl` during a quake | live | same stop as without load; `superd` keeps running | **pass** |

## 7. Assumptions and limits

- Timings come from a QNX 8.0 VM under QEMU/KVM on a laptop: they show the design works as intended, not worst-case execution times on automotive hardware.
- The car, the follower, the road and the sensors are simulated; earthquake shaking is replayed (synthetic or real OpenEEW records).
- `vehicled` stands in for a separate, certified brake controller; in a real car it would not be restarted by the same supervisor.
- The fleet study assumes a shallow quake, a constant S-wave speed (3.5 km/s) and cars spread at random.
- Warning authentication is an approved-sender list plus freshness and replay checks; message signatures are not implemented.
