# Nexus Android Emulator

![Version](https://img.shields.io/badge/version-3.4.0-3b82f6) ![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux-555) ![Language](https://img.shields.io/badge/language-C11-7c3aed) ![License](https://img.shields.io/badge/license-MIT-green)

An ultra-lightweight C-based manager for real Android virtual machines — **dual-backend: Hyper-V
native on Windows (no QEMU download) or QEMU on Linux** — built for long-running, unattended
("treo") workloads with a watchdog, auto-restart backoff and anti-idle keep-alive.

> **Giới thiệu nhanh (Tiếng Việt):** Nexus Android Emulator 3.4.0 chạy máy ảo Android **thật** trên
> hai backend: **Hyper-V native trên Windows — không cần tải QEMU** — hoặc **QEMU trên Linux** (và
> Windows nếu bạn muốn). Chương trình quản lý (manager) viết bằng C chỉ vài trăm KB, dùng khoảng
> 5–10 MB RAM khi rảnh. Nexus hỗ trợ **treo máy** (chạy game/app lâu dài không cần canh): watchdog
> tự khởi động lại khi máy bị crash, keep-alive chống treo idle, khởi động lại theo lịch hằng ngày.
> Xem hướng dẫn treo máy chi tiết tại **[docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md)** và hướng
> dẫn Hyper-V chi tiết tại **[docs/HYPERV.vi.md](docs/HYPERV.vi.md)**.

---

## Table of Contents

- [What is Nexus](#what-is-nexus)
- [Backends (v3)](#backends-v3)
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
machines on your platform's native hypervisor. On Windows it drives the **built-in Hyper-V
hypervisor** directly — no QEMU download, no extra virtualization package. On Linux it drives
[QEMU](https://www.qemu.org/), which is also available as an optional Windows fallback. It does not
contain an emulator engine of its own — and it does not pretend to. Every instance is a genuine
virtual machine (a Hyper-V VM with a dynamic VHDX, or a `qemu-system-x86_64` process with q35
machine type, virtio devices and a qcow2 disk), installed from a real
[Android-x86](https://www.android-x86.org/) ISO and controlled through PowerShell/Hyper-V
interfaces or the QEMU Machine Protocol (QMP), plus the Android Debug Bridge
([ADB](https://developer.android.com/tools/adb)).

This is version 3.4.0 — the "fix toàn diện" release: Hyper-V start failures now surface the
REAL PowerShell error text (no more dead-end "VM creation failed" dialogs), a stopped `vmms`
service is detected and explained, the launcher is fast/detached/verified (closing the console
never kills the GUI), and two one-click rescue scripts ship in the zip (`Diagnose.bat`,
`Fix-Defender.bat`). It includes all of v3.3 ("GUI opens everywhere"), v3.2 "Boost"
(input turbo, fast screenshots, VM tuning) and the v3.2 "Boost" pass: **Game Boost**,
**VM snapshots**, **live perf reporting** and a CI pipeline that boots a **real VM**
(Alpine on QEMU) to integration-test every push. Version 2.0.0 was a ground-up rewrite and
rebrand of the old "Soul Android Emulator 1.0.0": the v1 release made marketing claims it could
not back ("5x faster than BlueStacks", "70% less RAM", "100+ features") and shipped a launcher
dressed up as an engine. v2 deleted that approach entirely: the manager is honest about what it
is, every advertised CLI command maps to a real code path, and all performance characteristics
are stated as what they physically are — the manager itself is a few hundred KB of static C using
~5–10 MB RAM and under 1% of one CPU core while supervising; each Android instance consumes
exactly the VM RAM you configure for it, and instance startup time is simply VM boot time
(10–30 s first boot from disk, faster afterwards, plus a one-time ISO installation step). v3 adds
the Hyper-V backend on top of that honesty contract — no new benchmark claims, only structural
facts (fixed RAM, no ballooning, no auto-checkpoints, per-profile CPU weight/reserve).

The design goal remains *stability for long-running sessions* — in Vietnamese communities this is
called "treo máy": keeping one or many Android VMs alive for days while you sleep. To that end
every instance can be watched by a 1 Hz-class watchdog thread that detects crashes, restarts with
exponential backoff (30 s → 2 h), injects anti-idle input, and performs a scheduled daily restart
during low-traffic hours. Up to 64 instances are supported with persistent configuration.

## Backends (v3)

Each instance stores a concrete `backend` (`qemu` or `hyperv`) in `instances.json`. New instances
created with `--backend auto` (the default) resolve once at creation time: **Hyper-V on Windows,
QEMU on Linux**. Existing v2 instances keep running on QEMU automatically — their qcow2 disks are
incompatible with Hyper-V, so nothing changes for them. You can also change the default for new
instances with `nexus backend qemu|hyperv`.

| | **Hyper-V backend** (v3, Windows default) | **QEMU backend** (Linux default, optional on Windows) |
|---|---|---|
| Extra download | **None** — uses the hypervisor built into Windows | `qemu-system-x86_64` + `qemu-img` (external, not bundled) |
| Operating system | Windows 10/11 **Pro / Enterprise / Education** (Home not supported) | Windows 10/11 (any edition) and Linux x86-64 |
| Admin rights | Required (Administrator) for VM operations | Not required |
| Graphics | Hyper-V basic video console — plain framebuffer, **no 3D accel, no virgl** | VNC (127.0.0.1) — virgl possible on capable hosts |
| Disk format | Dynamic VHDX (`New-VHD`, sparse) | Sparse qcow2 (`qemu-img`) |
| Crash supervision | `vmwp.exe` worker pid (one per VM) | QEMU process pid |
| Console | `vmconnect.exe` (`nexus console <id>`) | Any VNC viewer at `127.0.0.1:5901+` |
| Screenshots | `adb exec-out screencap -p` | QMP `screendump` (PNG; QEMU >= 7.1) |
| ADB path | Guest over the host-private NAT subnet (IP auto-discovered by static MAC) | Local port forward on 127.0.0.1:5556+ |

**Both backends share:** the full treo suite (watchdog, 30 s → 2 h restart backoff, keep-alive,
daily restart), ADB input injection and macros, the 64-instance limit, the atomic `instances.json`
store, per-instance event logs, and the no-shell security posture (all child processes — including
`powershell.exe` for Hyper-V — spawn via explicit argv arrays).

The honest graphics statement: the Hyper-V console is basic video only. Android-x86 renders in
software into a framebuffer; there is no GPU paravirtualization for Android guests today. The
smoothest path on Hyper-V is the tuned compute side: per-profile CPU weight/reserve, fixed RAM
(no ballooning jitter) and auto-checkpoints disabled. If you need GPU-accelerated graphics, use
the QEMU backend (virgl) instead.

## v1 vs v2 — what was fake, what is real

This table documents the 2.0.0 rewrite (still true in 3.1.0):

| Soul Android 1.0.0 (old) | Nexus Android Emulator 2.0.0+ (since v2) |
|---|---|
| Claimed "5x faster than BlueStacks", "70% less RAM" with zero benchmarks | No competitor multipliers claimed. Manager: a few hundred KB static C, ~5–10 MB RAM idle, <1% of one core with the watchdog. Instances use exactly the VM RAM you configure |
| "Custom emulation engine" that actually just spawned QEMU (and hid it) | Real, documented launch paths: Hyper-V VMs (Gen 1, VHDX, vmwp supervision) or QEMU (q35 machine, virtio-blk/net, qcow2 sparse disk, ISO install boot, `-accel` KVM/WHPX) |
| "100+ features" — many listed features did not exist in code | Every CLI subcommand in the reference table below is implemented and exercised by `nexus_tests` |
| Shell injection risk: child processes via `system()` / `popen()` | No `system()`/`popen()` anywhere. All children spawn via argv arrays — QEMU, ADB and `powershell.exe` alike; nothing is ever passed through a shell |
| No persistence, no concurrency control | `instances.json` with atomic write + `.bak` rotation, single-manager lockfile, per-instance event logs |
| VNC bound on all interfaces by default | ADB / VNC / QMP all bind to **127.0.0.1 only** (fixed local port ranges); Hyper-V instances sit on the host-private NAT subnet |

## Highlights

- **Hyper-V native backend (v3, Windows)** — new instances run on the hypervisor built into
  Windows: **zero QEMU download**. Generation 1 VM (BIOS boot, which Android-x86 needs), dynamic
  VHDX, fixed RAM (no ballooning), auto-checkpoints disabled, CPU weight/reserve tuned per profile
  (eco 50 / balanced 100 / performance 200, performance also reserves 10% CPU), static MAC per
  instance, `vmconnect.exe` console, and crash supervision via the `vmwp.exe` worker pid.
- **Input turbo (v3.1)** — tap/swipe take the `sendevent` fast path: the whole gesture is
  written to the guest's kernel evdev device in a single shell command (swipes interpolated at
  ~60 Hz), cutting tap latency from ~400 ms to ~40–80 ms on common hardware (practical
  estimate — measure with `time nexus tap <id> 500 500`). Default ON; `nexus turbo <id>
  [on|off]`; automatic fallback to the classic `input` path after 3 consecutive failures. If a
  game's anti-cheat flags "too perfect" input, turn it off.
- **Fast screenshots & fast shell (v3.1)** — `nexus screenshot <id> --fast` captures the raw
  framebuffer to a host-side BMP (no guest PNG encode, typically 2–4x faster) for monitoring
  loops; PNG stays the default for compatibility. A persistent `adb shell` channel serves
  input, macros and keep-alive with one spawn for N commands.
- **Perf tuning (v3.1)** — Hyper-V tune v2 (legacy-compat processor mode off, VSS + Guest
  Service Interface integration services off, DhcpGuard/RouterGuard off) and QEMU smoothness
  flags (`hpet=off`, `-cpu max`, `virtio-rng-pci`, `aio=io_uring` auto-probe,
  `cache=writeback` for the performance profile). Details in
  [docs/PERF.vi.md](docs/PERF.vi.md).
- **Game Boost (v3.2)** — one switch, two halves: the VM process is raised to HIGH
  priority (Windows) / `nice -5` (Linux), and the Android guest gets animations off,
  Doze off, sustained-performance mode and a stay-awake screen through one fast-shell
  line. Persisted per instance, re-applied on every start. `nexus boost <id> on`.
- **VM snapshots (v3.2)** — save the whole machine state and restore it later
  (`savevm`/`loadvm` inside the qcow2 on QEMU; checkpoints on Hyper-V): save before the
  boss, retry in one command. `nexus snapshot save <id> <tag>`.
- **Live perf (v3.2)** — `nexus perf <id>` (or the GUI Perf button): host CPU/RAM of the
  VM process, uptime, turbo/boost state and the guest's loadavg + available memory.
- **Treo stability suite** — watchdog thread supervises every running instance: crash detection,
  auto-restart with exponential backoff (30 s → 2 h, capped restart count), anti-idle keep-alive
  input on a configurable interval (10–3600 s, default 60 s), and daily scheduled restart at a
  low-traffic hour you choose. Backend-independent: on QEMU it watches the QEMU pid, on Hyper-V
  the `vmwp.exe` worker pid — same behavior, same backoff.
- **Real VM boot** — Hyper-V: dynamic VHDX provisioned by `New-VHD`, ISO install boot, vmconnect
  console. QEMU: q35 machine type, virtio block/net devices, sparse qcow2 disks provisioned by
  `qemu-img`, one-time Android-x86 ISO installation (`image install-boot`), QMP control channel
  for pause/resume/screendump. Both: ADB-backed input injection (tap/swipe/key/text/location).
- **Security hardening** — no `system()`/`popen()` anywhere (argv-array spawns — including every
  Hyper-V PowerShell call, with single-quote-escaped values — no shell injection), all QEMU
  service ports (ADB 5556+ on even numbers, VNC 5901+, QMP 4444+) bind to 127.0.0.1 only, a
  single-manager lockfile prevents two managers corrupting state, instance names are validated
  against a safe charset, config writes are atomic (tmp + rename).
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
- **Screenshots without a window** — headless instances can still be captured: QMP `screendump`
  (PNG; needs QEMU >= 7.1) on the QEMU backend, `adb exec-out screencap -p` on Hyper-V.
- **Doctor diagnostics** — `nexus doctor` verifies ADB, hardware acceleration (KVM on Linux, WHPX
  on Windows for the QEMU backend) and, on Windows, the full Hyper-V environment (module,
  hypervisor, elevation, vmconnect, switch, edition) — and prints a human-readable report.

## Quick start

### Windows (portable zip, Hyper-V backend)

1. **Enable Hyper-V** — from any terminal:

   ```bat
   nexus hyperv enable
   ```

   Accept the UAC prompt and reboot when Windows asks. (Requires Windows 10/11
   Pro/Enterprise/Education — Home is not supported; see the [FAQ](#faq).) Alternative enablement
   paths are in [docs/INSTALLATION.md](docs/INSTALLATION.md).
2. **Open a terminal as Administrator** — Hyper-V VM operations require an elevated manager.
3. **Verify the environment** — `nexus doctor` should report the Hyper-V lines as OK.
4. **Install ADB** — download [platform-tools](https://developer.android.com/tools/releases/platform-tools)
   and put it on `PATH`. ADB is still required for input injection, keep-alive, macros and
   screenshots.
5. **Download an Android-x86 ISO** — recommended: `android-x86_64-9.0-r2.iso` from
   <https://www.android-x86.org/> (Android-x86 9.0+ or BlissOS; Hyper-V-aware kernels).
6. Download the latest `nexus-android-emulator-*-win64.zip` from
   [Releases](../../releases), extract the WHOLE zip to any folder, and double-click
   **`Launch-GUI.bat`** for the graphical manager (v3.4: the GUI launches detached — closing
   the launcher console never closes the app; every step is logged to `logs\launcher.log`,
   and the launcher verifies the GUI is alive 5 s later and tells you exactly what to do if
   an antivirus killed it), or run `NexusAndroid.exe`/`nexus.exe` directly from the
   Administrator terminal. The portable zip sets `NEXUS_PORTABLE=1`, so data is kept next to
   the exe. Then:

   ```bat
   nexus doctor
   nexus image import C:\iso\android-x86_64-9.0-r2.iso
   nexus create my-droid --treo
   nexus image install-boot 1
   nexus start 1
   nexus console 1
   ```

   `nexus create` defaults to `--backend auto`, which resolves to **Hyper-V on Windows**. The
   first `start` attaches the ISO and boots the Android-x86 installer; `nexus console 1` opens
   the VM Connect (vmconnect) window where the GRUB installer appears (one-time). After
   installing Android to the disk, run `nexus restart 1` — normal (non-install) starts boot from
   `disk.vhdx` and the ISO is auto-ejected.

> Prefer QEMU on Windows? It still works — install QEMU (see
> [docs/INSTALLATION.md](docs/INSTALLATION.md)) and create instances with
> `nexus create --backend qemu`.

### Two rescue scripts (v3.4, in the zip root)

- **`Diagnose.bat`** — one-click health check. Verifies the files, runs
  `NexusAndroid.exe --version`, checks PowerShell, Windows Defender status and the last
  Defender detections, and runs `nexus hyperv status`. Everything is written to
  `logs\diagnose.txt` and opened in Notepad — send that file when asking for help.
- **`Fix-Defender.bat`** — one-click antivirus self-service. Unsigned MinGW builds are
  routinely misflagged (e.g. `Wacatac.B!ml`) and silently quarantined; this script asks for
  UAC, adds Windows Defender exclusions for the app folder and its exes (+ Hyper-V's
  `vmwp.exe`), lists recent detections so you can restore them, and offers to open the GUI
  right away. Run it BEFORE anything else if the GUI/exe disappears.

### Linux (build from source, QEMU backend)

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

Full step-by-step instructions (Hyper-V enablement on Windows, WHPX/KVM for the QEMU backend):
[docs/INSTALLATION.md](docs/INSTALLATION.md). Treo/AFK guide (Vietnamese):
[docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md). Hyper-V guide (Vietnamese):
[docs/HYPERV.vi.md](docs/HYPERV.vi.md).

## CLI reference

`nexus <command> [args]` — on Windows the CLI is `nexus.exe`, on Linux `nexus`.

| Command | Description |
|---|---|
| `nexus help` | Show command help. |
| `nexus version` | Print version (3.4.0) and build info. |
| `nexus doctor` | Environment diagnostics: ADB, acceleration (KVM/WHPX), QEMU tools for the qemu backend and the full Hyper-V report on Windows (module, hypervisor, vmms service, admin, vmconnect, switch, edition). |
| `nexus backend [qemu\|hyperv]` | Show the default backend for new instances, or set it (`nexus backend hyperv`). Existing instances keep their own persisted backend. |
| `nexus hyperv status` | Deep Hyper-V environment report: module, hypervisor running, vmms service state, elevated token, vmconnect.exe path, virtual switch, Windows edition. |
| `nexus hyperv enable` | Launch the elevated Hyper-V enablement (UAC prompt; enables the Microsoft-Hyper-V feature and sets hypervisor launch type to auto). Reboot required. |
| `nexus hyperv cleanup` | Delete orphaned `NEXUS-*` Hyper-V VMs that no longer belong to any instance in the store (e.g. left behind by a deleted data dir). |
| `nexus create <name> [options]` | Create an instance. Options: `--backend <auto\|qemu\|hyperv>` (default `auto`: Hyper-V on Windows, QEMU on Linux; resolved once at creation), `--adb-ip <ip>` (Hyper-V: manual guest ADB address, skips auto-discovery), `--cpu N` (1–8), `--ram MB` (512–8192), `--disk GB` (4–128, alias `--storage`), `--res WxH` / `--width W --height H`, `--dpi D`, `--android <ver>`, `--profile eco\|balanced\|performance\|treo`, `--treo` / `--no-treo`, `--headless`, `--adb` / `--no-adb`, `--keep-alive [sec]` (10–3600), `--daily-restart H` (0–23, -1 disables), `--max-restarts N` (0 = unlimited), `--install` (boot the installer ISO on first start), `--json`. Returns the new instance id. |
| `nexus list` | List all instances with id, name, backend, state, ports, uptime (`--json` for machine output). |
| `nexus info <id>` | Detailed info: config (incl. backend, ADB endpoint), PID (QEMU pid or Hyper-V vmwp pid), live CPU/RAM metrics, restart count, last error (`--json` for machine output). |
| `nexus start <id>` | Start the instance (provisions `disk.qcow2` via qemu-img or `disk.vhdx` via New-VHD on first start). |
| `nexus stop <id> [--force]` | Graceful stop (QEMU: QMP system_powerdown then terminate; Hyper-V: Stop-VM then Turn-Off enforcement); `--force` stops immediately. |
| `nexus restart <id>` | Stop then start. On Hyper-V, a non-install start auto-ejects the install ISO. |
| `nexus delete <id> [-y]` | Stop (if running) and delete the instance, its disk and (Hyper-V) its VM registration (`-y` skips the confirmation prompt). |
| `nexus clone <id> <new-name>` | Clone an existing instance's disk and config into a new instance. |
| `nexus console <id>` | Open the console window: Hyper-V instances open `vmconnect.exe`; QEMU instances print the VNC endpoint to connect to (no window is opened). |
| `nexus iso-eject <id>` | Detach the install ISO from a Hyper-V VM's DVD drive (QEMU: no-op). Also happens automatically on every non-install start. |
| `nexus adb-rescan <id>` | Hyper-V: re-run guest ADB endpoint discovery (MAC → IP, subnet scan) and reconnect ADB. |
| `nexus treo <id> <on\|off>` | Toggle treo stability mode (watchdog + keep-alive + auto-restart). |
| `nexus batch <start\|stop> [--delay <ms>] [--force]` | Start/stop all instances, staggered to avoid I/O storms (start delay default 3000 ms). |
| `nexus screenshot <id> [out.png]` | Capture the screen: QMP `screendump` (PNG; requires QEMU >= 7.1) for the qemu backend, `adb exec-out screencap -p` for Hyper-V. Works headless. Default file: `nexus_screenshot_<id>_<timestamp>.png` in the current directory. |
| `nexus adb <id> <args...>` | Run an ADB command against the instance, e.g. `nexus adb 1 shell getprop ro.build.version.release`. |
| `nexus install <id> <app.apk>` | Install an APK through ADB. |
| `nexus uninstall <id> <package>` | Uninstall a package by name, e.g. `com.example.app`. |
| `nexus tap <id> <x> <y>` | Inject a tap at screen coordinates. |
| `nexus swipe <id> <x1> <y1> <x2> <y2> [duration-ms]` | Inject a swipe gesture. |
| `nexus turbo <id> [on\|off]` | Show or toggle turbo input (sendevent fast path, ~10x faster taps). |
| `nexus boost <id> [on\|off]` | Game Boost: host HIGH priority + guest tweaks (animations/Doze off, sustained perf mode, screen stays awake). Persisted, re-applied on every start. |
| `nexus perf <id>` | Live perf snapshot: host CPU/RAM of the VM process, uptime, turbo/boost state, guest loadavg + available memory. |
| `nexus snapshot save <id> <tag>` | Save the whole VM state now (qcow2 `savevm` / Hyper-V checkpoint). Tag: `[A-Za-z0-9._-]{1,32}`. |
| `nexus snapshot load <id> <tag>` | Restore a snapshot (QEMU: pause → loadvm → resume, instant; Hyper-V: stop → restore checkpoint → start, ~1 boot). |
| `nexus snapshot list <id>` | List saved snapshots. |
| `nexus snapshot delete <id> <tag>` | Delete one snapshot and reclaim disk space. |
| `nexus pause <id>` / `nexus resume <id>` | Freeze / unfreeze the VM (QMP stop/cont on QEMU, Suspend/Resume-VM on Hyper-V). |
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

1. **Watchdog** — a background thread checks every running instance on each ~2 s tick. If the VM
   died unexpectedly (QEMU process gone, or on Hyper-V the `vmwp.exe` worker process gone), the
   instance is restarted automatically.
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

Instances themselves are independent VMs: a QEMU instance is its own process, and a Hyper-V
instance is owned by the Hyper-V service — in both cases, if the manager (or the whole session)
exits, the VMs keep running and the next manager start re-adopts them (via pidfiles on QEMU, via
the persisted VM GUID on Hyper-V) — but crash auto-restart, keep-alive and the daily restart only
fire while `nexus watch` (or another manager process) is alive. On Hyper-V, run `watch` from an
elevated terminal, since VM operations require Administrator.

A practical, step-by-step guide (in Vietnamese, with recommended configs per instance count and
RAM-saving tips) lives at [docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md); Hyper-V-specific treo
notes are in section 8 of that guide and in [docs/HYPERV.vi.md](docs/HYPERV.vi.md).

## Architecture

```
+-------------------------------------------------------------------+
|                         NEXUS MANAGER (v3)                        |
|                                                                   |
|  nexus (CLI)             NexusAndroid.exe (Win GUI) /             |
|    |                     nexus-gui (Linux console GUI)            |
|    +---------------+------------------+---------------+           |
|                    v                  v               v           |
|                nexus_core  (C11 static library)                   |
|  +----------------+-----------------+----------------+-----+     |
|  | instance_store |  emulation      |    watchdog    | adb |     |
|  | (instances.json|  engine:        | (~2 s tick,    | int.|     |
|  |  atomic writes,|  BACKEND SPLIT  |  backoff 30 s- | egr.|     |
|  |  port alloc,   |  qemu launcher  |  >2 h, keep-   |     |     |
|  |  manager lock, |  hyperv backend |  alive, daily) |     |     |
|  |  backend field)|                 |                |     |     |
|  +-------+--------+--------+--------+--------+-------+-----+     |
|          |                 |                  |        |          |
|          v                 v                  v        v          |
|   instances.json     spawn argv[]         QMP client  spawn adb[] |
|   (atomic + .bak)    (no system())        (QEMU only)             |
+----------+-----------------+------------------+--------+----------+
           |                                              |
   +-------+---------------------+        +---------------+---------+
   | QEMU backend               |        | Hyper-V backend (Windows) |
   | (Linux default, optional   |        | default for NEW instances |
   |  on Windows)               |        | on Windows, zero download |
   +----------------------------+        +---------------------------+
   qemu_launcher                          hyperv_backend
   qemu-img create (qcow2)                powershell.exe — argv spawns,
        |                                 single-quote-escaped values
        v                                      |
   qemu-system-x86_64                          v
   q35 - virtio - qcow2                  Hyper-V VM "NEXUS-<id>-<name>"
   KVM (Linux) / WHPX (Windows)          Gen 1 BIOS - dynamic VHDX
   VNC 127.0.0.1:5901+                   fixed RAM - static MAC
   QMP 127.0.0.1:4444+                   auto-checkpoints off
   ADB 127.0.0.1:5556+                   CPU weight: eco 50 / bal 100 /
   screenshots: QMP screendump           perf 200 (perf reserves 10%)
                                         vmwp.exe pid -> watchdog
                                         vmconnect.exe console
                                         ADB over host-private NAT
                                         (IP auto-discovered by MAC)
                                         screenshots: adb screencap -p
```

All QEMU network services bind to **127.0.0.1 only**; Hyper-V instances live on the host-private
NAT subnet. The manager never spawns a shell: QEMU, qemu-img, ADB **and every Hyper-V operation**
(PowerShell) are launched with explicit argv arrays.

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
        |-- disk.qcow2      # QEMU backend: sparse qcow2 disk (provisioned by qemu-img)
        |-- disk.vhdx       # Hyper-V backend: dynamic VHDX (provisioned by New-VHD)
        |-- qemu.pid        # QEMU pid / Hyper-V vmwp.exe worker pid (re-adoption)
        `-- logs/
            |-- events.log  # per-instance event log (nexus events 1)
            `-- serial.log  # QEMU serial console output
```

Store format v3 (`instances.json`): each instance gains `backend` (`"qemu"` or `"hyperv"`),
`adb_ip` (Hyper-V manual ADB override, empty = auto-discover), and the runtime fields `vm_guid`
(the Hyper-V VMId) and `guest_ip` (last known NAT address); the store level gains
`default_backend` for newly created instances. The format is backwards compatible: a v2 store
loads unchanged and all its instances automatically stay on QEMU (their qcow2 disks are
incompatible with Hyper-V).

Screenshots are written where you ask: `nexus screenshot <id> out.png`, or
`nexus_screenshot_<id>_<timestamp>.png` in the current directory by default — they are not stored
under the data dir.

## Requirements

### Windows — Hyper-V backend (default, no QEMU)

- **OS**: Windows 10/11 **Pro / Enterprise / Education** (64-bit). Windows **Home** does not
  include Hyper-V and is not supported by this backend — use the QEMU backend instead.
- **Hyper-V feature enabled** — `nexus hyperv enable` (UAC prompt) + one reboot; verify with
  `nexus hyperv status` or `nexus doctor`.
- **Elevation**: run the manager from an Administrator terminal for VM operations.
- **VT-x/AMD-V** enabled in BIOS/UEFI (Task Manager → Performance → CPU → "Virtualization:
  Enabled").
- **ADB** — [platform-tools](https://developer.android.com/tools/releases/platform-tools) on
  `PATH` (still required: input injection, keep-alive, macros, screenshots).
- **An Android-x86 ISO** — Android-x86 **9.0+** (recommended: `android-x86_64-9.0-r2.iso` from
  <https://www.android-x86.org/download>) or BlissOS; the kernel must be Hyper-V-aware.

### Windows — QEMU backend (optional fallback)

- Any Windows 10/11 64-bit edition. QEMU (`qemu-system-x86_64` + `qemu-img`) installed — `choco
  install qemu` or the installer from <https://qemu.weilnetz.de/w64/>; add `C:\Program
  Files\qemu` to `PATH`. QEMU 7.1+ required for PNG screenshots. For hardware acceleration enable
  "Windows Hypervisor Platform" (WHPX) — without it QEMU falls back to TCG (works, considerably
  slower). ADB and an Android-x86 ISO as above. Create instances with
  `nexus create --backend qemu`.

### Linux — QEMU backend (default)

- Linux x86-64 (macOS is not supported).
- QEMU + qemu-img: `sudo apt install qemu-system-x86 qemu-utils` (Debian/Ubuntu),
  `sudo dnf install qemu-system-x86 qemu-img` (Fedora), `sudo pacman -S qemu-full` (Arch).
  KVM: make sure `/dev/kvm` exists and your user can access it (`ls -l /dev/kvm`, add yourself
  to the `kvm` group if needed). The Hyper-V backend is not available on Linux.
- ADB and an Android-x86 ISO as above.

**Hardware (all paths)**: virtualization enabled in BIOS (VT-x/AMD-V). RAM: manager ~10 MB plus
the VM RAM you allocate per instance (realistic Android-x86 use starts at 2 GB per instance; on
Hyper-V the memory is fixed per profile — there is no ballooning, so budget accordingly).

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
pull request, in four jobs:

1. **Build & test (Linux)** — native build + the `nexus_tests` self-test suite (193 checks).
2. **Cross-compile (Windows x64)** — MinGW-w64 static build of `nexus.exe` + `NexusAndroid.exe`.
3. **VM test (real QEMU + Alpine)** — the v3.2 headline job: after building, CI boots a
   **real virtual machine** (Alpine Linux on QEMU/TCG, since hosted runners have no nested
   KVM) and drives the manager end to end for 17 steps: import ISO → create → start → wait
   RUNNING → QMP screenshot → pause/resume → snapshot save/list/load/delete → game boost →
   perf report → **crash injection** (`kill -9` the QEMU pid) → watchdog auto-restart →
   stop → delete. This job already caught three real bugs during the v3.2 cycle (QEMU 10
   dropped the `virtio-gpu` alias, the `info snapshots` table format changed, and the CLI
   lacked `pause`/`resume`) — exactly the class of bug a mock-QEMU unit test can never find.
4. **Windows smoke (Wine)** — the cross-compiled binaries run under Wine: the full test
   suite plus a CLI round-trip (version, list, create, boost, perf, delete), exercising the
   Win32 code paths (UTF-8 paths, manager lock, store IO) in CI without a Windows runner.

Pushing a `v*` tag requires ALL FOUR jobs green and publishes a GitHub Release with the
zipped Linux and Windows artifacts plus SHA-256 checksums. Release binaries are therefore
always built and integration-tested by CI from source — nothing is hand-compiled.

## FAQ

**The GUI does not open — what do I do?**
Three separate causes, in order of likelihood:

1. **v3.2 bug (fixed in v3.3)**: the exe read `__argc` from `msvcrt.dll` (uninitialized in a
   GUI-subsystem MinGW binary), always took the CLI branch and exited — no window, ever.
   v3.3+ parses the command line locally; the CI boots the exe under Wine/Xvfb on every
   commit as a regression guard.
2. **Antivirus quarantine (v3.4 addresses it head-on)**: unsigned MinGW builds are routinely
   misflagged (e.g. Defender's `Wacatac.B!ml`) and the exe is silently removed or killed at
   launch — Task Manager shows nothing. Run **`Fix-Defender.bat`** (adds exclusions + lists
   detections for restore), or check Windows Security → Protection history → Allow. The v3.4
   launcher detects this case: if the process is not alive 5 s after launch it says exactly
   this and opens `logs\launcher.log`.
3. **Mark-of-the-Web**: downloaded files are "blocked" and SmartScreen can kill them. The v3.4
   launcher unblocks the two exes once on first run (`.unblocked` marker) — no manual step.

If the window still does not appear, run **`Diagnose.bat`** and send
`logs\diagnose.txt` + `logs\launcher.log` + `logs\gui-boot.log`.

**Hyper-V instance fails to start with "Hyper-V VM creation failed"**
v3.4 made these errors self-explanatory: the message now includes the actual PowerShell
failure text (e.g. "New-VM : The Hyper-V Virtual Machine Management service is not
running."), a stopped `vmms` service is detected up front with the exact fix
(`net start vmms` from an admin terminal), and `nexus hyperv status` shows the service state.
Common causes: vmms stopped (start it), no reboot after enabling Hyper-V (reboot),
virtualization disabled in BIOS (enable VT-x/AMD-V), or Windows Home (Hyper-V backend is not
available — use `nexus create --backend qemu`).

**Do I still need QEMU on Windows?**
No. New instances default to the Hyper-V backend, which uses the hypervisor built into Windows —
there is nothing extra to download. You only need QEMU if you explicitly choose the qemu backend
(`nexus create --backend qemu` or `nexus backend qemu`), for example on Windows Home or when you
want VNC/virgl graphics.

**Why does the Hyper-V backend need Administrator?**
Creating, starting and stopping Hyper-V VMs goes through the Hyper-V WMI/PowerShell management
interfaces, which require an elevated token. `nexus hyperv status` tells you whether your current
terminal is elevated. QEMU instances never require elevation.

**Why is my Hyper-V instance's graphics plain?**
The Hyper-V console is basic video: Android-x86 renders in software into a framebuffer — there is
no 3D acceleration and no GPU paravirtualization for Android guests today. The smooth path on
Hyper-V is compute tuning, which Nexus applies automatically: CPU weight/reserve per profile
(eco 50 / balanced 100 / performance 200, performance reserves 10%), fixed RAM (no ballooning
jitter) and auto-checkpoints disabled. If you need accelerated graphics, use the QEMU backend
(virgl) instead.

**Does Windows Home work?**
Not with the Hyper-V backend — Home editions do not ship Hyper-V and it cannot be enabled on
them. On Windows Home, install QEMU and use the qemu backend (`nexus create --backend qemu`),
which works on any edition.

**How does ADB reach a Hyper-V instance?**
Hyper-V VMs sit on a host-private NAT subnet (the Default Switch, or an internal switch Nexus
creates if none exists). Each instance gets a static MAC derived from its id, so Nexus can find
the guest IP — first from the neighbor cache by MAC, then by scanning the subnet for an open ADB
port — and connect `adb` to it. Inside the guest, enable Developer options → "ADB over network".
If auto-discovery fails, re-run it with `nexus adb-rescan <id>` or pass the address explicitly at
creation time: `nexus create my-droid --adb-ip 192.168.x.x`.

**Why is Google Play not preinstalled?**
Android-x86 does not ship Google apps (GApps) for licensing reasons. Install apps by sideloading
APKs (`nexus install <id> app.apk`) or with your own storefront APKs. Flashing a GApps package
inside the guest is possible but is your responsibility and untested by us.

**How do I get root?**
Android-x86 9.0-r2 has a root option in the installer, and you can install a su manager such as
SuperSU inside the guest yourself. Nexus does not modify the guest OS — root is whatever your ISO
gives you.

**How can I make instances faster?**
Use hardware acceleration (Hyper-V on Windows, KVM on Linux — check with `nexus doctor`), put disks
on an SSD, give the instance more CPU cores and RAM within your budget, and prefer disk boots over
re-running the ISO installer. On the QEMU backend, TCG (software emulation) works but is much
slower — fine for light background tasks, painful for games. On Hyper-V, pick the `performance`
profile (CPU weight 200, 10% reserve) for your main machine.

**How many instances can I run?**
Up to 64 managed instances. The real limit is RAM and CPU: each instance needs the VM RAM you
configure plus real CPU time. On Hyper-V, RAM is fixed per instance (no ballooning), so the sum
must fit your host. For long AFK farms, use `--headless` and the `eco` profile (see
[docs/TREO_GUIDE.vi.md](docs/TREO_GUIDE.vi.md) for recommended configs).

**Is my data sent anywhere?**
No. The manager makes no network connections except to your own QEMU/ADB processes on 127.0.0.1
and, for Hyper-V instances, to the guest's ADB port on the host-private NAT subnet. There is no
telemetry, no update pinger, no analytics.

## License

MIT — see [LICENSE](LICENSE). Copyright (c) 2026 Nexus Android Team.

Android-x86 is a separate project under its own licenses (<https://www.android-x86.org>).
Hyper-V, Windows and PowerShell are products of Microsoft; Nexus invokes them as external
interfaces and does not modify them. QEMU is GPL-licensed software by the QEMU project
(<https://www.qemu.org>); Nexus invokes it as an external program and does not link against it.
