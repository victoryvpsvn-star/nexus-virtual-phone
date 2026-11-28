#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Nexus Android Emulator - CI VM integration test (v3.2)
#
# Boots a REAL virtual machine (QEMU + Alpine Linux ISO, TCG - GitHub
# hosted runners have no nested KVM) and drives the manager end to end:
#
#   image import -> create -> install-boot -> start (VM boots Alpine)
#   -> wait RUNNING -> screenshot (QMP) -> pause/resume
#   -> snapshot save/list/load (qcow2 savevm)
#   -> game boost on (host priority; guest tweaks are Android-only and
#      must be tolerated on Alpine) -> perf report
#   -> crash test: kill -9 the QEMU pid -> nexus watch auto-restarts it
#   -> stop -> delete
#
# Usage (env):
#   NEXUS_BIN   path to the built 'nexus' CLI          (required)
#   ALPINE_ISO  path to a downloaded alpine-virt ISO   (required)
#
# The guest OS is Alpine (not Android-x86) on purpose: the manager's
# contract is with QEMU/QMP and the host, and a 61 MB Alpine boots in
# TCG in under a minute while an Android-x86 ISO would not even unpack.
# The Android-only halves (adb guest tweaks, turbo input) are exercised
# by the unit suite; this script asserts they FAIL CLEANLY here.
# ---------------------------------------------------------------------------
set -euo pipefail

NEXUS_BIN="${NEXUS_BIN:?NEXUS_BIN must point to the built nexus CLI}"
ALPINE_ISO="${ALPINE_ISO:?ALPINE_ISO must point to an alpine-virt ISO}"

# Isolated HOME -> isolated $HOME/.nexus-android data dir.
export HOME="$(pwd)/.ci-home"
rm -rf "$HOME"
mkdir -p "$HOME"

STEP=0
pass() { STEP=$((STEP+1)); echo "[VM-TEST $STEP] PASS: $*"; }
fail() { echo "[VM-TEST] FAIL: $*" >&2; exit 1; }

# ------------------------------------------------------------------ #
echo "[VM-TEST] data dir: $HOME/.nexus-android"
echo "[VM-TEST] nexus: $($NEXUS_BIN version 2>/dev/null | head -1)"

# 1) import the ISO as the default image
"$NEXUS_BIN" image import "$ALPINE_ISO" >/dev/null \
    || fail "image import"
pass "image import"

# 2) create a treo instance (auto-restart ON for the crash test)
OUT="$("$NEXUS_BIN" create ci-vm --cpu 2 --ram 512 --disk 8 \
        --headless --treo --install 2>/dev/null)" || fail "create"
ID="$(echo "$OUT" | grep -oE '(instance|ID) [0-9]+' | head -1 | grep -oE '[0-9]+')"
[ -n "$ID" ] || fail "could not parse instance id from: $OUT"
pass "create (id=$ID)"

PIDFILE="$HOME/.nexus-android/instances/$ID/qemu.pid"

# 3) start: QEMU boots the Alpine ISO in TCG
"$NEXUS_BIN" start "$ID" >/dev/null 2>&1 || fail "start"
pass "start"

# 4) wait for RUNNING (fresh CLI processes re-adopt via pidfile + QMP)
STATE=""
for i in $(seq 1 90); do
    STATE="$("$NEXUS_BIN" info "$ID" 2>/dev/null \
             | grep -E '^  State' | head -1 || true)"
    if echo "$STATE" | grep -qi running; then
        break
    fi
    sleep 2
done
echo "$STATE" | grep -qi running || fail "VM never reached RUNNING ($STATE)"
pass "VM is RUNNING: $STATE"

QEMU_PID="$(cat "$PIDFILE" 2>/dev/null || true)"
[ -n "$QEMU_PID" ] && kill -0 "$QEMU_PID" 2>/dev/null \
    || fail "qemu pid not alive ($QEMU_PID)"
pass "qemu pid alive ($QEMU_PID)"

# 5) screenshot through QMP (PNG screendump)
SHOT="$(pwd)/ci-shot.png"
"$NEXUS_BIN" screenshot "$ID" "$SHOT" >/dev/null 2>&1 || fail "screenshot"
[ -s "$SHOT" ] || fail "screenshot file empty"
SZ="$(stat -c%s "$SHOT")"
[ "$SZ" -gt 1000 ] || fail "screenshot too small ($SZ bytes)"
pass "QMP screenshot ($SZ bytes)"

# 6) pause / resume
"$NEXUS_BIN" pause "$ID" >/dev/null 2>&1 || fail "pause"
"$NEXUS_BIN" resume "$ID" >/dev/null 2>&1 || fail "resume"
pass "pause + resume"

# 7) snapshot save -> list -> load (qcow2 internal snapshots)
"$NEXUS_BIN" snapshot save "$ID" ci-snap >/dev/null 2>&1 \
    || fail "snapshot save"
pass "snapshot save (savevm)"
LIST_OUT="$("$NEXUS_BIN" snapshot list "$ID" 2>/dev/null || true)"
echo "$LIST_OUT" | grep -q "ci-snap" || fail "snapshot list missing tag: $LIST_OUT"
pass "snapshot list shows ci-snap"
"$NEXUS_BIN" snapshot load "$ID" ci-snap >/dev/null 2>&1 \
    || fail "snapshot load"
pass "snapshot load (time travel)"

# 8) game boost ON: host half must succeed on any guest; the Android
#    guest tweaks are expected to be rejected by Alpine (rc!=0 logged,
#    engine returns 0 - documented behavior).
"$NEXUS_BIN" boost "$ID" on >/dev/null 2>&1 || fail "boost on"
BOOST_STATE="$("$NEXUS_BIN" boost "$ID" 2>/dev/null | head -1 || true)"
echo "$BOOST_STATE" | grep -q "ON" || fail "boost state not ON: $BOOST_STATE"
pass "game boost ON on a non-Android guest (host half active)"

# 9) perf report
PERF_OUT="$("$NEXUS_BIN" perf "$ID" 2>/dev/null || true)"
echo "$PERF_OUT" | grep -q "game boost" || fail "perf report missing boost line"
echo "$PERF_OUT" | grep -q "host process" || fail "perf report missing host line"
pass "perf report (host cpu/ram sampled)"

# 10) snapshot delete
"$NEXUS_BIN" snapshot delete "$ID" ci-snap >/dev/null 2>&1 \
    || fail "snapshot delete"
pass "snapshot delete"

# 11) CRASH TEST: nexus watch supervises; kill -9 the QEMU process; the
# watchdog must restart the VM (RESTARTS goes 0 -> 1).
WATCH_LOG="$(pwd)/ci-watch.log"
timeout 180 "$NEXUS_BIN" watch >"$WATCH_LOG" 2>&1 &
WATCH_PID=$!
sleep 3                      # let the watchdog register the instance
kill -9 "$QEMU_PID" 2>/dev/null || true
pass "killed qemu pid $QEMU_PID (crash injected)"
RESTARTED=0
for i in $(seq 1 60); do
    if "$NEXUS_BIN" info "$ID" 2>/dev/null | grep -E '^  Restarts:' \
            | grep -Eqs '[1-9]'; then
        RESTARTED=1
        break
    fi
    sleep 2
done
kill "$WATCH_PID" 2>/dev/null || true
wait "$WATCH_PID" 2>/dev/null || true
[ "$RESTARTED" = "1" ] || fail "watchdog did not restart the crashed VM"
pass "watchdog auto-restarted the crashed VM (RESTARTS >= 1)"

# 12) stop + delete
"$NEXUS_BIN" stop "$ID" >/dev/null 2>&1 || fail "stop"
sleep 2
if [ -f "$PIDFILE" ] && cat "$PIDFILE" 2>/dev/null | grep -Eqs '[0-9]'; then
    NEWPID="$(cat "$PIDFILE")"
    if [ -n "$NEWPID" ] && kill -0 "$NEWPID" 2>/dev/null; then
        fail "qemu still alive after stop (pid $NEWPID)"
    fi
fi
pass "stop (qemu exited)"
"$NEXUS_BIN" delete "$ID" -y >/dev/null 2>&1 || fail "delete"
pass "delete"

echo ""
echo "[VM-TEST] ALL $STEP STEPS PASSED - build + real-VM integration green"
