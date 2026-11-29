# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [3.4.0] — 2026-11-29 — "Fix toàn diện"

**The release that shows you WHY: real Hyper-V error text, a launcher that cannot look dead, and one-click antivirus self-service.** Includes everything from 3.3.0 (the "GUI finally opens" fix and its regression guards) - upgrade from any 3.x in place.

### Fixed

- **Hyper-V failures now show the real reason** (was: the useless
  "Hyper-V VM creation failed - see 'nexus hyperv status'" dialog). The Hyper-V backend
  already captured PowerShell's stderr; v3.4 keeps the first meaningful line of the last
  FAILED operation (`nx_hv_last_error()`) and the engine appends it to every start-failure
  message, so the GUI/CLI now say e.g. "Hyper-V VM creation failed: New-VM : The Hyper-V
  Virtual Machine Management service is not running." Applies to VHDX provisioning, VM
  creation, ISO attach and Start-VM.
- **New VMMS pre-check**: the Hyper-V VM Management service can be STOPPED while module,
  hypervisor and admin all look fine - the exact combination that produced the old dead-end
  dialog. The env probe now queries `Get-Service vmms`; a stopped service fails fast with
  "admin cmd: net start vmms". `nexus hyperv status` / the GUI Hyper-V Status button show
  the service state too (doctor mask bit 0x80).

### Changed

- **Launch-GUI.bat fully redesigned** (the "bat looks dead / closing it kills the GUI"
  complaints): the GUI is now launched DETACHED (`start ""`), so closing the console window
  never kills the GUI; the slow recursive PowerShell `Unblock-File` scan (which could look
  like a hang on first run) is replaced by a one-time unblock of just the two exes, skipped
  forever afterwards via a `.unblocked` marker file; the launcher verifies the GUI process
  is actually alive 5 s after launch and, if it died (the classic Defender kill), prints the
  reason and opens `logs\launcher.log` automatically; every step is appended to
  `logs\launcher.log`.
- **Version headers realigned**: `nexus_core.h` still claimed 3.2.0 while the build said
  3.3.0 - `nexus version`, the GUI title and CMake now all read 3.4.0 from one place.

### Added

- **Diagnose.bat** (dist): one-click diagnostics written to `logs\diagnose.txt` (and opened
  in Notepad): file presence (quarantine check), `NexusAndroid.exe --version` exit code,
  PowerShell health, Windows Defender status + the last 5 detections, and
  `nexus hyperv status`.
- **Fix-Defender.bat** (dist): one-click antivirus self-service. Self-elevates via UAC,
  adds Windows Defender exclusions for the app folder + `NexusAndroid.exe` / `nexus.exe` /
  `vmwp.exe` (unsigned MinGW builds are routinely misflagged as `Wacatac.B!ml`), lists
  recent detections for restore, and offers to launch the GUI immediately.

## [3.3.0] — 2026-11-29 — "Mở được UI"

**The "GUI finally opens everywhere" release: the v3.2 launch bug is found, reproduced, fixed and regression-tested.**

### Fixed

- **CRITICAL - the GUI never opened from Launch-GUI.bat (v3.2 on real Windows, reproduced
  under Wine)**: `WinMain` gated GUI mode on `__argc > 1`, reading `__argc`/`__argv` as
  DATA IMPORTS from `msvcrt.dll`. In a GUI-subsystem MinGW binary those DLL-side globals
  are not reliably initialized: the v3.2 exe deterministically read a bogus `__argc >= 2`
  with an empty `argv[1]`, fell into the CLI branch, printed usage text into a console the
  user never saw (or a console that flashed and vanished) and exited - **no window, ever**.
  The fix removes the msvcrt `__argc`/`__argv` dependency entirely: the command line is now
  parsed locally from `GetCommandLineA()` by the new `nx_cmdline_to_argv()` with the exact
  MSVCRT splitting rules (quotes, `2n`/`2n+1` backslashes before quotes, tabs). Verified by
  running the rebuilt exe under Wine/Xvfb: the window appears in ~1 s (screenshot in the
  release notes), and 12 new unit tests cover the parser.
- **Latent entry-point ambiguity**: the Windows `NexusAndroid.exe` linked BOTH `main()`
  (from cli.c) and `WinMain()` - the `NEXUS_CONSOLE_GUI` define was only set on the Linux
  branch of the CMake GUI target. The define now applies to the Windows GUI target too, so
  cli.c's `main()` is compiled out of the combined image.

### Added

- **`--gui` / `/gui` force flag**: `NexusAndroid.exe --gui` always opens the GUI even when
  other arguments are present. `Launch-GUI.bat` passes it explicitly - belt and braces.
- **Hardened `Launch-GUI.bat` (v3.3)**: friendly Vietnamese/English status output; verifies
  `NexusAndroid.exe` exists (guide users who run it from inside the zip); best-effort
  `Unblock-File` sweep (downloads carry a Mark-of-the-Web "blocked" tag that SmartScreen
  can act on); launches the exe directly so the exit code is captured; on non-zero exit it
  prints the code, dumps `logs\gui-boot.log` and lists 4 concrete recovery steps
  (Properties > Unblock, Defender exclusion, run from cmd, send the boot log).
- **`nx_cmdline_to_argv()`** in the core (util.c/h) - platform-independent, overflow-safe,
  unit-tested (12 cases: quoting, escaped quotes, empty arguments, whitespace runs,
  overflow rejection, NULL handling).

## [3.2.0] — 2026-11-28 — "Boost"

**The game-ready release: Game Boost, VM snapshots, live perf, and CI that boots a real VM.**

### Added

- **Game Boost** (`nexus boost <id> [on|off]`, GUI Boost button): one persisted switch with
  two halves. Host: the VM process is raised to HIGH priority (Windows `HIGH_PRIORITY_CLASS`,
  never REALTIME - that starves the OS audio/GPU stack) or `nice -5` on Linux (best effort,
  tolerated when unprivileged). Guest: one fast-shell adb line turns all three Android
  animation scales off, disables Doze, enables sustained-performance mode (Android 11+,
  harmlessly rejected elsewhere) and keeps the screen awake while plugged. Non-Android
  guests reject the line (logged WARN) and keep the host half - boost never hard-fails on
  a non-Android guest. Re-applied automatically on every instance start (QEMU spawn and
  Hyper-V vmwp paths).
- **VM snapshots** (`nexus snapshot save|load|list|delete`): QEMU stores internal snapshots
  inside the qcow2 (`savevm`/`loadvm` via QMP human-monitor-command; load = pause, loadvm,
  resume and never leaves the VM frozen); Hyper-V uses Checkpoint-VM (load = stop, restore
  checkpoint, start - the "time travel" path). Tags are validated to `[A-Za-z0-9._-]{1,32}`
  (never a leading `-`), re-validated in the Hyper-V backend before the value is pasted
  into a PowerShell single-quoted literal. The list parser understands BOTH the QEMU <= 9
  numeric-id table and the QEMU 10 `--` id table, JSON-unescaping the QMP response.
- **Live perf** (`nexus perf <id>`, GUI Perf button): host CPU% (fresh two-sample
  measurement, ~400 ms, so a one-shot CLI shows a real number), host RAM, uptime, config,
  turbo/boost state, and the guest's loadavg + MemAvailable through one fast-shell round
  trip when ADB is up ("n/a" honestly when not).
- **CLI**: `pause <id>` / `resume <id>` (the engine APIs existed for the GUI; the CLI never
  exposed them - the VM CI test caught the gap).
- **CI**: new `test-vm-linux` job boots a REAL VM (Alpine-virt 3.20.3 ISO, pinned by
  SHA-256, on QEMU TCG) and runs a 17-step end-to-end script
  ([scripts/ci_vm_test.sh](../scripts/ci_vm_test.sh)): import, create, start, wait RUNNING,
  QMP screenshot, pause/resume, snapshot round-trip, game boost, perf, **crash injection**
  (kill -9 QEMU) and watchdog auto-restart verification, stop, delete. New
  `test-windows-wine` job runs the full test suite and a CLI round-trip under Wine.
  Releases now require all four CI jobs green.

### Fixed

- **QEMU 10 compatibility (caught by the new VM CI job)**: QEMU 10 removed the short
  `virtio-gpu`-style device aliases; the launcher now uses the canonical `virtio-gpu-pci`,
  `virtio-tablet-pci`, `virtio-keyboard-pci`, `virtio-balloon-pci` names that work across
  QEMU 6..10. On QEMU 10 the old args made every instance die at startup.
- Snapshot list returned nothing on QEMU 10 (`--` id column vs the old numeric one).
- A paused VM adopted by a fresh manager process showed as RUNNING; `nexus resume` then
  refused to run. Adoption now keeps the PAUSED state and resume accepts any live VM
  (QMP `cont` is idempotent).
- `nexus perf` title line ran into the state line (missing newline).

### Tests

- 193 checks (was 130): boost script builder + guest perf parsers (loadavg, MemAvailable),
  snapshot tag validation, JSON unescape, QMP return extraction, HMP table parsing (both
  QEMU 9 and 10 formats, dedupe, cap), game_boost store round-trip incl. the persisted
  `instances.json` text, boost/snapshot/perf engine API lifecycle. ASAN+UBSAN clean.

## [3.1.0] — 2026-11-28 — "Mượt"

**The smoothness release: input latency, screenshot speed, VM tuning.** v3.1 attacks the three
places a treo farm feels lag — how long a tap takes to land, how long a screenshot takes to
capture, and how the VM is tuned underneath. All numbers are practical estimates on common
desktop hardware, not lab benchmarks; the new Vietnamese perf guide
([docs/PERF.vi.md](docs/PERF.vi.md)) explains each change and how to measure it on your own
machine.

### Added

- Input turbo: a `sendevent` fast path for input injection. Instead of spawning a JVM-backed
  `input` command inside the guest for every gesture, Nexus writes the raw evdev event
  sequence to the guest's touchscreen device in a single shell command (swipes are
  interpolated at ~60 Hz for smooth trajectories). Tap latency drops from ~400 ms to ~40–80 ms
  on common hardware (estimate). CLI: `nexus turbo <id> [on|off]` (no argument shows the
  current state), default **ON**. Automatic fallback to the classic `input` path when the guest
  has no standard touchscreen device — 3 consecutive failures disable turbo for the session.
  Caveat, stated up front: turbo writes straight to kernel input, so if a game's anti-cheat
  flags "too perfect" input, turn it off.
- Fast screenshots: `nexus screenshot <id> --fast` — reads the raw framebuffer (RGBA) and packs
  a BMP host-side, skipping the guest PNG encode; typically 2–4x faster and meant for periodic
  monitoring loops. The default output stays PNG for compatibility.
- Persistent fast-shell ADB channels: up to four long-lived `adb shell` connections (one per
  actively used instance, LRU beyond that), shared by input injection, macros and keep-alive —
  one spawn, N commands (no more adb.exe per tap; macros and keep-alive benefit the most).
- QEMU smoothness tuning: `hpet=off`, `-cpu max` (resolves to the host model plus all KVM
  features — within noise of `-cpu host`, but unlike `host` it also boots on the TCG fallback
  when a machine's KVM is writable-but-broken), `virtio-rng-pci` (no
  more entropy-starved boot stalls on Linux), `aio=io_uring` auto-probe (QEMU >= 5.0 + KVM,
  silently disabled when unsupported) and `cache=writeback` for the `performance` profile
  only — with the honest trade-off documented in the perf guide: writeback is faster, but a
  sudden power loss carries a small qcow2 corruption risk, so serious farms should stay on
  treo/balanced with writethrough.
- Hyper-V tune v2: legacy-compat processor mode off, VSS and Guest Service Interface
  integration services disabled (background services a treo machine does not use — ADB does
  that work), DhcpGuard/RouterGuard off — on top of the v3.0 set (auto-checkpoints off,
  DynamicMemory off, CompatibilityForMigration off).
- Documentation: new Vietnamese performance guide ([docs/PERF.vi.md](docs/PERF.vi.md)) — turbo
  input, fast screenshots, the fast-shell channel, profile choice, Hyper-V/QEMU tuning and a
  self-measurement recipe.

### Fixed

- **GUI "opened but nothing appeared" (the big v3.0 report):** the window was only created
  AFTER `nexus_init()` finished, and init can spend tens of seconds in PowerShell probes
  (one per Hyper-V instance) plus ADB discovery before that — on machines with a few VMs the
  app looked dead. The window now shows within milliseconds and the engine initializes on a
  background thread; every action is guarded until it is ready, and a millisecond-stamped
  `<data>/logs/gui-boot.log` records each boot step so any future "it does not open" report
  is diagnosable from the log.
- **Turbo never disables on a healthy device again:** v3.1.0-rc counted transport failures
  (busy guest, flaky adb) toward the "3 strikes disable" rule and could wipe the persisted
  probe cache; only a real guest-side `sendevent` rejection counts now (transport trouble is
  neutral). Also, a `text` event no longer drops turbo for the rest of a macro.
- Fast screenshot on Windows: the raw capture could never land in the destination file
  (internal temp-path mixup) and non-ASCII user profile paths (`C:\Users\Nguyễn\...`)
  broke the BMP writer — both fixed with UTF-16-safe file I/O everywhere.
- Deadlock: `nexus turbo <id> on|off` re-locked the engine mutex on Linux (found by the
  pre-ship bug-hunt; a regression test now pins it).
- Manager singleton mutex moved from the `Global\` namespace to `Local\`: `Global\` object
  creation is denied for non-elevated processes on several hardened Windows configurations,
  which made the lock report errors on machines that did nothing wrong.
- Hyper-V tune script buffer truncation (`nums[96]` scratch array) that made the WHOLE v3.0
  tune script a PowerShell parse error — v3.0 tuning never actually applied; it does now (the
  v3.1 additions above are applied by the same fixed script).
- GUI freezes: the Doctor and Hyper-V Status buttons ran their PowerShell probes on the GUI
  thread (5–15 s of frozen window); both now run on a worker thread and pop the report when
  ready.

### Changed

- GUI: adaptive refresh — the instance list refreshes every 1.2 s while any VM is running and
  every 4 s when idle.
- `nexus version` reports 3.1.0.

## [3.0.0] — 2026-11-28

**Hyper-V native backend — no QEMU download on Windows.** On Windows, Nexus now runs Android-x86
VMs directly on the built-in Hyper-V hypervisor; QEMU remains the default backend on Linux and is
available as an optional Windows fallback. New instances on Windows default to Hyper-V; every
instance persists a concrete `backend` (`qemu`|`hyperv`).

### Added

- Hyper-V backend (Windows): Generation 1 VM (BIOS boot — Android-x86 needs legacy boot), sparse
  dynamic VHDX provisioned via `New-VHD`, fixed memory (`DynamicMemoryEnabled $false` — no
  ballooning jitter), auto-checkpoints / checkpoint type disabled (the Windows 10 1903+ default
  checkpoint behavior is a perf killer), static MAC per instance (deterministic, derived from the
  instance id), `Set-VMVideo` to the instance resolution, and `vmconnect.exe` console integration
  via `nexus console <id>`.
- Hyper-V performance tuning per profile, applied at VM creation and on re-tune: CPU
  `RelativeWeight` eco=50 / balanced=100 / treo=100 / performance=200, CPU reserve 10% for the
  performance profile (0 otherwise), `CompatibilityForMigrationEnabled $false` so host CPU
  features are exposed to the guest.
- Backend selection: `nexus create --backend <auto|qemu|hyperv>` (`auto` resolves once at creation
  time — Hyper-V on Windows, QEMU on Linux — and is never persisted) and
  `nexus backend [qemu|hyperv]` to show/set the default backend for new instances. Existing
  instances always keep their own persisted backend.
- ADB over the host-private Hyper-V NAT subnet: automatic guest IP discovery by the instance's
  static MAC (`Get-NetNeighbor`) with a fallback subnet scan for an open ADB port; manual
  override `nexus create --adb-ip <ip>`; re-discovery command `nexus adb-rescan <id>`. Switch
  policy: prefer "Default Switch", else the first external switch, else create an internal
  "NexusNAT" switch + NetNat.
- Crash supervision for Hyper-V instances with **zero watchdog changes**: the per-VM Hyper-V
  worker process (`vmwp.exe`) is resolved after `Start-VM` and published to the engine as the
  instance pid. `vmwp.exe` dies whenever the VM stops or crashes, so the existing pid-based
  watchdog detects Hyper-V crashes exactly like QEMU crashes — backoff (30 s → 2 h), keep-alive
  and daily restart behavior are unchanged.
- Screenshots on Hyper-V instances via `adb exec-out screencap -p` (the QEMU backend keeps QMP
  `screendump`).
- New CLI commands: `nexus hyperv status` (deep environment report: module, hypervisor, admin,
  vmconnect, switch, edition), `nexus hyperv enable` (elevated enablement with UAC prompt + reboot
  hint), `nexus hyperv cleanup` (removes orphaned `NEXUS-*` Hyper-V VMs not in the store),
  `nexus console <id>` (vmconnect for Hyper-V, prints the VNC endpoint for QEMU),
  `nexus iso-eject <id>` (detach the install ISO; also automatic on every non-install start;
  QEMU no-op), `nexus adb-rescan <id>`.
- Documentation: new Vietnamese Hyper-V guide ([docs/HYPERV.vi.md](HYPERV.vi.md)); README,
  INSTALLATION and the Vietnamese treo guide updated for the dual-backend world.

### Changed

- Store format v3: `instances.json` gains per-instance `backend`, `adb_ip`, `vm_guid` (Hyper-V
  VMId) and `guest_ip` (last known NAT address), plus a store-level `default_backend`. Fully
  back-compatible: v2 stores load unchanged and their instances stay on QEMU automatically
  (their qcow2 disks are incompatible with Hyper-V).
- New instances on Windows now default to the Hyper-V backend; the Linux default remains QEMU.
  Windows users who prefer QEMU opt in with `nexus create --backend qemu` (QEMU still has to be
  installed for that backend).
- `nexus doctor` on Windows now folds in the Hyper-V environment report; `nexus version` reports
  3.0.0.
- CMake links `iphlpapi` on Windows (used by the subnet/IP discovery helpers of the Hyper-V
  backend).

### Notes (honest requirements & limitations of the Hyper-V backend)

- Requires Windows 10/11 **Pro/Enterprise/Education** — Windows Home does not include Hyper-V
  and is not supported by this backend (use the QEMU backend there).
- The Hyper-V feature must be enabled (`nexus hyperv enable` + reboot) and the manager must run
  elevated (Administrator) for VM operations; VT-x/AMD-V must be enabled in BIOS/UEFI.
- Guests need a Hyper-V-aware kernel: Android-x86 9.0+ (9.0-r2 recommended) or BlissOS. ADB
  platform-tools remain required on all backends (input injection, keep-alive, macros,
  screenshots).
- The Hyper-V console is basic video only — a plain framebuffer, no 3D acceleration, no virgl.
  There is no GPU paravirtualization for Android guests today; the smoothest path is the tuned
  compute side (CPU profile weight/reserve, fixed RAM, no auto-checkpoints). We claim no
  benchmark numbers — only these structural facts.

## [2.0.0] — 2026-11-27

**Soul Android Emulator 1.0.0 → Nexus Android Emulator 2.0.0**: complete ground-up rewrite and
rebrand. The old "Soul Android 1.0.0" release claimed features and performance numbers its code
did not contain (fake benchmarks such as "5x faster than BlueStacks", "70% less RAM", and a
"custom emulation engine" that was actually a hidden QEMU launcher). v2 removes every dishonest
claim and replaces the project with a real, testable manager for Android-on-QEMU.

### Added

- Real QEMU boot chain: q35 machine type, virtio block/net devices, sparse qcow2 disks
  provisioned by `qemu-img`, and one-time Android-x86 ISO installation via
  `nexus image install-boot`.
- QMP (QEMU Machine Protocol) control channel per instance for pause/resume, graceful powerdown
  and PNG screenshots (`nexus screenshot` works on headless instances; PNG output requires
  QEMU >= 7.1, older QEMU only supports PPM screendumps).
- Treo stability suite ("AFK mode"): background watchdog thread supervising every running
  instance, crash auto-restart with exponential backoff (30 s → 2 h) and per-instance restart
  caps, anti-idle keep-alive input injection (interval 10–3600 s, default 60 s), and daily
  scheduled restart at a configurable low-traffic hour (`daily_restart_hour`, -1 disables).
- `nexus watch`: treo daemon mode — keeps a manager process alive so the watchdog keeps
  supervising (crash auto-restart, keep-alive, daily restart) until Ctrl+C; exiting `watch`
  leaves the instances running (they are re-adopted on the next manager run). Long unattended
  sessions should run `watch` in a terminal, because supervision only lives as long as a
  manager process does.
- Multi-instance support up to 64 managed instances with stable persisted IDs and staggered batch
  start/stop (`nexus batch start|stop`) to avoid I/O storms.
- Persistent instance store: `instances.json` with atomic writes (tmp + rename) and rotating
  `.bak` backup; port allocation (ADB 5556+, VNC 5901+, QMP 4444+) with bind-probing to avoid
  collisions.
- Per-instance event logs (`nexus events`) recording starts, crashes, restarts, keep-alives and
  errors, plus QEMU serial console logs.
- Environment doctor diagnostics (`nexus doctor`): checks QEMU, qemu-img, ADB and hardware
  acceleration (KVM on Linux, WHPX on Windows) with a human-readable report.
- Instance cloning (`nexus clone`) duplicating disk and config into a new instance.
- ADB-backed input injection: `tap`, `swipe`, `key`, `text`, and GPS `location` commands.
- APK install/uninstall through ADB (`nexus install`, `nexus uninstall`).
- Macro record/stop/play with real measured timing between events and repeat count.
- Performance profiles: `eco`, `balanced`, `performance`, `treo` (maps to CPU priority and core
  presets).
- Image management: `nexus image list` / `image import` / `image install-boot` with a default ISO
  per store.
- Cross-platform builds: Windows (MinGW-w64 → `NexusAndroid.exe` GUI + `nexus.exe` CLI) and
  Linux (gcc → `nexus` CLI + `nexus-gui` console GUI), plus a self-test binary `nexus_tests`
  run in CI.
- Single manager lockfile (`nexus.lock`) preventing concurrent managers from corrupting state.

### Changed

- **Rebrand**: Soul Android Emulator → Nexus Android Emulator; binary names `SoulAndroid.exe` →
  `NexusAndroid.exe` (GUI) and `soul` → `nexus` (CLI).
- Data directory moved: `%LOCALAPPDATA%\SoulAndroid` → `%LOCALAPPDATA%\NexusAndroidEmulator`
  (Windows, with `NEXUS_PORTABLE=1` override to keep data next to the exe), `~/.soul-android` →
  `~/.nexus-android` (Linux).
- All service ports (ADB / VNC / QMP) now bind to **127.0.0.1 only**; previously VNC could be
  reachable on other interfaces.
- All child processes (QEMU, qemu-img, ADB) are spawned with explicit argv arrays via the process
  manager — no shell is ever involved.
- GUI and CLI are thin frontends over a shared static `nexus_core` C library; all state lives in
  the engine, not the UI.
- Documentation rewritten to state only verifiable facts: the manager is a few hundred KB static
  C binary using ~5–10 MB RAM idle and under 1% of one CPU core with the watchdog; instance
  performance equals plain QEMU boot/execution speed with KVM/WHPX; startup time is QEMU boot
  time (10–30 s first boot from disk, faster afterwards).

### Fixed

- Removed the fake "emulation engine" marketing layer of v1: every advertised CLI command now
  maps to a real, tested code path (verified by `nexus_tests` in CI).
- Instance state no longer lives only in GUI memory: all instances persist across restarts via
  `instances.json`.
- Concurrency corruption: two managers could previously write conflicting state; the new
  manager lockfile makes the data dir single-owner.
- Config corruption on crash: all store writes are now atomic (write temp file, then rename),
  with a rotating backup.
- Crash-loop behavior: restarting no longer hammers the system — exponential backoff (30 s → 2 h)
  spaces out restart attempts and a configurable cap can stop them entirely.
- Watchdog daily restart is DST-safe: the schedule is keyed on the local calendar date, and an
  instance already (re)started during the restart hour is exempt, so a daylight-saving jump can
  no longer re-trigger or skip the scheduled restart.
- Manager restart recovery: QEMU processes still running after a manager exit or crash are
  re-adopted via their pidfiles instead of being misdetected or double-started.
- Hand-edited or damaged `instances.json` files self-heal on load: duplicate/out-of-range ids are
  re-minted and port collisions (across or within instances) are re-allocated from the canonical
  ADB/VNC/QMP ranges; the repaired store is persisted on the next write.
- No more manager deaths from SIGPIPE when QEMU or ADB exits first: QMP sends use
  MSG_NOSIGNAL / SO_NOSIGPIPE, and the ADB spawner resets SIGPIPE to the default disposition
  before exec on POSIX.

### Security

- **No `system()`/`popen()` anywhere** in the codebase. All child processes spawn via argv
  arrays, eliminating shell-injection vectors from instance names, paths and macro/text input.
- ADB, VNC and QMP services bind to localhost (127.0.0.1) only, so instances are not exposed to
  the network by default.
- Instance names are validated against a strict charset before being used in any path.
- Single-manager lockfile and atomic writes protect the on-disk store against concurrent
  modification.

### Breaking

- The v1 flag-style CLI (`soul --create`, `soul --list`, `soul --start 1`, …) is **removed**.
  v2 uses subcommands: `nexus create`, `nexus list`, `nexus start 1`, … (see the CLI reference in
  the README). Old `--flag` invocations will print an error.
- v1 instances are **not migrated**: the old `~/.soul-android` / `%LOCALAPPDATA%\SoulAndroid`
  data is ignored. Re-create instances in v2 (a fresh Android-x86 install per instance is
  required anyway).
- The old v1 Electron UI is no longer the product: the release binaries are native C only —
  a Win32 GUI on Windows (`NexusAndroid.exe`) and a console GUI on Linux (`nexus-gui`). A fresh,
  optional Electron dashboard (`source/ui/electron`) drives the exact same `nexus` CLI for users
  who want a desktop shell; it is a separate component and not part of the portable release
  archives.

## [1.0.0] — 2024 (Soul Android Emulator, superseded)

Initial (superseded) release. Listed here for the record only: the release shipped marketing
claims and feature lists that the code did not implement, and delegated all real work to QEMU
without disclosing it. It is replaced in full by 2.0.0.
