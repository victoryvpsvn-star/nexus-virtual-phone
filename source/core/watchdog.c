/*
 * Nexus - Watchdog ("treo" engine) implementation.
 *
 * One supervisor thread keeps every RUNNING Android instance alive for
 * days of unattended ("treo") operation.  Per registered instance, each
 * tick (default 2 s):
 *
 *   (a) liveness      - OS-level check by pid.  The engine OWNS the
 *                       NxProcess handles; the watchdog only remembers
 *                       pids (no handle duplication).  A dead pid is a
 *                       crash: WARN log, auto-restart through the engine
 *                       callback behind an exponential backoff gate,
 *                       honouring the per-instance restart cap.
 *   (b) keep-alive    - anti-idle adb input injection, min 10 s interval.
 *                       The watchdog gates on its OWN monotonic timestamp
 *                       (last_keep_alive_ms) so a lagging engine cannot
 *                       cause injection spam; engine's
 *                       info.last_keep_alive is display-only for the UI.
 *   (c) daily restart - one scheduled restart per local day at the
 *                       configured hour (low-traffic maintenance).
 *                       Instances started DURING that hour are exempt
 *                       (already fresh), so a start or crash-restart at
 *                       04:xx with daily_restart_hour=4 never causes an
 *                       immediate second restart.
 *
 * Metrics (cpu/ram/uptime) are deliberately NOT sampled here: the ENGINE's
 * own perf loop refreshes NexusInstanceInfo on its own cadence.  The
 * watchdog only supervises liveness - do not add metric sampling here.
 *
 * Threading / locking model
 * -------------------------
 *  - Registry: static array of NEXUS_MAX_INSTANCES entries guarded by
 *    g_lock (SRWLOCK on Windows, pthread_mutex on POSIX).
 *  - g_lock is a LEAF lock: never held while an engine callback runs.
 *    This matters because ops->restart() synchronously re-enters
 *    nx_watchdog_notify_started(), which takes the same lock - holding
 *    it across the callback would self-deadlock.
 *  - The tick thread therefore snapshots one entry (with its seq number),
 *    releases the lock, runs supervision + callbacks on the snapshot, then
 *    re-takes the lock and commits:
 *       seq unchanged -> commit the whole snapshot;
 *       seq changed   -> notify_started/stopped ran inside our callbacks;
 *                        commit only fields the notify calls do not own
 *                        (last_error, daily-restart marker).
 *    The one exception is the crash-restart path: because ops->restart()
 *    re-enters notify_started() synchronously, the backoff gate and crash
 *    counter are re-armed DIRECTLY in the registry right after the callback
 *    returns (on top of whatever baseline the notify just established) and
 *    the entry's seq is bumped, so the later snapshot commit takes the
 *    restricted path and cannot regress them.  The crash time is published
 *    to the registry BEFORE the callback so notify_started()'s stable-run
 *    rule can see how long the dead run actually lasted.
 *  - Daily restart: an instance that was STARTED during the configured
 *    restart hour (manual start, adoption, or a crash-path restart) is
 *    already fresh - the day is marked serviced without restarting.
 *  - Stop: atomic g_stop flag, noticed within one 50 ms sleep slice;
 *    join budget 3 s (WaitForSingleObject on Windows; poll + join and
 *    detach as last resort if an engine callback hangs).  A detached
 *    survivor is RETIRED by a generation counter: nx_watchdog_start()
 *    bumps g_generation, and any thread from an older generation exits
 *    as soon as it notices - a stale stop()/start() cycle can never
 *    leave two supervisor threads running.
 *  - The registry intentionally survives start/stop cycles so the engine
 *    may notify before the thread exists or while it is being restarted.
 *
 * Crash backoff (gate for the NEXT restart attempt after crash #n):
 *    #1 -> 30 s, #2 -> 60 s, #3 -> 2 m, #4 -> 4 m, #5 -> 8 m,
 *    #6 -> 16 m, #7 -> 32 m, #8+ -> 64 m, hard cap 2 h.
 *    The gate is armed from the END of the restart callback (the engine
 *    start sequence may take seconds), so a slow start cannot eat the
 *    window.  The 2 h cap is a safety net: the 64 m plateau (shift 7)
 *    keeps the table below it by construction.
 *  restarts_observed resets in nx_watchdog_notify_started() when the
 *  previous stop was manual or the run had been stable for > 1 h before
 *  the crash (stable runs earn a fresh baseline).
 *
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

/* Feature macros FIRST: with -std=c11 (strict ANSI) glibc hides kill(),
 * nanosleep() and localtime_r() unless _POSIX_C_SOURCE is requested. */
#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "watchdog.h"
#include "util.h"

#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600        /* SRWLOCK needs Vista+ */
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <signal.h>
#include <time.h>                  /* nanosleep, localtime_r */
#endif

/* ------------------------------------------------------------------ */
/* Tunables                                                            */
/* ------------------------------------------------------------------ */

#define WD_DEFAULT_TICK_MS    2000       /* supervision period            */
#define WD_MIN_TICK_MS        100        /* floor for nx_watchdog_set_tick_ms */
#define WD_SLICE_MS           50         /* stop-responsive sleep slice   */
#define WD_STOP_BUDGET_MS     3000       /* join budget                   */
#define WD_STOP_POLL_MS       10         /* POSIX join poll period        */
#define WD_BACKOFF_BASE_MS    30000ull   /* 30 s                          */
#define WD_BACKOFF_SHIFT_MAX  7          /* 2^7 -> 64 min                 */
#define WD_BACKOFF_CAP_MS     7200000ull /* hard cap: 2 h                 */
#define WD_KEEPALIVE_MIN_SEC  10         /* keep-alive interval floor     */
#define WD_STABLE_UPTIME_SEC  3600       /* >1 h stable run resets backoff*/

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    bool     in_use;                 /* slot occupied                       */
    int      id;                     /* instance id (ids are >= 1)          */
    uint64_t pid;                    /* last known QEMU pid (0 = none)      */
    uint64_t last_seen_ms;           /* monotonic ms of last RUNNING tick   */
    time_t   started_at;             /* wall clock of last notify_started   */
    time_t   crashed_at;             /* wall clock when crash was detected  */
    int64_t  restarts_observed;      /* crashes since last baseline reset   */
    uint64_t next_restart_ok_ms;     /* monotonic backoff gate              */
    uint64_t last_keep_alive_ms;     /* OUR monotonic keep-alive gate       */
    bool     manual_stop;            /* engine stopped it: never auto-restart */
    bool     crash_reported;         /* dead already announced (count once) */
    bool     quiet_logged;           /* one-shot "not restarting" log sent  */
    int      last_daily_key;         /* (year*1000+yday) of last daily restart */
    int      last_daily_hour;        /* hour of last daily restart          */
    uint32_t seq;                    /* bumped by notify_*: commit conflict */
    char     last_error[NEXUS_MAX_ERR];
} NxWdEntry;

/* last_error is read lock-free by nx_watchdog_last_error().  Every write
 * is bounded to NEXUS_MAX_ERR-1 bytes so the final byte stays NUL and a
 * torn read can never run off the buffer. */

static NxWdEntry    g_reg[NEXUS_MAX_INSTANCES];
static NxWatchdogOps g_ops;                  /* copy, set by _start(); the
                                              * thread snapshots it once at
                                              * startup (happens-before via
                                              * thread creation), so a later
                                              * start() can never tear the
                                              * ops an abandoned thread uses */

static _Atomic bool g_stop;                  /* set by nx_watchdog_stop()   */
static _Atomic bool g_thread_done;           /* POSIX join handshake        */
static _Atomic int  g_tick_ms = WD_DEFAULT_TICK_MS;
static _Atomic uint64_t g_generation;        /* bumped by every start(): a
                                              * thread abandoned by a timed-
                                              * out stop() must retire as
                                              * soon as a newer generation
                                              * starts (g_stop resets to
                                              * false, so the flag alone
                                              * cannot retire it) */

static bool g_running;                       /* guarded by g_lock           */
#ifdef _WIN32
static HANDLE g_thread;
#else
static pthread_t g_thread;
static bool      g_thread_valid;
#endif

/* ------------------------------------------------------------------ */
/* Platform primitives                                                 */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
static SRWLOCK g_lock;                       /* zeroed == SRWLOCK_INIT     */
static void wd_lock(void)   { AcquireSRWLockExclusive(&g_lock); }
static void wd_unlock(void) { ReleaseSRWLockExclusive(&g_lock); }
#else
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void wd_lock(void)   { pthread_mutex_lock(&g_lock); }
static void wd_unlock(void) { pthread_mutex_unlock(&g_lock); }
#endif

static void wd_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)(ms > 0 ? ms : 0));
#else
    struct timespec ts;
    if (ms < 0)
        ms = 0;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* All engine callbacks are optional: guard every call.  The thread's
 * private ops snapshot is passed down explicitly. */
static void wd_log(const NxWatchdogOps *ops, int id, NexusLogLevel lvl,
                   const char *msg)
{
    if (ops->log_event != NULL)
        ops->log_event(id, lvl, msg);
}

/* Direct OS liveness check by pid (no NxProcess handle duplication).
 * Windows: OpenProcess(SYNCHRONIZE) + non-blocking wait.  A closed
 *           process still opens but the wait is signalled -> dead.
 * POSIX:   kill(pid, 0); EPERM means "exists but not ours" -> alive.
 * Note: a zombie child still answers kill(pid,0) with 0 - the ENGINE
 * (which owns the QEMU child processes) reaps them via its process
 * manager, after which the pid reads dead.  Windows has no zombies.
 *
 * KNOWN LIMITATION (pid reuse): if QEMU dies and an unrelated process
 * immediately recycles its pid, kill(pid,0) succeeds and this check
 * reports "alive" - the crash goes unnoticed until the recycled pid
 * exits.  Rare in practice (pid space is large and wraps slowly), but
 * real.  Closing it here would require start-time validation
 * (/proc/<pid>/stat field 22) or a QMP probe, both of which would couple
 * this module to engine/OS internals it deliberately avoids; the
 * engine's own QMP health path is the backstop for that window. */
static bool alive_by_pid(uint64_t pid)
{
    if (pid == 0)
        return false;
#ifdef _WIN32
    {
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
        DWORD  wr;
        if (h == NULL)
            /* Access denied = process exists but is not ours: assume
             * alive rather than restart-looping over another user's pid. */
            return GetLastError() == ERROR_ACCESS_DENIED;
        wr = WaitForSingleObject(h, 0);      /* WAIT_OBJECT_0 = exited */
        CloseHandle(h);
        return wr == WAIT_TIMEOUT;           /* still running          */
    }
#else
    if (kill((pid_t)pid, 0) == 0)
        return true;
    return errno == EPERM;                   /* exists, owned by someone */
#endif
}

/* Local-day key (year*1000 + day-of-year) AND local hour for an
 * arbitrary wall time.  DST-safe: tm_yday belongs to the local calendar
 * date, which never changes mid-day (a DST jump moves the hour, not the
 * date), so a day yields exactly one key however often the clock jumps.
 * Returns -1 on localtime failure; key 0 means "never" (fresh entry).
 * Callers that need day AND hour must take both from this ONE call -
 * two separate time reads can straddle midnight and mix hour=23 with
 * the next day's key, marking the wrong day as serviced. */
static int wd_day_key_hour(time_t t, int *hour_out)
{
    struct tm tmv;
#ifdef _WIN32
    if (localtime_s(&tmv, &t) != 0)
        return -1;
#else
    if (localtime_r(&t, &tmv) == NULL)
        return -1;
#endif
    if (hour_out != NULL)
        *hour_out = tmv.tm_hour;
    return (tmv.tm_year + 1900) * 1000 + tmv.tm_yday;
}

/* Exponential backoff gate for the next restart attempt:
 * 30s * 2^min(restarts_observed, 7), hard-capped at 2 h.  Uses the crash
 * count from BEFORE the increment, so the table starts at 30 s. */
static uint64_t wd_backoff_ms(int64_t crashes)
{
    uint64_t shift = (crashes > 0) ? (uint64_t)crashes : 0;
    uint64_t ms;

    if (shift > WD_BACKOFF_SHIFT_MAX)
        shift = WD_BACKOFF_SHIFT_MAX;
    ms = WD_BACKOFF_BASE_MS << shift;
    if (ms > WD_BACKOFF_CAP_MS)
        ms = WD_BACKOFF_CAP_MS;
    return ms;
}

/* ------------------------------------------------------------------ */
/* Registry helpers (caller holds g_lock)                              */
/* ------------------------------------------------------------------ */

static NxWdEntry *wd_find_locked(int id)
{
    int i;
    for (i = 0; i < NEXUS_MAX_INSTANCES; i++)
        if (g_reg[i].in_use && g_reg[i].id == id)
            return &g_reg[i];
    return NULL;
}

static NxWdEntry *wd_alloc_locked(int id)
{
    int i;
    for (i = 0; i < NEXUS_MAX_INSTANCES; i++) {
        if (!g_reg[i].in_use) {
            NxWdEntry *e = &g_reg[i];
            memset(e, 0, sizeof *e);         /* last_error all-NUL */
            e->in_use          = true;
            e->id              = id;
            e->last_daily_hour = -1;
            return e;
        }
    }
    return NULL;                             /* registry full: drop notify */
}

/* ------------------------------------------------------------------ */
/* Supervision of one snapshot                                         */
/* ------------------------------------------------------------------ */

/* Runs WITHOUT g_lock held (engine callbacks re-enter the module).
 * Mutates the snapshot; returns true when the instance was deleted and
 * must be dropped from the registry. */
static bool wd_supervise(const NxWatchdogOps *ops, NxWdEntry *e)
{
    NexusInstanceInfo info;
    uint64_t now = nx_time_ms();
    char     msg[192];
    bool     restarted = false;
    bool     want_restart;
    bool     cap_ok;

    if (ops->get_info == NULL)
        return false;                        /* nothing observable */
    if (ops->get_info(e->id, &info) != 0)
        return true;                         /* instance deleted   */

    if (info.state != NEXUS_STATE_RUNNING)
        return false;                        /* only RUNNING is supervised */

    e->last_seen_ms = now;

    /* Defensive resync: engine restarted (or adopted) without calling
     * notify_started/stopped.  A stale manual_stop is also cleared here
     * since the engine demonstrably has the instance RUNNING. */
    if (info.pid > 0 && (info.pid != e->pid || e->manual_stop)) {
        if (info.pid != e->pid) {
            nx_snfmt(msg, (int)sizeof msg,
                     "watchdog: pid changed (%" PRIu64 " -> %" PRIu64
                     "), resynced", e->pid, info.pid);
            wd_log(ops, e->id, NEXUS_LOG_DEBUG, msg);
        }
        e->pid              = info.pid;
        e->manual_stop      = false;
        e->crash_reported   = false;
        e->crashed_at       = 0;
        e->quiet_logged     = false;
        e->next_restart_ok_ms = 0;
        e->last_keep_alive_ms = now;
        if (info.started_at > 0)
            e->started_at = info.started_at;
    }

    /* -------- (a) liveness: crash detect + backoff restart ---------- */

    if (!e->crash_reported && e->pid > 0 && !alive_by_pid(e->pid)) {
        e->crash_reported = true;            /* count each crash ONCE */
        e->crashed_at     = time(NULL);
        e->quiet_logged   = false;
        nx_snfmt(e->last_error, NEXUS_MAX_ERR - 1,
                 "process died (pid %" PRIu64 ")", e->pid);
        nx_snfmt(msg, (int)sizeof msg,
                 "watchdog: process died (pid %" PRIu64 ")", e->pid);
        wd_log(ops, e->id, NEXUS_LOG_WARN, msg);
    }

    if (e->crash_reported) {
        want_restart = info.config.auto_restart || info.config.treo_mode;
        cap_ok = info.config.max_restarts <= 0 ||
                 info.restart_count < info.config.max_restarts;

        if (want_restart && cap_ok && ops->restart != NULL &&
            now >= e->next_restart_ok_ms) {
            /* Gate open: issue the restart.  The engine performs the full
             * start sequence and synchronously calls notify_started()
             * inside this callback (which resets the baseline: gate=0,
             * crash flags cleared, counter maybe reset by the stable-run
             * rule, seq bumped).  AFTER it returns we arm the next backoff
             * gate on top of whatever the registry now holds - this
             * ordering is what makes the table work across quick
             * crashloops while still honouring stable-run resets. */
            uint64_t   backoff = wd_backoff_ms(e->restarts_observed);
            int        rc;
            NxWdEntry *cur;

            /* Publish WHEN this run died before the callback:
             * notify_started()'s stable-run rule (>1 h uptime earns a
             * fresh baseline) reads the REGISTRY, but crashed_at so far
             * only exists in our snapshot - the registry copy was zeroed
             * by the PREVIOUS notify.  Without this pre-write the rule
             * can never fire when the gate is already open at detection
             * time, i.e. exactly after a long stable run.  If the engine
             * restart fails without notifying, the value written equals
             * the snapshot's, so the later commit is a no-op. */
            wd_lock();
            cur = wd_find_locked(e->id);
            if (cur != NULL)
                cur->crashed_at = e->crashed_at;
            wd_unlock();

            rc = ops->restart(e->id);

            wd_lock();
            cur = wd_find_locked(e->id);
            if (cur != NULL) {
                backoff = wd_backoff_ms(cur->restarts_observed);
                /* Arm from the END of the (possibly multi-second) restart
                 * callback: arming from the supervise-entry `now` would
                 * let a slow start eat the whole window and re-restart
                 * with no effective backoff at all. */
                cur->next_restart_ok_ms = nx_time_ms() + backoff;
                cur->restarts_observed++;
                cur->quiet_logged = false;   /* next window logs once */
                if (rc != 0)
                    cur->crash_reported = true;  /* no notify ran: keep
                                                  * the dead state through
                                                  * the restricted commit
                                                  * below (retry path) */
                /* Mark the entry as externally modified: the snapshot
                 * commit in wd_pass() must take the restricted path so a
                 * stale snapshot (e.g. from a thread abandoned by a
                 * timed-out stop()) can never regress the freshly armed
                 * gate/counter. */
                cur->seq++;
                /* Mirror into the snapshot for the log line below. */
                e->next_restart_ok_ms = cur->next_restart_ok_ms;
                e->restarts_observed  = cur->restarts_observed;
            }
            wd_unlock();

            e->quiet_logged = false;
            restarted = true;
            if (rc == 0) {
                nx_snfmt(msg, (int)sizeof msg,
                         "watchdog: auto-restart issued (crash #%" PRId64
                         ", next retry in %" PRIu64 "s)",
                         e->restarts_observed, backoff / 1000ull);
                wd_log(ops, e->id, NEXUS_LOG_INFO, msg);
            } else {
                nx_snfmt(e->last_error, NEXUS_MAX_ERR - 1,
                         "auto-restart failed (rc %d)", rc);
                nx_snfmt(msg, (int)sizeof msg,
                         "watchdog: auto-restart failed (rc %d)", rc);
                wd_log(ops, e->id, NEXUS_LOG_ERROR, msg);
            }
        } else if (!e->quiet_logged) {
            /* One line per wait window (not per tick) - keeps AFK event
             * logs sane when a dead instance waits out a long backoff. */
            if (!want_restart) {
                wd_log(ops, e->id, NEXUS_LOG_DEBUG,
                       "watchdog: auto-restart disabled, not restarting");
            } else if (!cap_ok) {
                nx_snfmt(e->last_error, NEXUS_MAX_ERR - 1,
                         "max restarts (%d) reached",
                         info.config.max_restarts);
                nx_snfmt(msg, (int)sizeof msg,
                         "watchdog: max restarts (%d) reached, "
                         "not restarting", info.config.max_restarts);
                wd_log(ops, e->id, NEXUS_LOG_WARN, msg);
            } else {
                uint64_t left = (e->next_restart_ok_ms > now)
                                ? e->next_restart_ok_ms - now : 0;
                nx_snfmt(msg, (int)sizeof msg,
                         "watchdog: restart suppressed (backoff %" PRIu64
                         "s left)", (left + 999ull) / 1000ull);
                wd_log(ops, e->id, NEXUS_LOG_DEBUG, msg);
            }
            e->quiet_logged = true;
        }
    }

    /* -------- (b) anti-idle keep-alive ------------------------------ */
    /* Skipped while dead or freshly restarted: adb has nothing to talk
     * to.  Gated on OUR monotonic timestamp, never on engine state, so
     * a lagging engine cannot cause injection spam. */
    if (!restarted && !e->crash_reported &&
        (info.config.keep_alive || info.config.treo_mode) &&
        info.config.enable_adb && ops->keep_alive != NULL) {
        int64_t iv = info.config.keep_alive_interval_sec;
        if (iv < WD_KEEPALIVE_MIN_SEC)
            iv = WD_KEEPALIVE_MIN_SEC;
        if (now - e->last_keep_alive_ms >= (uint64_t)iv * 1000ull) {
            int rc = ops->keep_alive(e->id);
            e->last_keep_alive_ms = now;     /* advance even on failure */
            if (rc == 0) {
                wd_log(ops, e->id, NEXUS_LOG_DEBUG,
                       "watchdog: keep-alive injected");
            } else {
                nx_snfmt(msg, (int)sizeof msg,
                         "watchdog: keep-alive failed (rc %d)", rc);
                wd_log(ops, e->id, NEXUS_LOG_DEBUG, msg);
            }
        }
    }

    /* -------- (c) daily scheduled restart --------------------------- */
    /* One restart per local day at the configured hour.  Only for
     * healthy instances: a crashed one is owned by path (a), which also
     * satisfies "not already restarted this hour" - the crash path's
     * notify_started() lands inside the restart hour and the exemption
     * below then marks the day as serviced.  Not gated on
     * auto_restart/treo_mode - the hour is explicit user intent. */
    if (!restarted && !e->crash_reported &&
        info.config.daily_restart_hour >= 0 && ops->restart != NULL) {
        /* Sample day AND hour from ONE localtime call: separate reads
         * (nx_time_local_hour() + today-key) can straddle midnight and
         * stamp the NEXT day as serviced, silently suppressing that
         * day's scheduled restart. */
        int hour = -1;
        int day  = wd_day_key_hour(time(NULL), &hour);
        if (day > 0 && hour == info.config.daily_restart_hour) {
            if (e->last_daily_key != day) {
                /* A start/restart that happened DURING the restart hour
                 * (manual start, adoption, or the crash path above)
                 * already produced a fresh process this hour: mark the
                 * day serviced and skip - restarting a seconds-old
                 * instance is churn, not maintenance. */
                int st_hour = -1;
                int st_day  = (e->started_at > 0)
                              ? wd_day_key_hour(e->started_at, &st_hour)
                              : -1;
                /* Mark BEFORE the call so a failing restart is not
                 * retried every tick for the whole hour. */
                e->last_daily_key  = day;
                e->last_daily_hour = hour;

                if (st_day == day && st_hour == hour) {
                    wd_log(ops, e->id, NEXUS_LOG_DEBUG,
                           "watchdog: daily restart skipped "
                           "(instance started during hour)");
                } else if (ops->restart(e->id) == 0) {
                    nx_snfmt(msg, (int)sizeof msg,
                             "watchdog: scheduled daily restart (hour %d)",
                             hour);
                    wd_log(ops, e->id, NEXUS_LOG_INFO, msg);
                } else {
                    nx_snfmt(msg, (int)sizeof msg, "%s",
                             "watchdog: scheduled daily restart failed");
                    wd_log(ops, e->id, NEXUS_LOG_ERROR, msg);
                }
            }
        }
    }

    return false;
}

/* ------------------------------------------------------------------ */
/* Tick: snapshot -> supervise (unlocked) -> commit                    */
/* ------------------------------------------------------------------ */

static void wd_pass(const NxWatchdogOps *ops, uint64_t gen)
{
    int i;

    for (i = 0; i < NEXUS_MAX_INSTANCES; i++) {
        NxWdEntry snap;
        bool      drop;

        if (atomic_load(&g_stop) ||
            atomic_load(&g_generation) != gen)
            return;                          /* responsive stop / retired */

        wd_lock();
        if (!g_reg[i].in_use) {
            wd_unlock();
            continue;
        }
        snap = g_reg[i];                     /* struct copy under lock */
        wd_unlock();

        drop = wd_supervise(ops, &snap);     /* engine callbacks: NO lock */

        wd_lock();
        if (g_reg[i].in_use && g_reg[i].id == snap.id) {
            if (drop) {
                /* Deleted: remove unless it was re-registered (seq moved)
                 * by a notify_started that raced our callbacks. */
                if (g_reg[i].seq == snap.seq)
                    g_reg[i].in_use = false;
            } else if (g_reg[i].seq == snap.seq) {
                g_reg[i] = snap;             /* uncontended: commit all */
            } else {
                /* notify_started/stopped fired inside our callbacks
                 * (engine restart path).  Commit ONLY the fields the
                 * notify calls do not own, so the fresh baseline set by
                 * notify_started is not clobbered by stale snapshot
                 * state (gate, backoff counter, crash flags, pid). */
                nx_strlcpy(g_reg[i].last_error, snap.last_error,
                           NEXUS_MAX_ERR - 1);
                g_reg[i].last_daily_key  = snap.last_daily_key;
                g_reg[i].last_daily_hour = snap.last_daily_hour;
            }
        }
        wd_unlock();
    }
}

/* ------------------------------------------------------------------ */
/* Supervisor thread                                                   */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
static DWORD WINAPI wd_thread(LPVOID arg)
#else
static void *wd_thread(void *arg)
#endif
{
    uint64_t     next_tick = nx_time_ms();   /* first pass immediately */
    /* Generation arrives via the create ARGUMENT, never via an atomic
     * load at entry: a thread that gets scheduled late (e.g. created
     * right before a 3 s stop() timeout expires, then a new start()
     * bumps the counter) would otherwise adopt the NEWER generation and
     * keep running as a duplicate supervisor alongside the real one. */
    uint64_t     my_gen = (uint64_t)(uintptr_t)arg;
    NxWatchdogOps ops;
    ops = g_ops;                             /* private snapshot: safe even
                                                * if a later start() (after an
                                                * abandoned 3s-timeout stop)
                                                * rewrites g_ops underneath */
    while (!atomic_load(&g_stop) &&
           atomic_load(&g_generation) == my_gen) {
        int      tick = atomic_load(&g_tick_ms);
        uint64_t now  = nx_time_ms();

        if (tick < WD_MIN_TICK_MS)
            tick = WD_MIN_TICK_MS;
        if (now >= next_tick) {
            wd_pass(&ops, my_gen);
            /* Schedule from the END of the pass: never spin hot, even
             * when a slow pass overshoots the tick. */
            next_tick = nx_time_ms() + (uint64_t)tick;
        }
        wd_sleep_ms(WD_SLICE_MS);            /* small slices: stop stays responsive */
    }
    /* Raise the join-handshake flag ONLY while still the current
     * generation, and check that under g_lock so the check-and-set can
     * never interleave with a concurrent nx_watchdog_start()'s
     * reset+bump: an abandoned thread raising the flag would make a
     * later stop() pthread_join() a thread that is still alive - an
     * unbounded join that defeats the 3 s budget. */
    wd_lock();
    if (atomic_load(&g_generation) == my_gen)
        atomic_store(&g_thread_done, true);
    wd_unlock();
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

int nx_watchdog_start(const NxWatchdogOps *ops)
{
    uint64_t gen;
#ifdef _WIN32
    HANDLE t;
#else
    pthread_t t;
#endif

    wd_lock();
    if (g_running) {                         /* idempotent: keep running thread */
        wd_unlock();
        return 0;
    }

    memset(&g_ops, 0, sizeof g_ops);
    if (ops != NULL)
        g_ops = *ops;                        /* private copy: caller may free */

    atomic_store(&g_stop, false);
    atomic_store(&g_thread_done, false);
    /* Retire any thread abandoned by a timed-out stop(): g_stop just
     * reset to false, so the flag alone would let it keep ticking as a
     * duplicate supervisor.  Old generations see the mismatch in their
     * loop (and per-entry in wd_pass) and exit after the current pass.
     * The new value is handed to the thread as its create argument so
     * even a never-scheduled stale thread wakes up with the OLD gen. */
    gen = atomic_fetch_add(&g_generation, 1) + 1;

#ifdef _WIN32
    t = CreateThread(NULL, 0, wd_thread, (LPVOID)(uintptr_t)gen, 0, NULL);
    if (t == NULL) {
        wd_unlock();
        return -1;
    }
    g_thread = t;
#else
    if (pthread_create(&t, NULL, wd_thread, (void *)(uintptr_t)gen) != 0) {
        wd_unlock();
        return -1;
    }
    g_thread       = t;
    g_thread_valid = true;
#endif
    g_running = true;
    wd_unlock();                             /* thread takes g_lock in wd_pass */
    return 0;
}

void nx_watchdog_stop(void)
{
#ifdef _WIN32
    HANDLE t;
#else
    pthread_t t;
    bool      tv;
    int       i;
#endif

    wd_lock();
    if (!g_running) {                        /* safe if not started */
        wd_unlock();
        return;
    }
    g_running = false;
#ifdef _WIN32
    t       = g_thread;
    g_thread = NULL;
#else
    t              = g_thread;
    tv             = g_thread_valid;
    g_thread_valid = false;
#endif
    wd_unlock();

    atomic_store(&g_stop, true);

#ifdef _WIN32
    if (t != NULL) {
        /* Join with a 3 s budget; closing the handle does not kill the
         * thread, so if an engine callback hangs we simply abandon it. */
        WaitForSingleObject(t, WD_STOP_BUDGET_MS);
        CloseHandle(t);
    }
#else
    if (tv) {
        /* Portable timed join: poll the done flag for 3 s. */
        for (i = 0; i < WD_STOP_BUDGET_MS / WD_STOP_POLL_MS; i++) {
            if (atomic_load(&g_thread_done))
                break;
            wd_sleep_ms(WD_STOP_POLL_MS);
        }
        if (atomic_load(&g_thread_done))
            pthread_join(t, NULL);
        else
            pthread_detach(t);               /* callback hung: abandon */
    }
#endif
    /* Registry is intentionally kept: engine notifies continue to work
     * while the watchdog thread is down and are picked up on next start. */
}

void nx_watchdog_notify_started(int id, uint64_t pid)
{
    NxWdEntry *e;
    uint64_t   now  = nx_time_ms();
    time_t     noww = time(NULL);

    if (id <= 0)
        return;

    wd_lock();
    e = wd_find_locked(id);
    if (e == NULL) {
        e = wd_alloc_locked(id);
        if (e == NULL) {
            wd_unlock();                     /* registry full: ignore */
            return;
        }
        e->restarts_observed = 0;            /* fresh entry */
    } else {
        /* Backoff baseline reset: previous stop was manual, or the run
         * had been stable for > 1 h before it crashed. */
        bool reset = e->manual_stop;
        if (!reset && e->crashed_at > 0 && e->started_at > 0 &&
            (long long)(e->crashed_at - e->started_at) > WD_STABLE_UPTIME_SEC)
            reset = true;
        if (reset)
            e->restarts_observed = 0;
    }
    e->pid                = pid;
    e->last_seen_ms       = now;
    e->started_at         = noww;
    e->crashed_at         = 0;
    e->crash_reported     = false;
    e->quiet_logged       = false;
    e->manual_stop        = false;
    e->next_restart_ok_ms = 0;
    e->last_keep_alive_ms = now;             /* first injection after 1 interval */
    e->seq++;
    /* last_error is intentionally NOT cleared: the CLI keeps showing the
     * crash reason that led to this restart. */
    wd_unlock();
}

void nx_watchdog_notify_stopped(int id)
{
    NxWdEntry *e;

    if (id <= 0)
        return;

    wd_lock();
    e = wd_find_locked(id);
    if (e == NULL) {
        /* Remember manual stops even for ids we never saw start, so a
         * later RUNNING report is treated as a fresh baseline. */
        e = wd_alloc_locked(id);
        if (e == NULL) {
            wd_unlock();
            return;
        }
    }
    e->manual_stop    = true;                /* never auto-restart this run */
    e->pid            = 0;
    e->crash_reported = false;
    e->quiet_logged   = false;
    e->seq++;
    wd_unlock();
}

void nx_watchdog_set_tick_ms(int ms)
{
    if (ms < WD_MIN_TICK_MS)
        ms = WD_MIN_TICK_MS;
    atomic_store(&g_tick_ms, ms);
}

const char *nx_watchdog_last_error(int id)
{
    int i;

    /* Lock-free BY CONTRACT (watchdog.h: "thread-safe enough"): buffers are
     * written by the watchdog thread and once at entry creation (zeroed
     * before the entry becomes visible), the reserved final NUL byte makes
     * a torn read terminate safely, and a reader may transiently see a
     * just-replaced slot as empty.  Good enough for CLI debug output; a
     * ThreadSanitizer run will flag exactly this read - that is expected.
     * All other registry accesses go through g_lock. */
    for (i = 0; i < NEXUS_MAX_INSTANCES; i++)
        if (g_reg[i].in_use && g_reg[i].id == id)
            return g_reg[i].last_error;
    return "";
}
