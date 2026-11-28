/*
 * Nexus Android Emulator - Core Public API (v3.1.0)
 * Ultra-lightweight, high-stability Android emulator manager.
 * v3: dual backend - Hyper-V (native Windows hypervisor, no QEMU needed)
 *     or QEMU (Linux default / optional Windows fallback).
 *
 * Design principles (v2 rewrite, kept in v3):
 *   - Single source of truth: the C engine owns instances.json on disk.
 *   - No system()/popen anywhere: all child processes spawn via argv arrays
 *     (Hyper-V is driven through powershell.exe argv spawns, never a shell).
 *   - All network services (VNC/QMP/ADB) bind to 127.0.0.1 only, or reach
 *     the guest over the host-private Hyper-V NAT subnet.
 *   - "Treo" (long-running AFK) is a first-class feature: watchdog thread,
 *     crash auto-restart with backoff, anti-idle keep-alive, daily restart.
 *   - Cross-platform: Windows (Win32/MinGW) + Linux (POSIX), C11, no deps.
 *
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

#ifndef NEXUS_CORE_H
#define NEXUS_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include "input_turbo.h"   /* NxTurboInfo in NexusInstanceInfo (v3.1) */

#ifdef _WIN32
    #ifdef NEXUS_SHARED_BUILD
        #ifdef NEXUS_BUILDING_CORE
            #define NEXUS_API __declspec(dllexport)
        #else
            #define NEXUS_API __declspec(dllimport)
        #endif
    #else
        /* Static core (default): no import/export decoration needed. */
        #define NEXUS_API
    #endif
#else
    #define NEXUS_API __attribute__((visibility("default")))
#endif

/* ------------------------------------------------------------------ */
/* Version                                                             */
/* ------------------------------------------------------------------ */

#define NEXUS_VERSION_MAJOR 3
#define NEXUS_VERSION_MINOR 3
#define NEXUS_VERSION_PATCH 0
#define NEXUS_VERSION_STRING "3.3.0"
#define NEXUS_APP_NAME       "Nexus Android Emulator"
#define NEXUS_APP_SLUG       "nexus"

/* ------------------------------------------------------------------ */
/* Limits                                                              */
/* ------------------------------------------------------------------ */

#define NEXUS_MAX_INSTANCES        64
#define NEXUS_MAX_NAME             64
#define NEXUS_MAX_PATH             1024
#define NEXUS_MAX_ERR              160
#define NEXUS_ADB_PORT_BASE        5556   /* even numbers upward        */
#define NEXUS_ADB_PORT_MAX         5750
#define NEXUS_VNC_PORT_BASE        5901
#define NEXUS_VNC_PORT_MAX         5999
#define NEXUS_QMP_PORT_BASE        4444
#define NEXUS_QMP_PORT_MAX         4544
#define NEXUS_DEFAULT_RAM_MB       2048
#define NEXUS_DEFAULT_CPUS         2
#define NEXUS_DEFAULT_STORAGE_GB   16

/* ------------------------------------------------------------------ */
/* Enums                                                               */
/* ------------------------------------------------------------------ */

typedef enum {
    NEXUS_STATE_STOPPED = 0,
    NEXUS_STATE_STARTING,
    NEXUS_STATE_RUNNING,
    NEXUS_STATE_PAUSED,
    NEXUS_STATE_STOPPING,
    NEXUS_STATE_ERROR,
    NEXUS_STATE_RESTARTING
} NexusInstanceState;

typedef enum {
    NEXUS_PROFILE_ECO = 0,       /* low priority, minimal cores          */
    NEXUS_PROFILE_BALANCED,      /* default                              */
    NEXUS_PROFILE_PERFORMANCE,   /* high priority, more cores            */
    NEXUS_PROFILE_TREO           /* balanced + watchdog + keep-alive     */
} NexusPerfProfile;

/* ------------------------------------------------------------------ */
/* Virtualization backend (v3)                                         */
/* ------------------------------------------------------------------ */

/* The instance config stores a CONCRETE backend (never AUTO after the
 * instance exists): "auto" is resolved once at creation time. This keeps
 * v2 instances (created before the field existed) on QEMU - their qcow2
 * disks are incompatible with Hyper-V - while new Windows instances get
 * Hyper-V with zero QEMU download. */
typedef enum {
    NEXUS_BACKEND_AUTO = 0,   /* creation-time only: Hyper-V on Windows,
                               * QEMU on Linux; never persisted            */
    NEXUS_BACKEND_QEMU = 1,   /* external qemu-system-x86_64 + qemu-img   */
    NEXUS_BACKEND_HYPERV = 2  /* native Hyper-V VM (Windows only)         */
} NexusBackend;

/* Resolve AUTO for this build. NEXUS_BACKEND_HYPERV on Windows, QEMU on
 * everything else. */
int nexus_backend_default_for_os(void);

/* ------------------------------------------------------------------ */
/* Instance configuration (persisted)                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    char     name[NEXUS_MAX_NAME];       /* validated charset            */
    char     android_version[16];        /* "9.0", "11.0", ...           */
    int      cpu_cores;                  /* 1..8                         */
    int      ram_mb;                     /* 512..8192                    */
    int      storage_gb;                 /* 4..128                       */
    int      width, height;              /* resolution                   */
    int      dpi;                        /* 120..640                     */
    NexusPerfProfile profile;
    int      backend;                    /* NexusBackend (concrete 1|2)  */

    /* booleans */
    bool     headless;                   /* no VNC window (treo farms)   */
    bool     enable_adb;                 /* ADB port forwarding          */
    bool     treo_mode;                  /* master switch for stability  */
    bool     auto_restart;               /* restart on crash (backoff)   */
    bool     keep_alive;                 /* anti-idle input              */
    bool     low_priority;               /* background priority          */
    bool     input_turbo;                /* v3.1: sendevent fast input   */
    bool     game_boost;                 /* v3.2: high prio + guest tune */

    /* Hyper-V: manual ADB endpoint override ("192.168.77.50"). Empty =
     * auto-discover the guest IP by MAC. Ignored by the QEMU backend. */
    char     adb_ip[64];

    /* treo tuning */
    int      keep_alive_interval_sec;    /* 10..3600, default 60         */
    int      daily_restart_hour;         /* 0..23, -1 = disabled         */
    int      max_restarts;               /* per-instance cap, 0=unlimited*/
} NexusInstanceConfig;

/* ------------------------------------------------------------------ */
/* Instance runtime info                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    int                  id;             /* stable, persisted            */
    NexusInstanceState   state;
    NexusInstanceConfig  config;

    uint64_t             pid;            /* QEMU pid / Hyper-V vmwp pid  */
    int                  adb_port;
    int                  vnc_port;
    int                  qmp_port;

    /* Hyper-V runtime extras (v3) */
    char                 vm_guid[48];    /* Hyper-V VMId, "" if none/QEMU*/
    char                 guest_ip[64];   /* last known guest IP (NAT)    */

    /* v3.1 turbo probe cache (persisted; refreshed after each start).
     * turbo_dev "" = not probed yet. See input_turbo.h. */
    char                 turbo_dev[NX_TURBO_DEV_MAX];
    int                  turbo_max_x, turbo_max_y;
    int                  screen_w, screen_h;

    /* live metrics (updated by watchdog) */
    double               cpu_usage;      /* percent of one core*100 avg  */
    uint64_t             ram_usage_mb;   /* QEMU process working set     */
    uint64_t             uptime_seconds;
    time_t               started_at;
    int                  restart_count;
    time_t               last_keep_alive;
    time_t               next_restart_ok; /* backoff gate                 */
    char                 last_error[NEXUS_MAX_ERR];
} NexusInstanceInfo;

/* ------------------------------------------------------------------ */
/* Event log entry                                                     */
/* ------------------------------------------------------------------ */

typedef enum {
    NEXUS_LOG_DEBUG = 0,
    NEXUS_LOG_INFO,
    NEXUS_LOG_WARN,
    NEXUS_LOG_ERROR
} NexusLogLevel;

typedef void (*NexusLogFn)(NexusLogLevel level, const char *msg);

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

NEXUS_API int         nexus_init(void);
NEXUS_API void        nexus_shutdown(void);
NEXUS_API const char *nexus_get_version(void);
NEXUS_API const char *nexus_get_data_dir(void);   /* valid after init    */

/* ------------------------------------------------------------------ */
/* Instance management                                                 */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_create_instance(const NexusInstanceConfig *cfg);   /* returns id >=1, or -1 */
NEXUS_API int nexus_delete_instance(int id);
NEXUS_API int nexus_start_instance(int id);       /* returns 0 ok        */
NEXUS_API int nexus_stop_instance(int id);        /* graceful            */
NEXUS_API int nexus_force_stop_instance(int id);
NEXUS_API int nexus_pause_instance(int id);       /* QMP stop            */
NEXUS_API int nexus_resume_instance(int id);      /* QMP cont            */
NEXUS_API int nexus_restart_instance(int id);
NEXUS_API int nexus_clone_instance(int src_id, const char *new_name);
NEXUS_API int nexus_set_config(int id, const NexusInstanceConfig *cfg);
NEXUS_API int nexus_get_instance_info(int id, NexusInstanceInfo *out);
NEXUS_API int nexus_list_instances(NexusInstanceInfo *out, int max);  /* count */
NEXUS_API int nexus_instance_count(void);

/* Batch operations (staggered to avoid I/O storms) */
NEXUS_API int nexus_batch_start(int delay_ms_between);
NEXUS_API int nexus_batch_stop(int force);

/* Treo */
NEXUS_API int nexus_set_treo_mode(int id, bool on);
NEXUS_API int nexus_keep_alive_now(int id);      /* inject one anti-idle input */

/* Backend control (v3) */
NEXUS_API int  nexus_set_default_backend(int backend); /* store persisted    */
NEXUS_API int  nexus_get_default_backend(void);        /* concrete (resolved)*/
NEXUS_API const char *nexus_backend_name(int backend); /* "qemu"/"hyperv"   */
/* Open the instance console window: Hyper-V -> vmconnect.exe, QEMU -> prints
 * the VNC endpoint (no window is opened). 0 ok. */
NEXUS_API int  nexus_console_open(int id);
/* Hyper-V: eject the install ISO (also automatic on every non-install
 * start). QEMU: no-op. 0 ok. */
NEXUS_API int  nexus_iso_eject(int id);
/* Hyper-V: re-discover the guest ADB endpoint (MAC->IP, subnet scan) and
 * reconnect adb. 0 ok. */
NEXUS_API int  nexus_adb_rescan(int id);
/* Hyper-V deep environment report (module, hypervisor, admin, vmconnect,
 * switch, edition). Writes multi-line human text. Returns bitmask. */
NEXUS_API int  nexus_hyperv_status(char *report, int report_len);
/* Launch the elevated Hyper-V enablement (UAC prompt; reboot required).
 * out receives the human summary. 0 = elevation launched. */
NEXUS_API int  nexus_hyperv_enable(char *out, int out_len);
/* Remove NEXUS-* Hyper-V VMs that have no instance in the store (orphans
 * from deleted instances). Returns count removed, -1 on error. */
NEXUS_API int  nexus_hyperv_cleanup(void);

/* ------------------------------------------------------------------ */
/* Images & disks                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char path[NEXUS_MAX_PATH];
    char name[64];
    uint64_t size_bytes;
} NexusImageInfo;

NEXUS_API int nexus_image_list(NexusImageInfo *out, int max);          /* count */
NEXUS_API int nexus_image_set_default(const char *iso_path);
NEXUS_API int nexus_image_prepare_disk(int id);   /* qemu-img create    */
NEXUS_API int nexus_image_install_boot(int id);   /* next start = ISO install */

/* ------------------------------------------------------------------ */
/* Control & capture                                                   */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_screenshot(int id, const char *png_path);   /* QMP screendump */
NEXUS_API int nexus_screenshot_fast(int id, const char *bmp_path); /* v3.1: raw screencap -> BMP (2-4x faster) */
NEXUS_API int nexus_adb_command(int id, const char *args, char *out, int out_len);
NEXUS_API int nexus_install_apk(int id, const char *apk_path);
NEXUS_API int nexus_uninstall_app(int id, const char *package);

/* Input injection (ADB-backed, real) */
NEXUS_API int nexus_input_tap(int id, int x, int y);
NEXUS_API int nexus_input_swipe(int id, int x1, int y1, int x2, int y2, int dur_ms);
NEXUS_API int nexus_input_key(int id, int keycode);
NEXUS_API int nexus_input_text(int id, const char *text);
NEXUS_API int nexus_set_location(int id, double lat, double lon);

/* v3.1 input turbo (sendevent fast path; see input_turbo.h). Persisted
 * per instance. Default ON for instances CREATED on v3.1+ (the engine
 * sets it in nexus_create_instance); instances loaded from older store
 * files stay OFF until "nexus turbo <id> on". */
NEXUS_API int nexus_set_turbo(int id, int enabled);   /* 1 on / 0 off    */
NEXUS_API int nexus_get_turbo(int id);                /* 1/0, -1 unknown */

/* ------------------------------------------------------------------ */
/* Game Boost (v3.2)                                                   */
/* ------------------------------------------------------------------ */

/* One switch, two halves (both best-effort, both honest in the log):
 *   host  - VM process priority HIGH (Win) / nice -5 (Linux, may be
 *           denied for unprivileged users; the engine logs it).
 *   guest - one adb shell line: animation scales 0, Doze off, sustained
 *           performance mode on (Android 11+), screen stays awake.
 *           Non-Android guests simply reject the line (logged WARN) -
 *           the host half of the boost stays active.
 * Persisted per instance and re-applied on every start.
 * nexus_set_boost returns 0 when the flag was stored (hard fail -1);
 * nexus_get_boost returns 1/0, -1 unknown instance. */
NEXUS_API int nexus_set_boost(int id, int enabled);    /* 1 on / 0 off    */
NEXUS_API int nexus_get_boost(int id);                 /* 1/0, -1 unknown */

/* Live perf snapshot (host CPU/RAM of the VM process, uptime, config,
 * turbo/boost state, guest loadavg + MemAvailable when ADB is up).
 * Writes a bounded multi-line report into out. 0 ok, -1 not running /
 * unknown instance (out still gets a short reason when possible). */
NEXUS_API int nexus_perf_report(int id, char *out, int out_len);

/* ------------------------------------------------------------------ */
/* Snapshots (v3.2): save the whole VM state, restore it later         */
/* ------------------------------------------------------------------ */

/* Tag policy: [A-Za-z0-9._-]{1,32}, not starting with '-'. QEMU stores
 * internal snapshots inside the qcow2 disk (savevm); Hyper-V uses
 * Checkpoint-VM. 0 ok, -1 error (instance unknown, VM not running for
 * save, tag invalid, or the backend refused). */
NEXUS_API int nexus_snapshot_save(int id, const char *tag);
/* QEMU: pauses the VM, loadvm, resumes. Hyper-V: stops the VM, restores
 * the checkpoint, starts it again ("time travel", ~1 boot). 0 ok. */
NEXUS_API int nexus_snapshot_load(int id, const char *tag);
/* Delete one snapshot (disk space is reclaimed on the next GC by the
 * backend). 0 ok. */
NEXUS_API int nexus_snapshot_delete(int id, const char *tag);
/* Write one tag per line into out. Returns the count (0 = none), -1 on
 * error. */
NEXUS_API int nexus_snapshot_list(int id, char *out, int out_len);

/* ------------------------------------------------------------------ */
/* Macros (record/playback with real timing)                           */
/* ------------------------------------------------------------------ */

NEXUS_API int nexus_macro_record_start(int id);
NEXUS_API int nexus_macro_record_stop(int id, const char *save_name);
NEXUS_API int nexus_macro_play(int id, const char *macro_name, int repeat);

/* ------------------------------------------------------------------ */
/* Logs & diagnostics                                                  */
/* ------------------------------------------------------------------ */

NEXUS_API int  nexus_read_events(int id, char *out, int out_len, int tail_lines);
NEXUS_API void nexus_set_log_fn(NexusLogFn fn);
NEXUS_API int  nexus_doctor(char *report, int report_len);  /* env check */

/* Internal (used by watchdog + main): engine callbacks */
typedef void (*NexusStateFn)(int id, NexusInstanceState state);
NEXUS_API void nexus_set_state_fn(NexusStateFn fn);

#endif /* NEXUS_CORE_H */
