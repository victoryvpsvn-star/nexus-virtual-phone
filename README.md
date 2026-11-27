# Nexus Android Emulator

![Version](https://img.shields.io/badge/version-2.0.0-3b82f6) ![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux-555) ![Language](https://img.shields.io/badge/language-C11-7c3aed) ![License](https://img.shields.io/badge/license-MIT-green)

An ultra-lightweight C-based manager for real Android-on-QEMU virtual machines — built for
long-running, unattended ("treo") workloads with a watchdog, auto-restart backoff and anti-idle
keep-alive.

> **Giới thiệu nhanh (Tiếng Việt):** Nexus Android Emulator 2.0.0 là bản viết lại hoàn toàn từ
> "Soul Android Emulator 1.0.0" — quản lý máy ảo Android **thật** trên QEMU. Chương trình quản lý
> (manager) viết bằng C chỉ vài trăm KB, dùng khoảng 5–10 MB RAM khi rảnh. Nexus hỗ trợ **treo máy**
> (chạy game/app lâu dài không cần canh): watchdog tự khởi động lại khi máy bị crash, keep-alive
> chống treo idle, khởi động lại theo lịch hằng ngày. Xem hướng dẫn treo máy chi tiết bằng tiếng
> Việt tại **[docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md)**.

---

## Table of Contents

- [What is Nexus](#what-is-nexus)
- [v1 vs v2 — what was fake, what is real](#v1-vs-v2--what-was-fake-what-is-real)
- [Highlights](#highlights)
- [Quick start](#quick-start)
- [CLI reference](#cli-reference)
- [Treo (AFK) stability suite](#treo-afk-stability-suite)
- [Architecture](#architecture)
- [Data layout](#data-layout)
- [Requirements](#requirements)
- [Build from source](#build-from-source)
- [Continuous integration & releases](#continuous-integration--releases)
- [FAQ](#faq)
- [License](#license)

---

## What is Nexus

Nexus Android Emulator is a small, native manager that runs and supervises Android-x86 virtual
machines on top of [QEMU](https://www.qemu.org/). It does not contain an emulator engine of its
own — and it does not pretend to. Every instance is a genuine QEMU process (`qemu-system-x86_64`,
q35 machine type, virtio devices, qcow2 disk), installed from a real
[Android-x86](https://www.android-x86.org/) ISO, controlled through the QEMU Machine Protocol (QMP)
and the Android Debug Bridge ([ADB](https://developer.android.com/tools/adb)).

This is version 2.0.0 — a ground-up rewrite and rebrand of the old "Soul Android Emulator 1.0.0".
The v1 release made marketing claims it could not back ("5x faster than BlueStacks", "70% less
RAM", "100+ features") and shipped a launcher dressed up as an engine. v2 deletes that approach
entirely: the manager is honest about what it is, every advertised CLI command maps to a real code
path, and all performance characteristics are stated as what they physically are — the manager
itself is a few hundred KB of static C using ~5–10 MB RAM and under 1% of one CPU core while
supervising; each Android instance consumes the QEMU RAM you configure for it, and instance startup
time is simply QEMU boot time (10–30 s first boot from disk, faster afterwards, plus a one-time
ISO installation step).

The design goal of v2 is *stability for long-running sessions* — in Vietnamese communities this is
called "treo máy": keeping one or many Android VMs alive for days while you sleep. To that end
every instance can be watched by a 1 Hz-class watchdog thread that detects crashes, restarts with
exponential backoff (30 s → 2 h), injects anti-idle input, and performs a scheduled daily restart
during low-traffic hours. Up to 64 instances are supported with persistent configuration.

## v1 vs v2 — what was fake, what is real

| Soul Android 1.0.0 (old) | Nexus Android Emulator 2.0.0 (now) |
|---|---|
| Claimed "5x faster than BlueStacks", "70% less RAM" with zero benchmarks | No competitor multipliers claimed. Manager: a few hundred KB static C, ~5–10 MB RAM idle, <1% of one core with the watchdog. Instances use exactly the QEMU RAM you configure |
| "Custom emulation engine" that actually just spawned QEMU (and hid it) | Real, documented QEMU launch: q35 machine, virtio-blk/net, qcow2 sparse disk, ISO install boot, `-accel` KVM/WHPX |
| "100+ features" — many listed features did not exist in code | Every CLI subcommand in the reference table below is implemented and exercised by `nexus_tests` |
| Shell injection risk: child processes via `system()` / `popen()` | No `system()`/`popen()` anywhere. All children spawn via argv arrays — nothing is ever passed through a shell |
| No persistence, no concurrency control | `instances.json` with atomic write + `.bak` rotation, single-manager lockfile, per-instance event logs |
| VNC bound on all interfaces by default | ADB / VNC / QMP all bind to **127.0.0.1 only** (fixed local port ranges) |

## Highlights

- **Treo stability suite** — watchdog thread supervises every running instance: crash detection,
  auto-restart with exponential backoff (30 s → 2 h, capped restart count), anti-idle keep-alive
  input on a configurable interval (10–3600 s, default 60 s), and daily scheduled restart at a
  low-traffic hour you choose.
- **Real QEMU boot** — q35 machine type, virtio block/net devices, sparse qcow2 disks provisioned
  by `qemu-img`, one-time Android-x86 ISO installation (`image install-boot`), QMP control channel
  for pause/resume/screendump, ADB-backed input injection (tap/swipe/key/text/location).
- **Security hardening** — no `system()`/`popen()` anywhere (argv-array spawns, no shell
  injection), all service ports (ADB 5556+ on even numbers, VNC 5901+, QMP 4444+) bind to
  127.0.0.1 only, a single-manager lockfile prevents two managers corrupting state, instance
  names are validated against a safe charset, config writes are atomic (tmp + rename).
- **Ultra-light manager** — a few hundred KB static C binary, ~5–10 MB RAM idle, <1% of one CPU
  core with the 1 Hz-class watchdog running. No telemetry, no bundled adware, and the release
  binaries are 100% native C — no Electron runtime is needed or shipped. (An optional Electron
  dashboard lives in [source/ui/electron](source/ui/electron); it is a thin shell that spawns
  the same `nexus` CLI and is not part of the release archives.)
- **64 instances, persistent** — up to 64 managed instances with stable IDs, persistent
  `instances.json`, per-instance event logs, clone support, and staggered batch start to avoid
  I/O storms.
- **Macros with real timing** — record tap/swipe sequences with actual measured delays and play
  them back N times.
- **Screenshots without a window** — headless instances can still be captured via QMP
  `screendump` (PNG; needs QEMU >= 7.1).
- **Doctor diagnostics** — `nexus doctor` verifies QEMU, qemu-img, ADB, and hardware acceleration
  (KVM on Linux, WHPX on Windows) and prints a human-readable report.

## Quick start

### Windows (portable zip)

1. **Install QEMU** — `choco install qemu` (or run the installer from
   <https://qemu.weilnetz.de/w64/>), then make sure `qemu-system-x86_64.exe` is on `PATH`.
2. **Install ADB** — download [platform-tools](https://developer.android.com/tools/releases/platform-tools)
   and put it on `PATH`.
3. **Download an Android-x86 ISO** — recommended: `android-x86_64-9.0-r2.iso` from
   <https://www.android-x86.org/> (BlissOS also works).
4. Download the latest `nexus-android-emulator-*-win64.zip` from
   [Releases](../../releases), extract it anywhere, and run `NexusAndroid.exe` (GUI) or
   `nexus.exe` (CLI) from a terminal. The portable zip sets `NEXUS_PORTABLE=1`, so data is kept
   next to the exe.
5. Verify the environment and create your first instance:

```bat
nexus doctor
nexus image import C:\iso\android-x86_64-9.0-r2.iso
nexus create my-droid --treo --headless
nexus image install-boot 1
nexus start 1
```

The first `start` boots the ISO's Android-x86 installer (one-time); follow the on-screen GRUB /
installer prompts via VNC at `127.0.0.1:5901`. Subsequent boots start from `disk.qcow2` and take
QEMU-normal boot time.

### Linux (build from source)

```bash
sudo apt install cmake build-essential qemu-system-x86 adb   # Debian/Ubuntu
git clone <this-repo> nexus-android-emulator
cd nexus-android-emulator
./scripts/build_linux.sh
./build/nexus doctor
./build/nexus image import ~/iso/android-x86_64-9.0-r2.iso
./build/nexus create my-droid --treo --headless
./build/nexus image install-boot 1 && ./build/nexus start 1
```

Full step-by-step instructions (including WHPX/KVM enablement): [docs/INSTALLATION.md](docs/INSTALLATION.md).
Treo/AFK guide (Vietnamese): [docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md).

## CLI reference

`nexus <command> [args]` — on Windows the CLI is `nexus.exe`, on Linux `nexus`.

| Command | Description |
|---|---|
| `nexus help` | Show command help. |
| `nexus version` | Print version (2.0.0) and build info. |
| `nexus doctor` | Environment diagnostics: QEMU, qemu-img, ADB, KVM/WHPX acceleration. |
| `nexus create <name> [options]` | Create an instance. Options: `--cpu N` (1–8), `--ram MB` (512–8192), `--disk GB` (4–128, alias `--storage`), `--res WxH` / `--width W --height H`, `--dpi D`, `--android <ver>`, `--profile eco\|balanced\|performance\|treo`, `--treo` / `--no-treo`, `--headless`, `--adb` / `--no-adb`, `--keep-alive [sec]` (10–3600), `--daily-restart H` (0–23, -1 disables), `--max-restarts N` (0 = unlimited), `--install` (boot the installer ISO on first start), `--json`. Returns the new instance id. |
| `nexus list` | List all instances with id, name, state, ports, uptime (`--json` for machine output). |
| `nexus info <id>` | Detailed info: config, PID, live CPU/RAM metrics, restart count, last error (`--json` for machine output). |
| `nexus start <id>` | Start the instance (provisions the qcow2 disk on first start). |
| `nexus stop <id> [--force]` | Graceful stop (QMP system_powerdown, then terminate); `--force` kills the process immediately. |
| `nexus restart <id>` | Stop then start. |
| `nexus delete <id> [-y]` | Stop (if running) and delete the instance and its disk (`-y` skips the confirmation prompt). |
| `nexus clone <id> <new-name>` | Clone an existing instance's disk and config into a new instance. |
| `nexus treo <id> <on\|off>` | Toggle treo stability mode (watchdog + keep-alive + auto-restart). |
| `nexus batch <start\|stop> [--delay <ms>] [--force]` | Start/stop all instances, staggered to avoid I/O storms (start delay default 3000 ms). |
| `nexus screenshot <id> [out.png]` | Capture the screen via QMP `screendump` (PNG; requires QEMU >= 7.1). Works headless. Default file: `nexus_screenshot_<id>_<timestamp>.png` in the current directory. |
| `nexus adb <id> <args...>` | Run an ADB command against the instance, e.g. `nexus adb 1 shell getprop ro.build.version.release`. |
| `nexus install <id> <app.apk>` | Install an APK through ADB. |
| `nexus uninstall <id> <package>` | Uninstall a package by name, e.g. `com.example.app`. |
| `nexus tap <id> <x> <y>` | Inject a tap at screen coordinates. |
| `nexus swipe <id> <x1> <y1> <x2> <y2> [duration-ms]` | Inject a swipe gesture. |
| `nexus key <id> <keycode>` | Inject an Android key event (e.g. 4 = BACK, 3 = HOME). |
| `nexus text <id> <text>` | Type text into the focused field. |
| `nexus location <id> <lat> <lon>` | Set the GPS location of the instance. |
| `nexus macro record <id> [name]` | Start recording input events with real timing. |
| `nexus macro stop <id> <name>` | Stop recording and save the macro under `<name>`. |
| `nexus macro play <id> <name> [N]` | Play a macro back N times (default 1, or `--repeat N`; max 1000). |
| `nexus image list [--json]` | List registered ISO images and which one is default. |
| `nexus image import <iso-path>` | Register an ISO image (copied into `<data>/images/`) and set it as the default install source. |
| `nexus image install-boot <id>` | Mark the instance to boot from the ISO once (Android-x86 install), next `start` performs it. Shorthand: `nexus install-boot <id>`. |
| `nexus events <id> [N\|--tail N]` | Show the last N event-log lines (default 20, max 1000): starts, restarts, keep-alives, errors. |
| `nexus keepalive <id>` | Inject one keep-alive input immediately (manual test). |
| `nexus watch` | Run as the treo daemon: keeps a manager process alive so the watchdog (auto-restart, keep-alive, daily restart) keeps supervising until you press Ctrl+C. Exiting `watch` leaves instances running. |

## Treo (AFK) stability suite

"Treo" means keeping an Android VM running unattended for long stretches — overnight farming,
idle-hour tasks, always-on apps. Enable it per instance with `nexus create ... --treo` or
`nexus treo <id> on`. What the manager does for you:

1. **Watchdog** — a background thread checks every running instance on each ~2 s tick. If the QEMU
   process died unexpectedly, the instance is restarted automatically.
2. **Exponential backoff** — repeated crashes push the next allowed restart from 30 s up to 2 h,
   so a broken instance cannot machine-gun your CPU. A per-instance `max_restarts` cap can stop it
   entirely; a manual `start` resets the backoff.
3. **Anti-idle keep-alive** — every `keep_alive_interval_sec` (default 60 s) a small input is
   injected via ADB so apps that pause on "no user input" keep running.
4. **Daily restart** — at `daily_restart_hour` (e.g. 4 = 4 AM) the instance is cleanly restarted
   to clear memory fragmentation; set to -1 to disable. (DST-safe: the schedule follows the local
   calendar date, so a daylight-saving jump cannot re-trigger or skip it.)
5. **Event log** — every start, crash, restart, keep-alive and error is appended to the instance's
   `events.log`, viewable with `nexus events <id>`.

**When does the watchdog actually run?** The watchdog is a thread inside a manager process, so
supervision is active only while a manager is alive. For unattended overnight sessions leave a
manager running for the whole time:

```bash
nexus watch     # treo daemon: supervises until Ctrl+C; instances keep running when it exits
```

Instances themselves are independent QEMU processes: if the manager (or the whole session) exits,
the VMs keep running and the next manager start re-adopts them via their pidfiles — but crash
auto-restart, keep-alive and the daily restart only fire while `nexus watch` (or another manager
process) is alive.

A practical, step-by-step guide (in Vietnamese, with recommended configs per instance count and
RAM-saving tips) lives at [docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md).

## Architecture

```
+-----------------------------------------------------------------+
|                        NEXUS MANAGER                            |
|                                                                 |
|  nexus (CLI)             NexusAndroid.exe (Win GUI) /           |
|    |                     nexus-gui (Linux console GUI)          |
|    +---------------+------------------+---------------+         |
|                    v                  v               v         |
|               nexus_core  (C11 static library)                 |
|  +----------------+-----------------+----------------+-----+   |
|  | instance_store |  qemu_launcher  |    watchdog    | adb |   |
|  | (instances.json|(argv builder,   | (~1 Hz tick,   | int.|   |
|  |  atomic writes,|  qcow2 provi-   |  backoff 30s-  | egr.|   |
|  |  port alloc,   |  sion, install- |  >2h, keep-    |     |   |
|  |  manager lock) |  boot detect)   |  alive, daily) |     |   |
|  +-------+--------+--------+--------+--------+-------+-----+   |
|          |                 |                 |        |         |
|          v                 v                 v        v         |
|   instances.json     spawn argv[]        QMP client   spawn     |
|   (atomic + .bak)    (no system())       (TCP loop)   adb[]     |
+----------+-----------------+-----------------+--------+---------+
           |                 |                 |        |
           v                 v                 v        v
   <data>/instances/<id>/disk.qcow2      127.0.0.1:4444+  127.0.0.1:5556+
           |                 |                 |        |
+----------|-----------------|-----------------|--------|---------+
|          v                 v                 v        v         |
|  qemu-system-x86_64   (q35 - virtio - qcow2 - KVM/WHPX)         |
|    -hda disk.qcow2    [-cdrom android-x86 ISO for install]      |
|    VNC 127.0.0.1:5901+   QMP 127.0.0.1:4444+   ADB 5556+        |
|    (headless: -display none, QMP screendump still works)        |
+-----------------------------------------------------------------+
```

All network services bind to **127.0.0.1 only**. The manager never spawns a shell; QEMU, qemu-img
and ADB are launched with explicit argv arrays.

A fourth, optional frontend is the Electron dashboard in
[source/ui/electron](source/ui/electron): it keeps no state of its own — every click spawns the
same `nexus` CLI documented above, and `instances.json` remains the single source of truth. It
is not part of the portable release archives.

## Data layout

```
Windows : %LOCALAPPDATA%\NexusAndroidEmulator
          (set NEXUS_PORTABLE=1 to keep data next to the exe instead)
Linux   : ~/.nexus-android

<data_dir>/
|-- instances.json          # all instance configs, ports, counters (atomic writes)
|-- instances.json.bak      # rotating backup
|-- nexus.lock              # single-manager lockfile (contains holder pid)
|-- images/                 # imported Android-x86 ISOs (copied on `image import`)
|-- macros/                 # recorded macros (`.nxs`, shared across instances)
|-- logs/                   # manager/adb output captures
`-- instances/
    `-- 1/
        |-- disk.qcow2      # sparse qcow2 disk (provisioned by qemu-img)
        |-- qemu.pid        # current/last QEMU process id (used for re-adoption)
        `-- logs/
            |-- events.log  # per-instance event log (nexus events 1)
            `-- serial.log  # QEMU serial console output
```

Screenshots are written where you ask: `nexus screenshot <id> out.png`, or
`nexus_screenshot_<id>_<timestamp>.png` in the current directory by default — they are not stored
under the data dir.

## Requirements

- **OS**: Windows 10/11 64-bit or Linux x86-64 (macOS is not supported).
- **QEMU** (`qemu-system-x86_64` + `qemu-img`) — external dependency, not bundled. QEMU 7.1 or
  newer is required for PNG screenshots (`nexus screenshot` uses the QMP `screendump` PNG format;
  older QEMU only writes PPM and the command will fail):
  - Windows: `choco install qemu` or installer from <https://qemu.weilnetz.de/w64/>; add
    `C:\Program Files\qemu` to `PATH`. For hardware acceleration enable the Windows feature
    "Windows Hypervisor Platform" (WHPX) — see
    [docs/INSTALLATION.md](docs/INSTALLATION.md). Without WHPX, QEMU falls back to TCG emulation,
    which works but is considerably slower.
  - Linux: `sudo apt install qemu-system-x86 qemu-utils` (Debian/Ubuntu),
    `sudo dnf install qemu-system-x86 qemu-img` (Fedora), `sudo pacman -S qemu-full` (Arch).
    KVM: make sure `/dev/kvm` exists and your user can access it (`ls -l /dev/kvm`, add yourself
    to the `kvm` group if needed).
- **ADB** — [Android platform-tools](https://developer.android.com/tools/releases/platform-tools)
  on `PATH` (used for input injection, APK install, keep-alive).
- **An Android-x86 ISO** — recommended `android-x86_64-9.0-r2.iso` from
  <https://www.android-x86.org/download>; BlissOS ISOs also work.
- **Hardware**: virtualization enabled in BIOS (VT-x/AMD-V). RAM: manager ~10 MB plus the QEMU RAM
  you allocate per instance (realistic Android-x86 use starts at 2 GB per instance).

## Build from source

Prerequisites: a C11 compiler (gcc 9+ / MinGW-w64), CMake 3.16+.

### Linux (native)

```bash
./scripts/build_linux.sh
# or manually:
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/nexus_tests        # run the self-tests
```

Artifacts: `build/nexus` (CLI), `build/nexus-gui` (console GUI), `build/nexus_tests`.

### Cross-compile Windows binaries from Linux

```bash
sudo apt install mingw-w64          # Debian/Ubuntu
./scripts/build_windows.sh
```

Artifacts: `build-windows/NexusAndroid.exe` (GUI), `build-windows/nexus.exe` (CLI).

### Portable distribution archives

```bash
./scripts/create_dist.sh            # builds + packages dist/*.tar.gz and dist/*.zip
```

## Continuous integration & releases

[.github/workflows/build.yml](.github/workflows/build.yml) runs on every push to `main` and every
pull request: it builds and tests on Linux, cross-compiles the Windows binaries with MinGW-w64, and
runs the `nexus_tests` self-test suite. Pushing a `v*` tag builds both platforms and publishes a
GitHub Release with the zipped Linux and Windows artifacts plus SHA-256 checksums. Release binaries
are therefore always built by CI from source — nothing is hand-compiled.

## FAQ

**Why is Google Play not preinstalled?**
Android-x86 does not ship Google apps (GApps) for licensing reasons. Install apps by sideloading
APKs (`nexus install <id> app.apk`) or with your own storefront APKs. Flashing a GApps package
inside the guest is possible but is your responsibility and untested by us.

**How do I get root?**
Android-x86 9.0-r2 has a root option in the installer, and you can install a su manager such as
SuperSU inside the guest yourself. Nexus does not modify the guest OS — root is whatever your ISO
gives you.

**How can I make instances faster?**
Use hardware acceleration (KVM on Linux, WHPX on Windows — check with `nexus doctor`), put disks
on an SSD, give the instance more CPU cores and RAM within your budget, and prefer disk boots over
re-running the ISO installer. TCG (software emulation) works but is much slower — fine for light
background tasks, painful for games.

**How many instances can I run?**
Up to 64 managed instances. The real limit is RAM and CPU: each instance needs the QEMU RAM you
configure plus real CPU time. For long AFK farms, use `--headless` and the `eco` profile (see
[docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md) for recommended configs).

**Is my data sent anywhere?**
No. The manager makes no network connections except to your own QEMU/ADB processes on 127.0.0.1.
There is no telemetry, no update pinger, no analytics.

## License

MIT — see [LICENSE](LICENSE). Copyright (c) 2026 Nexus Android Team.

Android-x86 is a separate project under its own licenses (<https://www.android-x86.org>).
QEMU is GPL-licensed software by the QEMU project (<https://www.qemu.org>); Nexus invokes it as an
external program and does not link against it.
