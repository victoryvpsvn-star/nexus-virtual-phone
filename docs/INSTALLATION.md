# Installation Guide — Nexus Android Emulator 3.0.0

Nexus is a **manager**. On Windows it drives the hypervisor **built into Windows** (Hyper-V) —
nothing to download. On Linux (and optionally on Windows) it drives an externally installed QEMU.
You always need two more things before `nexus start` will work:

1. **ADB** (Android platform-tools) — required on every backend for input injection, keep-alive,
   macros and screenshots
2. **An Android-x86 ISO** (one-time, for installing Android into each instance's disk)

**Windows 10/11 Pro/Enterprise/Education** → use the
[Hyper-V backend](#windows-with-hyper-v-recommended-no-qemu) (recommended, no QEMU).
**Windows Home or QEMU preference** → use the [QEMU backend](#windows-with-qemu-optional-fallback-backend).
**Linux** → [QEMU backend](#linux-x86-64-qemu-backend) (the default there).

`nexus doctor` verifies everything at the end of this guide.

> Hướng dẫn chi tiết bằng tiếng Việt cho backend Hyper-V: [HYPERV.vi.md](HYPERV.vi.md).

---

## Table of Contents

- [Windows with Hyper-V (recommended, no QEMU)](#windows-with-hyper-v-recommended-no-qemu)
  - [Prerequisites](#prerequisites)
  - [Step 1 — Enable Hyper-V](#step-1--enable-hyper-v)
  - [Step 2 — Verify (nexus doctor / nexus hyperv status)](#step-2--verify-nexus-doctor--nexus-hyperv-status)
  - [Step 3 — Install ADB](#step-3--install-adb)
  - [Step 4 — Download an Android-x86 ISO](#step-4--download-an-android-x86-iso)
  - [Step 5 — Create your first VM](#step-5--create-your-first-vm)
  - [Step 6 — ADB setup inside the guest](#step-6--adb-setup-inside-the-guest)
- [Windows with QEMU (optional fallback backend)](#windows-with-qemu-optional-fallback-backend)
- [Linux x86-64 (QEMU backend)](#linux-x86-64-qemu-backend)
- [Verify with nexus doctor](#verify-with-nexus-doctor)
- [Troubleshooting](#troubleshooting)

---

## Windows with Hyper-V (recommended, no QEMU)

This path uses the Hyper-V hypervisor that ships with Windows. **You do not install QEMU at all.**

### Prerequisites

- **Windows 10/11 Pro, Enterprise or Education** (64-bit). Windows **Home** does not include
  Hyper-V and it cannot be enabled there — Home users must use the
  [QEMU backend](#windows-with-qemu-optional-fallback-backend) instead.
- **VT-x / AMD-V enabled in BIOS/UEFI.** Check: Task Manager → Performance → CPU →
  "Virtualization: Enabled". If it reads "Disabled", enable it in your BIOS/UEFI firmware
  settings first.
- **A terminal running as Administrator.** All Hyper-V VM operations (create/start/stop the VM,
  attach the ISO) go through the Hyper-V management interfaces, which require an elevated token.
  Right-click your terminal (Windows Terminal / cmd / PowerShell) → *Run as administrator*, and
  run `nexus` from there.

### Step 1 — Enable Hyper-V

Pick **one** of the three ways (they do the same thing). A **reboot is required** afterwards in
every case.

**Option A — Nexus (easiest):** from any terminal, even a non-elevated one:

```bat
nexus hyperv enable
```

This launches the elevated enablement: accept the **UAC prompt**, wait for it to finish, then
reboot. It enables the `Microsoft-Hyper-V` optional feature (all sub-features) and sets the
hypervisor launch type to `auto`.

**Option B — Windows Features GUI:**

- Windows 11: *Settings* → *Apps* → *Optional features* → *More Windows features* (bottom) →
  check **Hyper-V** → OK.
- Windows 10: *Start* → search **"Turn Windows features on or off"** → check **Hyper-V** → OK.

**Option C — PowerShell / DISM (admin):**

```powershell
# PowerShell (admin)
Enable-WindowsOptionalFeature -Online -FeatureName Microsoft-Hyper-V -All

# or the DISM equivalent (admin)
dism.exe /online /enable-feature /featurename:Microsoft-Hyper-V-All /All /NoRestart
```

> **UAC/elevation notes:** `nexus hyperv enable` is the only Hyper-V command that works from a
> normal terminal (it elevates itself via UAC). Everything else — `create`, `start`, `stop`,
> `console`, `iso-eject`, `adb-rescan` on Hyper-V instances — must run from an Administrator
> terminal. `nexus hyperv status` shows an `elevated` line so you can check your current terminal.

### Step 2 — Verify (nexus doctor / nexus hyperv status)

After the reboot, open an **Administrator** terminal and run:

```bat
nexus hyperv status
nexus doctor
```

`nexus hyperv status` prints a deep report: Hyper-V module present, hypervisor running, terminal
elevated, `vmconnect.exe` found, virtual switch available, Windows edition supported. Every line
should read OK. `nexus doctor` folds the same Hyper-V checks into the general environment report.

### Step 3 — Install ADB

ADB is still required on the Hyper-V backend (input injection, keep-alive, macros, screenshots):

1. Download **SDK Platform-Tools for Windows** from
   <https://developer.android.com/tools/releases/platform-tools>.
2. Extract it to a permanent folder, e.g. `C:\platform-tools`.
3. Add that folder to `PATH` (*Start* → search **"environment variables"** → *Edit the system
   environment variables* → *Environment Variables…* → under *System variables* select `Path` →
   *Edit* → *New* → enter `C:\platform-tools` → OK).
4. Verify in a **new** terminal:

```powershell
adb --version
```

### Step 4 — Download an Android-x86 ISO

- Recommended: **`android-x86_64-9.0-r2.iso`** from <https://www.android-x86.org/download>
  (Android-x86 **9.0 or newer** — the kernel must be Hyper-V-aware).
- BlissOS ISOs (<https://blissos.org/>) also work (BlissOS 12+ recommended).
- Keep the file somewhere permanent (e.g. `C:\iso\`) — you will register it with
  `nexus image import`.

### Step 5 — Create your first VM

From the **Administrator** terminal:

```bat
nexus image import C:\iso\android-x86_64-9.0-r2.iso
nexus create my-droid --treo
nexus image install-boot 1
nexus start 1
nexus console 1
```

What happens:

1. `nexus create` uses `--backend auto` by default, which resolves to **Hyper-V on Windows**.
   (You can see or change the default with `nexus backend` / `nexus backend hyperv|qemu`.)
2. The first `start` provisions a sparse dynamic `disk.vhdx` (`New-VHD`), creates a
   **Generation 1** VM named `NEXUS-<id>-<name>` (BIOS boot — Android-x86 needs legacy boot),
   applies the performance profile tuning, attaches the ISO to the DVD drive and starts the VM.
3. `nexus console 1` opens the **VM Connect** window (`vmconnect.exe`) — the Hyper-V console.

The GRUB / Android-x86 installer appears in the VM Connect window (one-time). Install Android to
the virtual disk as on a real PC: choose **Installation — Install Android-x86 to harddisk**,
partition the disk, pick the **ext4** filesystem, install GRUB when asked. Graphics note: the
Hyper-V console is **basic video** (a plain framebuffer, no 3D acceleration) — that is a platform
fact, not a bug.

**After Android is installed:** run

```bat
nexus restart 1
```

Non-install starts boot from `disk.vhdx`, and **the install ISO is auto-ejected** on every
non-install start (you can also detach it manually any time with `nexus iso-eject 1`).

**Portable mode:** the release zip ships with `Launch-GUI.bat`, which sets `NEXUS_PORTABLE=1`
before starting `NexusAndroid.exe`. With that variable set, Nexus keeps all data in a folder next
to the exe instead of `%LOCALAPPDATA%`. Without it, data lives in
`%LOCALAPPDATA%\NexusAndroidEmulator`.

### Step 6 — ADB setup inside the guest

Hyper-V instances live on the host-private NAT subnet; ADB talks to the guest over the network:

1. In the guest Android: *Settings* → *About* → tap **Build number** 7× to unlock
   **Developer options**, then enable **"ADB over network"** (on some builds:
   "Wireless debugging" / "ADB over Wi-Fi").
2. Nexus discovers the guest IP automatically from the instance's **static MAC** (neighbor-cache
   lookup, then a subnet scan for an open ADB port) and connects `adb` to it.
3. Test and troubleshoot:

```bat
nexus adb 1 get-state        :: should print: device
nexus adb-rescan 1           :: re-run IP discovery if ADB does not connect
```

If auto-discovery keeps failing (unusual network setups), pass the address explicitly at creation
time — find the guest IP in Android (Settings → Wi-Fi / `ip` in a terminal app, it will be on the
NAT subnet):

```bat
nexus create my-droid --adb-ip 192.168.137.50
```

---

## Windows with QEMU (optional fallback backend)

Choose this path if you run **Windows Home**, prefer **VNC**, or want **virgl** graphics. You
create instances with `nexus create --backend qemu` (or `nexus backend qemu` to make it the
default for new instances). Everything below is the same as before v3.

### Step 1 — Install QEMU (Windows)

**Option A — Chocolatey (easiest):**

```powershell
# If you don't have Chocolatey: https://chocolatey.org/install
choco install qemu -y
```

**Option B — Official installer:**

1. Download the latest `qemu-w64-setup.exe` from <https://qemu.weilnetz.de/w64/>.
2. Run the installer (default location: `C:\Program Files\qemu`).
3. Add QEMU to your PATH so `nexus` can find it:
   - `Start` → search **"environment variables"** → *Edit the system environment variables* →
     *Environment Variables…* → under *System variables* select `Path` → *Edit* → *New* →
     enter `C:\Program Files\qemu` → OK.
4. Open a **new** terminal and verify:

```powershell
qemu-system-x86_64 --version
qemu-img --version
```

### Step 2 — Enable WHPX (hardware acceleration for QEMU)

Without the Windows Hypervisor Platform, QEMU falls back to TCG software emulation — functional,
but much slower. Enable it once:

**GUI way:** `Start` → search **"Turn Windows features on or off"** → check
**"Windows Hypervisor Platform"** (on some systems listed under Hyper-V) → OK → reboot.

**PowerShell way (admin):**

```powershell
Enable-WindowsOptionalFeature -Online -FeatureName HypervisorPlatform -All
```

Also make sure virtualization (VT-x / AMD-V) is enabled in your BIOS/UEFI — check the Task Manager
→ Performance → CPU → "Virtualization: Enabled".

> Note: if you run a third-party hypervisor (VirtualBox older versions, some AV products with
> "core isolation" features) they can conflict with WHPX. If WHPX fails to start, Nexus still
> works via TCG — `nexus doctor` will tell you which one is active.

### Step 3 — Install ADB

Same as the Hyper-V path — see [Step 3 above](#step-3--install-adb).

### Step 4 — Download an Android-x86 ISO

Same as the Hyper-V path — see [Step 4 above](#step-4--download-an-android-x86-iso).

### Step 5 — Get Nexus and verify

1. Download `nexus-android-emulator-<version>-win64.zip` from the repository's **Releases** page
   and extract it anywhere (e.g. `C:\NexusAndroid`). The release zip is built automatically by CI
   from source.
2. Optional: add the folder to `PATH` so `nexus` works from any terminal.
3. Open a terminal in that folder and run (note the explicit `--backend qemu`):

```bat
nexus doctor
nexus image import C:\iso\android-x86_64-9.0-r2.iso
nexus create my-droid --backend qemu --treo --headless
nexus image install-boot 1
nexus start 1
```

4. First start boots the ISO installer: connect a VNC viewer to `127.0.0.1:5901` and install
   Android-x86 to the virtual disk (one-time). After that, `nexus start 1` boots from disk.
   `nexus console 1` prints the VNC endpoint (the QEMU backend opens no window of its own).

---

## Linux x86-64 (QEMU backend)

The Hyper-V backend is Windows-only; on Linux the QEMU backend is the default and `--backend auto`
resolves to it automatically.

### 1. Install QEMU + tools

```bash
# Debian / Ubuntu / Kali
sudo apt update
sudo apt install -y qemu-system-x86 qemu-utils

# Fedora / RHEL
sudo dnf install -y qemu-system-x86 qemu-img

# Arch / Manjaro
sudo pacman -S qemu-full
```

Verify:

```bash
qemu-system-x86_64 --version
qemu-img --version
```

### 2. Check KVM access

KVM is the Linux hardware-acceleration layer — Nexus checks for it automatically.

```bash
ls -l /dev/kvm
```

- If you see `/dev/kvm` with your user (or a group you're in, commonly `kvm`) having `rw` access,
  you're done.
- If the file exists but you lack permission: `sudo usermod -aG kvm $USER`, then log out and back in.
- If the file doesn't exist at all: enable **VT-x / AMD-V (SVM)** in BIOS, and check whether your
  kernel module is loaded (`lsmod | grep kvm`). On some distros you may need
  `sudo modprobe kvm_intel` (Intel) or `sudo modprobe kvm_amd` (AMD). Without KVM, QEMU runs in
  TCG mode — slower but still functional.

### 3. Install ADB

```bash
# Debian / Ubuntu
sudo apt install -y adb            # or: google-android-platform-tools-installer

# Fedora
sudo dnf install -y android-tools

# Arch
sudo pacman -S android-tools

# Or the official binaries (works on any distro):
# https://developer.android.com/tools/releases/platform-tools
```

Verify: `adb --version`

### 4. Download an Android-x86 ISO

```bash
mkdir -p ~/iso
# Download android-x86_64-9.0-r2.iso from https://www.android-x86.org/download
# Verify the checksum published on the download page, then:
sha1sum ~/iso/android-x86_64-9.0-r2.iso
```

### 5. Build and run Nexus

```bash
sudo apt install -y cmake build-essential   # Debian/Ubuntu; use dnf/pacman equivalents elsewhere
git clone <this-repository> nexus-android-emulator
cd nexus-android-emulator
./scripts/build_linux.sh

./build/nexus doctor
./build/nexus image import ~/iso/android-x86_64-9.0-r2.iso
./build/nexus create my-droid --treo --headless
./build/nexus image install-boot 1
./build/nexus start 1
```

First start boots the ISO installer (attach a VNC viewer to `127.0.0.1:5901`, or use
`./build/nexus screenshot 1 install.png` repeatedly to follow along headless). Data is kept in
`~/.nexus-android`.

Cross-compiling Windows binaries from Linux: `sudo apt install mingw-w64 && ./scripts/build_windows.sh`.

---

## Verify with nexus doctor

`nexus doctor` prints a human-readable report and is the first thing to run on any new machine.
Example output on a Hyper-V-ready Windows machine (illustrative):

```
Nexus Environment Doctor
========================
[OK] adb : C:\platform-tools\adb.exe
Hyper-V environment:
  [OK] module       : Hyper-V PowerShell module present
  [OK] hypervisor   : Hyper-V is running
  [OK] elevated     : yes (Administrator)
  [OK] vmconnect    : C:\Windows\System32\vmconnect.exe
  [OK] switch       : Default Switch
  [OK] edition      : Windows 10/11 Pro/Enterprise/Education
[INFO] qemu-system-x86_64 : not found (only needed for the qemu backend)
[INFO] qemu-img : not found (only needed for the qemu backend)
  [OK ] data directory : C:\Users\you\AppData\Local\NexusAndroidEmulator
  instances stored     : 0
  default ISO          : (none - run: nexus image import)
  manager version      : v3.0.0
```

On the QEMU paths (Windows fallback / Linux) the report instead lists
`qemu-system-x86_64` / `qemu-img` / `adb` / `accel (WHPX)` or `accel (KVM)` — all four should be
`[OK]` before you create instances on that backend. Any `[MISSING]` line tells you exactly which
step above to redo.

`nexus hyperv status` prints the standalone deep Hyper-V report (same checks, more detail) and is
the fastest way to answer "why is Hyper-V not working?".

---

## Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| `nexus hyperv status`: module not found | Hyper-V feature not enabled, or Windows Home | Enable it (Step 1). If you are on Windows **Home**, Hyper-V is not supported — install QEMU and use `nexus create --backend qemu`. |
| Hyper-V operations fail with access denied | Terminal not elevated | Close the terminal and reopen it with *Run as administrator*. Only `nexus hyperv enable` elevates itself. |
| `nexus hyperv enable` did nothing after reboot | UAC prompt declined, or feature install pending | Re-run it and accept the UAC prompt; check `nexus hyperv status`; reboot if Windows still asks. |
| ADB never connects to a Hyper-V instance | "ADB over network" not enabled in the guest, or IP discovery failed | Enable it in the guest's Developer options; run `nexus adb-rescan <id>`; check a virtual switch exists (`nexus hyperv status`); last resort: recreate with `--adb-ip <guest-ip>`. |
| VM Connect window shows 640x480 | Kernel video mode | At the GRUB prompt press `e` and add `vga=ask` (or a `UVESA_MODE=...` line) to the boot entry, then pick a mode; see [HYPERV.vi.md](HYPERV.vi.md). |
| Hyper-V instance is slow | CPU profile too low / data dir on HDD | Use `--profile performance` for the main machine (CPU weight 200, 10% reserve); keep the data dir on an SSD; auto-checkpoints are already disabled by Nexus. |
| `nexus doctor`: qemu missing (QEMU backend) | QEMU not installed or not on PATH | Reinstall (QEMU Step 1) and add its folder to `PATH`; reopen the terminal. |
| `nexus doctor`: adb missing | platform-tools not on PATH | Extract platform-tools and add the folder to `PATH` (Windows) or install the distro package (Linux). |
| `nexus doctor`: acceleration shows TCG / no KVM, no WHPX | Virtualization disabled in BIOS, or WHPX feature not enabled, or `/dev/kvm` inaccessible | Enable VT-x/AMD-V in BIOS; enable the Windows "Hypervisor Platform" feature and reboot; on Linux check `ls -l /dev/kvm` and the `kvm` group. TCG still works, just slower. |
| Instance starts then dies immediately | Bad ISO, corrupt disk, or host out of RAM | Check `nexus events <id>`; re-download the ISO and verify its checksum; delete and re-create the instance; free host RAM or lower `--ram`. On Hyper-V, RAM is fixed per instance — budget the sum. |
| First boot shows nothing in the console | Wrong window / instance not RUNNING | Hyper-V: `nexus console <id>` opens VM Connect. QEMU: `nexus list` shows each instance's VNC port (base 5901). Use `nexus screenshot <id>` as an alternative. |
| ADB commands time out (QEMU backend) | Guest not fully booted, or USB debugging disabled | Wait for boot (10–30 s), then Settings → Developer options → enable USB debugging inside the guest. Test with `nexus adb <id> get-state`. |
| `Another manager is already running` / lock error | Two Nexus processes at once | By design: only one manager may hold the data dir lock. Close the other GUI/CLI instance. |
| Antivirus flags the download | Unsigned binaries | Release binaries are built by GitHub Actions from this repository's source; you can also build them yourself with the scripts above. |
| Linux: `Could not access KVM kernel module` | `/dev/kvm` permissions | `sudo usermod -aG kvm $USER` and re-login, or run with KVM disabled (not recommended for speed). |

More documentation: [README](../README.md) · [Hyper-V guide (Vietnamese)](HYPERV.vi.md) ·
[Treo guide (Vietnamese)](TREO_GUIDE.vi.md) · [Changelog](CHANGELOG.md)
