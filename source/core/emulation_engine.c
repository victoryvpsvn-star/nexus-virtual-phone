/*
 * Nexus Android Emulator - Emulation Engine (public API orchestrator)
 * Copyright (c) 2026 Nexus Android Team - MIT License
 *
 * Wires the internal modules together:
 *   instance_store  -> persistence + port allocation + lockfile
 *   qemu_launcher   -> argv building + disk provisioning
 *   process_manager -> spawn / attach / terminate (no shells, ever)
 *   qmp_client      -> control channel (pause/resume/powerdown/screenshot)
 *   watchdog        -> treo supervision (crash restart, keep-alive, daily)
 *   adb_integration -> input injection, APK install, macros
 *
 * Locking model:
 *   g_lock protects store + runtime table. Engine may call
 *   nx_watchdog_notify_* while holding g_lock (lock order engine ->
 *   watchdog). The watchdog invokes engine callbacks WITHOUT holding its
 *   own lock (see watchdog.c), so no lock inversion is possible.
 */

#include "nexus_core.h"
#include "util.h"
#include "process_manager.h"
#include "qmp_client.h"
#include "instance_store.h"
#include "qemu_launcher.h"
#include "hyperv_backend.h"
#include "watchdog.h"
#include "adb_integration.h"
#include "game_boost.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <limits.h>
#include <inttypes.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
#endif

/* ------------------------------------------------------------------ */
/* Forward declarations                                                */
/* ------------------------------------------------------------------ */

static int  stop_instance_internal(int id, bool force);
static int  ensure_adb(int id);
static int  input_serial_for(int id, const char *macro_line,
                             char *serial_out, int serial_len);

/* ------------------------------------------------------------------ */
/* Runtime state                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    int      id;                    /* 0 = free slot                     */
    NexusInstanceState state;
    uint64_t pid;                   /* QEMU pid (0 = not running)        */
    NxProcess proc;                 /* valid only between spawn & detach */
    bool     proc_handle_live;
    NxProcess sample_proc;          /* cached attach handle for metrics  */
    bool     sample_live;           /* sample_proc valid (pid must match)*/
    time_t   started_at;
    time_t   last_keep_alive;
    char     last_error[NEXUS_MAX_ERR];
    char     adb_serial[32];
    bool     adb_ready;
    int      restart_count;
    double   cpu_usage;
    uint64_t ram_usage_mb;
    int      turbo_fail;        /* v3.1: fast-path failures this session */
} NxRuntime;

static NxStore      g_store;
static NxRuntime    g_runtime[NEXUS_MAX_INSTANCES];
static bool         g_initialized = false;
static NexusLogFn   g_log_fn;
static NexusStateFn g_state_fn;
static int          g_recording_id = 0;
static uint64_t     g_rec_start_ms = 0;
static uint64_t     g_last_trim_ms = 0;

#ifdef _WIN32
static CRITICAL_SECTION g_lock;
static bool g_lock_created = false;
#define LOCK_INIT() do { InitializeCriticalSection(&g_lock); \
                         g_lock_created = true; } while (0)
#define LOCK()   EnterCriticalSection(&g_lock)
#define UNLOCK() LeaveCriticalSection(&g_lock)
#else
#include <pthread.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK_INIT() do {} while (0)
#define LOCK()   pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
#endif

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void engine_log(NexusLogLevel lvl, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_log_fn) {
        g_log_fn(lvl, buf);
    } else {
        /* Default: stderr so stdout (JSON output) stays clean. */
        fprintf(stderr, "[nexus] %s\n", buf);
    }
}

static NxRuntime *rt_find(int id)
{
    for (int i = 0; i < NEXUS_MAX_INSTANCES; i++)
        if (g_runtime[i].id == id)
            return &g_runtime[i];
    return NULL;
}

static NxRuntime *rt_alloc(int id)
{
    for (int i = 0; i < NEXUS_MAX_INSTANCES; i++) {
        if (g_runtime[i].id == 0) {
            memset(&g_runtime[i], 0, sizeof(NxRuntime));
            g_runtime[i].id = id;
            g_runtime[i].state = NEXUS_STATE_STOPPED;
            return &g_runtime[i];
        }
    }
    return NULL;
}

static void rt_release(NxRuntime *rt)
{
    if (rt->proc_handle_live)
        nx_proc_close(&rt->proc);
    if (rt->sample_live)
        nx_proc_close(&rt->sample_proc);
    rt->id = 0;
}

static void notify_state(int id, NexusInstanceState s)
{
    if (g_state_fn)
        g_state_fn(id, s);
}

static void event_log_path(int id, char *out, int len)
{
    char ids[16];
    nx_snfmt(ids, sizeof(ids), "%d", id);
    nx_path_join3(out, len, nx_util_data_dir_raw(), "instances", ids);
    nx_path_join(out, len, out, "logs");     /* reuse out as scratch */
    nx_path_join(out, len, out, "events.log");
}

static void engine_event_log(int id, NexusLogLevel lvl, const char *msg)
{
    char path[NEXUS_MAX_PATH];
    event_log_path(id, path, sizeof(path));

    /* Ensure <data>/instances/<id>/logs exists (events are written before
     * the first start provisions the directory). */
    char dir[NEXUS_MAX_PATH];
    nx_strlcpy(dir, path, sizeof(dir));
    char *slash = strrchr(dir, '/');
#ifdef _WIN32
    char *bs = strrchr(dir, '\\');
    if (bs && (!slash || bs > slash)) slash = bs;
#endif
    if (slash) {
        *slash = '\0';
        nx_mkdir_p(dir);
    }

    char line[640];
    const char *tag = lvl == NEXUS_LOG_ERROR ? "ERROR" :
                      lvl == NEXUS_LOG_WARN  ? "WARN " :
                      lvl == NEXUS_LOG_INFO  ? "INFO " : "DEBUG";
    nx_snfmt(line, sizeof(line), "%s %s", tag, msg);
    nx_log_append(path, line);
}

static uint64_t read_pidfile(int id)
{
    NxLaunchPaths p;
    if (nx_launch_paths(id, &p) != 0) return 0;
    char buf[64];
    long n = nx_read_file(p.pid_path, buf, sizeof(buf));
    if (n <= 0) return 0;
    uint64_t pid = strtoull(nx_trim(buf), NULL, 10);
    return pid > 0 ? pid : 0;
}

static void write_pidfile(int id, uint64_t pid)
{
    NxLaunchPaths p;
    if (nx_launch_paths(id, &p) != 0) return;
    char buf[32];
    nx_snfmt(buf, sizeof(buf), "%llu\n", (unsigned long long)pid);
    FILE *f = fopen(p.pid_path, "wb");
    if (f) { fputs(buf, f); fclose(f); }
}

/* v3.1 forward decls: the turbo helpers are defined further down but the
 * start paths and keep-alive reference them early. */
static void maybe_turbo_probe(int id);
static bool turbo_info_of(int id, const char *serial, NxTurboInfo *t);
static void turbo_note_result(int id, int rc, bool fast_used,
                              bool fast_rejected);

/* Fill public info from store + runtime (metrics sampled live). */
static void fill_info(const NxStoredInstance *st, NxRuntime *rt,
                      NexusInstanceInfo *out)
{
    memset(out, 0, sizeof(*out));
    out->id = st->id;
    out->config = st->config;
    out->adb_port = st->adb_port;
    out->vnc_port = st->vnc_port;
    out->qmp_port = st->qmp_port;
    nx_strlcpy(out->vm_guid, st->vm_guid, sizeof(out->vm_guid));
    nx_strlcpy(out->guest_ip, st->guest_ip, sizeof(out->guest_ip));
    /* v3.1 turbo probe cache (persisted; see input_turbo.h) */
    nx_strlcpy(out->turbo_dev, st->turbo_dev, sizeof(out->turbo_dev));
    out->turbo_max_x = st->turbo_max_x;
    out->turbo_max_y = st->turbo_max_y;
    out->screen_w = st->screen_w;
    out->screen_h = st->screen_h;

    if (rt && rt->pid > 0) {
        /* Sample metrics through a REAL process handle.  Windows needs
         * h_process for GetProcessTimes - a bare pid view returns -1
         * there (metrics stuck at 0).  While we still own the spawn
         * handle use it; after the post-start detach, sample through a
         * cached attached handle.  The cache matters: nx_proc_close()
         * also wipes the pid-keyed CPU baseline, so attach+sample+close
         * on every call would freeze cpu_usage at 0. */
        double cpu = 0.0;
        uint64_t ram = 0;
        bool ok = false;
        if (rt->proc_handle_live && rt->proc.pid == rt->pid) {
            ok = nx_proc_cpu_ram(&rt->proc, &cpu, &ram) == 0;
        } else {
            if (!rt->sample_live || rt->sample_proc.pid != rt->pid) {
                if (rt->sample_live) {
                    nx_proc_close(&rt->sample_proc);
                    rt->sample_live = false;
                }
                if (nx_proc_attach(rt->pid, &rt->sample_proc) == 0)
                    rt->sample_live = true;
            }
            if (rt->sample_live) {
                ok = nx_proc_cpu_ram(&rt->sample_proc, &cpu, &ram) == 0;
                if (!ok) {                       /* process gone */
                    nx_proc_close(&rt->sample_proc);
                    rt->sample_live = false;
                }
            }
        }
        if (ok) {
            rt->cpu_usage = cpu;
            rt->ram_usage_mb = ram;
        }
        out->state = rt->state;
        out->pid = rt->pid;
        out->cpu_usage = rt->cpu_usage;
        out->ram_usage_mb = rt->ram_usage_mb;
        out->uptime_seconds = rt->started_at > 0
                              ? (uint64_t)difftime(time(NULL), rt->started_at)
                              : 0;
        out->started_at = rt->started_at;
        out->restart_count = rt->restart_count;
        out->last_keep_alive = rt->last_keep_alive;
        nx_strlcpy(out->last_error, rt->last_error,
                   sizeof(out->last_error));
    } else {
        /* Not running (or running without a resolvable pid): still
         * surface the recorded state and reason so a FAILED start
         * (state ERROR, pid 0) is not silently reported as a clean
         * STOPPED with no last_error - the CLI explains engine failures
         * through info.last_error.  With pid == 0 only STOPPED /
         * STARTING / ERROR are observable for QEMU (stop clears pid and
         * sets STOPPED atomically under g_lock); a Hyper-V instance may
         * legitimately sit here as RUNNING/PAUSED when its vmwp.exe pid
         * could not be resolved (degraded crash supervision). */
        out->state = rt ? rt->state : NEXUS_STATE_STOPPED;
        out->restart_count = rt ? rt->restart_count : st->restart_count;
        if (rt) {
            out->last_keep_alive = rt->last_keep_alive;
            /* A Hyper-V instance can be RUNNING/PAUSED with pid 0 (vmwp
             * not resolved): the uptime is still real, so report it from
             * the runtime started_at.  Metrics stay 0 - there is no
             * process handle to sample.  QEMU never reaches this branch
             * in a live state (pid is published before RUNNING). */
            if (rt->state == NEXUS_STATE_RUNNING ||
                rt->state == NEXUS_STATE_PAUSED) {
                out->started_at = rt->started_at;
                out->uptime_seconds = rt->started_at > 0
                                      ? (uint64_t)difftime(time(NULL),
                                                           rt->started_at)
                                      : 0;
            }
            nx_strlcpy(out->last_error, rt->last_error,
                       sizeof(out->last_error));
        }
    }
}

/* Periodic working-set trim for treo instances (called from list). */
static void maybe_trim_all(void)
{
    uint64_t now = nx_time_ms();
    if (g_last_trim_ms != 0 && now - g_last_trim_ms < 60000)
        return;
    g_last_trim_ms = now;

    /* Whole scan under g_lock: the store/runtime reads below would
     * otherwise race a concurrent create/delete from another thread
     * (GUI timer + button).  nx_proc_trim_memory is non-blocking (it
     * opens its own temporary handle on Windows; no-op on Linux). */
    LOCK();
    for (int i = 0; i < NEXUS_MAX_INSTANCES; i++) {
        NxRuntime *rt = &g_runtime[i];
        if (rt->id == 0 || rt->pid == 0)
            continue;
        NxStoredInstance *st = nx_store_find(&g_store, rt->id);
        if (st && (st->config.treo_mode || st->config.low_priority)) {
            NxProcess h;
            memset(&h, 0, sizeof(h));
            h.pid = rt->pid;
            nx_proc_trim_memory(&h); /* opens its own handle if needed */
        }
    }
    UNLOCK();
}

/* Recursive directory delete (guarded: only under data/instances). */
static int delete_tree(const char *path)
{
#ifdef _WIN32
    char pat[NEXUS_MAX_PATH];
    nx_snfmt(pat, sizeof(pat), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 ||
                strcmp(fd.cFileName, "..") == 0)
                continue;
            char child[NEXUS_MAX_PATH];
            nx_path_join(child, sizeof(child), path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                delete_tree(child);
            else
                nx_delete_file(child);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    wchar_t w[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(path, w, NEXUS_MAX_PATH) < 0) return -1;
    return RemoveDirectoryW(w) ? 0 : -1;
#else
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
                continue;
            char child[NEXUS_MAX_PATH];
            nx_path_join(child, sizeof(child), path, e->d_name);
            struct stat sb;
            if (stat(child, &sb) == 0 && S_ISDIR(sb.st_mode))
                delete_tree(child);
            else
                nx_delete_file(child);
        }
        closedir(d);
    }
    return remove(path) == 0 ? 0 : -1;
#endif
}

static bool path_is_absolute(const char *p)
{
    if (!p || !p[0]) return false;
#ifdef _WIN32
    if (p[0] == '\\' || p[0] == '/') return true;
    if (p[1] == ':' && p[2] != '\0') return true;
    return false;
#else
    return p[0] == '/';
#endif
}

/* ------------------------------------------------------------------ */
/* Watchdog bridge                                                     */
/* ------------------------------------------------------------------ */

static int wd_get_info(int id, NexusInstanceInfo *out)
{
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    NxRuntime *rt = rt_find(id);
    fill_info(st, rt, out);
    UNLOCK();
    return 0;
}

static int wd_restart(int id)
{
    engine_log(NEXUS_LOG_INFO, "watchdog: restarting instance %d", id);
    engine_event_log(id, NEXUS_LOG_WARN, "crash detected - auto restarting");
    return nexus_restart_instance(id);
}

static int wd_keep_alive(int id)
{
    return nexus_keep_alive_now(id);
}

static void wd_log_event(int id, NexusLogLevel lvl, const char *msg)
{
    engine_event_log(id, lvl, msg);
}

static NxWatchdogOps g_wd_ops = {
    wd_get_info, wd_restart, wd_keep_alive, wd_log_event
};

/* ------------------------------------------------------------------ */
/* Config sanitization                                                 */
/* ------------------------------------------------------------------ */

static void sanitize_config(NexusInstanceConfig *c)
{
    if (!c->name[0])
        nx_strlcpy(c->name, "instance", sizeof(c->name));
    if (c->cpu_cores < 1) c->cpu_cores = 1;
    if (c->cpu_cores > 8) c->cpu_cores = 8;
    if (c->ram_mb < 512) c->ram_mb = 512;
    if (c->ram_mb > 8192) c->ram_mb = 8192;
    if (c->storage_gb < 4) c->storage_gb = 4;
    if (c->storage_gb > 128) c->storage_gb = 128;
    if (c->width < 320) c->width = 320;
    if (c->height < 240) c->height = 240;
    if (c->dpi < 120) c->dpi = 120;
    if (c->dpi > 640) c->dpi = 640;
    if (c->keep_alive_interval_sec == 0)
        c->keep_alive_interval_sec = 60;
    if (c->keep_alive_interval_sec < 10) c->keep_alive_interval_sec = 10;
    if (c->keep_alive_interval_sec > 3600) c->keep_alive_interval_sec = 3600;
    if (c->daily_restart_hour < -1) c->daily_restart_hour = -1;
    if (c->daily_restart_hour > 23) c->daily_restart_hour = -1;
    if (c->max_restarts < 0) c->max_restarts = 0;
    if (c->profile < 0 || c->profile > 3) c->profile = NEXUS_PROFILE_BALANCED;

    /* v3: backend must be concrete (store_repair also enforces this, but
     * sanitize covers freshly built configs from the CLI/GUI). Callers
     * hold g_lock, so the store default is read directly (no re-LOCK). */
    if (c->backend != NEXUS_BACKEND_QEMU &&
        c->backend != NEXUS_BACKEND_HYPERV) {
        int def = g_store.default_backend;
        c->backend = (def == NEXUS_BACKEND_QEMU || def == NEXUS_BACKEND_HYPERV)
                       ? def : nexus_backend_default_for_os();
    }
    if (c->backend != NEXUS_BACKEND_HYPERV)
        c->adb_ip[0] = '\0';           /* adb_ip is a Hyper-V-only hint */

    /* Treo mode implies the stability suite. */
    if (c->treo_mode) {
        c->auto_restart = true;
        if (c->max_restarts == 0) c->max_restarts = 10;
    }
    if (!c->android_version[0])
        nx_strlcpy(c->android_version, "9.0", sizeof(c->android_version));
}

static int fail_start(NxRuntime *rt, int id, const char *msg)
{
    LOCK();
    /* The caller's rt pointer may be stale: provisioning/spawn happen
     * unlocked and a concurrent delete can release (and even re-use) the
     * slot meanwhile - validate before writing. */
    if (!rt || rt->id != id)
        rt = rt_find(id);
    if (rt) {
        nx_strlcpy(rt->last_error, msg, sizeof(rt->last_error));
        rt->state = NEXUS_STATE_ERROR;
    }
    UNLOCK();
    if (rt)
        engine_event_log(id, NEXUS_LOG_ERROR, msg);
    engine_log(NEXUS_LOG_ERROR, "start instance %d failed: %s", id, msg);
    if (rt)
        notify_state(id, NEXUS_STATE_ERROR);
    return -1;
}

#ifdef _WIN32
/* v3.4: fail_start + the REAL Hyper-V reason. The Hyper-V backend now
 * keeps the first PowerShell stderr line of the last failed operation
 * (nx_hv_last_error, hyperv_backend.c); appending it turns the useless
 * "Hyper-V VM creation failed - see 'nexus hyperv status'" into an
 * actionable message ("... failed: New-VM : <the actual reason>"). */
static int hv_fail_start(NxRuntime *rt, int id, const char *base)
{
    const char *detail = nx_hv_last_error();
    if (detail && detail[0]) {
        /* one line only, and trimmed to fit rt->last_error (160) */
        char d[NEXUS_MAX_ERR];
        size_t i = 0;
        while (detail[i] && detail[i] != '\n' && detail[i] != '\r' &&
               i < sizeof(d) - 1) {
            d[i] = detail[i];
            i++;
        }
        d[i] = '\0';
        char msg[NEXUS_MAX_ERR + 64];
        nx_snfmt(msg, (int)sizeof(msg), "%s: %s", base, d);
        return fail_start(rt, id, msg);
    }
    return fail_start(rt, id, base);
}
#endif /* _WIN32 */

/* ------------------------------------------------------------------ */
/* Backend selection + Hyper-V helpers (v3)                            */
/* ------------------------------------------------------------------ */

int nexus_backend_default_for_os(void)
{
#ifdef _WIN32
    return NEXUS_BACKEND_HYPERV;
#else
    return NEXUS_BACKEND_QEMU;
#endif
}

const char *nexus_backend_name(int backend)
{
    switch (backend) {
        case NEXUS_BACKEND_QEMU:   return "qemu";
        case NEXUS_BACKEND_HYPERV: return "hyperv";
        default:                   return "auto";
    }
}

int nexus_get_default_backend(void)
{
    LOCK();
    int db = g_store.default_backend;
    UNLOCK();
    if (db == NEXUS_BACKEND_QEMU || db == NEXUS_BACKEND_HYPERV)
        return db;
    return nexus_backend_default_for_os();
}

int nexus_set_default_backend(int backend)
{
    if (!g_initialized) return -1;
    if (backend != NEXUS_BACKEND_AUTO &&
        backend != NEXUS_BACKEND_QEMU &&
        backend != NEXUS_BACKEND_HYPERV)
        return -1;
#ifdef _WIN32
    if (backend == NEXUS_BACKEND_HYPERV) {
        NxHvEnv env;
        (void)nx_hv_env_probe(&env);        /* warm the cache for doctor */
    }
#endif
    LOCK();
    g_store.default_backend = backend;
    nx_store_save(&g_store);
    UNLOCK();
    engine_log(NEXUS_LOG_INFO, "default backend set: %s",
               nexus_backend_name(backend));
    return 0;
}

/* Hyper-V instance paths (vhdx instead of qcow2). */
typedef struct {
    char instance_dir[NEXUS_MAX_PATH];
    char disk_path[NEXUS_MAX_PATH];       /* .../disk.vhdx             */
} NxHvPaths;

static void hv_paths(int id, NxHvPaths *p)
{
    char ids[16];
    nx_snfmt(ids, sizeof(ids), "%d", id);
    nx_path_join3(p->instance_dir, NEXUS_MAX_PATH,
                  nx_util_data_dir_raw(), "instances", ids);
    nx_path_join(p->disk_path, NEXUS_MAX_PATH, p->instance_dir, "disk.vhdx");
}

/* VM name for a (possibly stored) instance. */
static void hv_vm_name_of(const NxStoredInstance *st, char *out, int len)
{
    nx_hv_vm_name(out, len, st->id, st->config.name);
}

/* Resolve + connect the ADB endpoint for a RUNNING Hyper-V instance.
 * Order: manual --adb-ip, MAC->IP discovery, last known guest_ip.
 * 0 ok (serial_out filled, guest_ip persisted). */
static int hv_connect_adb(int id, char *serial_out, int serial_len)
{
    if (serial_out && serial_len > 0) serial_out[0] = '\0';

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt || !st->config.enable_adb ||
        (rt->pid == 0 && rt->state != NEXUS_STATE_RUNNING)) {
        /* Same liveness rule as keep-alive/macros/adb-rescan: a Hyper-V
         * instance may be RUNNING with pid 0 (vmwp not resolved) - its
         * guest is reachable on the NAT subnet all the same. */
        UNLOCK();
        return -1;
    }
    char manual[64], last_ip[64];
    nx_strlcpy(manual, st->config.adb_ip, sizeof(manual));
    nx_strlcpy(last_ip, st->guest_ip, sizeof(last_ip));
    UNLOCK();

    const char *host = NULL;
    char found_ip[64] = "";

    if (manual[0]) {
        host = manual;
    } else {
        char mac[18];
        nx_hv_mac_for(id, mac);
        char sw[64] = "", veth[80] = "";
        if (nx_hv_ensure_switch(sw, (int)sizeof(sw), veth, (int)sizeof(veth))
                == NX_HV_OK) {
            if (nx_hv_guest_ip(mac, veth, 5555, found_ip,
                               (int)sizeof(found_ip)) == NX_HV_OK)
                host = found_ip;
        }
        if (!host && last_ip[0])
            host = last_ip;               /* VM booted before: reuse */
    }
    if (!host)
        return -1;

    char serial[64];
    if (nx_adb_connect_host(host, 5555, serial, sizeof(serial)) != 0)
        return -1;

    /* persist the discovered guest ip (manual override stays untouched) */
    if (found_ip[0]) {
        LOCK();
        NxStoredInstance *st2 = nx_store_find(&g_store, id);
        if (st2 && strcmp(st2->guest_ip, found_ip) != 0) {
            nx_strlcpy(st2->guest_ip, found_ip, sizeof(st2->guest_ip));
            nx_store_save(&g_store);
        }
        UNLOCK();
    }

    if (serial_out && serial_len > 0)
        nx_strlcpy(serial_out, serial, (size_t)serial_len);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_init(void)
{
    if (g_initialized)
        return 0;

    LOCK_INIT();
    LOCK();
    memset(g_runtime, 0, sizeof(g_runtime));
    UNLOCK();

    if (nx_util_init_data_dir() != 0) {
        engine_log(NEXUS_LOG_ERROR, "cannot create data directory");
        return -1;
    }

    /* Single-manager lock (soft: warn, do not fail). */
    if (nx_store_lock_acquire() != 0)
        engine_log(NEXUS_LOG_WARN,
                   "another Nexus manager appears to be running - "
                   "concurrent writes to instances.json are unsafe");

    nx_store_load(&g_store);
    nx_adb_init();

    /* Adopt instances whose QEMU survived a manager restart. */
    for (int i = 0; i < g_store.count; i++) {
        NxStoredInstance *st = &g_store.items[i];
        NxRuntime *rt = rt_alloc(st->id);
        if (!rt) break;
        rt->restart_count = st->restart_count;

        if (st->config.backend == NEXUS_BACKEND_HYPERV) {
            /* Hyper-V VMs are owned by the hv service, not by us: adopt
             * any that are still Running/Paused and re-resolve vmwp.exe
             * so the watchdog keeps its crash handle. */
#ifdef _WIN32
            char vmn[80];
            hv_vm_name_of(st, vmn, (int)sizeof(vmn));
            NxHvVmInfo info;
            if (nx_hv_vm_info(vmn, &info, 0) == NX_HV_OK &&
                (info.state == NX_HV_STATE_RUNNING ||
                 info.state == NX_HV_STATE_PAUSED)) {
                uint64_t vmwp = 0;
                if (nx_hv_vmwp_pid(vmn, &vmwp) != NX_HV_OK)
                    vmwp = 0;
                rt->pid = vmwp;
                rt->state = NEXUS_STATE_RUNNING;
                rt->started_at = time(NULL); /* best effort */
                if (!st->vm_guid[0] && info.guid[0]) {
                    nx_strlcpy(st->vm_guid, info.guid, sizeof(st->vm_guid));
                    nx_store_save(&g_store);
                }
                nx_watchdog_notify_started(st->id, vmwp);
                char amsg[96];
                nx_snfmt(amsg, sizeof(amsg),
                         "adopted running Hyper-V VM (vmwp pid %llu)",
                         (unsigned long long)vmwp);
                engine_event_log(st->id, NEXUS_LOG_INFO, amsg);
            }
#endif
            continue;
        }

        uint64_t pid = read_pidfile(st->id);
        if (pid > 0) {
            NxProcess probe;
            memset(&probe, 0, sizeof(probe));
            if (nx_proc_attach(pid, &probe) == 0) {
                bool adopted = false;
                bool was_paused = false;
                NxQmp q;
                if (nx_qmp_connect(st->qmp_port, 1500, &q) == 0) {
                    char status[32] = {0};
                    if (nx_qmp_query_status(&q, status, sizeof(status)) == 0 &&
                        (strcmp(status, "running") == 0 ||
                         strcmp(status, "paused") == 0)) {
                        adopted = true;
                        /* v3.2: keep the paused state honest across manager
                         * restarts, so 'nexus pause' + fresh CLI + 'nexus
                         * resume' round-trips correctly. */
                        was_paused = (strcmp(status, "paused") == 0);
                    }
                    nx_qmp_close(&q);
                }
                if (adopted) {
                    rt->pid = pid;
                    rt->state = was_paused ? NEXUS_STATE_PAUSED
                                           : NEXUS_STATE_RUNNING;
                    rt->started_at = time(NULL); /* best effort */
                    nx_watchdog_notify_started(st->id, pid);
                    engine_event_log(st->id, NEXUS_LOG_INFO,
                                     "adopted running QEMU process");
                } else {
                    nx_proc_close(&probe);
                }
            }
        }
    }

    nx_watchdog_start(&g_wd_ops);
    g_initialized = true;
    engine_log(NEXUS_LOG_INFO, "Nexus engine v%s ready (%d instances)",
               NEXUS_VERSION_STRING, g_store.count);
    return 0;
}

NEXUS_API void nexus_shutdown(void)
{
    if (!g_initialized)
        return;

    nx_watchdog_stop();

    /* v3.1: close the persistent fast-shell adb child (if any) BEFORE
     * the runtime teardown - it is a host-side child of this process,
     * not an engine-owned VM, and must never outlive the manager. */
    nx_fsh_close_all();

    LOCK();
    /*
     * Detach from QEMU children: closing the handles (with the job
     * kill-on-close limit defused by nx_proc_close) leaves instances
     * running so a treo farm survives manager exit AND crash. They are
     * re-adopted on the next nexus_init().
     */
    for (int i = 0; i < NEXUS_MAX_INSTANCES; i++) {
        if (g_runtime[i].id != 0) {
            if (g_runtime[i].proc_handle_live)
                nx_proc_close(&g_runtime[i].proc);
            if (g_runtime[i].sample_live)
                nx_proc_close(&g_runtime[i].sample_proc); /* attach handle:
                                            closing never kills */
            g_runtime[i].id = 0;
        }
    }
    g_initialized = false;
    UNLOCK();

    nx_store_lock_release();
    engine_log(NEXUS_LOG_INFO, "Nexus engine shut down (instances detached)");
}

NEXUS_API const char *nexus_get_version(void)
{
    return NEXUS_VERSION_STRING;
}

NEXUS_API const char *nexus_get_data_dir(void)
{
    return nx_util_data_dir_raw();
}

/* ------------------------------------------------------------------ */
/* Instance management                                                 */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_create_instance(const NexusInstanceConfig *cfg)
{
    if (!g_initialized || !cfg) return -1;
    if (nx_name_valid(cfg->name) != 0) {
        engine_log(NEXUS_LOG_ERROR, "invalid instance name '%s' "
                   "(allowed: letters, digits, space, . _ -)", cfg->name);
        return -1;
    }
    LOCK();
    if (g_store.count >= NEXUS_MAX_INSTANCES) {
        UNLOCK();
        engine_log(NEXUS_LOG_ERROR, "instance limit reached (%d)",
                   NEXUS_MAX_INSTANCES);
        return -1;
    }
    /* id space guard (load already repairs next_id, this covers a store
     * mutated behind our back / id exhaustion through create). */
    if (g_store.next_id < 1 || g_store.next_id > INT_MAX - NEXUS_MAX_INSTANCES) {
        UNLOCK();
        engine_log(NEXUS_LOG_ERROR, "instance id space exhausted");
        return -1;
    }

    int adb, vnc, qmp;
    if (nx_store_alloc_ports(&g_store, &adb, &vnc, &qmp) != 0) {
        UNLOCK();
        engine_log(NEXUS_LOG_ERROR, "no free ports");
        return -1;
    }

    NxStoredInstance *st = &g_store.items[g_store.count];
    memset(st, 0, sizeof(*st));
    st->id = g_store.next_id++;
    st->config = *cfg;
    sanitize_config(&st->config);
    /* v3.1: turbo input defaults ON for NEW instances (CHANGELOG contract).
     * It is a pure fast path with automatic fallback, so ON can never
     * break input; "nexus turbo <id> off" turns it off explicitly. */
    st->config.input_turbo = true;
    st->adb_port = adb;
    st->vnc_port = vnc;
    st->qmp_port = qmp;
    st->install_pending = false;
    g_store.count++;

    if (nx_store_save(&g_store) != 0)
        engine_log(NEXUS_LOG_WARN, "failed to persist instances.json");
    int id = st->id;
    char name[NEXUS_MAX_NAME];
    int backend = st->config.backend;
    nx_strlcpy(name, st->config.name, sizeof(name));
    UNLOCK();

    char msg[256];
    nx_snfmt(msg, sizeof(msg),
             "created '%s' (backend %s, adb %d, vnc %d, qmp %d)",
             name, nexus_backend_name(backend), adb, vnc, qmp);
    engine_event_log(id, NEXUS_LOG_INFO, msg);
    engine_log(NEXUS_LOG_INFO, "created instance %d '%s'", id, name);
    notify_state(id, NEXUS_STATE_STOPPED);
    return id;
}

NEXUS_API int nexus_delete_instance(int id)
{
    if (!g_initialized) return -1;

    LOCK();
    bool exists = nx_store_find(&g_store, id) != NULL;
    bool is_hv = false;
    char cfg_name[NEXUS_MAX_NAME];
    NxStoredInstance *st0 = nx_store_find(&g_store, id);
    if (st0) {
        is_hv = st0->config.backend == NEXUS_BACKEND_HYPERV;
        nx_strlcpy(cfg_name, st0->config.name, sizeof(cfg_name));
    }
    UNLOCK();
    if (!exists) return -1;

    /* Stop if running (graceful). */
    stop_instance_internal(id, false);

    /* Hyper-V: remove the VM registration (the VHDX dies with the
     * instance directory below). */
    if (is_hv) {
#ifdef _WIN32
        char vmn[80];
        nx_hv_vm_name(vmn, (int)sizeof(vmn), id, cfg_name);
        (void)nx_hv_vm_delete(vmn, true);
#endif
    }

    /* Safety: only delete directories under <data>/instances. */
    char base[NEXUS_MAX_PATH], ids[16], target[NEXUS_MAX_PATH];
    nx_snfmt(ids, sizeof(ids), "%d", id);
    nx_path_join3(base, sizeof(base), nx_util_data_dir_raw(), "instances", ids);
    nx_strlcpy(target, base, sizeof(target));

    char inst_root[NEXUS_MAX_PATH];
    nx_path_join(inst_root, sizeof(inst_root), nx_util_data_dir_raw(),
                 "instances");

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (st) {
        int idx = (int)(st - g_store.items);
        for (int i = idx; i < g_store.count - 1; i++)
            g_store.items[i] = g_store.items[i + 1];
        g_store.count--;
        nx_store_save(&g_store);
    }
    NxRuntime *rt = rt_find(id);
    uint64_t zombie_pid = 0;
    if (rt) {
        /* A watchdog auto-restart can (re)spawn QEMU while we were in the
         * unlocked stop window above.  rt_release only closes handles
         * (job kill defused), so capture the pid and terminate the orphan
         * after unlocking - otherwise a deleted instance leaves a zombie
         * QEMU running on a deleted disk. */
        zombie_pid = rt->pid;
        rt_release(rt);
    }
    UNLOCK();

    if (zombie_pid != 0) {
        NxProcess h;
        memset(&h, 0, sizeof(h));
        if (nx_proc_attach(zombie_pid, &h) == 0) {
            nx_proc_terminate(&h, 3000);
            nx_proc_close(&h);
        }
    }

    if (strncmp(target, inst_root, strlen(inst_root)) == 0)
        delete_tree(target);

    engine_log(NEXUS_LOG_INFO, "deleted instance %d", id);
    return 0;
}

/* Hyper-V start sequence: mirrors the QEMU flow (snapshot under lock,
 * all slow Hyper-V/PowerShell work unlocked, re-find runtime after). */
static int start_hyperv(int id, NxRuntime *rt)
{
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    NexusInstanceConfig cfg = st->config;
    bool install_boot = st->install_pending;
    char iso_rel[NEXUS_MAX_PATH];
    nx_strlcpy(iso_rel, g_store.default_iso, sizeof(iso_rel));
    UNLOCK();

#ifndef _WIN32
    (void)rt;
    (void)cfg;
    (void)install_boot;
    return fail_start(rt, id,
        "Hyper-V backend requires Windows. Create with --backend qemu "
        "on this platform.");
#else
    NxHvEnv env;
    int erc = nx_hv_env_probe(&env);
    if (erc == NX_HV_ERR_UNSUPPORTED)
        return fail_start(rt, id,
            "powershell.exe not found - Hyper-V backend unavailable "
            "(use --backend qemu)");
    if (!env.module_present)
        return fail_start(rt, id,
            "Hyper-V module missing - run 'nexus hyperv enable' and reboot "
            "(or use --backend qemu)");
    if (!env.hypervisor_present)
        return fail_start(rt, id,
            "Hyper-V hypervisor not running - enable virtualization in "
            "BIOS and run 'nexus hyperv enable' (or use --backend qemu)");
    if (!env.is_admin)
        return fail_start(rt, id,
            "Hyper-V requires Administrator - relaunch elevated "
            "(or use --backend qemu)");
    /* v3.4: vmms down = EVERY Get-VM/New-VM call fails while module,
     * hypervisor and admin all look fine - the exact combination that
     * produced the old, useless "VM creation failed" dialog. */
    if (!env.vmms_running)
        return fail_start(rt, id,
            "Hyper-V VM Management service (vmms) is stopped - "
            "admin cmd: net start vmms");

    char sw[64] = "", veth[80] = "";
    if (nx_hv_ensure_switch(sw, (int)sizeof(sw), veth, (int)sizeof(veth))
            != NX_HV_OK) {
        engine_event_log(id, NEXUS_LOG_WARN,
            "no usable virtual switch - VM starts without network/ADB");
    }

    NxHvPaths hp;
    hv_paths(id, &hp);
    nx_mkdir_p(hp.instance_dir);
    if (!nx_file_exists(hp.disk_path)) {
        int prc = nx_hv_provision_disk(hp.disk_path, cfg.storage_gb);
        if (prc != NX_HV_OK)
            return hv_fail_start(rt, id,
                "VHDX provisioning failed (New-VHD) - check free disk space");
    }

    char vmn[80];
    nx_hv_vm_name(vmn, (int)sizeof(vmn), id, cfg.name);
    char mac[18];
    nx_hv_mac_for(id, mac);

    int ex = nx_hv_vm_exists(vmn);
    if (ex < 0)
        engine_event_log(id, NEXUS_LOG_WARN,
                         "could not query VM existence - assuming present");
    if (ex == 0) {
        char guid[48] = "";
        int crc = nx_hv_vm_create(vmn, hp.disk_path,
                                  sw[0] ? sw : NULL,
                                  cfg.cpu_cores, cfg.ram_mb,
                                  cfg.width, cfg.height, cfg.profile,
                                  guid, (int)sizeof(guid));
        if (crc != NX_HV_OK)
            return hv_fail_start(rt, id, "Hyper-V VM creation failed");
        (void)nx_hv_set_static_mac(vmn, mac);   /* best effort */
        if (guid[0]) {
            LOCK();
            NxStoredInstance *stg = nx_store_find(&g_store, id);
            if (stg) {
                nx_strlcpy(stg->vm_guid, guid, sizeof(stg->vm_guid));
                nx_store_save(&g_store);
            }
            UNLOCK();
        }
        char msg[256];
        nx_snfmt(msg, sizeof(msg),
                 "Hyper-V VM created (Gen1, %dMB fixed, MAC %s, profile %d)",
                 cfg.ram_mb, mac, (int)cfg.profile);
        engine_event_log(id, NEXUS_LOG_INFO, msg);
    } else {
        /* re-pin tuning (cheap; ignored when the VM is running) */
        (void)nx_hv_vm_tune(vmn, cfg.cpu_cores, cfg.ram_mb,
                            cfg.width, cfg.height, cfg.profile);
        (void)nx_hv_set_static_mac(vmn, mac);
    }

    /* install ISO: attach when armed, eject otherwise (Gen1 boot order
     * is CD-first, so a detached DVD boots the installed disk). */
    char iso_path[NEXUS_MAX_PATH] = "";
    if (install_boot) {
        if (!iso_rel[0])
            return fail_start(rt, id,
                "install pending but no ISO imported. Run: "
                "nexus image import <android-x86.iso>");
        if (path_is_absolute(iso_rel))
            nx_strlcpy(iso_path, iso_rel, sizeof(iso_path));
        else
            nx_path_join(iso_path, sizeof(iso_path),
                         nx_util_data_dir_raw(), iso_rel);
        if (nx_hv_attach_iso(vmn, iso_path) != NX_HV_OK)
            return hv_fail_start(rt, id,
                "failed to attach install ISO to the DVD drive");
    } else {
        int drc = nx_hv_detach_iso(vmn);
        if (drc != NX_HV_OK && drc != NX_HV_ERR_NOTFOUND &&
                drc != NX_HV_ERR_UNSUPPORTED)
            engine_event_log(id, NEXUS_LOG_WARN,
                             "ISO eject failed (continuing)");
    }

    uint64_t vmwp = 0;
    int src = nx_hv_vm_start(vmn, &vmwp);
    if (src != NX_HV_OK)
        return hv_fail_start(rt, id, "Hyper-V Start-VM failed");

    LOCK();
    NxRuntime *rt2 = rt_find(id);
    if (!rt2) {
        UNLOCK();
        /* instance deleted during start: turn the orphan VM off */
        (void)nx_hv_vm_force_off(vmn);
        engine_log(NEXUS_LOG_ERROR,
                   "start instance %d aborted: instance deleted during start",
                   id);
        return -1;
    }
    rt2->pid = vmwp;                  /* 0 = degraded crash supervision */
    rt2->started_at = time(NULL);
    rt2->adb_ready = false;
    rt2->adb_serial[0] = '\0';
    rt2->last_error[0] = '\0';
    rt2->state = NEXUS_STATE_RUNNING;
    UNLOCK();
    write_pidfile(id, vmwp);
    notify_state(id, NEXUS_STATE_RUNNING);

    /* v3.2 Game Boost on Hyper-V: raise the vmwp priority when the
     * worker pid was resolved. */
    if (cfg.game_boost && vmwp != 0) {
        NxProcess h;
        memset(&h, 0, sizeof(h));
        if (nx_proc_attach(vmwp, &h) == 0) {
            (void)nx_proc_set_priority_high(&h, true);
            nx_proc_close(&h);
        }
    }

    if (vmwp == 0)
        engine_event_log(id, NEXUS_LOG_WARN,
            "vmwp pid not resolved - crash auto-restart degraded until "
            "the next restart");

    if (cfg.enable_adb) {
        char serial[64];
        if (hv_connect_adb(id, serial, (int)sizeof(serial)) == 0) {
            LOCK();
            NxRuntime *rt3 = rt_find(id);
            if (rt3) {
                nx_strlcpy(rt3->adb_serial, serial,
                           sizeof(rt3->adb_serial));
                rt3->adb_ready = true;
            }
            UNLOCK();
            /* v3.1: warm the fast input path right after ADB is up. */
            maybe_turbo_probe(id);
        } else {
            engine_event_log(id, NEXUS_LOG_WARN,
                "ADB endpoint not found yet - after Android boots run: "
                "nexus adb-rescan <id>");
        }
    }

    if (install_boot) {
        LOCK();
        NxStoredInstance *st2 = nx_store_find(&g_store, id);
        if (st2) {
            st2->install_pending = false;
            nx_store_save(&g_store);
        }
        UNLOCK();
        engine_event_log(id, NEXUS_LOG_INFO,
            "install boot started from ISO - after the Android installer "
            "finishes run: nexus restart <id> (ISO auto-ejects)");
    }

    LOCK();
    NxRuntime *rt4 = rt_find(id);
    uint64_t started_pid = rt4 ? rt4->pid : 0;
    bool rt_live = (rt4 != NULL);
    UNLOCK();
    /* Register the watchdog entry even when vmwp stayed unresolved
     * (pid 0): keep-alive and the daily restart do not need the pid,
     * only crash detection is degraded - the adoption path in
     * nexus_init() registers pid-0 runs the same way. */
    if (rt_live)
        nx_watchdog_notify_started(id, started_pid);
    engine_event_log(id, NEXUS_LOG_INFO, "instance started (Hyper-V)");
    return 0;
#endif /* _WIN32 */
}

NEXUS_API int nexus_start_instance(int id)
{
    if (!g_initialized) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }

    NxRuntime *rt = rt_find(id);
    if (!rt) {
        rt = rt_alloc(id);
        if (!rt) { UNLOCK(); return -1; }
    }
    /* Already running / stopping?  pid > 0 covers QEMU and Hyper-V with
     * a resolved vmwp pid.  A Hyper-V instance whose vmwp.exe pid could
     * not be resolved runs with pid == 0, so also honor the recorded
     * live state: re-running Start-VM on a live VM would fail and mark
     * a RUNNING instance ERROR.  (QEMU never holds these states with
     * pid == 0 - stop clears pid and state atomically under g_lock.) */
    if (rt->pid > 0 ||
        rt->state == NEXUS_STATE_RUNNING ||
        rt->state == NEXUS_STATE_PAUSED ||
        rt->state == NEXUS_STATE_STOPPING) { UNLOCK(); return 0; }
    if (rt->state == NEXUS_STATE_STARTING) {
        /* Another thread is mid-start for this instance (pid is published
         * only after spawn): a second concurrent spawn would leak a QEMU
         * whose handle is overwritten and never closed. */
        nx_strlcpy(rt->last_error, "start already in progress",
                   sizeof(rt->last_error));
        UNLOCK();
        engine_log(NEXUS_LOG_WARN,
                   "instance %d: start already in progress", id);
        return -1;
    }

    NexusInstanceConfig cfg = st->config;
    int adb_port = st->adb_port, vnc_port = st->vnc_port,
        qmp_port = st->qmp_port;
    bool install_boot = st->install_pending;
    char iso_rel[NEXUS_MAX_PATH];
    nx_strlcpy(iso_rel, g_store.default_iso, sizeof(iso_rel));
    rt->state = NEXUS_STATE_STARTING;
    UNLOCK();
    notify_state(id, NEXUS_STATE_STARTING);

    if (cfg.backend == NEXUS_BACKEND_HYPERV)
        return start_hyperv(id, rt);

    NxLaunchPaths paths;
    if (nx_launch_paths(id, &paths) != 0)
        return fail_start(rt, id, "cannot resolve instance paths");

    if (nx_launch_provision(&paths, &cfg) != 0)
        return fail_start(rt, id,
            "disk provisioning failed - QEMU/qemu-img missing. "
            "Install QEMU or set NEXUS_TOOLS_DIR.");

    char iso_path[NEXUS_MAX_PATH] = "";
    if (install_boot) {
        if (!iso_rel[0])
            return fail_start(rt, id,
                "install pending but no ISO imported. Run: "
                "nexus image import <android-x86.iso>");
        if (path_is_absolute(iso_rel))
            nx_strlcpy(iso_path, iso_rel, sizeof(iso_path));
        else
            nx_path_join(iso_path, sizeof(iso_path),
                         nx_util_data_dir_raw(), iso_rel);
    }

    char mac[8] = {0};
    char **argv = nx_launch_build_argv(&paths, &cfg, adb_port, vnc_port,
                                       qmp_port, install_boot,
                                       install_boot ? iso_path : "", mac);
    if (!argv)
        return fail_start(rt, id, "failed to build QEMU command line");

    int flags = NX_SPAWN_DETACHED;
    if (cfg.low_priority || cfg.profile == NEXUS_PROFILE_ECO)
        flags |= NX_SPAWN_LOW_PRIORITY;

    NxProcess proc;
    memset(&proc, 0, sizeof(proc));
    const char *exe = paths.qemu_exe[0] ? paths.qemu_exe
                                        : "qemu-system-x86_64";
    int rc = nx_proc_spawn(exe, argv, flags, &proc);
    nx_launch_free_argv(argv);
    if (rc != 0)
        return fail_start(rt, id,
            "QEMU not found or failed to start. Install QEMU and make sure "
            "qemu-system-x86_64 is reachable (PATH or NEXUS_TOOLS_DIR).");

    /* v3.2 Game Boost: raise the VM process priority right after spawn
     * (boost wins over low_priority - the user asked for speed). */
    if (cfg.game_boost)
        (void)nx_proc_set_priority_high(&proc, true);

    LOCK();
    /* Re-find: provisioning above runs unlocked for seconds and a
     * concurrent delete can release (and re-use) the runtime slot - the
     * rt captured earlier must not be trusted. */
    rt = rt_find(id);
    if (!rt) {
        UNLOCK();
        /* Instance deleted during start: kill the QEMU we just spawned
         * (its store entry and disk are gone) instead of orphaning it. */
        NxProcess h;
        memset(&h, 0, sizeof(h));
        if (nx_proc_attach(proc.pid, &h) == 0) {
            nx_proc_terminate(&h, 3000);
            nx_proc_close(&h);
        }
        engine_log(NEXUS_LOG_ERROR,
                   "start instance %d aborted: instance deleted during start",
                   id);
        return -1;
    }
    rt->proc = proc;
    rt->proc_handle_live = true;
    rt->pid = proc.pid;
    rt->started_at = time(NULL);
    rt->adb_ready = false;
    rt->adb_serial[0] = '\0';
    rt->last_error[0] = '\0';
    UNLOCK();
    write_pidfile(id, proc.pid);

    /* Wait for QMP to answer (VM still booting is fine). */
    bool qmp_up = false;
    for (int i = 0; i < 30 && !qmp_up; i++) {
        NxQmp q;
        if (nx_qmp_connect(qmp_port, 500, &q) == 0) {
            nx_qmp_close(&q);
            qmp_up = true;
            break;
        }
        LOCK();
        rt = rt_find(id);
        bool alive = rt != NULL && rt->proc_handle_live &&
                     nx_proc_alive(&rt->proc) == 1;
        UNLOCK();
        if (!rt) {
            /* Deleted mid-start: terminate the orphan QEMU by pid. */
            NxProcess h;
            memset(&h, 0, sizeof(h));
            if (nx_proc_attach(proc.pid, &h) == 0) {
                nx_proc_terminate(&h, 3000);
                nx_proc_close(&h);
            }
            engine_log(NEXUS_LOG_ERROR,
                       "start instance %d aborted: instance deleted during start",
                       id);
            return -1;
        }
        if (!alive) {
            LOCK();
            NxRuntime *rt2 = rt_find(id);
            if (rt2) {
                if (rt2->proc_handle_live) {
                    nx_proc_close(&rt2->proc);
                    rt2->proc_handle_live = false;
                }
                rt2->pid = 0;
                if (rt2->sample_live) {
                    nx_proc_close(&rt2->sample_proc);
                    rt2->sample_live = false;
                }
            }
            UNLOCK();
            return fail_start(NULL, id,
                "QEMU exited during startup - check instances/<id>/logs/"
                "serial.log and run 'nexus doctor'");
        }
#ifdef _WIN32
        Sleep(500);
#else
        usleep(500 * 1000);
#endif
    }

    /*
     * Treo-critical: detach from the child now. nx_proc_close defuses the
     * job kill-on-close limit, so the instance keeps running even if the
     * manager exits or crashes; the next manager run re-adopts it.
     */
    LOCK();
    NxRuntime *rt3 = rt_find(id);
    if (rt3) {
        if (rt3->proc_handle_live) {
            nx_proc_close(&rt3->proc);
            rt3->proc_handle_live = false;
        }
        rt3->state = NEXUS_STATE_RUNNING;
    }
    UNLOCK();
    notify_state(id, NEXUS_STATE_RUNNING);

    if (!qmp_up)
        engine_event_log(id, NEXUS_LOG_WARN,
                         "started but QMP not answering within 15s");

    if (cfg.enable_adb) {
        char serial[32];
        if (nx_adb_connect(adb_port, serial, sizeof(serial)) == 0) {
            LOCK();
            NxRuntime *rt2 = rt_find(id);
            if (rt2) {
                nx_strlcpy(rt2->adb_serial, serial, sizeof(rt2->adb_serial));
                rt2->adb_ready = true;
            }
            UNLOCK();
            /* v3.1: probe the touchscreen right after ADB is up so the
             * fast input path is warm before the first tap. */
            maybe_turbo_probe(id);
        }
    }

    if (install_boot) {
        LOCK();
        NxStoredInstance *st2 = nx_store_find(&g_store, id);
        if (st2) {
            st2->install_pending = false;
            nx_store_save(&g_store);
        }
        UNLOCK();
        engine_event_log(id, NEXUS_LOG_INFO, "install boot started from ISO");
    }

    LOCK();
    NxRuntime *rt4 = rt_find(id);
    uint64_t started_pid = rt4 ? rt4->pid : 0;
    UNLOCK();
    if (started_pid != 0)
        nx_watchdog_notify_started(id, started_pid);
    engine_event_log(id, NEXUS_LOG_INFO, "instance started");
    return 0;
}

static int stop_instance_internal(int id, bool force)
{
    if (!g_initialized) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt) { UNLOCK(); return 0; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    if (!is_hv && rt->pid == 0) { UNLOCK(); return 0; }
    if (is_hv && rt->pid == 0 &&
        rt->state != NEXUS_STATE_RUNNING && rt->state != NEXUS_STATE_PAUSED &&
        rt->state != NEXUS_STATE_STARTING) { UNLOCK(); return 0; }
    char vmn[80] = "";
    if (is_hv)
        hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    rt->state = NEXUS_STATE_STOPPING;
    uint64_t pid = rt->pid;
    int qmp_port = st->qmp_port;
    UNLOCK();
    notify_state(id, NEXUS_STATE_STOPPING);

    if (is_hv) {
#ifdef _WIN32
        int hvrc = force ? nx_hv_vm_force_off(vmn)
                         : nx_hv_vm_stop(vmn, 20);
        if (hvrc != NX_HV_OK && hvrc != NX_HV_ERR_NOTFOUND) {
            char smsg[96];
            nx_snfmt(smsg, sizeof(smsg),
                     "Hyper-V stop returned %d (enforcing)", hvrc);
            engine_event_log(id, NEXUS_LOG_WARN, smsg);
            (void)nx_hv_vm_force_off(vmn);
        }
#endif
    } else {
    /* Graceful: ACPI powerdown via QMP first. */
    if (!force) {
        NxQmp q;
        if (nx_qmp_connect(qmp_port, 1500, &q) == 0) {
            nx_qmp_powerdown(&q);
            nx_qmp_close(&q);
        }
    }

    /* Wait for exit, then enforce. */
    NxProcess h;
    memset(&h, 0, sizeof(h));
    if (pid > 0 && nx_proc_attach(pid, &h) == 0) {
        int grace = force ? 1000 : 8000;
        if (nx_proc_wait(&h, grace) != 1)
            nx_proc_terminate(&h, 3000);
        nx_proc_close(&h);
    }
    }

    LOCK();
    /* Re-find BOTH pointers: the unlocked QMP/wait window above is long
     * enough (up to ~9.5 s) for a concurrent delete to compact
     * g_store.items (st would dangle into another instance) or to release
     * and re-use this runtime slot (rt).  Delete removes st and rt in the
     * same critical section, so they are both valid or both gone. */
    st = nx_store_find(&g_store, id);
    rt = rt_find(id);
    if (st && rt) {
        rt->pid = 0;
        rt->started_at = 0;
        rt->cpu_usage = 0;
        rt->ram_usage_mb = 0;
        rt->adb_ready = false;
        rt->adb_serial[0] = '\0';
        rt->state = NEXUS_STATE_STOPPED;
        if (rt->sample_live) {
            nx_proc_close(&rt->sample_proc);
            rt->sample_live = false;
        }
        st->restart_count = rt->restart_count;
        nx_store_save(&g_store);
    }
    UNLOCK();

    nx_watchdog_notify_stopped(id);
    notify_state(id, NEXUS_STATE_STOPPED);
    engine_event_log(id, NEXUS_LOG_INFO,
                     force ? "force stopped" : "stopped");
    return 0;
}

NEXUS_API int nexus_stop_instance(int id)
{
    return stop_instance_internal(id, false);
}

NEXUS_API int nexus_force_stop_instance(int id)
{
    return stop_instance_internal(id, true);
}

NEXUS_API int nexus_pause_instance(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    char vmn[80];
    if (is_hv) hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    int port = st->qmp_port;
    bool live = rt->state == NEXUS_STATE_RUNNING || rt->pid > 0;
    UNLOCK();
    if (!live) return -1;

    if (is_hv) {
#ifdef _WIN32
        if (nx_hv_vm_pause(vmn) != NX_HV_OK)
            return -1;
        LOCK();
        NxRuntime *rt2 = rt_find(id);
        if (rt2) rt2->state = NEXUS_STATE_PAUSED;
        UNLOCK();
        notify_state(id, NEXUS_STATE_PAUSED);
        engine_event_log(id, NEXUS_LOG_INFO, "paused (Suspend-VM)");
        return 0;
#else
        return -1;
#endif
    }

    NxQmp q;
    if (nx_qmp_connect(port, 1500, &q) != 0)
        return -1;
    int rc = nx_qmp_stop(&q);
    nx_qmp_close(&q);
    if (rc == 0) {
        LOCK();
        NxRuntime *rt2 = rt_find(id);
        if (rt2 && rt2->pid > 0)
            rt2->state = NEXUS_STATE_PAUSED;
        UNLOCK();
        notify_state(id, NEXUS_STATE_PAUSED);
        engine_event_log(id, NEXUS_LOG_INFO, "paused (QMP stop)");
    }
    return rc;
}

NEXUS_API int nexus_resume_instance(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    char vmn[80];
    if (is_hv) hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    int port = st->qmp_port;
    bool paused = rt->state == NEXUS_STATE_PAUSED;
    /* v3.2: resume is also accepted for a VM the runtime thinks is
     * RUNNING - QMP 'cont' is idempotent and a fresh manager process
     * may have adopted the paused VM before the state was refined. */
    bool live = paused || rt->pid > 0;
    UNLOCK();
    if (!live) return -1;

    if (is_hv) {
#ifdef _WIN32
        if (nx_hv_vm_resume(vmn) != NX_HV_OK)
            return -1;
        LOCK();
        NxRuntime *rt2 = rt_find(id);
        if (rt2) rt2->state = NEXUS_STATE_RUNNING;
        UNLOCK();
        notify_state(id, NEXUS_STATE_RUNNING);
        engine_event_log(id, NEXUS_LOG_INFO, "resumed (Resume-VM)");
        return 0;
#else
        return -1;
#endif
    }

    NxQmp q;
    if (nx_qmp_connect(port, 1500, &q) != 0)
        return -1;
    int rc = nx_qmp_cont(&q);
    nx_qmp_close(&q);
    if (rc == 0) {
        LOCK();
        NxRuntime *rt2 = rt_find(id);
        if (rt2 && rt2->pid > 0)
            rt2->state = NEXUS_STATE_RUNNING;
        UNLOCK();
        notify_state(id, NEXUS_STATE_RUNNING);
        engine_event_log(id, NEXUS_LOG_INFO, "resumed (QMP cont)");
    }
    return rc;
}

NEXUS_API int nexus_restart_instance(int id)
{
    if (!g_initialized) return -1;

    LOCK();
    NxRuntime *rt = rt_find(id);
    NxStoredInstance *st = nx_store_find(&g_store, id);
    bool was_running;
    if (st && st->config.backend == NEXUS_BACKEND_HYPERV) {
        /* Hyper-V may run with pid 0 (vmwp unresolved): a live VM is
         * recognized by its state, mirroring the guard in
         * stop_instance_internal.  Without this, restart would skip the
         * stop and re-run Start-VM on the live VM (which fails and
         * corrupts the state to ERROR). */
        was_running = rt && (rt->pid > 0 ||
                             rt->state == NEXUS_STATE_RUNNING ||
                             rt->state == NEXUS_STATE_PAUSED);
    } else {
        was_running = rt && rt->pid > 0;
    }
    if (rt) rt->restart_count++;
    UNLOCK();

    if (was_running)
        stop_instance_internal(id, false);

#ifdef _WIN32
    Sleep(700);
#else
    usleep(700 * 1000);
#endif
    int rc = nexus_start_instance(id);
    if (rc == 0) {
        LOCK();
        NxStoredInstance *st = nx_store_find(&g_store, id);
        NxRuntime *rt2 = rt_find(id);
        if (st && rt2) {
            st->restart_count = rt2->restart_count;
            nx_store_save(&g_store);
        }
        UNLOCK();
    }
    return rc;
}

NEXUS_API int nexus_clone_instance(int src_id, const char *new_name)
{
    if (!g_initialized || !new_name) return -1;
    if (nx_name_valid(new_name) != 0) return -1;

    LOCK();
    NxStoredInstance *src = nx_store_find(&g_store, src_id);
    if (!src) { UNLOCK(); return -1; }
    NexusInstanceConfig cfg = src->config;
    nx_strlcpy(cfg.name, new_name, sizeof(cfg.name));
    UNLOCK();

    int id = nexus_create_instance(&cfg);
    if (id < 0) return -1;

    /* Copy the disk so the clone boots the same system. */
    if (cfg.backend == NEXUS_BACKEND_HYPERV) {
        NxHvPaths sp, dp;
        hv_paths(src_id, &sp);
        hv_paths(id, &dp);
        if (nx_file_exists(sp.disk_path) &&
            nx_copy_file(sp.disk_path, dp.disk_path) == 0) {
            LOCK();
            NxStoredInstance *ns = nx_store_find(&g_store, id);
            if (ns) {
                ns->install_pending = false;
                nx_store_save(&g_store);
            }
            UNLOCK();
            engine_event_log(id, NEXUS_LOG_INFO, "disk cloned from parent");
        }
    } else {
    NxLaunchPaths sp, dp;
    if (nx_launch_paths(src_id, &sp) == 0 && nx_launch_paths(id, &dp) == 0 &&
        nx_file_exists(sp.disk_path)) {
        if (nx_copy_file(sp.disk_path, dp.disk_path) == 0) {
            LOCK();
            NxStoredInstance *ns = nx_store_find(&g_store, id);
            if (ns) {
                ns->install_pending = false;
                nx_store_save(&g_store);
            }
            UNLOCK();
            engine_event_log(id, NEXUS_LOG_INFO, "disk cloned from parent");
        }
    }
    }
    engine_event_log(id, NEXUS_LOG_INFO, "cloned from instance");
    return id;
}

NEXUS_API int nexus_set_config(int id, const NexusInstanceConfig *cfg)
{
    if (!g_initialized || !cfg) return -1;
    if (nx_name_valid(cfg->name) != 0) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    st->config = *cfg;
    sanitize_config(&st->config);
    nx_store_save(&g_store);
    UNLOCK();

    /* Apply live priority if running. */
    uint64_t live_pid = 0;
    LOCK();
    NxRuntime *rt = rt_find(id);
    if (rt && rt->pid > 0)
        live_pid = rt->pid;
    UNLOCK();
    if (live_pid != 0) {
        NxProcess h;
        memset(&h, 0, sizeof(h));
        if (nx_proc_attach(live_pid, &h) == 0) {
            nx_proc_set_priority_low(&h, cfg->low_priority);
            nx_proc_close(&h);
        }
    }
    engine_event_log(id, NEXUS_LOG_INFO, "config updated");
    return 0;
}

NEXUS_API int nexus_get_instance_info(int id, NexusInstanceInfo *out)
{
    if (!g_initialized || !out) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    NxRuntime *rt = rt_find(id);
    fill_info(st, rt, out);
    UNLOCK();
    return 0;
}

NEXUS_API int nexus_list_instances(NexusInstanceInfo *out, int max)
{
    if (!g_initialized || !out || max <= 0) return -1;

    LOCK();
    int count = 0;
    for (int i = 0; i < g_store.count && count < max; i++) {
        NxRuntime *rt = rt_find(g_store.items[i].id);
        fill_info(&g_store.items[i], rt, &out[count]);
        count++;
    }
    UNLOCK();

    maybe_trim_all();
    return count;
}

NEXUS_API int nexus_instance_count(void)
{
    return g_initialized ? g_store.count : 0;
}

NEXUS_API int nexus_batch_start(int delay_ms_between)
{
    if (!g_initialized) return -1;
    NexusInstanceInfo all[NEXUS_MAX_INSTANCES];
    int n = nexus_list_instances(all, NEXUS_MAX_INSTANCES);
    int started = 0;
    for (int i = 0; i < n; i++) {
        if (all[i].state == NEXUS_STATE_STOPPED) {
            if (nexus_start_instance(all[i].id) == 0)
                started++;
            if (delay_ms_between > 0 && i + 1 < n) {
#ifdef _WIN32
                Sleep(delay_ms_between);
#else
                usleep((unsigned)(delay_ms_between * 1000));
#endif
            }
        }
    }
    engine_log(NEXUS_LOG_INFO, "batch start: %d instance(s) started", started);
    return started;
}

NEXUS_API int nexus_batch_stop(int force)
{
    if (!g_initialized) return -1;
    NexusInstanceInfo all[NEXUS_MAX_INSTANCES];
    int n = nexus_list_instances(all, NEXUS_MAX_INSTANCES);
    int stopped = 0;
    for (int i = 0; i < n; i++) {
        if (all[i].state == NEXUS_STATE_RUNNING ||
            all[i].state == NEXUS_STATE_PAUSED) {
            if (stop_instance_internal(all[i].id, force) == 0)
                stopped++;
        }
    }
    engine_log(NEXUS_LOG_INFO, "batch stop: %d instance(s) stopped", stopped);
    return stopped;
}

NEXUS_API int nexus_set_treo_mode(int id, bool on)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    st->config.treo_mode = on;
    if (on) {
        st->config.auto_restart = true;
        st->config.keep_alive = true;
        st->config.low_priority = true;
        if (st->config.max_restarts == 0) st->config.max_restarts = 10;
    }
    sanitize_config(&st->config);
    nx_store_save(&g_store);
    UNLOCK();
    engine_event_log(id, NEXUS_LOG_INFO,
                     on ? "treo mode ON" : "treo mode OFF");
    return 0;
}

NEXUS_API int nexus_keep_alive_now(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt || !st->config.enable_adb ||
        (rt->pid == 0 && rt->state != NEXUS_STATE_RUNNING)) {
        UNLOCK();
        return -1;
    }
    UNLOCK();

    if (ensure_adb(id) != 0) return -1;
    LOCK();
    rt = rt_find(id);
    char serial[64];
    bool ready = rt && rt->adb_ready;
    if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    if (rt) rt->last_keep_alive = time(NULL);
    UNLOCK();
    if (!ready) return -1;

    /* v3.1: keep-alive rides the turbo path when available - it is the
     * highest-frequency background writer on a treo farm. */
    {
        NxTurboInfo t;
        if (turbo_info_of(id, serial, &t)) {
            bool fast_used = false, fast_rejected = false;
            int rc = nx_input_swipe_t_serial(serial, 640, 360, 642, 360,
                                             300, &t, &fast_used,
                                             &fast_rejected);
            turbo_note_result(id, rc, fast_used, fast_rejected);
            return rc;
        }
    }
    return nx_input_keep_alive_serial(serial, 0);
}

/* ------------------------------------------------------------------ */
/* Images & disks                                                      */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_image_list(NexusImageInfo *out, int max)
{
    if (!g_initialized || !out || max <= 0) return -1;
    char dir[NEXUS_MAX_PATH];
    nx_path_join(dir, sizeof(dir), nx_util_data_dir_raw(), "images");
    int count = 0;

#ifdef _WIN32
    char pattern[NEXUS_MAX_PATH];
    nx_snfmt(pattern, sizeof(pattern), "%s\\*.iso", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (count >= max) break;
            nx_path_join(out[count].path, NEXUS_MAX_PATH, dir, fd.cFileName);
            nx_strlcpy(out[count].name, fd.cFileName, sizeof(out[0].name));
            out[count].size_bytes =
                ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            count++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL && count < max) {
            size_t n = strlen(e->d_name);
            if (n < 4 || strcasecmp(e->d_name + n - 4, ".iso") != 0)
                continue;
            nx_path_join(out[count].path, NEXUS_MAX_PATH, dir, e->d_name);
            nx_strlcpy(out[count].name, e->d_name, sizeof(out[0].name));
            struct stat sb;
            out[count].size_bytes = stat(out[count].path, &sb) == 0
                                    ? (uint64_t)sb.st_size : 0;
            count++;
        }
        closedir(d);
    }
#endif
    return count;
}

NEXUS_API int nexus_image_set_default(const char *iso_path)
{
    if (!g_initialized || !iso_path || !nx_file_exists(iso_path))
        return -1;

    /* Copy into the managed images dir when imported from elsewhere. */
    char dir[NEXUS_MAX_PATH];
    nx_path_join(dir, sizeof(dir), nx_util_data_dir_raw(), "images");

    const char *base = strrchr(iso_path, '/');
#ifdef _WIN32
    const char *bs = strrchr(iso_path, '\\');
    if (bs && (!base || bs > base)) base = bs;
#endif
    base = base ? base + 1 : iso_path;

    char rel[NEXUS_MAX_PATH];
    nx_path_join(rel, sizeof(rel), "images", base);
    char dest[NEXUS_MAX_PATH];
    nx_path_join(dest, sizeof(dest), nx_util_data_dir_raw(), rel);

    if (strcmp(iso_path, dest) != 0 && strcmp(iso_path, rel) != 0 &&
        !nx_file_exists(dest)) {
        if (nx_copy_file(iso_path, dest) != 0) {
            engine_log(NEXUS_LOG_ERROR, "failed to copy ISO into images dir");
            return -1;
        }
    }

    LOCK();
    nx_strlcpy(g_store.default_iso, rel, sizeof(g_store.default_iso));
    nx_store_save(&g_store);
    UNLOCK();
    engine_log(NEXUS_LOG_INFO, "default ISO set: %s", rel);
    return 0;
}

NEXUS_API int nexus_image_prepare_disk(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    NexusInstanceConfig cfg = st->config;
    UNLOCK();

    if (cfg.backend == NEXUS_BACKEND_HYPERV) {
#ifdef _WIN32
        NxHvPaths hp;
        hv_paths(id, &hp);
        nx_mkdir_p(hp.instance_dir);
        if (nx_file_exists(hp.disk_path))
            return 0;
        return nx_hv_provision_disk(hp.disk_path, cfg.storage_gb) == NX_HV_OK
               ? 0 : -1;
#else
        return -1;
#endif
    }

    NxLaunchPaths p;
    if (nx_launch_paths(id, &p) != 0) return -1;
    return nx_launch_provision(&p, &cfg);
}

NEXUS_API int nexus_image_install_boot(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    st->install_pending = true;
    nx_store_save(&g_store);
    UNLOCK();
    engine_event_log(id, NEXUS_LOG_INFO,
                     "install boot armed (next start boots from ISO)");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Control & capture                                                   */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_screenshot(int id, const char *png_path)
{
    if (!g_initialized || !png_path) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    int port = st->qmp_port;
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    UNLOCK();

    if (is_hv) {
        /* No QMP on Hyper-V: capture through ADB (adb exec-out screencap
         * -p writes the PNG binary-safe straight to the file). */
        if (ensure_adb(id) != 0) return -1;
        LOCK();
        NxRuntime *rt = rt_find(id);
        char serial[64];
        bool ready = rt && rt->adb_ready;
        if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
        UNLOCK();
        if (!ready) return -1;
        return nx_adb_screencap_serial(serial, png_path, 30000);
    }

    NxQmp q;
    if (nx_qmp_connect(port, 2000, &q) != 0)
        return -1;
    int rc = nx_qmp_screendump(&q, png_path, true);
    nx_qmp_close(&q);
    if (rc == -2)
        engine_log(NEXUS_LOG_ERROR,
                   "QMP rejected PNG screendump (needs QEMU >= 7.1)");
    return rc;
}

/* Ensure ADB connection for an instance; caches serial in runtime.
 * QEMU:    adb connect 127.0.0.1:<adb_port> (host-side forward).
 * Hyper-V: adb connect <guest-ip>:5555 (NAT subnet, discovered by MAC
 *          or the manual --adb-ip override). */
static int ensure_adb(int id)
{
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt || !st->config.enable_adb) {
        UNLOCK();
        return -1;
    }
    if (rt->adb_ready) { UNLOCK(); return 0; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    int port = st->adb_port;
    UNLOCK();

    if (is_hv) {
        char serial[64];
        if (hv_connect_adb(id, serial, (int)sizeof(serial)) != 0)
            return -1;
        LOCK();
        rt = rt_find(id);
        /* Hyper-V may be RUNNING with pid 0 (vmwp unresolved) - cache
         * the serial all the same, or every later adb command would
         * re-run the full ~10 s endpoint discovery. */
        if (rt && (rt->pid > 0 || rt->state == NEXUS_STATE_RUNNING)) {
            nx_strlcpy(rt->adb_serial, serial, sizeof(rt->adb_serial));
            rt->adb_ready = true;
        }
        UNLOCK();
        return 0;
    }

    /* QEMU path: the VM process must be alive to have the forward. */
    LOCK();
    rt = rt_find(id);
    if (!rt || rt->pid == 0) { UNLOCK(); return -1; }
    UNLOCK();

    char serial[64];
    if (nx_adb_connect(port, serial, sizeof(serial)) != 0)
        return -1;

    LOCK();
    rt = rt_find(id);
    if (rt && rt->pid > 0) {
        nx_strlcpy(rt->adb_serial, serial, sizeof(rt->adb_serial));
        rt->adb_ready = true;
    }
    UNLOCK();
    return 0;
}

NEXUS_API int nexus_adb_command(int id, const char *args, char *out,
                                int out_len)
{
    if (!g_initialized || !args) return -1;
    if (ensure_adb(id) != 0) return -1;

    LOCK();
    NxRuntime *rt = rt_find(id);
    if (!rt || !rt->adb_ready) { UNLOCK(); return -1; }
    char serial[32];
    nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();

    /* Tokenize on spaces (documented limitation: quoted args are not
     * supported).  LOCAL buffer: no engine lock is held here, so a
     * shared static would corrupt under concurrent callers (watchdog
     * callbacks + GUI can run in parallel with the CLI thread). */
    char buf[2048];
    char *tokens[40];
    int ntok = 0;
    nx_strlcpy(buf, args, sizeof(buf));
    char *save = NULL;
    for (char *tok = strtok_r(buf, " \t", &save); tok && ntok < 39;
         tok = strtok_r(NULL, " \t", &save))
        tokens[ntok++] = tok;
    if (ntok == 0) return -1;
    tokens[ntok] = NULL;

    return nx_adb_run(serial, tokens, out, out_len, 15000);
}

NEXUS_API int nexus_install_apk(int id, const char *apk_path)
{
    if (!g_initialized || !apk_path || !nx_file_exists(apk_path))
        return -1;

    if (ensure_adb(id) != 0) return -1;
    LOCK();
    NxRuntime *rt = rt_find(id);
    char serial[64];
    bool ready = rt && rt->adb_ready;
    if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();
    if (!ready) return -1;
    return nx_adb_install_serial(serial, apk_path, 60000);
}

NEXUS_API int nexus_uninstall_app(int id, const char *package)
{
    if (!g_initialized || !package) return -1;

    if (ensure_adb(id) != 0) return -1;
    LOCK();
    NxRuntime *rt = rt_find(id);
    char serial[64];
    bool ready = rt && rt->adb_ready;
    if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();
    if (!ready) return -1;
    return nx_adb_uninstall_serial(serial, package);
}

/* ------------------------------------------------------------------ */
/* Input injection (ADB-backed, macro-aware)                          */
/* ------------------------------------------------------------------ */

/* Resolve the ADB serial for a RUNNING instance; append macro line if
 * recording. Works for both backends (serial is 127.0.0.1:port for QEMU,
 * guest-ip:5555 for Hyper-V). */
static int input_serial_for(int id, const char *macro_line,
                            char *serial_out, int serial_len)
{
    if (ensure_adb(id) != 0) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt || !st->config.enable_adb || !rt->adb_ready) {
        UNLOCK();
        return -1;
    }
    nx_strlcpy(serial_out, rt->adb_serial, (size_t)serial_len);
    bool rec = (g_recording_id == id);
    uint64_t now_ms = nx_time_ms();
    UNLOCK();

    if (rec && macro_line) {
        char line[320];
        uint64_t delta = now_ms > g_rec_start_ms
                         ? now_ms - g_rec_start_ms : 0;
        nx_snfmt(line, sizeof(line), "%llu %s",
                 (unsigned long long)delta, macro_line);
        nx_macro_save_event_serial(serial_out, line);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* v3.1 input turbo: cache lookup, failure tracking, probing           */
/* ------------------------------------------------------------------ */

/* Snapshot of the persisted turbo cache for `serial`'s instance.
 * Returns false when turbo is off or not probed (plain path). The
 * serial is only used for a sanity match - the store owns the data. */
static bool turbo_info_of(int id, const char *serial, NxTurboInfo *t)
{
    (void)serial;
    memset(t, 0, sizeof(*t));
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt || !st->config.input_turbo || rt->turbo_fail >= 3) {
        UNLOCK();
        return false;
    }
    nx_strlcpy(t->dev, st->turbo_dev, NX_TURBO_DEV_MAX);
    t->max_x = st->turbo_max_x;
    t->max_y = st->turbo_max_y;
    t->screen_w = st->screen_w;
    t->screen_h = st->screen_h;
    t->valid = st->turbo_dev[0] != '\0';
    UNLOCK();
    return nx_turbo_ready(t);
}

/* Session failure accounting (v3.1.1 semantics, matches the docs):
 *   - fast path delivered (rc==0, fast_used)      -> reset the counter
 *   - GUEST rejected sendevent (fast_rejected)    -> count it; 3 in a
 *     row disable turbo for the session AND clear the persisted probe
 *     cache (the device path is genuinely unusable)
 *   - transport trouble (-100 timeout, -110 dead, plain-path failure,
 *     turbo not applicable)                        -> NEUTRAL. A busy
 *     guest or a flaky adb server must never disable turbo - that was
 *     the v3.1.0 bug: three slow keep-alives wiped the probe cache. */
static void turbo_note_result(int id, int rc, bool fast_used,
                              bool fast_rejected)
{
    bool reset = (rc == 0 && fast_used);
    bool count = fast_rejected;
    if (!reset && !count)
        return;                            /* neutral outcome */

    bool drop = false;
    LOCK();
    NxRuntime *rt = rt_find(id);
    if (rt) {
        if (reset)
            rt->turbo_fail = 0;
        else {
            rt->turbo_fail++;
            drop = rt->turbo_fail >= 3;
        }
    }
    UNLOCK();

    if (drop) {
        LOCK();
        NxStoredInstance *st = nx_store_find(&g_store, id);
        if (st && st->turbo_dev[0]) {
            st->turbo_dev[0] = '\0';
            st->turbo_max_x = st->turbo_max_y = 0;
            nx_store_save(&g_store);
        }
        UNLOCK();
        engine_event_log(id, NEXUS_LOG_WARN,
                         "turbo input disabled for this session "
                         "(guest rejected sendevent 3x) - using 'input'");
    }
}

/* Probe the guest's touchscreen (getevent -pl) and screen size (wm size)
 * over the fast-shell channel, persist the cache. Best effort: failures
 * leave the previous cache untouched; wm size failing is fine (identity
 * scaling is the Android-x86 norm - see input_turbo.h). */
/* v3.1 turbo probe buffer: "getevent -pl" on a device with ~12 input
 * devices prints 4-8 KB; 16 KB leaves headroom. */
#define NX_FSH_PROBE_OUT 16384

static void turbo_probe(int id, const char *serial)
{
    char out[NX_FSH_PROBE_OUT];
    NxTurboInfo t;

    if (nx_fsh_send(serial, NX_TURBO_CMD_GETEVENT, out, (int)sizeof(out),
                    12000) != 0)
        return;
    if (nx_turbo_parse_getevent(out, &t) != 0) {
        engine_event_log(id, NEXUS_LOG_INFO,
                         "turbo probe: no multitouch device found");
        return;
    }

    int w = 0, h = 0;
    if (nx_fsh_send(serial, NX_TURBO_CMD_WMSIZE, out, (int)sizeof(out),
                    8000) == 0)
        (void)nx_turbo_parse_wm_size(out, &w, &h);   /* optional */

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (st) {
        nx_strlcpy(st->turbo_dev, t.dev, sizeof(st->turbo_dev));
        st->turbo_max_x = t.max_x;
        st->turbo_max_y = t.max_y;
        if (w > 0 && h > 0) {
            st->screen_w = w;
            st->screen_h = h;
        }
        nx_store_save(&g_store);
    }
    NxRuntime *rt = rt_find(id);
    if (rt) rt->turbo_fail = 0;
    UNLOCK();

    {
        char msg[160];
        nx_snfmt(msg, sizeof(msg),
                 "turbo input ready: %s (max %dx%d, screen %dx%d)",
                 t.dev, t.max_x, t.max_y, w, h);
        engine_event_log(id, NEXUS_LOG_INFO, msg);
    }
}

/* Post-start hook: probe when turbo is configured for the instance. */
static void maybe_turbo_probe(int id)
{
    char serial[64];
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    bool want = st && st->config.input_turbo && st->config.enable_adb &&
                rt && rt->adb_ready;
    if (want) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();
    if (want)
        turbo_probe(id, serial);
}

NEXUS_API int nexus_input_tap(int id, int x, int y)
{
    char serial[64];
    char ml[64];
    NxTurboInfo t;
    bool turbo_on;
    nx_snfmt(ml, sizeof(ml), "tap %d %d", x, y);
    if (input_serial_for(id, ml, serial, (int)sizeof(serial)) != 0) return -1;
    turbo_on = turbo_info_of(id, serial, &t);
    if (!turbo_on) return nx_input_tap_serial(serial, x, y);

    bool fast_used = false, fast_rejected = false;
    int rc = nx_input_tap_t_serial(serial, x, y, &t, &fast_used,
                                   &fast_rejected);
    turbo_note_result(id, rc, fast_used, fast_rejected);
    return rc;
}

NEXUS_API int nexus_input_swipe(int id, int x1, int y1, int x2, int y2,
                                int dur_ms)
{
    char serial[64];
    char ml[96];
    NxTurboInfo t;
    bool turbo_on;
    nx_snfmt(ml, sizeof(ml), "swipe %d %d %d %d %d", x1, y1, x2, y2, dur_ms);
    if (input_serial_for(id, ml, serial, (int)sizeof(serial)) != 0) return -1;
    turbo_on = turbo_info_of(id, serial, &t);
    if (!turbo_on)
        return nx_input_swipe_serial(serial, x1, y1, x2, y2, dur_ms);

    bool fast_used = false, fast_rejected = false;
    int rc = nx_input_swipe_t_serial(serial, x1, y1, x2, y2, dur_ms,
                                     &t, &fast_used, &fast_rejected);
    turbo_note_result(id, rc, fast_used, fast_rejected);
    return rc;
}

NEXUS_API int nexus_input_key(int id, int keycode)
{
    char serial[64];
    char ml[48];
    NxTurboInfo t;
    bool turbo_on;
    nx_snfmt(ml, sizeof(ml), "key %d", keycode);
    if (input_serial_for(id, ml, serial, (int)sizeof(serial)) != 0) return -1;
    turbo_on = turbo_info_of(id, serial, &t);
    if (!turbo_on) return nx_input_key_serial(serial, keycode);

    bool fast_used = false, fast_rejected = false;
    int rc = nx_input_key_t_serial(serial, keycode, &t, &fast_used,
                                   &fast_rejected);
    turbo_note_result(id, rc, fast_used, fast_rejected);
    return rc;
}

NEXUS_API int nexus_input_text(int id, const char *text)
{
    if (!text) return -1;
    char serial[64];
    char ml[1100];
    nx_snfmt(ml, sizeof(ml), "text %s", text);
    if (input_serial_for(id, ml, serial, (int)sizeof(serial)) != 0) return -1;
    return nx_input_text_serial(serial, text);
}

NEXUS_API int nexus_set_location(int id, double lat, double lon)
{
    if (ensure_adb(id) != 0) return -1;
    LOCK();
    NxRuntime *rt = rt_find(id);
    char serial[64];
    bool ready = rt && rt->adb_ready;
    if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();
    if (!ready) return -1;
    return nx_adb_set_location_serial(serial, lat, lon);
}

/* ------------------------------------------------------------------ */
/* Macros                                                              */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_macro_record_start(int id)
{
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt || !st->config.enable_adb ||
        (rt->pid == 0 && rt->state != NEXUS_STATE_RUNNING)) {
        UNLOCK();
        return -1;
    }
    UNLOCK();

    if (ensure_adb(id) != 0) return -1;
    LOCK();
    rt = rt_find(id);
    char serial[64];
    bool ready = rt && rt->adb_ready;
    if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();
    if (!ready) return -1;

    g_recording_id = id;
    g_rec_start_ms = nx_time_ms();
    return nx_macro_save_start_serial(serial);
}

NEXUS_API int nexus_macro_record_stop(int id, const char *save_name)
{
    if (g_recording_id != id) return -1;
    g_recording_id = 0;
    return nx_macro_record_stop(save_name);
}

NEXUS_API int nexus_macro_play(int id, const char *macro_name, int repeat)
{
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt || !st->config.enable_adb ||
        (rt->pid == 0 && rt->state != NEXUS_STATE_RUNNING)) {
        UNLOCK();
        return -1;
    }
    UNLOCK();
    if (ensure_adb(id) != 0) return -1;

    LOCK();
    rt = rt_find(id);
    char serial[64];
    bool ready = rt && rt->adb_ready;
    if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();
    if (!ready) return -1;

    /* v3.1: macro playback over the turbo path (the biggest win: a 50
     * event macro drops from ~20 s of app_process spawns to ~1-2 s). */
    {
        NxTurboInfo t;
        if (turbo_info_of(id, serial, &t))
            return nx_macro_play_t_serial(serial, macro_name, repeat, &t);
    }
    return nx_macro_play_serial(serial, macro_name, repeat);
}

/* ------------------------------------------------------------------ */
/* v3.1 turbo input API + fast screenshot                              */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_set_turbo(int id, int enabled)
{
    if (!g_initialized) return -1;
    if (enabled != 0 && enabled != 1) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    st->config.input_turbo = (enabled != 0);
    bool clear = enabled == 0;
    if (clear) {
        /* Off: drop the probe cache too - a later 'turbo on' re-probes
         * instead of trusting a possibly stale device path. */
        st->turbo_dev[0] = '\0';
        st->turbo_max_x = st->turbo_max_y = 0;
    }
    nx_store_save(&g_store);
    NxRuntime *rt = rt_find(id);         /* still under the same LOCK() */
    if (rt) rt->turbo_fail = 0;
    UNLOCK();

    engine_event_log(id, NEXUS_LOG_INFO, enabled
                     ? "turbo input enabled (sendevent fast path)"
                     : "turbo input disabled");

    /* Enabling on a running instance: probe right away so the fast
     * path is live for the very next input. */
    if (enabled)
        maybe_turbo_probe(id);
    return 0;
}

NEXUS_API int nexus_get_turbo(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    int rc = st ? (st->config.input_turbo ? 1 : 0) : -1;
    UNLOCK();
    return rc;
}

/* ================================================================== */
/* v3.2 Game Boost / perf / snapshots                                  */
/* ================================================================== */

/* Run one HMP command through QMP human-monitor-command. cmd must be a
 * single line without quotes/backslashes (all our HMP lines are
 * "savevm <tag>" style with a validated tag). resp may be NULL. */
static int qmp_hmp(NxQmp *q, const char *hmp_cmd, char *resp,
                   int resp_len)
{
    char args[256];
    int n = snprintf(args, sizeof(args), "\"command-line\":\"%s\"",
                     hmp_cmd);
    if (n < 0 || (size_t)n >= sizeof(args)) return -101;
    return nx_qmp_exec(q, "human-monitor-command", args, resp, resp_len,
                       30000);
}

/* Best-effort guest tweak over the fast-shell channel with the
 * documented one-shot fallback. Returns the LAST guest rc (0 ok),
 * or -1 when no channel could deliver the line at all. */
static int boost_guest_apply(const char *serial, int on)
{
    const char *script = nx_boost_guest_script(on);
    char small[128];
    int rc = nx_fsh_send(serial, script, small, (int)sizeof(small),
                         15000);
    if (rc == -110) {                       /* channel dead: reopen once */
        if (nx_fsh_open(serial) == 0)
            rc = nx_fsh_send(serial, script, small,
                             (int)sizeof(small), 15000);
        if (rc == -110)                     /* still dead: one-shot adb  */
            rc = nx_adb_shell_serial(serial, script, small,
                                     (int)sizeof(small), 20000);
    } else if (rc != 0 && rc != -100) {
        /* fast path refused (e.g. guest rc != 0): the plain shell is
         * unlikely to change the answer, but it is cheap to confirm
         * for the OFF path where we WANT the restore to land. */
        (void)nx_adb_shell_serial(serial, script, small,
                                  (int)sizeof(small), 20000);
    }
    return rc;
}

NEXUS_API int nexus_set_boost(int id, int enabled)
{
    if (!g_initialized) return -1;
    if (enabled != 0 && enabled != 1) return -1;

    uint64_t live_pid = 0;
    bool low_prio = false;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    st->config.game_boost = (enabled != 0);
    low_prio = st->config.low_priority;
    nx_store_save(&g_store);
    NxRuntime *rt = rt_find(id);
    if (rt && rt->pid > 0)
        live_pid = rt->pid;
    UNLOCK();

    /* 1) host half: raise (or restore) the VM process priority. */
    if (live_pid != 0) {
        NxProcess h;
        memset(&h, 0, sizeof(h));
        if (nx_proc_attach(live_pid, &h) == 0) {
            if (enabled)
                (void)nx_proc_set_priority_high(&h, true);
            else
                (void)nx_proc_set_priority_low(&h, low_prio);
            nx_proc_close(&h);
        }
    }

    /* 2) guest half: best effort, honest logging (a non-Android guest
     * answers rc 127 - the host half stays active). */
    int guest_rc = -1;
    bool tried_guest = false;
    if (live_pid != 0 && ensure_adb(id) == 0) {
        char serial[64];
        bool ready = false;
        LOCK();
        NxRuntime *rt2 = rt_find(id);
        if (rt2 && rt2->adb_ready) {
            nx_strlcpy(serial, rt2->adb_serial, sizeof(serial));
            ready = true;
        }
        UNLOCK();
        if (ready) {
            guest_rc = boost_guest_apply(serial, enabled);
            tried_guest = true;
        }
    }

    if (enabled) {
        char msg[NEXUS_MAX_ERR];
        if (tried_guest)
            nx_snfmt(msg, sizeof(msg),
                     "game boost ON (host priority high; guest tweaks rc=%d)",
                     guest_rc);
        else if (live_pid != 0)
            nx_strlcpy(msg, "game boost ON (host priority high; ADB not "
                            "connected - guest tweaks skipped)",
                       sizeof(msg));
        else
            nx_strlcpy(msg, "game boost ON (persisted; will apply on "
                            "next start)", sizeof(msg));
        engine_event_log(id, NEXUS_LOG_INFO, msg);
        if (tried_guest && guest_rc != 0)
            engine_event_log(id, NEXUS_LOG_WARN,
                             "guest tweaks rejected - is the guest "
                             "Android? (host boost stays active)");
    } else {
        engine_event_log(id, NEXUS_LOG_INFO, "game boost OFF "
                         "(priority restored, guest settings restored)");
    }
    return 0;
}

NEXUS_API int nexus_get_boost(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    int rc = st ? (st->config.game_boost ? 1 : 0) : -1;
    UNLOCK();
    return rc;
}

/* Bounds-safe multi-line report builder for nexus_perf_report. */
static void sb_append(char *buf, int cap, const char *line)
{
    if (!buf || !line || cap < 1) return;
    int used = (int)strlen(buf);
    int avail = cap - used - 2;      /* room for \n + NUL            */
    if (avail <= 0) return;
    int n = (int)strlen(line);
    if (n > avail) n = avail;
    memcpy(buf + used, line, (size_t)n);
    buf[used + n]     = '\n';
    buf[used + n + 1] = '\0';
}

NEXUS_API int nexus_perf_report(int id, char *out, int out_len)
{
    if (!g_initialized || !out || out_len < 64) return -1;
    out[0] = '\0';
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st) { UNLOCK(); return -1; }
    NexusInstanceConfig cfg = st->config;
    int id_copy = st->id;
    uint64_t pid = rt ? rt->pid : 0;
    NexusInstanceState state = rt ? rt->state : NEXUS_STATE_STOPPED;
    time_t started = rt ? rt->started_at : 0;
    double cpu = rt ? rt->cpu_usage : 0.0;
    uint64_t ram = rt ? rt->ram_usage_mb : 0;
    UNLOCK();

    /* Fresh one-shot CPU sample: a CLI process just adopted the VM, the
     * watchdog's cached cpu_usage is 0 until its first tick. Sample
     * twice with a short gap - outside the engine lock. */
    if (pid != 0) {
        NxProcess h;
        memset(&h, 0, sizeof(h));
        if (nx_proc_attach(pid, &h) == 0) {
            double c1 = 0;
            (void)nx_proc_cpu_ram(&h, &c1, NULL);      /* baseline     */
#ifdef _WIN32
            Sleep(400);
#else
            usleep(400 * 1000);
#endif
            double c2 = 0;
            if (nx_proc_cpu_ram(&h, &c2, NULL) == 0)
                cpu = c2;
            nx_proc_close(&h);
        }
    }

    /* Guest stats (best effort, one fast-shell round trip). */
    double load1 = -1.0;
    uint64_t mem_avail_kb = 0;
    if (pid != 0 && ensure_adb(id) == 0) {
        char serial[64];
        bool ready = false;
        LOCK();
        NxRuntime *rt2 = rt_find(id);
        if (rt2 && rt2->adb_ready) {
            nx_strlcpy(serial, rt2->adb_serial, sizeof(serial));
            ready = true;
        }
        UNLOCK();
        if (ready) {
            char gout[512];
            int grc = nx_fsh_send(serial,
                                  "cat /proc/loadavg; "
                                  "grep MemAvailable /proc/meminfo",
                                  gout, (int)sizeof(gout), 12000);
            if (grc == -110) {
                if (nx_fsh_open(serial) == 0)
                    grc = nx_fsh_send(serial,
                                      "cat /proc/loadavg; "
                                      "grep MemAvailable /proc/meminfo",
                                      gout, (int)sizeof(gout), 12000);
            }
            if (grc == 0) {
                char *save = NULL;
                for (char *line = strtok_r(gout, "\r\n", &save); line;
                     line = strtok_r(NULL, "\r\n", &save)) {
                    if (load1 < 0.0)
                        (void)nx_boost_parse_loadavg(line, &load1);
                    if (mem_avail_kb == 0)
                        (void)nx_boost_parse_mem_kb(line, "MemAvailable",
                                                    &mem_avail_kb);
                }
            }
        }
    }

    char line[256];
    nx_snfmt(out, out_len, "Instance %d '%s' perf snapshot (v3.2)\n",
             id_copy, cfg.name);
    nx_snfmt(line, sizeof(line), "  state        : %s",
             state == NEXUS_STATE_RUNNING ? "RUNNING" :
             state == NEXUS_STATE_PAUSED  ? "PAUSED"  :
             state == NEXUS_STATE_STOPPED ? "STOPPED" : "other");
    sb_append(out, out_len, line);
    if (started != 0) {
        long up = (long)(time(NULL) - started);
        if (up < 0) up = 0;
        nx_snfmt(line, sizeof(line),
                 "  uptime       : %ldh %02ldm %02lds",
                 up / 3600, (up / 60) % 60, up % 60);
        sb_append(out, out_len, line);
    }
    if (pid != 0) {
        nx_snfmt(line, sizeof(line),
                 "  host process : pid %llu, cpu %.1f%% of one core",
                 (unsigned long long)pid, cpu);
        sb_append(out, out_len, line);
        if (ram != 0) {
            nx_snfmt(line, sizeof(line), "  host memory  : %llu MB",
                     (unsigned long long)ram);
            sb_append(out, out_len, line);
        }
    }
    nx_snfmt(line, sizeof(line), "  vm config    : %d vCPU, %d MB ram, "
             "%dx%d dpi %d [%s]",
             cfg.cpu_cores, cfg.ram_mb, cfg.width, cfg.height, cfg.dpi,
             cfg.backend == NEXUS_BACKEND_HYPERV ? "hyperv" : "qemu");
    sb_append(out, out_len, line);
    nx_snfmt(line, sizeof(line), "  input turbo  : %s",
             cfg.input_turbo ? "ON" : "off");
    sb_append(out, out_len, line);
    nx_snfmt(line, sizeof(line), "  game boost   : %s",
             cfg.game_boost ? "ON" : "off");
    sb_append(out, out_len, line);
    if (load1 >= 0.0 || mem_avail_kb != 0) {
        if (load1 >= 0.0) {
            nx_snfmt(line, sizeof(line), "  guest load   : %.2f (1-min)",
                     load1);
            sb_append(out, out_len, line);
        }
        if (mem_avail_kb != 0) {
            nx_snfmt(line, sizeof(line),
                     "  guest mem    : %llu MB available",
                     (unsigned long long)(mem_avail_kb / 1024));
            sb_append(out, out_len, line);
        }
    } else {
        nx_strlcpy(line, "  guest load   : n/a (adb not connected)",
                   sizeof(line));
        sb_append(out, out_len, line);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Snapshots                                                           */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_snapshot_save(int id, const char *tag)
{
    if (!g_initialized || !tag) return -1;
    if (nx_snap_name_valid(tag) != 0) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    int port = st->qmp_port;
    char vmn[80];
    if (is_hv) hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    bool live = rt && (rt->state == NEXUS_STATE_RUNNING || rt->pid > 0);
    UNLOCK();

    if (!live) return -1;

    if (is_hv) {
#ifdef _WIN32
        int rc = nx_hv_snap_save(vmn, tag);
        if (rc == NX_HV_OK) {
            char msg[128];
            nx_snfmt(msg, sizeof(msg), "snapshot '%s' saved (checkpoint)",
                     tag);
            engine_event_log(id, NEXUS_LOG_INFO, msg);
            return 0;
        }
        return -1;
#else
        return -1;
#endif
    }

    NxQmp q;
    if (nx_qmp_connect(port, 2000, &q) != 0)
        return -1;
    char hmp[64];
    nx_snfmt(hmp, sizeof(hmp), "savevm %s", tag);
    int rc = qmp_hmp(&q, hmp, NULL, 0);
    nx_qmp_close(&q);
    if (rc == 0) {
        char msg[128];
        nx_snfmt(msg, sizeof(msg), "snapshot '%s' saved (savevm)", tag);
        engine_event_log(id, NEXUS_LOG_INFO, msg);
    }
    return rc == 0 ? 0 : -1;
}

NEXUS_API int nexus_snapshot_load(int id, const char *tag)
{
    if (!g_initialized || !tag) return -1;
    if (nx_snap_name_valid(tag) != 0) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    int port = st->qmp_port;
    char vmn[80];
    if (is_hv) hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    bool live = rt && (rt->state == NEXUS_STATE_RUNNING ||
                       rt->state == NEXUS_STATE_PAUSED || rt->pid > 0);
    UNLOCK();

    if (!live) return -1;

    if (is_hv) {
#ifdef _WIN32
        /* Restore-VMSnapshot requires the VM off: stop -> restore ->
         * start (the "time travel" path, ~1 boot). */
        if (stop_instance_internal(id, true) != 0)
            return -1;
        int rc = nx_hv_snap_restore(vmn, tag);
        if (rc != NX_HV_OK)
            return -1;
        if (nexus_start_instance(id) != 0)
            return -1;
        char msg[128];
        nx_snfmt(msg, sizeof(msg), "snapshot '%s' restored", tag);
        engine_event_log(id, NEXUS_LOG_INFO, msg);
        return 0;
#else
        return -1;
#endif
    }

    /* QEMU: pause -> loadvm -> resume. On load failure the VM is
     * resumed anyway (never leave the user's VM frozen). */
    NxQmp q;
    if (nx_qmp_connect(port, 2000, &q) != 0)
        return -1;
    char hmp[64];
    nx_snfmt(hmp, sizeof(hmp), "loadvm %s", tag);
    int rc = qmp_hmp(&q, hmp, NULL, 0);
    if (rc != 0) {
        /* loadvm needs the VM stopped: stop, retry, then continue. */
        if (nx_qmp_stop(&q) == 0) {
            rc = qmp_hmp(&q, hmp, NULL, 0);
            if (rc == 0) {
                nx_qmp_cont(&q);
            } else {
                /* could not load: unfreeze and report */
                nx_qmp_cont(&q);
            }
        }
    }
    nx_qmp_close(&q);
    if (rc == 0) {
        char msg[128];
        nx_snfmt(msg, sizeof(msg), "snapshot '%s' restored", tag);
        engine_event_log(id, NEXUS_LOG_INFO, msg);
    }
    return rc == 0 ? 0 : -1;
}

NEXUS_API int nexus_snapshot_delete(int id, const char *tag)
{
    if (!g_initialized || !tag) return -1;
    if (nx_snap_name_valid(tag) != 0) return -1;

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    int port = st->qmp_port;
    char vmn[80];
    if (is_hv) hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    bool known_vm = st->vm_guid[0] != '\0' || !is_hv;
    UNLOCK();
    if (!known_vm) return -1;

    if (is_hv) {
#ifdef _WIN32
        int rc = nx_hv_snap_delete(vmn, tag);
        if (rc == NX_HV_OK) {
            char msg[128];
            nx_snfmt(msg, sizeof(msg), "snapshot '%s' deleted", tag);
            engine_event_log(id, NEXUS_LOG_INFO, msg);
            return 0;
        }
        return -1;
#else
        return -1;
#endif
    }

    NxQmp q;
    if (nx_qmp_connect(port, 2000, &q) != 0)
        return -1;
    char hmp[64];
    nx_snfmt(hmp, sizeof(hmp), "delvm %s", tag);
    int rc = qmp_hmp(&q, hmp, NULL, 0);
    nx_qmp_close(&q);
    if (rc == 0) {
        char msg[128];
        nx_snfmt(msg, sizeof(msg), "snapshot '%s' deleted", tag);
        engine_event_log(id, NEXUS_LOG_INFO, msg);
    }
    return rc == 0 ? 0 : -1;
}

NEXUS_API int nexus_snapshot_list(int id, char *out, int out_len)
{
    if (!g_initialized || !out || out_len < 1) return -1;
    out[0] = '\0';

    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    int port = st->qmp_port;
    char vmn[80];
    if (is_hv) hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    UNLOCK();

    if (is_hv) {
#ifdef _WIN32
        return nx_hv_snap_list(vmn, out, out_len);
#else
        return -1;
#endif
    }

    NxQmp q;
    if (nx_qmp_connect(port, 2000, &q) != 0)
        return -1;
    char resp[4096];
    int rc = qmp_hmp(&q, "info snapshots", resp, (int)sizeof(resp));
    nx_qmp_close(&q);
    if (rc != 0)
        return -1;

    char value[4096];
    if (nx_snap_extract_return(resp, value, (int)sizeof(value)) != 0)
        return -1;

    char names[64][40];
    int count = nx_snap_parse_list(value, names, 64);
    if (count <= 0) {
        return 0;
    }
    int w = 0;
    for (int i = 0; i < count; i++) {
        int len = (int)strlen(names[i]);
        if (w + len + 2 > out_len) break;
        if (w > 0) out[w++] = '\n';
        memcpy(out + w, names[i], (size_t)len);
        w += len;
        out[w] = '\0';
    }
    return count;
}

NEXUS_API int nexus_screenshot_fast(int id, const char *bmp_path)
{
    if (!g_initialized || !bmp_path || !bmp_path[0]) return -1;

    if (ensure_adb(id) != 0) {
        LOCK();
        NxRuntime *rt = rt_find(id);
        if (rt)
            nx_strlcpy(rt->last_error, "adb not available",
                       sizeof(rt->last_error));
        UNLOCK();
        return -1;
    }

    LOCK();
    NxRuntime *rt = rt_find(id);
    char serial[64];
    bool ready = rt && rt->adb_ready;
    if (ready) nx_strlcpy(serial, rt->adb_serial, sizeof(serial));
    UNLOCK();
    if (!ready) return -1;

    int rc = nx_adb_screencap_raw_serial(serial, bmp_path, 15000);
    if (rc != 0) {
        char msg[NEXUS_MAX_ERR];
        nx_snfmt(msg, sizeof(msg),
                 "fast screenshot failed (adb rc=%d)", rc);
        LOCK();
        rt = rt_find(id);
        if (rt) nx_strlcpy(rt->last_error, msg, sizeof(rt->last_error));
        UNLOCK();
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* v3 public API: console / ISO / ADB rescan / Hyper-V                 */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_console_open(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    char vmn[80], guid[48];
    if (is_hv) {
        hv_vm_name_of(st, vmn, (int)sizeof(vmn));
        nx_strlcpy(guid, st->vm_guid, sizeof(guid));
    }
    int vnc_port = st->vnc_port;
    UNLOCK();

    if (!is_hv) {
        engine_log(NEXUS_LOG_INFO,
                   "console: QEMU backend - VNC 127.0.0.1:%d", vnc_port);
        return 0;
    }
#ifdef _WIN32
    int rc = nx_hv_open_console(vmn, guid);
    if (rc != NX_HV_OK) {
        engine_log(NEXUS_LOG_ERROR,
                   "vmconnect not found - install Hyper-V management tools");
        return -1;
    }
    engine_event_log(id, NEXUS_LOG_INFO, "vmconnect console opened");
    return 0;
#else
    (void)vmn; (void)guid;
    return -1;
#endif
}

NEXUS_API int nexus_iso_eject(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    if (!st) { UNLOCK(); return -1; }
    bool is_hv = st->config.backend == NEXUS_BACKEND_HYPERV;
    char vmn[80];
    if (is_hv) hv_vm_name_of(st, vmn, (int)sizeof(vmn));
    UNLOCK();

    if (!is_hv) {
        engine_log(NEXUS_LOG_INFO,
                   "ISO eject is Hyper-V only (QEMU boots disk directly)");
        return 0;
    }
#ifdef _WIN32
    int rc = nx_hv_detach_iso(vmn);
    if (rc == NX_HV_OK) {
        engine_event_log(id, NEXUS_LOG_INFO, "install ISO ejected");
        return 0;
    }
    if (rc == NX_HV_ERR_NOTFOUND)
        return 0;                      /* VM or drive absent: nothing to do */
    return -1;
#else
    (void)vmn;
    return -1;
#endif
}

NEXUS_API int nexus_adb_rescan(int id)
{
    if (!g_initialized) return -1;
    LOCK();
    NxStoredInstance *st = nx_store_find(&g_store, id);
    NxRuntime *rt = rt_find(id);
    if (!st || !rt) { UNLOCK(); return -1; }
    if (!st->config.enable_adb) { UNLOCK(); return -1; }
    if (rt->pid == 0 && rt->state != NEXUS_STATE_RUNNING) { UNLOCK(); return -1; }
    UNLOCK();

    /* Force a fresh discovery: drop the cached serial, then re-ensure. */
    LOCK();
    rt = rt_find(id);
    if (rt) {
        rt->adb_ready = false;
        rt->adb_serial[0] = '\0';
    }
    UNLOCK();

    if (ensure_adb(id) != 0) {
        engine_event_log(id, NEXUS_LOG_WARN,
            "ADB rescan failed - is 'ADB over network' enabled in the "
            "guest developer options?");
        return -1;
    }
    engine_event_log(id, NEXUS_LOG_INFO, "ADB endpoint rediscovered");
    return 0;
}

NEXUS_API int nexus_hyperv_status(char *report, int report_len)
{
    if (!report || report_len <= 0) return -1;
    report[0] = '\0';
#ifdef _WIN32
    return nx_hv_doctor(report, report_len);
#else
    nx_snfmt(report, report_len,
             "Hyper-V backend: Windows only (this build runs on Linux).\r\n");
    return 0;
#endif
}

NEXUS_API int nexus_hyperv_enable(char *out, int out_len)
{
#ifdef _WIN32
    int rc = nx_hv_enable(out, out_len);
    engine_log(NEXUS_LOG_INFO, "Hyper-V enablement requested (rc=%d)", rc);
    return rc == NX_HV_OK ? 0 : -1;
#else
    if (out && out_len > 0)
        nx_snfmt(out, out_len, "Hyper-V is only available on Windows.\r\n");
    return -1;
#endif
}

NEXUS_API int nexus_hyperv_cleanup(void)
{
    if (!g_initialized) return -1;
#ifdef _WIN32
    NxHvVmInfo vms[64];
    int n = nx_hv_vm_list_all(vms, 64);
    if (n < 0) return -1;

    char expected[NEXUS_MAX_INSTANCES][80];
    int en = 0;
    LOCK();
    for (int i = 0; i < g_store.count && en < NEXUS_MAX_INSTANCES; i++)
        nx_hv_vm_name(expected[en++], 80,
                      g_store.items[i].id, g_store.items[i].config.name);
    UNLOCK();

    int removed = 0;
    for (int i = 0; i < n; i++) {
        bool known = false;
        for (int j = 0; j < en && !known; j++)
            known = strcmp(vms[i].name, expected[j]) == 0;
        if (known) continue;
        if (nx_hv_vm_delete(vms[i].name, true) == NX_HV_OK) {
            engine_log(NEXUS_LOG_INFO,
                       "hyperv cleanup: removed orphan VM %s", vms[i].name);
            removed++;
        }
    }
    return removed;
#else
    return 0;
#endif
}

/* ------------------------------------------------------------------ */
/* Logs & diagnostics                                                  */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_read_events(int id, char *out, int out_len, int tail_lines)
{
    if (!out || out_len <= 0) return -1;
    out[0] = '\0';
    if (tail_lines <= 0) tail_lines = 20;
    char path[NEXUS_MAX_PATH];
    event_log_path(id, path, sizeof(path));

    /* Heap buffer: 512 KiB is too large for a stack frame, and a static
     * would corrupt when two threads read events concurrently. */
    char *big = (char *)malloc(512 * 1024);
    if (!big) return -1;
    long n = nx_read_file(path, big, 512 * 1024);
    if (n <= 0) {
        free(big);
        return 0; /* no events yet is success, empty output */
    }

    /* Walk backwards to find the start of the last N lines. */
    int lines = 0;
    long start = 0;
    for (long i = n - 1; i >= 0; i--) {
        if (big[i] == '\n') {
            lines++;
            if (lines >= tail_lines) { start = i + 1; break; }
        }
        if (i == 0) start = 0;
    }
    long len = n - start;
    if (len >= out_len) len = out_len - 1;
    memcpy(out, big + start, (size_t)len);
    out[len] = '\0';
    free(big);
    return 0;
}

NEXUS_API void nexus_set_log_fn(NexusLogFn fn) { g_log_fn = fn; }
NEXUS_API void nexus_set_state_fn(NexusStateFn fn) { g_state_fn = fn; }

NEXUS_API int nexus_doctor(char *report, int report_len)
{
    if (!report || report_len <= 0) return -1;
    int mask = nx_launch_doctor(report, report_len);

#ifdef _WIN32
    /* v3: the Hyper-V environment decides the default backend's health. */
    {
        char hvrep[4096];
        nx_hv_doctor(hvrep, (int)sizeof(hvrep));
        nx_strlcat(report, hvrep, (size_t)report_len);
    }
#endif

    char adb_exe[NEXUS_MAX_PATH];
    bool adb_ok = nx_adb_available(adb_exe, sizeof(adb_exe));

    char tail[640];
    nx_snfmt(tail, sizeof(tail),
             "  [%s] adb             : %s\r\n"
             "  [OK ] data directory : %s\r\n"
             "  default backend      : %s%s\r\n"
             "  instances stored     : %d\r\n"
             "  default ISO          : %s\r\n"
             "  manager version      : v%s\r\n",
             adb_ok ? "OK " : "X  ",
             adb_ok ? adb_exe : "not found (install platform-tools)",
             nx_util_data_dir_raw(),
             nexus_backend_name(nexus_get_default_backend()),
             g_store.default_backend == NEXUS_BACKEND_AUTO ? " (auto)" : "",
             g_initialized ? g_store.count : 0,
             g_store.default_iso[0] ? g_store.default_iso
                                    : "(none - run: nexus image import)",
             NEXUS_VERSION_STRING);
    nx_strlcat(report, tail, (size_t)report_len);
    if (adb_ok) mask |= 0x4;
    return mask;
}
