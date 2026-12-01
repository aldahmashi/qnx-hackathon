# Project name (TBD)

> One-sentence pitch: what it does and who it helps.
> *QNX Global Hackathon 2026, category: TBD*

**Demo video:** _link (YouTube/Vimeo)_ · **Devpost:** _link_

---

## What it does
_2–3 short paragraphs. Judges may score "based solely on the text description", so make this standalone._

## Why it matters (impact)
_Who has this problem? What happens if it isn't solved? Why does QNX's reliability matter here?_

## How it works
_Architecture diagram (see [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)) and a short walkthrough of each process._

## QNX technologies used
_List each QNX-specific feature and where in the code it's used. This is the "really on QNX" proof and targets the "Best Use of QNX-specific Technologies" bonus._

| QNX feature | Where | Why |
|---|---|---|
| e.g. message passing (`MsgSend`/`MsgReceive`) | `apps/...` | ... |
| e.g. process isolation / restart | ... | ... |

## AI and innovation
_What model or AI technique is used, where it runs, and what is new about the approach._

---

## Build and run

Tested on **QNX SDP 8.0** with the official **QEMU x86_64 quick start image**, built from Ubuntu 24.04 (WSL2).
Full environment setup: [docs/SETUP_NOTES.md](docs/SETUP_NOTES.md).

```bash
# 1. Start QNX (separate terminal). Log in as qnxuser / qnxuser
scripts/qnx-start.sh

# 2. Build for QNX
source scripts/env.sh          # loads qcc / q++ from SDP 8.0
make                           # output: build/x86_64/bin/

# 3. Copy to QNX and run
make deploy
make run APP=hello
```

Expected output on QNX:

```
Hello from QNX!
OS:       QNX 8.0.0
Machine:  x86pc
Hostname: qnxqemu
```

Target settings can be overridden: `QNX_TARGET_HOST=qnxuser@<ip> make deploy`.
To build for Raspberry Pi instead of QEMU: `make ARCH=aarch64le`.

## Repository layout

```
apps/<name>/      QNX programs, one folder each (built by mk/qnx.mk)
common/           headers shared between apps (e.g. message formats)
tools/            host-side tools/scripts (Linux/Windows), e.g. model training
assets/           files deployed to the target (models, sample data)
scripts/          env, start/stop QNX, deploy, run
docs/             setup notes, architecture, submission checklist
```

## Challenges, what we learned, what's next
_Fill in near the end._

## Team
- **aldahmashi**: _role_
- **_teammate_**: _role_

## License
[MIT](LICENSE). Third-party components and their licences are listed in [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).
