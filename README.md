# QuakeStop

> A real-time safety layer for self-driving cars: when an earthquake warning arrives, it slows the car without causing a crash from behind, and stops it **away from bridges, tunnels, overpasses and junctions**. Runs on QNX 8.0.
> *QNX Global Hackathon 2026, category: Automotive & Mobility*

**Demo video:** _[link](https://www.youtube.com/watch?v=jLPyzy1cMRU)_ · **Devpost:** _[link](https://devpost.com/software/quakestop-d4uit7?ref_content=user-portfolio&ref_feature=in_progress)_

---

## What it does

When a strong earthquake hits, a car has a few seconds to act, and **where it stops decides whether the people inside survive**. Collapsed viaducts, fallen bridge decks and rockfall at tunnel mouths have killed people in vehicles in Oakland (1989), Kobe (1995) and Hualien (2024). National early-warning networks can give seconds of notice, but cars do not act on those warnings by themselves.

QuakeStop is a safety layer that sits between the driving system and the car's speed control. When a warning arrives it:

1. **Checks the warning** (approved sender, not stale, not a replay, plausible values) and turns on the hazard lights within one control tick.
2. **Slows gently** at a rate the car behind can match, and never speeds up.
3. **Picks where to stop**, using a map of the road. It never stops on or under a bridge or overpass, in a tunnel or its mouth, or near a junction. Inside a no-stop zone it keeps its speed (never faster) and stops after the zone (rule R8): it drives off a bridge, through a tunnel to 100 m past the mouth, and out from under an overpass. Once a bridge is shaking it slows gently to 20 km/h and rolls off, so it could stop within about 8 m of a gap at a joint (rule R8b, based on USGS guidance and bridge failure data; the 20 km/h is our engineering choice).
4. **Stops only when 2 of 3 sources agree** (official warning, roadside station or another QuakeStop car, the car's own motion sensor). A single unconfirmed warning gives a slow-down, then cancels itself.
   An **on-board AI** tells an earthquake from a pothole, speed bump or hard braking, so the car's own sensor votes only for real earthquakes. It was trained only on physics-based synthetic data, and it recognised **36 of 36 real earthquake records** it had never seen.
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
                                     │ /qs_ai shared memory + pulse (never blocks)  │
                                     ▼                                             │
                                  aid      (prio 10)  AI: quake or road? ─MsgSend──┤
                                                                                ▼
                                  smrmd    (prio 55)  decision core, 100 Hz timer pulse
                                     │   state machine · 2-of-3 voting · stop-place planner
                                     └──MsgSend(command)──▶ vehicled (prio 60) car + follower
                                                              (safe braking if no command for 200 ms)
                                  /qs_state  shared memory: decision + car state (crash recovery)
                                  superd   (prio 62)  starts, restarts crashed or frozen daemons
 dashboard.py ◀──UDP 47010─────  telemd   (prio 20)  telemetry + /dev/quakestop/status, /ctl
```

| Process | Role |
|---|---|
| `alertd` | UDP warning gateway. Rejects bad size/magic, unapproved senders, stale (> 2 s), replayed and implausible warnings. Forwards accepted ones to `smrmd`. |
| `sensord` | Shaking data (the car's own sensor or a roadside station) → level none/weak/strong. Frozen or silent sensors are marked stale and never vote. |
| `aid` | The AI (lowest priority). Wakes on a pulse from `sensord`, reads the last 10 s from shared memory, computes 15 features and a small neural network, smooths the result and tells `smrmd` "earthquake" or "road". If it is silent for 3 s, `smrmd` falls back to the plain strong-shaking rule. |
| `smrmd` | The decision core. Runs the state machine NORMAL → WARN → STOPPING → HOLD → LEAVE_READY → RESUME (or CANCEL) every 10 ms and on every warning. Saves its state to shared memory every tick. |
| `vehicled` | Car and following-car model (Intelligent Driver Model, 1 s reaction delay). Obeys the command's speed and braking limit. If no command arrives for 200 ms it brakes at 2 m/s² with hazards on. |
| `superd` | Supervisor. Restarts a crashed daemon at once and a frozen one (no heartbeat for 50 ms) after killing it. |
| `telemd` | Telemetry to the host dashboard and a QNX resource manager: `cat /dev/quakestop/status`. |
| `dashboard.py` (host) | Live web dashboard: road side view with no-stop zones, state machine, stop plan, 2-of-3 votes, AI verdict, time charts, QNX process health, event log, the live QNX console, and one-click demo scenarios and fault tests. |
| Passenger screen (host, `/passenger`) | What the people in the car see and hear: one large plain-language message per state ("Earthquake warning", "Stopping safely", "Stay in the car"), why the car stops where it does ("Driving off the bridge first: it is safer to stop on solid ground"), and the same words read aloud by the browser's voice. |
| `qs_sim` | Evidence campaign: the same decision code in hundreds of random scenarios, faster than real time. |

The decision logic (`common/libquakestop/`) is plain C with no QNX calls, so the exact same code runs in the QNX daemons, in `qs_sim` and in the host unit tests. More detail: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/QUAKESTOP_DESIGN.md](docs/QUAKESTOP_DESIGN.md).

## QNX technologies used

| QNX feature | Where | Why |
|---|---|---|
| Message passing: `name_attach` / `name_open`, `MsgSend` / `MsgReceive` / `MsgReply` | `alertd`, `sensord` → `smrmd` → `vehicled` | The only path from a warning to the car. Synchronous, with the car state returned in the reply. Kernel trace: **network packet to driving command in 55 µs** (`evidence/trace_chain.txt`). |
| `TimerTimeout()` on `MsgSend` | `common/qs_qnx.h` `qs_send_timeout()`, every client → server send | A frozen server must not freeze its clients: `smrmd` gives up on a stuck `vehicled` after 20 ms (the car brakes by its own 200 ms rule meanwhile), inputs give up on a stuck `smrmd` after 50 ms. |
| Priority inheritance | `vehicled` serving `smrmd` | A server runs at its client's priority while serving it (seen live: `vehicled` at 55 while handling `smrmd`'s command). |
| Pulses + `timer_create` (`SIGEV_PULSE_INIT`) | `common/qs_qnx.h` `qs_start_tick()` | 100 Hz control and physics ticks. The pulse carries the daemon's own priority, so a tick never runs at a lower priority. |
| `SCHED_FIFO` priorities | every daemon (`-P`) | superd 62 > vehicled 60 > smrmd 55 > alertd 50 > sensord 45 > telemd 20 > aid 10. Safety work always runs before telemetry and the AI. Tested with `cpuhog` (8 busy threads at priority 12, one per CPU): the stop is unchanged (864.4 m vs 864.5 m), and the kernel trace shows **packet → driving command in 119 µs** while every CPU is busy (`evidence/trace_chain_hog.txt`). The AI starves under the hog, by design, and `smrmd` uses the plain 2-of-3 rule. |
| CPU pinning: `ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET_INHERIT)` | `common/qs_qnx.h` `qs_pin_cpus()` | Safety daemons run on CPU 0 only; `aid` on CPU 1, `telemd` on CPU 2. The mask is inherited by later threads. (QNX 8.0 accepts only runmasks that match a scheduler cluster, by default one CPU or all, so each process gets one CPU.) |
| `procmgr_ability()`: deny + lock | `common/qs_qnx.h` `qs_lockdown()` | After start-up each daemon gives up 26–28 abilities for good (spawn, fork, setuid, I/O privileges, interrupts, physical memory, reboot, clock set, path space, tracing, …), locked so they cannot be taken back and not passed on. A hijacked daemon cannot start programs or touch hardware. Only `superd` and `telemd` keep spawn. |
| `mlockall()` + a granted ability | safety daemons; `superd` grants `PROCMGR_AID_MEM_LOCK` | Code and data of every safety daemon stay in RAM: no page fault in the stop path. Normal users may not lock memory, so `superd`, while still root, allows exactly this one ability to the daemons it starts, then drops root. |
| `MsgSendPulse` with a fixed priority | `sensord` → `aid` | The AI is fed by a pulse, which is queued and never waited on, so a slow or crashed AI cannot delay the safety path. The pulse is sent at priority 10, so it cannot lift `aid` to `sensord`'s priority. |
| POSIX shared memory (`shm_open`, `mmap`) with a seqlock | `/qs_state`, `/qs_ai`, `common/qs_qnx.h`, `common/qs_ai.h` | `smrmd` saves its decision and `vehicled` the car state every tick; after a restart both continue mid-manoeuvre. `sensord` hands the AI 10 s of sensor data without copying it through a message. |
| Process supervision: `posix_spawn`, `waitpid`, heartbeats, `clock_nanosleep` | `superd` | Crash → restart in ~1–3 ms; frozen → detected after 50 ms, killed, restarted. Crash loops back off. superd never waits for a killed process to finish dying (a starved low-priority process can take seconds), so it keeps watching the others. It blames the root cause: if `smrmd` is stuck because `vehicled` stopped answering, superd restarts `vehicled`, not both. If superd itself (highest priority) wakes late, the whole machine paused (e.g. the VM was descheduled), so no daemon is blamed. A new `aid` binary can be swapped in while the car drives (rename, then `slay aid`: restarted in 2.9 ms). |
| Resource manager (`iofunc` / `dispatch`, `resmgr_attach`) | `telemd`: `/dev/quakestop/status`, `/dev/quakestop/ctl` | `status`: live state, votes, alert counters and process health, readable with `cat`. `ctl` (mode 0620, owner only): fault injection with `echo "kill smrmd"`, `"stop vehicled"`, `"hog 20"` > `/dev/quakestop/ctl`. Commands are checked and can never touch `superd` or `telemd`. The dashboard's fault buttons use it. |
| System logger `slog2` | `common/qs_qnx.h` `qs_log()` | Every daemon also logs to its own slog2 buffer: `slog2info -b smrmd` on the target. The lines also appear in kernel traces. |
| Least privilege | `superd`, `telemd` | Root is used only to register the `/dev` path; then `setuid` to the normal user. All safety daemons run as `qnxuser`; `/qs_state` is handed to that user with mode 0660. |
| `io-sock` network stack (a message-passing server) | UDP in `alertd`, `sensord`, `telemd` | Visible in the kernel trace as the `io-sock → alertd` reply that delivers the packet. |
| Kernel event tracing: `tracelogger`, `traceprinter`, `on -p` | `scripts/trace.sh [--hog]`, `tools/trace_chain.py`, `tools/trace_load.py` | Proves the warning path and its timing from kernel timestamps, with and without a full CPU load; `.kev` files open in Momentics System Profiler. `tracelogger` runs at priority 50 so the hog cannot stop it. |

## Evidence

`make evidence` runs `qs_sim` **on the QNX target**: 500 random scenarios × 3 policies per route, with the same seed so anyone can reproduce the numbers. Each scenario draws a start position, speed (40–90 km/h), following gap (1–3 s), warning time (2–20 s, or no warning at all in 15% of runs) and whether a roadside station confirms. The three policies are:

- **stop-in-lane:** what stalled robotaxis did
- **pull-over:** stop at the nearest kerb or shoulder, ignoring structures
- **QuakeStop:** all rules

"Bad place" means stopped on or under a bridge or overpass, in a tunnel or within 100 m of its mouth, or within 30 m of a junction.

**Synthetic city route** (junction every 250 m, overpasses, a short bridge, a viaduct, a tunnel):

| Car's position when the warning came | runs | stop-in-lane | pull-over | **QuakeStop** |
|---|---|---|---|---|
| on road, more than 150 m from a structure | 401 | 27.2% | 20.4% | **0.2%** |
| on road, less than 150 m before a structure | 67 | 68.7% | 71.6% | **0.0%** |
| on a bridge | 24 | 83.3% | 58.3% | **0.0%** |
| in a tunnel or under an overpass | 8 | 37.5% | 25.0% | **0.0%** |
| **all** | 500 | 35.6% | 29.2% | **0.2%** |

**Bay Bridge corridor** (approximate lengths, about 70% bridge):

| Car's position when the warning came | runs | stop-in-lane | pull-over | **QuakeStop** |
|---|---|---|---|---|
| on road, more than 150 m from a structure | 55 | 23.6% | 32.7% | **0.0%** |
| on road, less than 150 m before a structure | 39 | 79.5% | 76.9% | **0.0%** |
| on a bridge | 396 | 98.2% | 96.7% | **0.0%** |
| in a tunnel or under an overpass | 10 | 90.0% | 90.0% | **0.0%** |
| **all** | 500 | 88.4% | 88.0% | **0.0%** |

**On a bridge deck while it shook** (Bay Bridge route, same runs; plain R8 = the same code built with `-DQS_BRIDGE_SHAKE_SLOW=0`, `evidence/r8b_bridge_compare.txt`):

| | plain R8 (keep speed) | **R8b (20 km/h on a shaking deck)** |
|---|---|---|
| fastest speed on a shaking deck, 10 s after the shaking began | 90 km/h | **22 km/h** |
| average distance driven above 20 km/h on a shaking deck | 340 m | **88 m** |
| stopped on the deck | 0 | **0** |

- **No rear-end collisions** in any of the 3,000 runs; braking never exceeded 3.5 m/s².
- The one remaining city "bad place" (1 run of 500) is a stop near a junction.
- Trade-offs, stated honestly: QuakeStop rolls on to a safer place, so it is at rest before the strong shaking in fewer runs than stop-in-lane (city: 11% against 36%). Inside a no-stop zone it keeps its speed until the zone ends, except on a shaking bridge (20 km/h). On a very long bridge that is slow: the 3.5 km East Span takes about 10 minutes at 20 km/h.
- 1,500 runs (7.1 hours of simulated driving) take 0.3 s on the QNX VM (Bay Bridge: 42.6 hours in 1.3 s).

Full outputs: [evidence/](evidence/) (`summary_*.txt`, `results_*.csv` per run, kernel trace).

**Live fault tests on QNX** (logs in the terminal; repeatable with `slay`):

| Fault | Result |
|---|---|
| `smrmd` killed (`SIGKILL`) while braking for a bridge | restarted in 1–1.5 ms, recovered STOPPING and its stop target from `/qs_state`, car stopped at 866.6 m (no-stop zone starts at 870 m) |
| `vehicled` frozen (`SIGSTOP`) at 20.8 km/h | detected after 51–59 ms, killed and restarted from `/qs_state`, smooth stop, follower gap stayed above 4 m |
| fake, stale, replayed, garbage warnings | all rejected and counted (`/dev/quakestop/status`), valid ones accepted |

**Automated fault campaign on QNX** (`tools/fault_campaign.py -n 50`, `evidence/fault_campaign.txt`): 220 real-time runs, each with one fault injected through `/dev/quakestop/ctl` at a random moment during a Bay Bridge stop (kill `smrmd`, freeze `vehicled`, kill `aid`, kill `vehicled`, kill `alertd`, and no fault). **220 of 220 stopped safely before the bridge** (15 Dec run, with rules R8/R8b). The faulty process was restarted every time, in 1.45–1.82 ms median depending on the fault; a frozen `vehicled` was found in 55 ms median. In 7 runs a second process was also restarted, 6 of them while superd saw the whole VM paused by host load (the laptop was busy); every one still stopped safely. (11 Dec run: 219/220, the other interrupted by laptop standby.) The campaign also found a real bug, now fixed: a frozen `vehicled` used to take `smrmd` down with it (fixed with `TimerTimeout`, see the QNX table above).

**Safety case:** [docs/SAFETY_CASE.md](docs/SAFETY_CASE.md) lists the hazards, the safety goals, the mechanism behind each goal, the failure modes of every process, and the test and evidence file for each claim.

---

## AI: earthquake or pothole?

The car's own motion sensor is the only source that works with no warning network (the "blind zone" near the epicentre). But potholes, speed bumps, rail crossings and hard braking also shake a car hard: with a plain threshold (≥ 0.10 g), **80–99% of such road events would cast a stop vote**. QuakeStop adds a small on-board AI that answers one question: *is this shaking an earthquake or the road?*

- **Model:** 15 features from the last 2.56 s (and 10 s of context): how the energy splits over 6 frequency bands, spectral centroid, kurtosis, crest factor, how long the shaking is sustained, envelope trend, zero crossings. Then a neural network 15 → 16 (tanh) → 1. About 300 multiply-adds; **0.12 ms per window on the QNX VM** (max 0.45 ms), every 0.2 s, at priority 10.
- **Training data: physics, not recordings.** `common/libquakestop/qs_synth.c` generates earthquakes (P-wave then S-wave with a Brune ω² source spectrum, site attenuation, far-field and soft-soil basin cases) and six kinds of road events (pothole wheel-hop, speed-bump body bounce, rough road, rail joints, braking, door slam), all over driving vibration. Training is plain C on the host (`make -C tools/ai`), with the *same* feature code the car runs.
- **Decision rule:** the score is smoothed and must stay above 0.5 for 2 s to say "earthquake" (`qs_ai_vote_update`, shared by the car and the trainer). Very strong shaking (≥ 0.5 g) counts whatever the AI says, and a silent AI means the plain rule is used again: the AI can only remove false stops, never block a real one for long.
- **Tested on real earthquakes it never saw:** 36 records of three Mexican earthquakes (Pinotepa 2018 M7.2, Oaxaca 2020 M7.4, Acapulco 2021 M7.0) from the public OpenEEW network (CC BY-SA 4.0). The records are used only for testing, never for training.

| Test (`evidence/ai_report.txt`) | Result |
|---|---|
| Real earthquakes (OpenEEW, 36 records) | **36 / 36 confirmed**, median 0.0 s and at most 1.6 s after strong shaking began |
| New synthetic earthquakes (400) | 400 / 400 confirmed, 90% within 1.6 s of strong shaking |
| Road events that would cast a stop vote | **without AI → with AI** |
| pothole | 79.2% → **0.2%** |
| speed bump | 84.5% → **1.0%** |
| rough road | 98.5% → **0.2%** |
| rail joints | 82.5% → **0.0%** |
| hard braking | 99.5% → **1.2%** |
| door slam | 79.8% → **0.0%** |

**Live on QNX** (`evidence/ai_qnx_run.txt`): a speed bump and hard braking at 0.3–0.4 g are held back 28 times ("strong own-sensor shaking NOT counted: AI says road") and the car keeps driving; then a real earthquake record (Pinotepa 2018) is replayed into the car's sensor: `aid` confirms it, and the car stops at a kerb spot.

How we got here, honestly: the first model recognised 33 of 36 real records. All three misses were dominated by slow 0.4–1.2 Hz shaking, typical of distant quakes on soft soil, which the generator did not produce. We added far-field and basin cases to the *generator* (physics, not the records) and retrained. Our whole-event test then exposed a second gap: windows of plain driving were missing from training, so 40–70% of road events were called earthquakes at some point; adding those windows to the training set fixed it.

## Fleet: every QuakeStop car is a seismometer

Official networks need time to locate a quake, so cars near the epicentre get no warning at all (the blind zone). But every QuakeStop car already has a motion sensor and an AI that tells an earthquake from the road. When `aid` confirms an earthquake from its own sensor, it sends a **peer warning** to other cars (the same 80-byte warning packet, with its car id as the sender). The S-wave travels at about 3.5 km/s, so cars further out get seconds of notice.

- `alertd` checks peer warnings like any other: approved car id (101–103 in the demo), fresh, not a replay, plausible.
- A peer warning counts as the **roadside/peer vote, never the official one**. On its own it only slows the car (WARN: hazards, 30 km/h, do not enter bridges or tunnels; it cancels itself after 15 s). The car stops when a second source agrees, usually its own sensor once the shaking arrives. One faulty or hostile car can slow others down, but it cannot stop them.
- Live on QNX: car 101's warning → WARN, first safety command in 244 µs; own shaking 6 s later → `aid` confirms and **sends its own peer warning as car 100** → 2 of 3 → stop at a kerb spot from 30 km/h.

**Fleet study on QNX** (`qs_sim -F`, `evidence/fleet_study.txt`). The warning a car gets from the fleet when there is no official warning (median):

| distance from epicentre | 0.01 cars/km² | 0.1 cars/km² | 1 car/km² |
|---|---|---|---|
| 10 km | 0.0 s | 0.1 s | 0.4 s |
| 20 km | 2.1 s | 3.0 s | 3.3 s |
| 30 km | 4.9 s | 5.8 s | 6.1 s |
| 40 km | 7.8 s | 8.7 s | 9.0 s |

Re-running 500 blind-zone scenarios (car 8–40 km from the epicentre, no official warning) through the same decision code: with the fleet (0.1 cars/km²), the car is slowed **from 65 km/h to 49 km/h on average when strong shaking reaches it** (43% less kinetic energy) and stops 2.6 s sooner after the shaking starts. No run ends in a bad place, with or without the fleet. A peer warning alone never stops the car. Cars within about 8 km of the epicentre cannot be helped: the wave covers that distance while the first car's AI confirms.

## Build and run

Tested on **QNX SDP 8.0** with the official **QEMU x86_64 quick start image**, built from Ubuntu 24.04 (WSL2) with `qcc`. Environment setup: [docs/SETUP_NOTES.md](docs/SETUP_NOTES.md).

```bash
scripts/qnx-start.sh           # terminal 1: start QNX (login qnxuser / qnxuser)

source scripts/env.sh          # terminal 2: load qcc from SDP 8.0
make                           # build all programs -> build/x86_64/bin/
make test                      # host unit tests: decision logic + AI gate + shipped model (17 checks)
make -C tools/ai               # (optional) retrain the AI -> common/libquakestop/qs_ai_weights.h
make deploy                    # copy programs and maps to the target

# Start QuakeStop on QNX (sudo only to register /dev/quakestop; root is dropped at once)
ssh -t qnx 'cd qnx-hackathon/bin && sudo ./superd -b . -r ../assets/maps/baybridge.route -p 700'

tools/dashboard.py -r assets/maps/baybridge.route --bind 0.0.0.0   # terminal 3, then open http://<WSL IP>:8080
                                                    # passenger screen: http://<WSL IP>:8080/passenger
                                                    # 3D view: /v2 (simple) and /v3 (with QNX process details)
                                                    # (WSL IP: hostname -I; the first address)
tools/inject_alerts.py valid --eta 10               # an earthquake warning, S-wave in 10 s
tools/inject_shake.py --s-at 1                      # the car's own sensor feels the shaking
tools/inject_alerts.py all                          # fake / stale / replay / garbage tests
tools/inject_alerts.py peer                         # another QuakeStop car (id 101) felt a quake
tools/inject_shake.py --event pothole --amp 0.4     # the AI says "road": no stop
tools/inject_shake.py --replay tools/ai/data/openeew/oaxaca2020_015.csv --peak 0.3   # a real quake
scripts/qs-restart.sh city.route 300 60             # restart QuakeStop on QNX (route, position, km/h)
ssh qnx cat /dev/quakestop/status                   # live state from the resource manager
ssh qnx 'echo "kill smrmd" > /dev/quakestop/ctl'  # fault test: superd restarts it
ssh qnx 'echo "hog 20" > /dev/quakestop/ctl'      # all CPUs busy for 20 s (cpuhog, priority 12)
ssh qnx slog2info -b smrmd                          # the decision log in the QNX system logger

python3 -I tools/ai/fetch_openeew.py  # download the real test records (not in git)
make evidence                  # evidence campaign on QNX -> evidence/
scripts/trace.sh               # kernel trace of a warning -> evidence/trace_chain.txt
scripts/trace.sh --hog         # the same with every CPU busy -> evidence/trace_chain_hog.txt
```

The QNX VM clock drifts from the host clock (no time sync on the image); the injectors measure the offset over ssh and stamp warnings in QNX time.

## Repository layout

```
apps/            QNX programs: alertd, sensord, aid, smrmd, vehicled, superd, telemd, qs_sim
common/          quakestop.h (wire + message formats, shared memory), qs_qnx.h (QNX helpers), qs_ai.h
common/libquakestop/  decision core, stop-place planner, route, vehicle model, AI features,
                 network, weights, synthetic event generator (plain C)
tools/ai/        AI training + evaluation (train.c), synth_event, OpenEEW downloader
assets/maps/     routes: baybridge.route (approximate), city.route (synthetic),
                 bridge/street/tunnel.route (3D view scenarios)
tools/           injectors, dashboards (main, 3D, passenger), trace analyser, fault campaign,
                 host unit tests (test_lib/)
scripts/         env, start/stop QNX, deploy, run, evidence, trace
evidence/        campaign results and kernel trace
docs/            design, architecture, safety case, setup notes, third-party licences
```

## Limits

- The car, the car behind and the road are simulated. QuakeStop controls a model car in real time on QNX, not a real vehicle.
- The Bay Bridge route uses rounded public lengths, not survey data, and the city route is synthetic. An OpenStreetMap export is planned.
- Shaking input is replayed into the car's sensor input: synthetic events or real earthquake records (OpenEEW). No physical sensor is attached.
- The AI is trained only on synthetic data. The real test records come from sensors far from the epicentres (weak shaking, rescaled; the features ignore scale) and from three earthquakes in one region. Hard braking is the hardest road case (1.2%); a real car could also subtract its own known braking from the sensor signal.
- Warnings are authenticated by an approved-sender list, freshness and replay checks; message signatures are not implemented yet (field reserved).
- The fleet is simulated: in the demo the host stands in for the other cars (it sends car 101's warning and receives ours). The fleet study assumes a shallow quake, a constant S-wave speed and cars spread at random.

## Team
- **Nasser (aldahmashi):** AI, tools, video
- **Haithm:** engineering

## License
[MIT](LICENSE). Third-party components and their licences are listed in [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).
