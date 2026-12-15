# QuakeStop: earthquake-safe stop for self-driving cars (system design)

**Version 2, 10 Dec 2026.** Team: Haithm Al-Bakri (engineering) and Nasser Al-Dahmashi (AI).
**Target:** QNX Global Hackathon 2026, Automotive & Mobility category. Deadline: Tue 15 Dec, 2:00 pm US Eastern = **Wed 16 Dec, 03:00 Malaysia time**. **Aim to submit on the evening of Mon 14 Dec**; Tue 15 Dec is the emergency day.

**Changes in version 2** (design review, 10 Dec):
1. `smrmd` keeps its state in **QNX shared memory**, so it can recover after a crash (its own `/dev/quakestop` dies with it).
2. All decision logic lives in a **plain C library (`libquakestop`)** with no QNX calls. `smrmd` uses it in real time; a **batch simulator (`qs_sim`)** uses the same code at full speed for the 1,500-run evidence campaign, run on QNX.
3. One timeout rule for `vehicled`: no command for 200 ms → **keep braking at 2.0 m/s², hazards on, never accelerate**.
4. Messages from Python to QNX use a **fixed, packed byte layout** with a size check.
5. `roadd` is merged into `libquakestop` as a route module (fewer processes). `telemd` reads shared memory, so telemetry never slows the control path.
6. `superd` detects crashes instantly through child-exit notification; heartbeats only catch *frozen* processes.
7. Checked on our image (10 Dec): it boots the instrumented kernel (tracelogger works), runs **SLM**, and includes the secpol tools. 4 virtual CPUs.
**"QuakeStop" is a working name.** Change it if you like.

This is the full design: what the system must do, how it decides, how it is built on QNX, how we prove it works, and who does what each day. A one-page summary is in `QuakeStop - project brief.md`.

Marks used:
- **(check)**: a fact we saw only in a search summary. Confirm it before it goes into the video.
- **Must / Should / Could**: feature priority. Must = needed for the demo. Should = add if time allows. Could = only if everything else is done.

---

## 1. The problem

### 1.1 In one paragraph
Self-driving cars and robotaxis now carry passengers in earthquake cities: San Francisco, Los Angeles, Tokyo, Wuhan and others. When a strong quake hits, the car has only a few seconds to act. National warning systems can give those seconds, but **no car on sale today acts on its own when a warning arrives.** In-car products only show a message to the driver. When something unusual happens, today's robotaxis either freeze where they are or wait for a remote operator. In a quake, the place where a car stops decides whether people live. A car stopped on a viaduct, under an overpass, inside a tunnel or at a tunnel mouth is in the most dangerous place on the road.

### 1.2 Evidence (harm on record)

| Event | What happened to vehicles | Deaths | Source |
|---|---|---|---|
| Loma Prieta 1989, Cypress Viaduct, Oakland | Upper deck fell onto cars below, at rush hour | **42** | [Caltrans](https://dot.ca.gov/ctnews/archive/2019-04/features/00-introduction2) |
| Loma Prieta 1989, Bay Bridge | A 50-ft deck section fell; a car drove into the gap | **1** | [SFist](https://sfist.com/2019/10/17/loma-prieta-at-30-i-was-the-guy-driving-the-pickup-behind-the-disappearing-car-in-the-video-on-the-bay-bridge) |
| Kobe 1995, Hanshin Expressway | 635 m toppled; a tour bus stopped with its front wheels over the edge | **16** | [Kobe Shimbun](https://www.kobe-np.co.jp/rentoku/sinsai/25/202001/0013039028.shtml) |
| Christchurch 2011 | A building front fell onto a bus | **8** passengers | [Architecture Now](https://architecturenow.co.nz/articles/luck-played-no-part-in-this) |
| Kumamoto 2016, Aso Ohashi bridge | The bridge fell with a student's car on it | **1** (Hikaru Yamato, 22) | [Gulf Times/AFP](https://www.gulf-times.com/story/506738/last-victim-of-massive-quake-found-in-japan) |
| Hualien, Taiwan 2024 | Rockfall killed a truck driver near a tunnel mouth; about 60 people trapped in Jinwen Tunnel | Several | [Taipei Times](https://www.taipeitimes.com/News/taiwan/archives/2024/04/04/2003815934) (check) |
| Hokkaido 2018 | Island-wide blackout; traffic lights dark; expressways closed by jams | None reported | [NEXCO East](https://www.e-nexco.co.jp/en/pressroom/hokkaido/2018/0906/00001945.html) |

**Robotaxis have already failed in city-wide events (not earthquakes):**
- **San Francisco, 20 Dec 2025:** during a power blackout, Waymo cars stalled **more than 1,500 times** and **64** were towed ([SF Standard](https://sfstandard.com/2026/07/18/waymo-pauses-service-sf-blackout-lessons-learned/)). Philip Koopman (Carnegie Mellon) said: "If this had been an earthquake, it would have been a problem" ([Reuters](https://www.yahoo.com/news/articles/analysis-waymos-san-francisco-outage-140157889.html)).
- **Wuhan, 31 Mar 2026:** about 100 Baidu robotaxis stopped at once, some on elevated roads (check) ([TechCrunch](https://techcrunch.com/2026/04/01/system-failure-paralyzes-baidu-robotaxis-in-china)).

**Why a person cannot do this well:** Japan's intensity scale says that at intensity 5-upper, "driving becomes difficult and some cars stop" ([JMA](https://www.jma.go.jp/jma/kishou/know/shindo/kaisetsu.html)). Human drivers react late, brake hard or steer wrongly.

### 1.3 Problem statement (ready to use)
> "When an earthquake strikes, a self-driving car has only seconds to act, and **where** it stops decides whether its passengers survive. Collapsed viaducts, falling bridge decks and rockfalls at tunnel mouths have killed people in vehicles from Oakland to Kobe to Hualien. Early-warning networks can give a few seconds of notice, yet no car on sale acts on that warning by itself. In recent city-wide failures, robotaxis simply froze in place, some on elevated roads. Cars need a real-time safety layer that turns official earthquake driving rules into an automatic, safe stop: slow down without causing a crash, never stop on or under a structure, and stay safe after the shaking."

---

## 2. What already exists, and what we claim

| What exists | What it does | Acts by itself? |
|---|---|---|
| Japanese car units and services (Panasonic ETC2.0 unit, Honda Internavi, Toyota) | Warn the driver; map passable roads after the quake | No |
| China, Korea, USA | Warnings go to phones, not cars | No |
| Patents: Ford US 10,599,152; Toyota US 11,281,215; Zoox US 10,807,591; GM Cruise US 11,636,715 | Describe cars that slow, stop or reroute on a warning | On paper only |
| 2020 test bus, Kawaguchi (Japan) | Stopped automatically on a practice warning; its report says *how* to stop safely on real roads is still unsolved ([report](https://qzss.go.jp/ex-demo/isos7j000000mtqr-att/applidemo19_mss.pdf)) | Demo only |
| Robotaxi operators (Waymo, Baidu and others) | No public earthquake policy found | No |
| **Headstart** (another QNX Global Hackathon 2026 entry, with an earthquake codelab) | Earthquake-related project on QNX (check its scope before the README is written) | Name it as prior art; our difference is **where to stop** (bridge, tunnel and junction rules), follower-safe braking and warning-source voting |
| Standards and laws (ISO 23793-1, UN rules, California SB 1246, China GB 44721) | Minimal-risk stops in general; none names earthquakes | n/a |

**What we can honestly say:**
- "We found no car on sale that acts on its own in an earthquake."
- "We turned official police driving rules into an automatic earthquake-safe stop (a seismic minimum-risk manoeuvre) and built it on QNX."
- "It decides on the car itself, in milliseconds, without waiting for a remote operator."

**What we must never say:**
- "First earthquake-aware car in the world." The patents above exist.
- "Our car detects earthquakes with its own sensors while driving." Nobody has proven that.
- "QNX is faster than Linux." Licence clause 4.6(i) forbids publishing comparisons of QNX with other systems.

### 2.1 Your patent question (from the meeting)
In short, the patents do not stop you from building this for the hackathon. This is general information, not legal advice:
- **Patents are national.** A US patent only has force in the US. Building and showing a prototype in Malaysia does not touch a US patent unless the same patent was also granted in Malaysia.
- **Patents protect what someone sells, not what you study.** They give the owner the right to stop others from *making, using or selling* the claimed invention for business. A non-commercial hackathon prototype is very low risk. Most countries also have an exception for research and experiments.
- **A patent protects its exact claims, not the whole idea.** Our system adds things the patents we read do not describe: police-rule stop-place logic, the bridge and tunnel rules, voting between warning sources, and a real-time design on QNX. We did not fully read the patents' claims, so we say "we did not find" rather than "they do not have".
- **Use them as strength.** Name the four patents in the README as prior art: "Four companies patented the idea. Nobody shipped it. We built a working version."
- **Only for later:** if you ever sell this, you would need a proper "freedom to operate" check by a patent lawyer.

---

## 3. The idea, the scope and the main assumptions

**The idea:** QuakeStop is a safety layer that sits on top of a self-driving system. When an earthquake warning arrives, QuakeStop takes over speed and stopping. It follows police earthquake driving rules: hazard lights on, slow down gently, never stop on or under a bridge, overpass or in a tunnel, and pull to the kerb. Then it holds the car safely until the shaking ends, and restarts carefully afterwards.

**What it is NOT:**
- **Not an earthquake detector.** The car cannot feel the first wave (P-wave) while driving; road noise is too strong. The city's seismic network detects the quake and broadcasts a warning, and the car receives it. Your team agreed this in the meeting.
- **Not a full self-driving stack.** We simulate a simple car and assume a normal self-driving system exists. QuakeStop controls speed, lane position toward the kerb, and the stop. Normal steering stays with the self-driving system.
- **Not certified.** It demonstrates an approach.

**Main assumptions:**
1. Warnings arrive as a digital message (radio, cellular broadcast or V2X). The message gives the quake size and location, plus the predicted shaking and **S-wave arrival time** at the car's position. Real systems already compute these: JMA in Japan, ShakeAlert in the US, China's network. For the demo we **simulate** the warning broadcast with real earthquake records.
2. The car knows where it is on a map, and the map marks bridges, tunnels, overpasses and junctions. OpenStreetMap already uses the tags `bridge=yes`, `tunnel=yes` and `layer` ([OSM wiki](https://wiki.openstreetmap.org/wiki/Key:bridge)).
3. The car's own motion sensor (IMU) can tell **strong** shaking from normal driving, but only once shaking is strong. So it is used to **confirm** a warning, or to act when no warning came (near the epicentre).

---

## 4. Situations the system must handle

| # | Situation | What the right behaviour looks like |
|---|---|---|
| S1 | City street, warning with 10 s to the S-wave, a car following closely | Hazards on, gentle slowing that the follower can match, pull to the kerb away from the junction, stop before the shaking |
| S2 | Approaching an overpass or a bridge, 8 s of warning | Do not enter; stop before it, outside the area where it could fall |
| S3 | On a short bridge, 8 s of warning, no shaking yet | Keep speed (never speed up), drive off the bridge, stop after it |
| S4 | On a long bridge, 3 s of warning, then strong shaking (Bay Bridge 1989: a deck section fell and a driver drove into the gap at speed) | Never stop on the deck. Before the shaking keep speed and drive off; once it shakes, slow gently to 20 km/h and roll off, so the car can stop within ~8 m of a gap it sees (R8, R8b) |
| S5 | Inside a tunnel | Do not stop inside; continue slowly to the exit, then go well past the tunnel mouth (rockfall zone) before stopping |
| S6 | No warning at all (car is near the epicentre, the "blind zone"), strong shaking starts | Own sensor detects strong shaking; go straight to the safe stop |
| S7 | Fake or wrong warning ("M7.7" from an unknown source; China pushed an M4.7 as M7.7 in Aug 2026 ([Xinhua](https://www.news.cn/politics/20260826/b5451f703436413fa6b6b7635642bfb5/c.html))) | Only the cheap step (hazards, gentle slowing); no full stop without confirmation; cancel after the expected arrival time passes |
| S8 | After the shaking | Hold; doors closed but unlocked; send status; resume slowly; treat dark traffic lights as all-way stops; avoid bridges until cleared |
| S9 | A QuakeStop process crashes during the manoeuvre | The car keeps slowing safely; the crashed process restarts within milliseconds; the manoeuvre continues |
| S10 | Coastal road with a tsunami warning | Tell passengers to walk to high ground if traffic stops; the car is the last resort |

---

## 5. Features

| ID | Feature | Priority | What it does |
|---|---|---|---|
| F1 | Warning receiver | **Must** | Accepts warnings only from approved sources. Rejects old (stale), repeated (replayed) or out-of-order messages. Computes time left until the S-wave reaches the car |
| F2 | Stage 1 "Warn" | **Must** | Within one control tick: hazard lights on, passenger message, no speeding up, gentle slowing that is safe for cars behind, and no entering bridges, tunnels or underpasses |
| F3 | Safe stop-place planner | **Must** | Uses the map to pick where to stop: kerb side, never on or under a structure, never in a tunnel or its mouth, never at a junction |
| F4 | Bridge and tunnel rules | **Must** | Never stop on a bridge, in a tunnel or under an overpass: drive on and stop after it (R8); on a bridge that is shaking, at 20 km/h (R8b). The tunnel rule continues to the exit, then past the mouth |
| F5 | Confirmation by voting | **Must** | Full stop needs 2 of 3 sources (official warning, roadside station, own sensor), or strong shaking measured by the car itself |
| F6 | False-alarm cancel | **Must** | Cancels and resumes if an official cancel arrives, or if nothing confirms the quake by the expected arrival time plus a margin |
| F7 | After-shaking behaviour | **Must** | Hold, doors unlocked, status report, careful resume (crawl, dark lights treated as all-way stops, avoid bridges) |
| F8 | QNX safety core | **Must** | Separate processes, message passing, a 100 Hz timer, real-time priorities. Only one process can command the car. A supervisor restarts crashed parts, and the car holds the last safe command if messages stop |
| F9 | Dashboard | **Must** | Road strip with the car and follower, stage banner, countdown to the S-wave, three source "votes", event log, LIVE or REPLAY label |
| F10 | Evidence pipeline | **Must** | Two honest baselines, hundreds of random runs, fault injection, `make evidence` builds all tables from logs |
| F11 | AI shaking confirmer | Should | Small model that tells real quake shaking from bumps, potholes and hard braking. Exported to plain C and run at low priority |
| F12 | `/dev/quakestop` resource manager + tracelogger | Should | Read status with `cat`; inject faults with `echo`; tracelogger proves the warning-to-brake time |
| F13 | Passenger messages in several languages | Should | Malay, English, Chinese and Arabic text (later voice) |
| F14 | Live phone as a "roadside station" | Could | Phone motion data via the phyphox app and a relay, only if the network path works by Friday |
| F15 | Tsunami mode | Could | Coastal segments are tagged; message passengers to walk to high ground |
| F16 | secpol | Could | QNX security policy so only the decision process can talk to the car process |
| F17 | Metro and train profile (future) | Future | Haithm's idea: an underground train stops at the nearest station or emergency exit, not between exits. Same core, different stop-place rules |

---

## 6. How the car behaves: the stages

QuakeStop is a **state machine**. Each state has a clear entry rule, a set of actions and a clear exit rule.

```
            valid warning (approved, fresh, new)            confirmed (2 of 3)
 NORMAL ───────────────────────────────────────► WARN ─────────────────────────► STOPPING
   ▲  ▲         strong shaking measured, no warning  │  (blind zone) ───────────────▲   │
   │  │                                              │                               │   │ car stopped
   │  └──── CANCEL ◄── cancel msg, or no confirmation by ETA + margin                │   ▼
   │                                                                                 │  HOLD
   │                                                                     shaking ends│   │
   └──────────────── RESUME (crawl, careful) ◄── LEAVE-READY ◄───────────────────────┘ ◄─┘
                     tsunami warning on a coastal segment ─► TSUNAMI (overlay)
```

| State | Enters when | What the car does | Leaves when |
|---|---|---|---|
| **NORMAL** | Start, or after RESUME / CANCEL | Normal driving | A valid warning arrives (→ WARN), or strong shaking is measured (→ STOPPING) |
| **WARN** (Stage 1) | Valid warning, predicted intensity at the car of 4 or more | Hazard lights on at once. Passenger message. Speed is capped (never speed up). Gentle slowing toward 30 km/h, safe for the follower (section 7.3). Planner blocks entering any bridge, tunnel or underpass ahead and plans a stop before it | Confirmation (→ STOPPING); cancel or timeout (→ CANCEL) |
| **STOPPING** (Stage 2) | 2 of 3 sources agree on strong shaking (intensity 5-lower or more), **or** own strong shaking alone | Follow the stop-place plan (section 7) to the chosen spot, using gentle braking unless time forces firmer braking (up to the follower-safe limit) | Speed is 0 (→ HOLD) |
| **HOLD** | Car stopped | Parking brake on. Hazards on. Doors closed but **unlocked**. Passengers told to stay inside with seatbelts until the shaking stops. Status sent | Shaking measured below threshold for 10 s (→ LEAVE-READY) |
| **LEAVE-READY** | Shaking ended | Keep the doors unlocked; keep systems on so rescuers can move the car; show the nearest safe walking direction | Route check passes (→ RESUME), or the car stays parked |
| **RESUME** | Road ahead confirmed intact, no tsunami warning | Crawl (20 km/h or less). Dark traffic lights are treated as all-way stops. Route avoids bridges until they are cleared | Back to NORMAL after a set calm time |
| **CANCEL** | Official cancel, or no confirmation by expected arrival + 5 s | Hazards off, speed back up slowly, event logged | → NORMAL |
| **TSUNAMI** (overlay) | Tsunami warning and the car is on a coastal segment | Message: "If traffic stops, leave the car and walk to high ground." Route inland | Warning lifted |

**Where the rules come from:**
- **Japan's National Police Agency:** avoid sudden steering and braking; stop on the left as safely as possible; after stopping, listen for information. If you leave the car: engine off, key inside, windows closed, doors unlocked, not on emergency routes. Don't use the car to flee a tsunami unless there is no other way ([NPA](https://www.npa.go.jp/bureau/traffic/seibi2/saigaiji/daizisinnunntennsya.html)).
- **Kanagawa police:** on an early warning, hazards on and slow gently; when strong shaking is felt, stop on the left, away from intersections ([Kanagawa police](https://www.police.pref.kanagawa.jp/kotsu/kotsu_kisei/mesf1004.html)).
- **California (Earthquake Country Alliance):** pull over, set the parking brake, avoid overpasses, bridges, power lines, signs and trees, and stay inside until the shaking stops ([ECA](https://www.earthquakecountry.org/step5/)).
- **Malaysia drives on the left**, like Japan, so "stop on the left" carries over directly.

---

## 7. Where to stop: the stop-place rules

### 7.1 Inputs to the decision
The planner looks at:
- **Map:** the segment the car is on: plain road, bridge or viaduct, tunnel, under an overpass, or junction zone. It also needs the distance to the next structure's entry and to the current structure's exit.
- **Speed:** `v`.
- **Time left:** `T`, until the S-wave reaches the car (from the warning; 0 if no warning).
- **Follower:** the gap and closing speed of the car behind.
- **Own shaking level:** none, weak or strong.
- **Forward check:** "road intact ahead", true or false. This is simulated; a real car would use its cameras and lidar.

### 7.2 The rules, in order

| # | Rule | Why |
|---|---|---|
| R1 | **Never speed up** after a warning | Police rules; more speed means longer stopping distance |
| R2 | **Never enter** a bridge, tunnel or underpass after a warning. If the car can stop before the entry with gentle braking, plan the stop **before** it, at least 30 m short of an overpass or bridge (outside the area where it could fall) | Cypress Viaduct, Bay Bridge, Hanshin Expressway |
| R3 | *(15 Dec: replaced by R8/R8b, kept behind `-DQS_KEEP_SPEED_IN_ZONES=0`)* **Already on a bridge:** keep speed and drive off **only if** both are true: (a) time to clear the bridge + 2 s margin < `T`, and (b) own sensor feels no shaking yet. Then stop after the bridge, outside the fall zone. **Otherwise** slow to a crawl (10 km/h or less) and stop in the lane with hazards | The council's fix. The Bay Bridge driver died driving on into a fallen gap. During shaking the car cannot know if the deck ahead is still there |
| R4 | **Already inside a tunnel:** do not stop inside if possible. Continue (15 Dec, R8: at the current speed, never faster; was 40 km/h or less) to the exit, then go at least 100 m past the tunnel mouth before stopping. If traffic ahead has stopped or the road is blocked, slow and stop in the lane with hazards and lights on | People trapped inside Hualien's tunnels; rockfall killed a driver near a tunnel mouth (check). A US patent family also says to drive through a tunnel before stopping (check) |
| R5 | **Under an overpass or sign gantry:** never stop under it. Stop before it if possible; if already under it, pass it first | Police rules (California, Japan) |
| R6 | **Junctions:** never stop within 30 m of a junction or on a rail crossing | Kanagawa police |
| R7 | **Pick the stop spot:** the first kerb-side spot ahead that passes R2–R6 and can be reached before `T` with follower-safe braking (7.3). If none can be reached, stop in the lane with hazards on | ISO 23793-1 allows an in-lane stop as the minimal manoeuvre (check) |
| R8 | **Inside any no-stop zone** (bridge, tunnel, overpass, junction): keep the current speed (never faster) to the end of the zone, then slow gently and stop after it. Code: `QS_KEEP_SPEED_IN_ZONES` | USGS: "DO NOT stop on or under a bridge or overpass"; Cal OES: avoid bridges, overpasses and tunnels |
| R8b | **Exception on a bridge that is shaking:** once strong shaking is felt on the deck, or so close to it that braking would not reach 20 km/h first, slow gently (≤ 2 m/s², no sudden braking) to 20 km/h and roll off; stop on the deck only if the lane is blocked. Code: `QS_BRIDGE_SHAKE_SLOW` | Bridges fail at joints and seats, leaving gaps and steps (FHWA-HRT-11-029/030; Caltrans raised seat widths 12 → 18 → 24 in). The 1989 Bay Bridge death was a car at speed into the gap. USGS: "stop, but carefully" and "watch for … bumps in the road at bridge approaches"; Japan NPA/FDMA: no sudden braking. Stopping distance at 2 m/s²: 69 m from 60 km/h, 8 m from 20 km/h. **20 km/h is our engineering choice; no authority gives a number.** Japan's NEXCO says to stop on the shoulder and makes no bridge exception: we follow USGS here |
| R10 | **During strong shaking:** never start moving again, never change lanes except toward the kerb at low speed | Shaking makes steering hard (JMA) |
| R11 | **After the shaking:** move only at a crawl, and only if "road intact ahead" covers more than the stopping distance. If not, stay stopped, unlock the doors and call for help | Avoids driving into damage that cannot be seen |

### 7.3 Braking that is safe for the car behind
A sudden hard stop can cause a rear-end crash, which you raised in the meeting. Starting values, to tune in the simulator:
- **Gentle slowing:** 2.0 m/s² (comfortable, like normal braking).
- **Firmer, only when time forces it:** up to 3.5 m/s², and only if the follower's time gap is more than 2 s.
- **Follower closer than 2 s:** braking stays at 2.0 m/s², and the car stops later or in the lane.
- **The only exception:** emergency braking for an obstacle directly ahead. That is handled by the normal self-driving system, not by QuakeStop.
- **Brake lights and hazards** come on before slowing begins.

### 7.4 How time to the S-wave is found
- **From the warning message:** use the predicted S-wave arrival time for the car's area.
- **The car's own estimate:** `T = (distance to epicentre ÷ 3.5 km/s) − time since the quake started`, a rough S-wave speed.
- **Use whichever is smaller.** Near the epicentre this gives 0, which correctly means "no warning time".

---

## 8. Warnings and confirmation

### 8.1 The warning message (simulated, modelled on real systems)
The message travels over UDP from Python (WSL2) to C (QNX). Both sides must agree on every byte, so the struct is **packed** (no hidden padding), **little-endian** (both sides are x86_64), and checked with a compile-time size assertion. Python uses the matching `struct` format string, which lives next to the C definition in `common/quakestop.h` and in `tools/qs_wire.py`.
```
struct __attribute__((packed)) qs_alert {   /* common/quakestop.h — wire format v1 */
    uint32_t magic;          /* 'QSA1' — rejects random packets */
    uint16_t source_id;      /* must be on the approved list */
    uint8_t  cancel;         /* 1 = official cancel of event_id */
    uint8_t  reserved;
    uint32_t seq;            /* must increase; repeats = replay */
    uint32_t event_id;
    uint64_t issued_ms;      /* message older than 2 s = stale */
    uint64_t origin_ms;      /* when the quake started */
    double   epi_lat, epi_lon;
    float    depth_km;
    float    magnitude;
    float    pred_intensity; /* predicted shaking at this area (JMA-style 0-7) */
    uint32_t s_arrival_ms;   /* predicted S-wave arrival, ms after origin */
    uint8_t  mac[16];        /* Could: shared-key signature check */
};
_Static_assert(sizeof(struct qs_alert) == 80, "wire format changed");
/* Python: struct.Struct('<IHBBIIQQddfffI16s') */
```
**Clock note:** "fresh" compares `issued_ms` with the QNX clock. For the demo, the injector stamps messages with the QNX VM's time (it asks once at start-up and keeps the offset), so a small clock difference between WSL2 and QNX does not make every warning "stale".

### 8.2 Checks before a warning is accepted (F1)
| Check | Fails when | Action |
|---|---|---|
| Approved source | `source_id` not on the list | Ignore; log "unapproved source" |
| Fresh | Message age > 2 s | Ignore; log "stale" |
| New | `seq` not higher than the last from that source | Ignore; log "replay" |
| Sensible | Magnitude, location or arrival time impossible | Ignore; log "implausible" |
| Signed (Could) | Signature wrong | Ignore; log "forged" |

### 8.3 Voting (F5)
Three possible sources say "strong shaking is coming or happening here":
- **A. Official warning:** accepted warning with predicted intensity of 5-lower or more.
- **B. Roadside or neighbouring station:** a nearby seismic station or V2X message. In the demo this is a replayed record, or the live phone (F14).
- **C. Own sensor:** the car's IMU measures strong shaking, confirmed by the AI (F11).

**Rules:**
- Any single valid A → **WARN** only (cheap and reversible).
- 2 of A/B/C agree → **STOPPING**.
- **C alone with strong measured shaking → STOPPING.** This covers the blind zone, where no warning comes.
- A from an unapproved source never counts.

A "vote" stays valid for 10 s. A quake reaches different places at slightly different times, so votes that arrive a little apart still count together.

### 8.4 The AI's role (F11): honest and limited
- **Job:** confirm that strong shaking measured by the car is an earthquake, not a pothole, speed bump, hard braking or a door slam.
- **Limits:**
  - It **never** stops the car alone. It only adds or removes vote C.
  - **Measured very strong shaking always counts, whatever the AI says,** so a broken AI cannot cause a missed quake.
- **Training data:**
  - Phone recordings from real drives (bus or car rides): bumps, potholes, braking, turns.
  - Real earthquake records (Chilean OpenEEW data), passed through a simple car-suspension model so they look like what a car would feel.
- **Honest test:**
  - Test on earthquakes the model never saw in training.
  - Report misses and false trips both with and without the AI.
  - Label the results "real quake records mixed into our own road recordings".
- **Runs as:** a tiny model exported as C arrays, at **low** priority, so it can never delay braking.

---

## 9. Architecture on QNX 8.0

### 9.1 Processes
```
                          ┌──────────────────────────── QNX 8.0 (QEMU x86_64, 4 CPUs) ────────────────────────────┐
 alert injector  ──UDP──► │ alertd (50)  F1 checks ───────MsgSend────────┐                                        │
 (WSL2, Python)           │                                              ▼                                        │
 quake replay /  ──UDP──► │ sensord (45) shaking level ──MsgSend───► smrmd (55)  DECISION CORE                    │
 phone relay              │      │                                    │  libquakestop: state machine, stop-place   │
                          │      └─MsgSend─► aid (10) AI ──MsgSend───►│  rules, voting, route module               │
                          │                                           │  100 Hz timer pulse                       │
                          │                                           │  /dev/quakestop/{status,ctl} (resmgr)     │
                          │                                           │  writes state ──► shared memory /qs_state │
                          │                                           ▼ MsgSend (the ONLY path to the car)        │
                          │                                  vehicled (60) car + follower model                   │
                          │                                  timeout 200 ms → brake 2.0 m/s², hazards, no accel   │
                          │ superd (62) starts all in order, restarts on child exit, heartbeats catch freezes      │
                          │ telemd (8)  reads /qs_state (read-only) ──UDP JSON──► dashboard (WSL2 → browser)       │
                          └───────────────────────────────────────────────────────────────────────────────────────┘
 qs_sim (batch simulator, same libquakestop, accelerated time) — runs the 1,500-run evidence campaign on QNX
```
Numbers in brackets are starting SCHED_FIFO priorities. **Don't copy Headstart's process layout or thresholds.**

| Process | Language | Job |
|---|---|---|
| `alertd` | C | Receives warning messages over UDP, runs the F1 checks, computes `T`, sends accepted warnings to `smrmd` |
| `sensord` | C | Reads shaking data (replay file, or the phone via relay), computes shaking level, sends it to `aid` and `smrmd`. Marks the data stale if values freeze |
| `aid` | C (model as C arrays) | AI confirmer: quake vs road bump. Lowest control-side priority |
| `smrmd` | C | **Decision core.** Calls `libquakestop` every 10 ms tick (timer pulse). Publishes `/dev/quakestop`. Writes its full state to shared memory `/qs_state` every tick and **reloads it from there after a restart** |
| `vehicled` | C | Simulated car plus the car behind. **The only process that can change speed.** Enforces braking limits. **Timeout rule:** no command for 200 ms → keep braking at 2.0 m/s² with hazards on until a command arrives or the car stops; never accelerates on its own |
| `superd` | C | Starts everything in order (`posix_spawn`). Gets notified the moment a child exits (`SIGCHLD` / `waitpid`) and restarts it. Heartbeats in shared memory detect a *frozen* (not crashed) process. Logs to slog2. SLM is on our image and is an option, but our own supervisor is easier to show and measure |
| `telemd` | C | Reads `/qs_state` read-only at low priority and sends JSON lines over UDP to the dashboard. Telemetry can never slow the control path |
| `qs_sim` | C | Not a daemon. Batch simulator: runs thousands of random scenarios through the **same** `libquakestop` code, faster than real time, and writes CSV logs for `make evidence` |

**`libquakestop` (plain C, no QNX calls):** `qs_core.c` (state machine, 2-of-3 voting, stop-place rules R1–R11), `qs_route.c` (loads `.route` text file, segment queries; replaces the old `roadd` process), `qs_vehicle.c` (car + follower physics, shared by `vehicled` and `qs_sim`). Because it has no QNX calls, it can also be unit-tested on the host with plain `gcc`.

**Shared memory `/qs_state`:** one struct with the current state, the plan, votes, the last command, a sequence counter and one heartbeat counter per process. Created by `superd` (`shm_open` + `mmap`), so it survives any single process crash. Writers use a sequence counter (seqlock) so readers never see a half-written state.

Host side, in WSL2 Ubuntu, in Python:
- **Scenario and alert injector:** sends warnings, including fake and stale ones.
- **Replay and phone relay:** feeds shaking data.
- **Map tool:** OpenStreetMap to a `.route` text file.
- **Dashboard server.**
- **Evidence scripts.**

### 9.2 QNX features we use (for the judges and the "QNX-specific tech" bonus)
| QNX feature | Where | How we show it |
|---|---|---|
| Separate protected processes (microkernel) | All parts | Kill `aid` or `alertd`; the car still stops safely |
| Message passing (MsgSend / MsgReceive / MsgReply) with priority inheritance | `alertd`, `sensord`, `aid` to `smrmd`; `smrmd` to `vehicled` | Code, plus a tracelogger capture |
| Shared memory (`shm_open` / `mmap`) | `/qs_state`: crash-surviving state, heartbeats, read-only telemetry | `smrmd` killed and restarted mid-manoeuvre resumes the same plan |
| Pulses and timers | 100 Hz control tick; alert timeouts; sensor updates | Timing log |
| Real-time priorities (SCHED_FIFO) | Control high; AI and telemetry low | Timing holds while a CPU-hog process runs |
| Resource manager | `/dev/quakestop/status` (read) and `/dev/quakestop/ctl` (fault injection) | `cat /dev/quakestop/status` on camera |
| Supervision and restart | `superd` (or SLM) | `slay smrmd` mid-manoeuvre; it restarts and the car stays safe |
| tracelogger, slog2 | Timing proof, logs | Screenshot in the README |
| secpol (Could) | Only `smrmd` may open `vehicled`'s channel | Denial shown in the log |

**Skip** APS and PPS: they are discontinued in QNX 8.0. **Skip** QPLMS unless you confirm it is on your image.

### 9.3 Timing budget (targets to measure)
These are starting targets the council set, not values from a standard. QEMU timings are **demonstration evidence only**, not proof of real-time behaviour.

| Path | Target (worst case) | Why it matters |
|---|---|---|
| Warning received → hazards + first brake command | **≤ 25 ms** | At 60 km/h a car moves 1.7 m every 100 ms |
| Control tick period | 10 ms (100 Hz) | Smooth, predictable braking |
| Detect a crashed process | near-instant (child-exit notification) | The car must not "drive blind" |
| Detect a frozen process | ≤ 50 ms (heartbeat every 10 ms) | A hung process does not exit, so it needs heartbeats |
| Restart a dead process and continue the manoeuvre | ≤ 250 ms | Meanwhile `vehicled` applies its timeout rule (brake 2.0 m/s², hazards on) |

**Priority check (day 1):** setting SCHED_FIFO priorities as `qnxuser` may be refused. If so, run the stack with `sudo` (or `on -p`), and say so in the README.

**Allowed comparison:** our good priority setup against a deliberately bad one, both on QNX. **Not allowed:** QNX against Linux or any other OS.

### 9.4 Faults and what happens
| Fault | What QuakeStop does |
|---|---|
| `alertd` crashes | `superd` restarts it; any current stage continues; new warnings are delayed by under 250 ms |
| `smrmd` crashes mid-manoeuvre | `vehicled` applies its timeout rule after 200 ms (brake 2.0 m/s², hazards on); `superd` restarts `smrmd`, which reloads its state and plan from shared memory `/qs_state` and continues the manoeuvre |
| `vehicled` crashes | `superd` restarts it; it reloads the car state from `/qs_state`. (In a real car this would be a separate, certified brake controller; we say so in the README) |
| `aid` crashes or freezes | Vote C uses the raw strong-shaking rule only; logged |
| Sensor data frozen (same values) | `sensord` marks the data stale; vote C is invalid |
| Stale, replayed or fake warning | Rejected by the F1 checks; logged |
| CPU hog at high load | Control timing is held by priorities; the AI slows down, not the braking |

---

## 10. Simulation and dashboard

- **Car model (`vehicled`):**
  - Position along the route, speed, and braking limited to the values in 7.3.
  - A follower car that reacts after 1 s and brakes up to 4 m/s².
  - The program logs the gap and the time-to-collision.
- **Route:** a real road from OpenStreetMap, converted to a `.route` text file: segments with length and type (road, bridge, tunnel, overpass, junction), plus allowed stop spots.
  - **Main choice:** the **I-80 San Francisco–Oakland Bay Bridge** corridor, which includes a long bridge and the Yerba Buena Island tunnel. This is where the 1989 deck section fell, and the city has robotaxis today.
  - **Local option:** a Kuala Lumpur route with an elevated highway and the SMART Tunnel.
  - **Fallback if the map export takes too long:** a hand-made route with real bridge and tunnel lengths.
  - **Map licence:** OpenStreetMap data is under the **ODbL**. Credit "© OpenStreetMap contributors" in the README and `docs/THIRD_PARTY.md`, and keep the `.route` files marked as derived from OSM.
- **Quake data:**
  - Chilean records from OpenEEW, free on AWS (s3://grillo-openeew). **Confirm the licence on the dataset page before downloading** (we expect CC BY-SA 4.0 or similar) and credit it in `docs/THIRD_PARTY.md`.
  - Don't use Headstart's three Mexican quakes.
- **Dashboard** (a browser on Windows, served from WSL2):
  - A side view of the route with bridge, tunnel and overpass shapes; the car and the follower; hazard lights; speed.
  - A big stage banner (NORMAL, WARN, STOPPING, HOLD…).
  - A countdown to the S-wave.
  - Three vote lights (Official, Roadside, Own sensor + AI).
  - An event log ("12:04:31.200 warning rejected: replay").
  - A LIVE (phone) or REPLAY (real record) label.
  - A small panel for faults: stale, replay, fake source, kill a process, CPU hog.
- **esmini or CARLA:** skip. CARLA needs a big graphics card. The 2-D dashboard is enough.

---

## 11. How we prove it works (evidence)

**Write the test plan first, commit it to git, then run it.**

**Three policies on the same random scenarios:**
1. **Stop in lane:** what the Waymo and Baidu cars actually did. Brake to a stop in the lane wherever you are.
2. **Normal pull-over:** stop at the nearest kerb, ignoring bridges, tunnels and overpasses.
3. **QuakeStop:** all the rules.

**How the runs are executed:** 1,500 runs of about a minute each would take about 25 hours in real time. So the campaign uses **`qs_sim`**, a batch program that links the **same `libquakestop` code** as `smrmd` and `vehicled` and steps simulated time as fast as the CPU allows. It is cross-compiled with `qcc` and **runs on QNX**, so the evidence still comes from the target. The live, real-time stack (`smrmd`, `vehicled`, …) is used for the demo scenes, the fault-injection runs (50 each, real time, scripted) and the timing measurements. The README states clearly which numbers come from which.

**Random scenarios:** 500 runs per policy, with a fixed random seed written in the test plan. `qs_sim` draws each run at random:
- start point on the route;
- speed between 40 and 100 km/h;
- warning time between 0 and 20 s;
- follower gap;
- with or without a fallen bridge section.

**What we measure (from logs only):**
| Measure | Meaning |
|---|---|
| Stops on or under a structure | Bridge, viaduct, overpass |
| Stops inside a tunnel or within 100 m of its mouth | Tunnel risk |
| Stops within 30 m of a junction | Blocking and crash risk |
| Drove into a fallen section | The Bay Bridge case |
| Smallest gap to the follower / rear-end crashes | Safety for the car behind |
| Peak braking | Comfort and safety |
| Stopped before the S-wave arrived | Timeliness |
| Warning to first brake command (median, 95th percentile, worst case) | QNX timing (our own software only) |
| False stops on fake or stale warnings | Robustness |
| Misses and false trips, with and without the AI | AI value |
| Restarts and time spent in degraded mode | Fault handling |

**Fault injection:**
- stale, replayed, out-of-order and fake-source warnings;
- frozen sensor;
- killing `alertd`, `smrmd` and `aid`;
- a CPU hog.

Each fault is run 50 times.

**Credibility rules:**
- raw logs are kept in `evidence/`;
- `make evidence` rebuilds every table;
- the numbers in the video come straight from those tables;
- the limits are written in the README.

---

## 12. Demo and video (under 3 minutes)

Label every scene **LIVE** or **REPLAY**. Use your own animations: no news footage, no copyrighted music. **No third-party logos** (Waymo, Baidu, Ford, Toyota, USGS…): the rules forbid third-party trademarks in the video. Company names may appear only as plain text facts with a source.

| Time | Scene |
|---|---|
| 0:00–0:15 | Animation: a car on a bridge as the deck ahead falls (Bay Bridge 1989). Text: 42 dead on the Cypress Viaduct, 16 on the Hanshin Expressway |
| 0:15–0:35 | The gap: "No car on sale acts on its own." Waymo blackout: 1,500+ stalls. Koopman's quote. Four patents, no product |
| 0:35–0:50 | QNX proof: `uname -a`, `pidin` showing the processes and priorities, `cat /dev/quakestop/status` |
| 0:50–1:25 | REPLAY, Bay Bridge route, split screen. Stop-in-lane stops on the bridge; QuakeStop stops before the bridge |
| 1:25–1:50 | On a bridge when the shaking starts: QuakeStop slows to 20 km/h, rolls off and stops after it (R8b). The final scene list is in `docs/VIDEO_SCRIPT.md` |
| 1:50–2:05 | Fake "M7.7" from an unapproved source: rejected; car stays in WARN, then cancels |
| 2:05–2:20 | `slay smrmd` during the stop: the car keeps slowing; the process restarts; tracelogger timing shown |
| 2:20–2:45 | Evidence table: three policies × 500 runs |
| 2:45–2:58 | Close: who would use it (robotaxi fleets, Japan, US West Coast, China, Indonesia), and the QNX features used |

---

## 13. Repository layout (team repo `qnx-hackathon`)
```
common/
  quakestop.h               # wire formats, states, shared-memory layout - agree first, then don't change alone
  libquakestop/             # plain C, no QNX calls: state machine, planner, voting, route, vehicle model
apps/
  alertd/  sensord/  aid/  smrmd/  vehicled/  superd/  telemd/  qs_sim/
tools/
  qs_wire.py  inject_alerts.py  replay_quake.py  phone_relay.py
  osm_to_route.py   dashboard/   evidence/ (run_all.py, tables.py)
  test_lib/                 # host unit tests for libquakestop (plain gcc)
assets/maps/route_bay_bridge.json  (route_kl.json)
evidence/test_plan.md  logs/  results/
docs/QUAKESTOP_DESIGN.md  docs/ARCHITECTURE.md  docs/THIRD_PARTY.md
README.md   # story, diagram, QNX features table, results, prior art (incl. Headstart, the four patents), honest limits
```
Build and run with the existing system: `make`, `make deploy`, `make run APP=...`. `assets/` is deployed to the target by `make deploy`.

---

## 14. Who does what

Adjust as you like.

| Haithm (engineering) | Nasser (AI) |
|---|---|
| `common/quakestop.h` (with Nasser) | `common/quakestop.h` (with Haithm) |
| `libquakestop`: state machine + stop-place planner + voting | `aid`: road-vibration recordings, quake data, training, export to C |
| `vehicled` + vehicle model; `smrmd` (timer pulse, resmgr, shared memory) | `osm_to_route.py` → `.route` file |
| `alertd`: checks, ETA | Alert injector (`inject_alerts.py`) and scenario generator |
| `superd`, `telemd`, priorities | Dashboard |
| `qs_sim` + `make evidence` pipeline; tracelogger timing, CPU-hog test | Test plan (written first), fault campaign script, checking every (check) fact |
| README technical parts | Video script and editing, Devpost text |

**One laptop:** Nasser's work is mostly host-side Python (WSL2) and can run in a second terminal while Haithm works on QNX code. Agree on who types when; review each other's work instead of waiting. The evidence pipeline moved to Haithm because it is tied to `qs_sim`.

---

## 15. Day-by-day plan (today is Thursday 10 Dec)

| Day | Haithm | Nasser | Done when |
|---|---|---|---|
| **Thu 10** | Agree `quakestop.h`. Skeleton: `alertd` → `smrmd` → `vehicled` with a 100 Hz timer pulse, printing state changes. Test UDP from WSL2 into QNX; test SCHED_FIFO priorities as `qnxuser` | `qs_wire.py` + `inject_alerts.py` (send one warning). Test plan draft. Export the Bay Bridge route to a `.route` file | A hand-sent warning makes the car slow in QNX; UDP path works |
| **Fri 11** | `libquakestop`: stop-place rules R1–R11; follower-safe braking; HOLD and RESUME; host unit tests | Dashboard v1 (route, car, stage, countdown) from `telemd`; scenario generator; start road-vibration recordings | Bay Bridge replay: car stops before the bridge |
| **Sat 12** | Voting, cancel, F1 checks; `superd` restart + shared-memory recovery; `/dev/quakestop`; tracelogger; `qs_sim` | AI trained and exported to C; joined to vote C; fault panel | **Feature freeze at midnight** |
| **Sun 13** | Run `make evidence` (500 runs × 3 policies via `qs_sim` + live fault runs); README | Record all video takes; check every (check) fact | All numbers and footage ready |
| **Mon 14** | Fresh-clone build test; Devpost text; **submit in the evening** | Edit the video under 3:00; upload it public on YouTube | **Submitted** |
| **Tue 15** | Emergency day only: fixes, re-upload if needed | Open the video while logged out | Final check well before 03:00 Wed 16 Dec |

**Cut list if late, in this order:**
1. live phone (F14);
2. secpol (F16);
3. tsunami mode (F15);
4. multi-language messages (F13);
5. the Kuala Lumpur route;
6. the AI. Keep the raw strong-shaking rule and say so honestly.

**Never cut:** the stop-place rules, the follower-safe braking, the crash-and-restart test or the evidence table.

---

## 16. Risks and backups

| Risk | Backup |
|---|---|
| UDP from WSL2 into the QNX guest does not work | Send through a relay inside WSL2 to 192.168.122.x. If that also fails, read scenario files on QNX directly |
| OpenStreetMap export takes too long | Hand-made route with real Bay Bridge and tunnel lengths |
| AI is weak | Keep it as a confirmer only; report the numbers honestly; the safety rules do not depend on it |
| Judges say "Ford and Toyota did this" | "They patented the trigger. Nobody shipped it. We built the stop-place logic from police rules and proved it with 1,500 runs" |
| Judges say "any OS could run a state machine" | Show the timing budget, priority inheritance, crash-and-restart under load, and tracelogger proof |
| Time runs out | Follow the cut list; the feature freeze on Saturday is firm |

## 17. Honest limits (write these in the README)
- **Simulated:** the warnings and the car are simulated; the earthquake records are real.
- **Timing:** QEMU under WSL2 is not proof of real-time behaviour. Timing numbers are demonstration evidence only.
- **Forward check:** "road intact ahead" is simulated. A real car would need its cameras and lidar for this.
- **Starting values:** braking limits, distances and thresholds are starting values tuned on our own scenarios.
- **No certification:** nothing is certified.
- **Warnings:** the system depends on a warning network for early action. Without a network, only strong-shaking detection works.

## 18. Future uses (one slide, not part of the build)
- **Underground metro (Haithm's idea):** on a warning, the train stops at the next station or emergency exit, not between exits where passengers would be trapped.
- **Buses, cable cars and trucks carrying dangerous goods:** the same safety core with a different stop-place map.
- **Robotaxi fleets:** an operator can see every car's state on one screen after a quake.

## Words used
- **P-wave:** the small first earthquake wave.
- **S-wave:** the strong second wave that does the damage.
- **EEW:** earthquake early warning.
- **Blind zone:** the area near the epicentre where the warning comes too late.
- **Minimum-risk manoeuvre:** the standard name for what an automated car does to reach a safe stopped state.
- **Resource manager:** a QNX program that appears as a file, such as `/dev/quakestop`.
- **SCHED_FIFO:** a real-time scheduling mode.
- **Fall zone:** the area under or right next to a structure that could fall.
