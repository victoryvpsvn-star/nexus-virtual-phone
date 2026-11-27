# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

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
