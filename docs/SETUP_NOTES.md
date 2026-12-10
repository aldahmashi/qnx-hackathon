# QNX 8.0 setup notes (QNX Global Hackathon)

How we set up QNX on a Windows laptop, so a teammate can do the same.
The chain is: **Windows 11 → WSL2 (Ubuntu 24.04) → QEMU → QNX 8.0**.

---

## 0. Requirements

- Windows 11 with WSL2 and **Ubuntu 24.04** (22.04 also works).
- `/dev/kvm` must exist inside Ubuntu (`ls -l /dev/kvm`). It gives QEMU hardware speed.
- About 10 GB free disk space and at least 8 GB of RAM in the laptop.
- A free myQNX account with the **QNX SDP 8.0 non-commercial licence** (QNX Everywhere).

Optional: cap the RAM WSL can use. Create `C:\Users\<you>\.wslconfig` containing:

```ini
[wsl2]
memory=6GB
```

then run `wsl --shutdown` in PowerShell and reopen Ubuntu.

---

## 1. One-time install

### 1.1 QEMU and host tools (Ubuntu 24.04)

```bash
sudo apt update
sudo apt install -y qemu-system qemu-utils qemu-user qemu-user-binfmt qemu-block-extra \
    libvirt-daemon-system libvirt-clients libguestfs-tools bridge-utils \
    build-essential cmake ninja-build pkg-config python3-pip net-tools
sudo usermod -aG kvm,libvirt $USER
```

Then restart WSL so the new groups take effect. In **PowerShell**: `wsl --shutdown`, wait 10 seconds, and reopen Ubuntu.
Check with `id -nG`: the list must include `kvm` and `libvirt`.

### 1.2 QNX Software Center

1. In a browser, log in at qnx.com and download the **Linux** installer
   (`qnx-setup-<version>-linux.run`).
2. In Ubuntu:

   ```bash
   mkdir -p ~/qnx-installer
   cp /mnt/c/Users/<you>/Downloads/qnx-setup-*-linux.run ~/qnx-installer/
   cd ~/qnx-installer && chmod +x qnx-setup-*-linux.run && ./qnx-setup-*-linux.run
   ```

   The licence text appears in the terminal. Press `q`, type `y`, and press Enter. The Software Center window then opens. Sign in with myQNX.

### 1.3 SDP 8.0 and the QEMU image

- In the Software Center, go to **Add Installation**, choose **QNX Software Development Platform 8.0**
  (use 8.0, not newer, because the hackathon requires QNX 8.0), and set the folder to `~/qnx800`.
- Then add the package **`com.qnx.qnx800.quickstart.qemu`**.
  If typing in the GUI search box doesn't work (a WSL quirk), use the command line instead:

  ```bash
  read -p "myQNX email: " QU; read -s -p "myQNX password: " QP; echo
  ~/qnx/qnxsoftwarecenter/qnxsoftwarecenter_clt -myqnx.user "$QU" -myqnx.password "$QP" \
      -destination ~/qnx800 -installPackage com.qnx.qnx800.quickstart.qemu
  unset QU QP
  ```

### 1.4 Unpack the QEMU image (once)

```bash
cd ~/qnx800/images/qemu && ./unpack_qemu_image.sh
```

---

## 2. Start QNX

Shortcut from the repo: `scripts/qnx-start.sh` (stop: `scripts/qnx-stop.sh`, IP: `scripts/qnx-ip.sh`). By hand:

```bash
cd ~/qnx800 && source qnxsdp-env.sh
cd images/qemu/qemu
mkqnximage --run
```

- **The first time only**, it asks for your sudo password to set up QEMU networking.
- Boot messages scroll by, then you see a `login:` prompt. Errors about `/dev/screen` are **normal**,
  because this image has no graphics.
- **Login:** `qnxuser` / password `qnxuser`. (`root`/`root` does **not** work.)
- Leave this window open. QNX keeps running in it.

**Get the QNX IP** (from another Ubuntu window):

```bash
cd ~/qnx800 && source qnxsdp-env.sh && cd images/qemu/qemu && mkqnximage --getip
# or: virsh -c qemu:///system net-dhcp-leases default
```

On our machine it was `192.168.122.146`. It may change, so check after each restart.

---

## 3. Build a program and run it on QNX

**With the repo (normal way):**

```bash
cd ~/qnx-hackathon
source scripts/env.sh        # load QNX tools (once per terminal)
make                         # build all apps/ for QNX x86_64
make deploy                  # copy to QNX: /data/home/qnxuser/qnx-hackathon/bin
make run APP=hello           # run on QNX
```

(`make deploy` and `make run` use the `qnx` SSH alias from "log in with no password" below.
Without it, use `QNX_TARGET_HOST=qnxuser@<QNX-IP> make deploy`.)

**By hand (what the Makefile does underneath):**

```bash
cd ~/qnx800 && source qnxsdp-env.sh          # load QNX tools
cd ~/qnx-hackathon/apps/hello
qcc -Vgcc_ntox86_64 -Wall -o hello hello.c   # cross-compile for QNX x86_64 (use q++ for C++)
scp hello qnxuser@<QNX-IP>:/tmp/hello        # copy to QNX
ssh qnxuser@<QNX-IP> /tmp/hello              # run on QNX
```

Expected output:

```
Hello from QNX!
OS:       QNX 8.0.0
Machine:  x86pc
Hostname: qnxqemu
```

`/tmp` on QNX is wiped when QNX restarts. For files you want to keep, use `/data/home/qnxuser`.

### Optional: log in with no password

```bash
ssh-keygen -t ed25519 -N "" -C "qnx-vm-dev" -f ~/.ssh/qnx_vm_ed25519
ssh-copy-id -i ~/.ssh/qnx_vm_ed25519.pub qnxuser@<QNX-IP>     # password: qnxuser
printf '\nHost qnx\n    HostName <QNX-IP>\n    User qnxuser\n    IdentityFile ~/.ssh/qnx_vm_ed25519\n    IdentitiesOnly yes\n' >> ~/.ssh/config
```

After this, `ssh qnx`, `scp hello qnx:/tmp/` and `ssh qnx /tmp/hello` work without a password.

---

## 4. Stop QNX

Either of these:

- In the QNX window, press **Ctrl+A**, then **X**.
- From another Ubuntu window:

  ```bash
  cd ~/qnx800 && source qnxsdp-env.sh && cd images/qemu/qemu && mkqnximage --stop
  ```

---

## 5. VS Code

1. On Windows, install VS Code and the **WSL** extension (Microsoft).
2. In Ubuntu, run `cd ~/qnx-hackathon && code .`. The bottom-left corner should say **WSL: Ubuntu**.
3. In that window, open Extensions, find **QNX Toolkit** (publisher QNX), and click **Install in WSL: Ubuntu**.
4. Settings go in the **Remote [WSL: Ubuntu]** tab, not the User tab (the User tab is Windows-side and can't see Linux paths).
   These are the WSL-side settings we use, saved in `~/.vscode-server/data/Machine/settings.json`:

   ```json
   {
       "qnx.sdpPath": "/home/<you>/qnx800",
       "qnx.targets.list": [
           { "name": "qnx-qemu", "address": "<QNX-IP>", "port": "8000",
             "path": "/home/<you>/qnx800/images/qemu/qemu" }
       ],
       "qnx.targets.defaultTarget": "qnx-qemu",
       "qnx.targets.defaults.sshCommand": "ssh qnxuser@${env:QNX_TARGET_ADDRESS}",
       "qnx.archList": "x86_64"
   }
   ```

5. Reload the window (Ctrl+Shift+P, then **Reload Window**). In the QNX panel, the `qnx-qemu` target should
   appear. Right-click it and choose **Start Monitoring** to see the QNX processes.

---

## 6. Problems we hit (and the fixes)

| Problem | Fix |
|---|---|
| `sudo` fails inside a non-interactive terminal prompt | Run sudo commands in a normal Ubuntu window |
| `apt` install did nothing on the first try | Ubuntu's auto-updater was holding the lock. Wait a minute and run it again |
| Commands fail with `PS C:\...>` errors | That's PowerShell. Type `wsl` first to switch into Ubuntu |
| Forgot the Ubuntu password | PowerShell: `wsl -u root`, then `passwd <user>`, then `exit` |
| Installer stuck or no window | The licence is shown in the terminal. Press `q` and then `y` |
| Can't type in the Software Center search box | Use `qnxsoftwarecenter_clt` (see 1.3) |
| `mkqnximage --getip`: "Cannot find arp" | `sudo apt install net-tools` |
| QNX login "incorrect" | Use `qnxuser` / `qnxuser`, not your myQNX account |
| VS Code: "/home/... is not a directory" | Set `qnx.sdpPath` under **Remote [WSL: Ubuntu]**, not under User |

---

## 7. Useful facts for the project

- On QNX's `apk` repositories (x86_64, QNX 8.0.5), these are available as ready-made packages:
  **onnxruntime 1.24.4**, **ffmpeg 8.0**, **python3 3.14**, **gstreamer**, and **cmake**.
  Install on QNX with `sudo apk update && sudo apk add <package>` (the sudo password is `qnxuser`).
- TensorFlow Lite and OpenCV are not packaged. You have to build them from `github.com/qnx-ports/build-files`.
- The QEMU image has **no graphics** (no `/dev/screen`), so GUI samples like `gles2-gears` won't run.
- Hackathon deadline: **Tue 15 Dec 2026, 2:00 pm ET = Wed 16 Dec, 3:00 am Malaysia time**.

## Day-1 checks on the QNX target (10 Dec 2026, task T0)

- **Real-time priority as `qnxuser`: works.** `on -p 60f` and `pthread_setschedparam(SCHED_FIFO, 60)` both succeed without root.
  `pidin` shows a server's priority *while it waits*; it changes to the client's priority while serving a message (priority inheritance).
  Timer pulses must carry the daemon's own priority (`qs_start_tick()` does this); a default-priority pulse drops the thread to 10.
- **UDP from WSL2 to QNX: works.** The host is `192.168.122.1` as seen from the VM (libvirt bridge); QNX listens on 47001/47002, telemetry goes back to 47010.
- **The QNX image has no `date` command.** Read the time with `python3 -c "import time;print(time.time())"`.
- **The VM clock drifts behind the host clock** (about 1.7 s at boot, 3+ s after half an hour). The injectors measure the offset over ssh
  (cached 60 s in `tools/.qnx_offset`) and stamp warnings in QNX time; without that, `alertd` would reject warnings as stale.
- **`qcc` ignores `-MMD`.** `mk/qnx.mk` passes `-Wp,-MMD,…` instead so header edits trigger rebuilds.
- **Needs root:** `tracelogger` (kernel tracing), `resmgr_attach` under `/dev`, and `pidin` listing other users' processes (e.g. `io-sock`).
  Use `sudo` on the target; `superd`/`telemd` drop root right after registering `/dev/quakestop/status`.
- `traceprinter` (host, in the SDP) decodes `.kev` files from the target.
