/*
 * Nexus - Process Manager
 * Safe child process lifecycle WITHOUT system()/popen.
 *   - argv-array spawn (no shell -> no injection, ever)
 *   - Windows: CreateProcessW + CREATE_NO_WINDOW + Job Object (kill-on-close)
 *   - Linux:   posix_spawn + process group
 *   - non-blocking liveness / wait
 *   - graceful terminate (signal, then force after grace_ms)
 *   - priority control + memory trim + CPU/RAM sampling
 */

#ifndef NEXUS_PROCESS_MANAGER_H
#define NEXUS_PROCESS_MANAGER_H

#include <stdint.h>
#include <stdbool.h>
#include "nexus_core.h"

typedef struct {
    uint64_t pid;                 /* OS process id, 0 = invalid          */
#ifdef _WIN32
    void    *h_process;           /* HANDLE, owned                       */
    void    *h_job;               /* Job object handle (Windows only)    */
#else
    int      dummy;               /* keep struct non-empty               */
#endif
    char     exe[NEXUS_MAX_PATH]; /* resolved executable used to spawn   */
} NxProcess;

/* Spawn exe with NULL-terminated argv (argv[0] = program name).
 * Flags: NX_SPAWN_DETACHED - detached from parent console (Windows:
 * CREATE_NO_WINDOW + DETACHED_PROCESS; Linux: setsid).
 * Returns 0 ok, -1 spawn failed (errno-ish), -2 bad args. */
#define NX_SPAWN_NONE      0
#define NX_SPAWN_DETACHED  1
#define NX_SPAWN_LOW_PRIORITY 2

int nx_proc_spawn(const char *exe, char *const argv[], int flags, NxProcess *out);

/* Attach to an existing pid (for adoption of QEMU found via pidfile).
 * Windows: opens handle with PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE|
 * PROCESS_TERMINATE|PROCESS_SET_QUOTA|PROCESS_VM_READ. 0 ok. */
int nx_proc_attach(uint64_t pid, NxProcess *out);

/* 1 = alive, 0 = exited, -1 = invalid handle. Non-blocking. */
int nx_proc_alive(const NxProcess *p);

/* Wait up to timeout_ms for exit. 1 = exited, 0 = still running, -1 = err. */
int nx_proc_wait(const NxProcess *p, int timeout_ms);

/* Graceful stop: Windows PostMessage WM_CLOSE is not applicable to console
 * children -> this sends TerminateProcess / SIGTERM, waits grace_ms, then
 * force-kills. QEMU is told to powerdown via QMP by the caller first.
 * 0 = terminated. */
int nx_proc_terminate(NxProcess *p, int grace_ms);

/* Force kill immediately. 0 ok. */
int nx_proc_kill(NxProcess *p);

/* Lower/restore scheduling priority (eco mode).
 * Windows: BELOW_NORMAL_PRIORITY_CLASS. Linux: setpriority(+5).
 * 0 ok. */
int nx_proc_set_priority_low(const NxProcess *p, bool low);

/* v3.2 Game Boost: raise/restore scheduling priority.
 * Windows: HIGH_PRIORITY_CLASS (never REALTIME - that starves the OS
 * and the GPU/audio stack and makes games stutter). Linux: nice -5,
 * best effort (unprivileged callers without CAP_SYS_NICE keep 0 -
 * not an error, the caller reports "partial").
 * 0 ok, -1 bad handle/args. */
int nx_proc_set_priority_high(const NxProcess *p, bool high);

/* Trim child working set (Windows K32EmptyWorkingSet; Linux: no-op, returns 0).
 * 0 ok. */
int nx_proc_trim_memory(const NxProcess *p);

/* Sample CPU% (of one core) and RAM MB of child. cpu may be NULL.
 * First call initializes baseline. 0 ok, -1 = proc gone. */
int nx_proc_cpu_ram(const NxProcess *p, double *cpu_percent, uint64_t *ram_mb);

/* Release handles (does not kill). */
void nx_proc_close(NxProcess *p);

/* Resolve an external tool: returns 0 and fills full path if found.
 * Search order: 1) env NEXUS_QEMU_DIR / NEXUS_ADB_DIR (for qemu/adb),
 * 2) <data_dir>/tools/<name>, 3) PATH lookup (safe _wexecvp-free manual
 * scan of getenv("PATH") entries with nx_file_exists check).
 * name examples: "qemu-system-x86_64" (".exe" appended on Windows),
 * "qemu-img", "adb". */
int nx_tool_find(const char *name, char *out, int out_len);

#endif /* NEXUS_PROCESS_MANAGER_H */
