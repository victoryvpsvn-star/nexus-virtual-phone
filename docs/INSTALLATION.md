# Installation Guide — Nexus Android Emulator 2.0.0

Nexus is a **manager**: it drives an externally installed QEMU. You need three things on your
machine before `nexus start` will work:

1. **QEMU** (`qemu-system-x86_64` + `qemu-img`)
2. **ADB** (Android platform-tools)
3. **An Android-x86 ISO** (one-time, for installing Android into each instance's disk)

`nexus doctor` verifies all of them at the end of this guide.

---

## Table of Contents

- [Windows 10/11 x64](#windows-1011-x64)
  - [Step 1 — Install QEMU](#step-1--install-qemu-windows)
  - [Step 2 — Enable WHPX (hardware acceleration)](#step-2--enable-whpx-hardware-acceleration)
  - [Step 3 — Install ADB](#step-3--install-adb)
  - [Step 4 — Download an Android-x86 ISO](#step-4--download-an-android-x86-iso)
  - [Step 5 — Get Nexus and verify](#step-5--get-nexus-and-verify)
- [Linux x86-64](#linux-x86-64)
- [Verify with nexus doctor](#verify-with-nexus-doctor)
- [Troubleshooting](#troubleshooting)

---

## Windows 10/11 x64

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

### Step 2 — Enable WHPX (hardware acceleration)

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

1. Download **SDK Platform-Tools for Windows** from
   <https://developer.android.com/tools/releases/platform-tools>.
2. Extract it to a permanent folder, e.g. `C:\platform-tools`.
3. Add that folder to `PATH` (same procedure as Step 1).
4. Verify in a **new** terminal:

```powershell
adb --version
```

### Step 4 — Download an Android-x86 ISO

- Recommended: **`android-x86_64-9.0-r2.iso`** from <https://www.android-x86.org/download>
  (Android 9, 64-bit, stable).
- BlissOS ISOs (<https://blissos.org/>) also work.
- Keep the file somewhere permanent (e.g. `C:\iso\`) — you will register it with
  `nexus image import`.
- Optionally verify the download against the checksums published on the download page.

### Step 5 — Get Nexus and verify

1. Download `nexus-android-emulator-<version>-win64.zip` from the repository's **Releases** page
   and extract it anywhere (e.g. `C:\NexusAndroid`). The release zip is built automatically by CI
   from source.
2. Optional: add the folder to `PATH` so `nexus` works from any terminal.
3. Open a terminal in that folder and run:

```bat
nexus doctor
nexus image import C:\iso\android-x86_64-9.0-r2.iso
nexus create my-droid --treo --headless
nexus image install-boot 1
nexus start 1
```

4. First start boots the ISO installer: connect a VNC viewer to `127.0.0.1:5901` and install
   Android-x86 to the virtual disk (one-time). After that, `nexus start 1` boots from disk.

**Portable mode:** the release zip ships with `Launch-GUI.bat`, which sets `NEXUS_PORTABLE=1`
before starting `NexusAndroid.exe`. With that variable set, Nexus keeps all data in a folder next
to the exe instead of `%LOCALAPPDATA%` — handy for USB sticks and second machines. Without it,
data lives in `%LOCALAPPDATA%\NexusAndroidEmulator`.

---

## Linux x86-64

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

`nexus doctor` prints a human-readable report and is the first thing to run on any new machine:

```
Nexus Environment Doctor
========================
[OK] qemu-system-x86_64 : C:\Program Files\qemu\qemu-system-x86_64.exe
[OK] qemu-img : C:\Program Files\qemu\qemu-img.exe
[OK] adb : C:\platform-tools\adb.exe
[OK] accel (WHPX) : assumed available - check 'systeminfo' Hyper-V Requirements; QEMU falls back to TCG automatically (accel=whpx:tcg)
Data dir: C:\Users\you\AppData\Local\NexusAndroidEmulator

Tips:
  * Put qemu-system-x86_64 and qemu-img in one folder and point NEXUS_QEMU_DIR at it (or install them on PATH).
  * adb ships with Android 'platform-tools'; point NEXUS_ADB_DIR at its folder.
  * WHPX needs the 'Windows Hypervisor Platform' optional feature (Turn Windows features on or off).
  [OK ] adb             : C:\platform-tools\adb.exe
  [OK ] data directory : C:\Users\you\AppData\Local\NexusAndroidEmulator
  instances stored     : 0
  default ISO          : (none - run: nexus image import)
  manager version      : v2.0.0
```

The first four `[OK]` lines (QEMU, qemu-img, ADB, acceleration) → you are ready to create and start
instances. Any `[MISSING]` / `[X  ]` line tells you exactly which step above to redo (on Linux the
acceleration line reads `accel (KVM)` and reports `/dev/kvm` status).

---

## Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| `nexus doctor`: qemu missing | QEMU not installed or not on PATH | Reinstall (Step 1) and add its folder to `PATH`; reopen the terminal. |
| `nexus doctor`: adb missing | platform-tools not on PATH | Extract platform-tools and add the folder to `PATH` (Windows) or install the distro package (Linux). |
| `nexus doctor`: acceleration shows TCG / no KVM, no WHPX | Virtualization disabled in BIOS, or WHPX feature not enabled, or `/dev/kvm` inaccessible | Enable VT-x/AMD-V in BIOS; enable the Windows "Hypervisor Platform" feature and reboot; on Linux check `ls -l /dev/kvm` and the `kvm` group. TCG still works, just slower. |
| Instance starts then dies immediately | Bad ISO, corrupt disk, or host out of RAM | Check `nexus events <id>`; re-download the ISO and verify its checksum; delete and re-create the instance; free host RAM or lower `--ram`. |
| First boot shows nothing in VNC | Connected to the wrong port / instance not RUNNING | `nexus list` shows each instance's VNC port (base 5901). Use `nexus screenshot <id>` as an alternative. |
| ADB commands time out | Guest not fully booted, or USB debugging disabled in Android | Wait for boot (10–30 s), then Settings → Developer options → enable USB debugging inside the guest. Test with `nexus adb <id> get-state`. |
| `Another manager is already running` / lock error | Two Nexus processes at once | By design: only one manager may hold the data dir lock. Close the other GUI/CLI instance. |
| Antivirus flags the download | Unsigned binaries | Release binaries are built by GitHub Actions from this repository's source; you can also build them yourself with the scripts above. |
| Linux: `Could not access KVM kernel module` | `/dev/kvm` permissions | `sudo usermod -aG kvm $USER` and re-login, or run with KVM disabled (not recommended for speed). |

More documentation: [README](../README.md) · [Treo guide (Vietnamese)](TREO_GUIDE.vi.md) ·
[Changelog](CHANGELOG.md)
