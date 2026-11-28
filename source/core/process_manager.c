/*
 * Nexus - Process Manager (implementation)
 * Copyright (c) 2026 Nexus Android Team - MIT License
 *
 * Child process lifecycle WITHOUT system()/popen()/cmd/shell -- ever.
 * All spawns go through argv arrays (CreateProcessW / posix_spawnp).
 *
 * Platform notes
 * --------------
 * Windows (MinGW-w64, _WIN32_WINNT >= 0x0601):
 *   - CreateProcessW with a hand-quoted UTF-16 command line built from a
 *     UTF-16 argv array (exe + argv[] converted via nx_utf8_to_utf16).
 *   - Child is created SUSPENDED, assigned to a Job Object with
 *     JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, then resumed: if the manager dies
 *     for any reason (crash, kill -9, power loss) the kernel closes our job
 *     handle and QEMU dies with it -- no orphaned VMs ("treo" stability).
 *   - DETACHED spawns use CREATE_NO_WINDOW|DETACHED_PROCESS|
 *     CREATE_BREAKAWAY_FROM_JOB so a parent job cannot capture the child.
 *
 * Linux (POSIX):
 *   - posix_spawnp() preferred; detached => POSIX_SPAWN_SETSID flag (glibc
 *     performs setsid() in its spawn helper). When only SETPGROUP exists we
 *     use that; when neither exists a fork+setsid+execvp fallback compiles.
 *   - Children we spawned are reaped inside nx_proc_alive() (waitpid with
 *     WNOHANG) so zombies never masquerade as "alive". Adopted (non-child)
 *     pids are probed with kill(pid, 0).
 *
 * Known, accepted limitations (documented for reviewers):
 *   - Linux pid reuse can theoretically fool the adopted-process liveness
 *     probe (kill(pid,0) on a recycled pid); spawned children are immune
 *     while unreaped because waitpid() is authoritative.
 *   - nx_proc_cpu_ram() keeps a small static per-pid baseline table guarded
 *     by a spinlock; it is not distributed but is safe for the watchdog.
 *   - Windows: no parent-death signal equivalent needed -- the Job Object
 *     covers it. Linux has no job equivalent; an orphaned QEMU keeps running
 *     (callers persist pids and can re-attach/kill on restart).
 */

#ifndef _WIN32
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE           /* POSIX_SPAWN_SETSID (glibc ext) + friends */
#  endif
#endif

#include "process_manager.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <errno.h>
#include <wchar.h>

#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0601   /* Windows 7+ (build normally sets this)  */
#  endif
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <psapi.h>
#  ifndef ERROR_NO_BREAKAWAY
#    define ERROR_NO_BREAKAWAY 0x217L  /* some MinGW-w64 headers lack it */
#  endif
#else
#  include <unistd.h>
#  include <signal.h>
#  include <time.h>
#  include <sched.h>
#  include <spawn.h>
#  include <fcntl.h>
#  include <sys/wait.h>
#  include <sys/resource.h>
#  include <sys/stat.h>
   extern char **environ;         /* POSIX; some strict modes hide it        */
#endif

/* Defined in util.c but not declared in util.h (internal core helper). */
extern const char *nx_util_data_dir_raw(void);

/* ------------------------------------------------------------------ */
/* Internal limits                                                     */
/* ------------------------------------------------------------------ */

#define NX_PROC_MAX_ARGS  512     /* sane cap; QEMU uses ~60               */
#define NX_CPU_BASE_MAX   128     /* per-pid CPU sampling baselines        */

/* ------------------------------------------------------------------ */
/* CPU/RAM sampling baseline table (shared by both platforms)          */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t pid;
    uint64_t cpu_ms;              /* cumulative process CPU time, ms       */
    uint64_t wall_ms;             /* monotonic wall clock at sample, ms    */
} NxCpuBaseline;

static NxCpuBaseline nx__cpu_base[NX_CPU_BASE_MAX];

#ifdef _WIN32
static LONG nx__cpu_base_lock = 0;
static void nx__cpu_lock(void)
{
    while (InterlockedCompareExchange(&nx__cpu_base_lock, 1, 0) != 0)
        Sleep(0);
}
static void nx__cpu_unlock(void)
{
    InterlockedExchange(&nx__cpu_base_lock, 0);
}
#else
static volatile int nx__cpu_base_lock = 0;
static void nx__cpu_lock(void)
{
    while (!__sync_bool_compare_and_swap(&nx__cpu_base_lock, 0, 1))
        sched_yield();
}
static void nx__cpu_unlock(void)
{
    __sync_lock_release(&nx__cpu_base_lock);
}
#endif

static int nx__cpu_base_get(uint64_t pid, uint64_t *cpu_ms, uint64_t *wall_ms)
{
    for (int i = 0; i < NX_CPU_BASE_MAX; i++) {
        if (nx__cpu_base[i].pid == pid) {
            *cpu_ms  = nx__cpu_base[i].cpu_ms;
            *wall_ms = nx__cpu_base[i].wall_ms;
            return 1;
        }
    }
    return 0;
}

static void nx__cpu_base_put(uint64_t pid, uint64_t cpu_ms, uint64_t wall_ms)
{
    int slot = -1;
    for (int i = 0; i < NX_CPU_BASE_MAX; i++) {
        if (nx__cpu_base[i].pid == pid) { slot = i; break; }
        if (slot < 0 && nx__cpu_base[i].pid == 0) slot = i;
    }
    if (slot < 0)
        slot = (int)(pid % NX_CPU_BASE_MAX);      /* full: evict deterministically */
    nx__cpu_base[slot].pid     = pid;
    nx__cpu_base[slot].cpu_ms  = cpu_ms;
    nx__cpu_base[slot].wall_ms = wall_ms;
}

static void nx__cpu_base_clear(uint64_t pid)
{
    if (pid == 0) return;
    nx__cpu_lock();
    for (int i = 0; i < NX_CPU_BASE_MAX; i++) {
        if (nx__cpu_base[i].pid == pid)
            nx__cpu_base[i].pid = 0;
    }
    nx__cpu_unlock();
}

/* ------------------------------------------------------------------ */
/* Small shared helpers                                                */
/* ------------------------------------------------------------------ */

static void nx__sleep_ms(int ms)
{
    if (ms <= 0) return;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* getenv returning a malloc'd UTF-8 copy (Windows-safe for non-ASCII PATH).
 * Returns NULL when unset or empty. */
static char *nx__getenv_dup(const char *name)
{
#ifdef _WIN32
    wchar_t wname[64];
    int wn = 0;
    for (; name[wn] != '\0' && wn < 63; wn++)
        wname[wn] = (wchar_t)(unsigned char)name[wn];
    if (name[wn] != '\0') return NULL;             /* name too long */
    wname[wn] = L'\0';

    DWORD need = GetEnvironmentVariableW(wname, NULL, 0);
    if (need < 2) return NULL;                     /* unset or empty */
    wchar_t *wval = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!wval) return NULL;
    DWORD got = GetEnvironmentVariableW(wname, wval, need);
    if (got == 0 || got >= need) { free(wval); return NULL; }

    int nbytes = WideCharToMultiByte(CP_UTF8, 0, wval, -1, NULL, 0, NULL, NULL);
    if (nbytes <= 0) { free(wval); return NULL; }
    char *val = (char *)malloc((size_t)nbytes);
    if (!val) { free(wval); return NULL; }
    if (WideCharToMultiByte(CP_UTF8, 0, wval, -1, val, nbytes, NULL, NULL) <= 0) {
        free(val); free(wval); return NULL;
    }
    free(wval);
    return val;
#else
    const char *v = getenv(name);
    if (!v || !v[0]) return NULL;
    size_t n = strlen(v) + 1;
    char *val = (char *)malloc(n);
    if (!val) return NULL;
    memcpy(val, v, n);
    return val;
#endif
}

/* ================================================================== */
/* Windows-only helpers                                                */
/* ================================================================== */
#ifdef _WIN32

/* PSAPI linkage: with _WIN32_WINNT >= 0x0601 the headers default to
 * PSAPI_VERSION 2 and expose the K32* names in kernel32 (psapi.h maps the
 * classic names to K32* via macros). With PSAPI_VERSION 1 the classic names
 * are real functions exported from psapi.dll. Support both configurations;
 * the mandated build (0x0601, link psapi) uses K32* directly. */
#ifdef GetProcessMemoryInfo
#  define NX_PM_GetProcessMemoryInfo K32GetProcessMemoryInfo
#else
#  define NX_PM_GetProcessMemoryInfo GetProcessMemoryInfo
#endif
#ifdef EmptyWorkingSet
#  define NX_PM_EmptyWorkingSet K32EmptyWorkingSet
#else
#  define NX_PM_EmptyWorkingSet EmptyWorkingSet
#endif

/* Does this argument need double quotes on a Windows command line? */
static int nx__win_arg_needs_quotes(const wchar_t *arg)
{
    if (arg[0] == L'\0') return 1;
    for (const wchar_t *p = arg; *p != L'\0'; p++) {
        if (*p == L' ' || *p == L'\t' || *p == L'\n' || *p == L'\r' ||
            *p == L'\v' || *p == L'"')
            return 1;
    }
    return 0;
}

/* Length (wchar units, NUL excluded) of arg in quoted command-line form.
 * Implements the MSDN "Parsing C Command-Line Arguments" rules:
 *   - 2n backslashes + '"'  -> n backslashes, quote toggles
 *   - 2n+1 backslashes + '"'<-> n backslashes + literal quote
 *   - trailing backslashes double up before the closing quote
 */
static size_t nx__win_quoted_len(const wchar_t *arg)
{
    const int quote = nx__win_arg_needs_quotes(arg);
    size_t n = 0;
    if (quote) n++;
    const wchar_t *p = arg;
    while (*p != L'\0') {
        size_t nbs = 0;
        while (*p == L'\\') { nbs++; p++; }
        if (*p == L'"')
            nbs = nbs * 2 + 1;                 /* escaped quote doubles the bs */
        else if (*p == L'\0' && quote)
            nbs *= 2;                          /* bs run into closing quote   */
        n += nbs;
        if (*p == L'"') { n++; p++; }
        else if (*p != L'\0') { n++; p++; }
    }
    if (quote) n++;
    return n;
}

/* Write arg at dst[*pos] in quoted form; caller sized the buffer with
 * nx__win_quoted_len(). Updates *pos. */
static void nx__win_write_quoted(const wchar_t *arg, wchar_t *dst, size_t *pos)
{
    const int quote = nx__win_arg_needs_quotes(arg);
    size_t n = *pos;
    if (quote) dst[n++] = L'"';
    const wchar_t *p = arg;
    while (*p != L'\0') {
        size_t nbs = 0;
        while (*p == L'\\') { nbs++; p++; }
        if (*p == L'"')
            nbs = nbs * 2 + 1;
        else if (*p == L'\0' && quote)
            nbs *= 2;
        for (size_t k = 0; k < nbs; k++) dst[n++] = L'\\';
        if (*p == L'"') { dst[n++] = L'"'; p++; }
        else if (*p != L'\0') { dst[n++] = *p; p++; }
    }
    if (quote) dst[n++] = L'"';
    *pos = n;
}

/* FILETIME (100ns units since 1601) -> milliseconds. */
static uint64_t nx__win_ft_ms(const FILETIME *ft)
{
    uint64_t t = (uint64_t)ft->dwLowDateTime | ((uint64_t)ft->dwHighDateTime << 32);
    return t / 10000ULL;
}

#endif /* _WIN32 */

/* ================================================================== */
/* nx_proc_spawn                                                       */
/* ================================================================== */

int nx_proc_spawn(const char *exe, char *const argv[], int flags, NxProcess *out)
{
    if (!exe || !exe[0] || !argv || !argv[0] || !out)
        return -2;                              /* bad args */

    int argc = 0;
    while (argv[argc] != NULL) {
        if (argc >= NX_PROC_MAX_ARGS)
            return -2;
        argc++;
    }

    memset(out, 0, sizeof(*out));

#ifdef _WIN32
    /* ---- 1. Convert exe + argv into one UTF-16 block (argv array). ---- */
    size_t wtotal = (size_t)strlen(exe) + 1;
    for (int i = 0; i < argc; i++)
        wtotal += strlen(argv[i]) + 1;          /* UTF-16 units <= UTF-8 bytes */

    wchar_t  *wbuf  = (wchar_t *)malloc(wtotal * sizeof(wchar_t));
    wchar_t **wargs = (wchar_t **)malloc(((size_t)argc + 1) * sizeof(wchar_t *));
    if (!wbuf || !wargs) { free(wbuf); free(wargs); return -1; }

    size_t off = 0;
    for (int i = 0; i < argc; i++) {
        if (nx_utf8_to_utf16(argv[i], wbuf + off, (int)(wtotal - off)) < 0) {
            free(wbuf); free(wargs); return -1;
        }
        wargs[i] = wbuf + off;
        off += wcslen(wbuf + off) + 1;
    }
    wargs[argc] = NULL;

    wchar_t *wexe = wbuf + off;                 /* exe lives at the tail */
    if (nx_utf8_to_utf16(exe, wexe, (int)(wtotal - off)) < 0) {
        free(wbuf); free(wargs); return -1;
    }

    /* ---- 2. Build the quoted UTF-16 command line (argv[0] = prog name). ---- */
    size_t cmdcap = 4;
    for (int i = 0; i < argc; i++)
        cmdcap += nx__win_quoted_len(wargs[i]) + 2;   /* arg + separator */
    wchar_t *wcmd = (wchar_t *)malloc(cmdcap * sizeof(wchar_t));
    if (!wcmd) { free(wbuf); free(wargs); return -1; }

    size_t pos = 0;
    for (int i = 0; i < argc; i++) {
        if (i > 0) wcmd[pos++] = L' ';
        nx__win_write_quoted(wargs[i], wcmd, &pos);
    }
    wcmd[pos] = L'\0';

    /* ---- 3. Job object: QEMU dies if the manager dies (crash safety). ---- */
    HANDLE hjob = CreateJobObjectW(NULL, NULL);
    if (hjob != NULL) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION ji;
        memset(&ji, 0, sizeof(ji));
        ji.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(hjob, JobObjectExtendedLimitInformation,
                                     &ji, sizeof(ji))) {
            CloseHandle(hjob);
            hjob = NULL;                        /* spawn without job linkage */
        }
    }

    DWORD cflags = CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED;
    if (flags & NX_SPAWN_DETACHED)
        cflags |= CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_BREAKAWAY_FROM_JOB;
    if (flags & NX_SPAWN_LOW_PRIORITY)
        cflags |= BELOW_NORMAL_PRIORITY_CLASS;

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);

    /* No shell, no cmd, no quoting tricks: argv array -> command line only. */
    BOOL ok = CreateProcessW(wexe,             /* lpApplicationName (UTF-16)   */
                             wcmd,             /* lpCommandLine (quoted UTF-16)*/
                             NULL, NULL, FALSE,
                             cflags,
                             NULL,             /* inherit parent environment   */
                             NULL,             /* inherit parent working dir   */
                             &si, &pi);
    if (!ok && (cflags & CREATE_BREAKAWAY_FROM_JOB) != 0 &&
        GetLastError() == ERROR_NO_BREAKAWAY) {
        /* Parent itself lives in a job that forbids breakaway; the flag has
         * no effect when the parent is not in a job, so this only triggers
         * in the nested-job case. Retry without it. */
        cflags &= ~(DWORD)CREATE_BREAKAWAY_FROM_JOB;
        ok = CreateProcessW(wexe, wcmd, NULL, NULL, FALSE, cflags,
                            NULL, NULL, &si, &pi);
    }
    if (!ok) {
        if (hjob) CloseHandle(hjob);
        free(wbuf); free(wargs); free(wcmd);
        return -1;
    }

    /* ---- 4. Job assignment before the child runs a single instruction ---- */
    if (hjob != NULL && !AssignProcessToJobObject(hjob, pi.hProcess)) {
        /* e.g. Win7 flat-job restriction: keep the child, drop the job. */
        CloseHandle(hjob);
        hjob = NULL;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    out->pid       = (uint64_t)pi.dwProcessId;
    out->h_process = pi.hProcess;               /* owned; freed in nx_proc_close */
    out->h_job     = hjob;                      /* owned; kill-on-close          */
    nx_strlcpy(out->exe, exe, sizeof(out->exe));

    free(wbuf); free(wargs); free(wcmd);
    return 0;

#else /* ---------------------------------------------------------------- */
    /* POSIX: posix_spawnp with attrs; never a shell.                       */
    const int detached = (flags & NX_SPAWN_DETACHED) != 0;
    pid_t pid = -1;

#if defined(POSIX_SPAWN_SETSID) || defined(POSIX_SPAWN_SETPGROUP)
    posix_spawnattr_t attr;
    if (posix_spawnattr_init(&attr) != 0)
        return -1;
    short sflags = 0;
#ifdef POSIX_SPAWN_SETSID
    /* glibc: setting the flag makes the spawn helper call setsid(). */
    if (detached)
        sflags |= (short)POSIX_SPAWN_SETSID;
#endif
#if defined(POSIX_SPAWN_SETPGROUP)
    if (detached && sflags == 0 &&
        posix_spawnattr_setpgroup(&attr, 0) == 0)
        sflags |= (short)POSIX_SPAWN_SETPGROUP;     /* new process group */
#endif
    if (sflags != 0 && posix_spawnattr_setflags(&attr, sflags) != 0) {
        posix_spawnattr_destroy(&attr);
        return -1;
    }

    /*
     * A detached daemon must NOT hold the parent's stdio pipes open:
     * redirect stdin/stdout/stderr to /dev/null via file actions.
     * Otherwise the caller (e.g. the CLI in a pipe) blocks forever
     * waiting for the pipe to close even after it exits.
     */
    posix_spawn_file_actions_t fa;
    bool fa_ok = posix_spawn_file_actions_init(&fa) == 0;
    if (fa_ok) {
        if (posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY,
                                             0) != 0)
            fa_ok = false;
        else if (posix_spawn_file_actions_addopen(&fa, 1, "/dev/null",
                                                  O_WRONLY, 0) != 0)
            fa_ok = false;
        else if (posix_spawn_file_actions_addopen(&fa, 2, "/dev/null",
                                                  O_WRONLY, 0) != 0)
            fa_ok = false;
    }

    int rc;
    if (fa_ok) {
        rc = posix_spawnp(&pid, exe, &fa, &attr, argv, environ);
        posix_spawn_file_actions_destroy(&fa);
    } else {
        rc = posix_spawnp(&pid, exe, NULL, &attr, argv, environ);
    }
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        errno = rc;                             /* posix_spawn returns errorno */
        return -1;
    }
#else
    /* Fallback for exotic POSIX systems without spawn attributes. */
    pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        /* child: no shell, direct exec of the argv array */
        if (detached)
            (void)setsid();
        if (detached) {
            int nfd = open("/dev/null", O_RDWR);
            if (nfd >= 0) {
                dup2(nfd, 0); dup2(nfd, 1); dup2(nfd, 2);
                if (nfd > 2) close(nfd);
            }
        }
        execvp(exe, argv);
        _exit(127);                             /* exec failed */
    }
#endif

    out->pid = (uint64_t)pid;
    nx_strlcpy(out->exe, exe, sizeof(out->exe));

    if (flags & NX_SPAWN_LOW_PRIORITY) {
        /* Best effort right after spawn; nice(10) survives exec. */
        (void)setpriority(PRIO_PROCESS, (id_t)pid, 10);
    }
    return 0;
#endif
}

/* ================================================================== */
/* nx_proc_attach                                                      */
/* ================================================================== */

int nx_proc_attach(uint64_t pid, NxProcess *out)
{
    if (!out || pid == 0)
        return -1;
    memset(out, 0, sizeof(*out));

#ifdef _WIN32
    if (pid > 0xFFFFFFFFULL)
        return -1;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE |
                            PROCESS_TERMINATE | PROCESS_SET_QUOTA |
                            PROCESS_VM_READ,
                            FALSE, (DWORD)pid);
    if (h == NULL)
        return -1;
    out->h_process = h;
    out->h_job     = NULL;      /* adopted processes get no job linkage */
#else
    if (pid > (uint64_t)INT32_MAX)
        return -1;
    /* Verify it is alive: ESRCH = gone; EPERM = exists (not ours) -> ok. */
    if (kill((pid_t)pid, 0) != 0 && errno == ESRCH)
        return -1;
#endif

    out->pid = pid;
    return 0;
}

/* ================================================================== */
/* nx_proc_alive / nx_proc_wait                                        */
/* ================================================================== */

int nx_proc_alive(const NxProcess *p)
{
    if (!p || p->pid == 0)
        return -1;

#ifdef _WIN32
    if (p->h_process == NULL)
        return -1;
    DWORD r = WaitForSingleObject((HANDLE)p->h_process, 0);
    if (r == WAIT_OBJECT_0) return 0;           /* signaled -> exited */
    if (r == WAIT_TIMEOUT)  return 1;           /* still running      */
    return -1;
#else
    if (p->pid > (uint64_t)INT32_MAX)
        return -1;
    pid_t pid = (pid_t)p->pid;

    /* Our own child: reap it so a zombie never reads as "alive". */
    int r = waitpid(pid, NULL, WNOHANG);
    if (r == pid) return 0;                     /* exited, now reaped  */
    if (r == 0)   return 1;                     /* running             */

    /* Not our child (adopted via pidfile): signal-0 probe. */
    if (kill(pid, 0) == 0) return 1;
    if (errno == EPERM)    return 1;            /* exists, owned by other */
    if (errno == ESRCH)    return 0;            /* gone                   */
    return -1;
#endif
}

int nx_proc_wait(const NxProcess *p, int timeout_ms)
{
    if (!p || p->pid == 0)
        return -1;
    if (timeout_ms < 0)
        timeout_ms = 0;

    uint64_t start = nx_time_ms();
    for (;;) {
        int a = nx_proc_alive(p);
        if (a == 0) return 1;                   /* exited    */
        if (a < 0)  return -1;                  /* bad state */
        if (nx_time_ms() - start >= (uint64_t)timeout_ms)
            return 0;                           /* still running */
        nx__sleep_ms(10);
    }
}

/* ================================================================== */
/* nx_proc_terminate / nx_proc_kill                                    */
/* ================================================================== */

/* QEMU has already been asked for an ACPI powerdown via QMP by the caller;
 * this is the enforcement layer. */
int nx_proc_terminate(NxProcess *p, int grace_ms)
{
    if (!p || p->pid == 0)
        return -1;
    if (grace_ms < 0)
        grace_ms = 0;

    int a = nx_proc_alive(p);
    if (a == 0) { nx__cpu_base_clear(p->pid); return 0; }   /* already dead */
    if (a < 0)  return -1;

#ifdef _WIN32
    if (p->h_process == NULL) return -1;
    (void)TerminateProcess((HANDLE)p->h_process, 1);
#else
    if (p->pid > (uint64_t)INT32_MAX) return -1;
    if (kill((pid_t)p->pid, SIGTERM) != 0 && errno == ESRCH) {
        nx__cpu_base_clear(p->pid);             /* died in the race */
        return 0;
    }
#endif

    if (nx_proc_wait(p, grace_ms) == 1) {
        nx__cpu_base_clear(p->pid);
        return 0;
    }

    /* Force stage. */
#ifdef _WIN32
    (void)TerminateProcess((HANDLE)p->h_process, 1);
#else
    (void)kill((pid_t)p->pid, SIGKILL);
#endif
    if (nx_proc_wait(p, 2000) == 1) {
        nx__cpu_base_clear(p->pid);
        return 0;
    }
    return -1;
}

int nx_proc_kill(NxProcess *p)
{
    if (!p || p->pid == 0)
        return -1;

    int a = nx_proc_alive(p);
    if (a == 0) { nx__cpu_base_clear(p->pid); return 0; }
    if (a < 0)  return -1;

#ifdef _WIN32
    if (p->h_process == NULL) return -1;
    if (!TerminateProcess((HANDLE)p->h_process, 1) && nx_proc_alive(p) != 0)
        return -1;                              /* failed and still alive */
#else
    if (p->pid > (uint64_t)INT32_MAX) return -1;
    if (kill((pid_t)p->pid, SIGKILL) != 0 && errno != ESRCH &&
        nx_proc_alive(p) != 0)
        return -1;
#endif

    if (nx_proc_wait(p, 1000) == 1) {           /* brief confirmation */
        nx__cpu_base_clear(p->pid);
        return 0;
    }
    return -1;
}

/* ================================================================== */
/* nx_proc_set_priority_low                                            */
/* ================================================================== */

int nx_proc_set_priority_low(const NxProcess *p, bool low)
{
    if (!p || p->pid == 0)
        return -1;

#ifdef _WIN32
    if (p->h_process == NULL) return -1;
    DWORD cls = low ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS;
    if (SetPriorityClass((HANDLE)p->h_process, cls))
        return 0;
    /* Attached processes are opened without PROCESS_SET_INFORMATION;
     * try a dedicated handle before giving up. */
    if (p->pid <= 0xFFFFFFFFULL) {
        HANDLE h2 = OpenProcess(PROCESS_SET_INFORMATION |
                                 PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, (DWORD)p->pid);
        if (h2 != NULL) {
            BOOL ok = SetPriorityClass(h2, cls);
            CloseHandle(h2);
            return ok ? 0 : -1;
        }
    }
    return -1;
#else
    /* nice 10 = low, 0 = normal. Permission failures are tolerable:
     * unprivileged callers may not be able to restore priority. */
    int rc = setpriority(PRIO_PROCESS, (id_t)p->pid, low ? 10 : 0);
    if (rc != 0 && (errno == EACCES || errno == EPERM))
        return 0;
    return (rc == 0) ? 0 : -1;
#endif
}

/* ================================================================== */
/* nx_proc_set_priority_high (v3.2 Game Boost)                         */
/* ================================================================== */

int nx_proc_set_priority_high(const NxProcess *p, bool high)
{
    if (!p || p->pid == 0)
        return -1;

#ifdef _WIN32
    if (p->h_process == NULL) return -1;
    /* HIGH, never REALTIME: realtime starves the OS audio/GPU stack and
     * makes games stutter or the whole desktop hang ("treo" unfriendly). */
    DWORD cls = high ? HIGH_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS;
    if (SetPriorityClass((HANDLE)p->h_process, cls))
        return 0;
    if (p->pid <= 0xFFFFFFFFULL) {
        HANDLE h2 = OpenProcess(PROCESS_SET_INFORMATION |
                                 PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, (DWORD)p->pid);
        if (h2 != NULL) {
            BOOL ok = SetPriorityClass(h2, cls);
            CloseHandle(h2);
            return ok ? 0 : -1;
        }
    }
    return -1;
#else
    /* nice -5 on boost, 0 back to normal. Unprivileged callers cannot
     * lower nice (needs CAP_SYS_NICE): keep 0 and let the caller report
     * "host priority: partial" - the guest-side boost tweaks still apply.
     * ESRCH = process gone between lookups -> real error. */
    errno = 0;
    int rc = setpriority(PRIO_PROCESS, (id_t)p->pid, high ? -5 : 0);
    if (rc == 0) return 0;
    if (errno == EACCES || errno == EPERM) return 0;   /* tolerated */
    return -1;
#endif
}

/* ================================================================== */
/* nx_proc_trim_memory                                                 */
/* ================================================================== */

int nx_proc_trim_memory(const NxProcess *p)
{
    if (!p || p->pid == 0)
        return -1;

#ifdef _WIN32
    /* Our handles already carry the needed rights by construction
     * (spawn: PROCESS_ALL_ACCESS; attach: SET_QUOTA + QUERY_LIMITED),
     * so the owned handle is tried first. */
    if (p->h_process != NULL && NX_PM_EmptyWorkingSet((HANDLE)p->h_process))
        return 0;
    if (p->pid <= 0xFFFFFFFFULL) {
        HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_INFORMATION,
                                FALSE, (DWORD)p->pid);
        if (h != NULL) {
            BOOL ok = NX_PM_EmptyWorkingSet(h);
            CloseHandle(h);
            return ok ? 0 : -1;
        }
    }
    return -1;
#else
    return 0;                                   /* no-op on Linux */
#endif
}

/* ================================================================== */
/* nx_proc_cpu_ram                                                     */
/* ================================================================== */

int nx_proc_cpu_ram(const NxProcess *p, double *cpu_percent, uint64_t *ram_mb)
{
    if (!p || p->pid == 0)
        return -1;
    if (cpu_percent) *cpu_percent = 0.0;
    if (ram_mb)      *ram_mb      = 0;

    uint64_t cpu_ms    = 0;
    uint64_t ram_bytes = 0;
    uint64_t wall      = nx_time_ms();

#ifdef _WIN32
    if (p->h_process == NULL) return -1;

    FILETIME ft_create, ft_exit, ft_kernel, ft_user;
    PROCESS_MEMORY_COUNTERS pmc;
    memset(&pmc, 0, sizeof(pmc));
    pmc.cb = sizeof(pmc);

    if (!GetProcessTimes((HANDLE)p->h_process, &ft_create, &ft_exit,
                         &ft_kernel, &ft_user) ||
        !NX_PM_GetProcessMemoryInfo((HANDLE)p->h_process, &pmc,
                                    (DWORD)sizeof(pmc))) {
        nx__cpu_base_clear(p->pid);             /* process gone */
        return -1;
    }
    cpu_ms    = nx__win_ft_ms(&ft_kernel) + nx__win_ft_ms(&ft_user);
    ram_bytes = (uint64_t)pmc.WorkingSetSize;

#else
    if (p->pid > (uint64_t)INT32_MAX) return -1;

    /* /proc/<pid>/stat -- fields: ... ) state ppid pgrp session tty tpgid
     * flags minflt cminflt majflt cmajflt utime stime ... (utime=14, stime=15).
     * comm may contain spaces -> parse after the LAST ')'. */
    char path[64];
    char buf[1024];
    snprintf(path, sizeof(path), "/proc/%llu/stat",
             (unsigned long long)p->pid);
    long n = nx_read_file(path, buf, sizeof(buf));
    if (n < 0) { nx__cpu_base_clear(p->pid); return -1; }

    const char *cp = strrchr(buf, ')');
    unsigned long ut = 0, st = 0;
    if (cp == NULL ||
        sscanf(cp + 1,
               " %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %lu %lu",
               &ut, &st) != 2) {
        nx__cpu_base_clear(p->pid);
        return -1;
    }
    long clk = sysconf(_SC_CLK_TCK);
    if (clk <= 0) clk = 100;
    cpu_ms = (uint64_t)(((double)(ut + st)) * 1000.0 / (double)clk);

    /* /proc/<pid>/statm -- field 2 = resident pages. */
    snprintf(path, sizeof(path), "/proc/%llu/statm",
             (unsigned long long)p->pid);
    unsigned long res_pages = 0;
    n = nx_read_file(path, buf, sizeof(buf));
    if (n < 0 || sscanf(buf, "%*s %lu", &res_pages) != 1) {
        nx__cpu_base_clear(p->pid);
        return -1;
    }
    long pgsz = sysconf(_SC_PAGESIZE);
    if (pgsz <= 0) pgsz = 4096;
    ram_bytes = (uint64_t)res_pages * (uint64_t)pgsz;
#endif

    /* Delta against the previous sample for this pid (percent of ONE core,
     * so a busy multi-threaded QEMU can report > 100%). */
    double pct = 0.0;
    nx__cpu_lock();
    {
        uint64_t prev_cpu = 0, prev_wall = 0;
        if (nx__cpu_base_get(p->pid, &prev_cpu, &prev_wall)) {
            uint64_t dcpu  = (cpu_ms > prev_cpu)  ? (cpu_ms - prev_cpu)   : 0;
            uint64_t dwall = (wall > prev_wall)   ? (wall - prev_wall)    : 0;
            if (dwall > 0)
                pct = 100.0 * (double)dcpu / (double)dwall;
        }
        nx__cpu_base_put(p->pid, cpu_ms, wall);
    }
    nx__cpu_unlock();

    if (cpu_percent) *cpu_percent = pct;
    if (ram_mb)      *ram_mb      = ram_bytes / (1024ULL * 1024ULL);
    return 0;
}

/* ================================================================== */
/* nx_proc_close                                                       */
/* ================================================================== */

void nx_proc_close(NxProcess *p)
{
    if (!p) return;

#ifdef _WIN32
    if (p->h_job != NULL) {
        /* Explicit close must NOT kill a still-running child ("does not
         * kill"): clear the kill-on-close limit first. If the manager
         * instead dies without calling this, the OS closes the handle with
         * the limit still armed and the child dies -- crash safety. */
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION ji;
        memset(&ji, 0, sizeof(ji));
        (void)SetInformationJobObject((HANDLE)p->h_job,
                                      JobObjectExtendedLimitInformation,
                                      &ji, sizeof(ji));
        CloseHandle((HANDLE)p->h_job);
    }
    if (p->h_process != NULL)
        CloseHandle((HANDLE)p->h_process);
#endif

    nx__cpu_base_clear(p->pid);
    memset(p, 0, sizeof(*p));
}

/* ================================================================== */
/* nx_tool_find                                                        */
/* ================================================================== */

/* "qemu-system-x86_64" -> "NEXUS_QEMU_SYSTEM_X86_64_DIR" ("adb" -> NEXUS_ADB_DIR). */
static int nx__tool_env_name(const char *name, char *out, int out_len)
{
    int n = 0;
    static const char prefix[] = "NEXUS_";
    for (const char *q = prefix; *q != '\0'; q++) {
        if (n + 1 >= out_len) return -1;
        out[n++] = *q;
    }
    for (const char *s = name; *s != '\0'; s++) {
        /* keep room for one char + "_DIR" + NUL */
        if (n + 6 >= out_len) return -1;
        char c = (*s == '-') ? '_' : (char)toupper((unsigned char)*s);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return -1;                          /* not env-name-safe */
        out[n++] = c;
    }
    out[n++] = '_'; out[n++] = 'D'; out[n++] = 'I'; out[n++] = 'R';
    out[n] = '\0';
    return 0;
}

/* Try dir/<fname>; returns 0 and fills out (full path) when it exists
 * AND is a regular file (a directory named like the tool must not shadow
 * the real executable). */
static int nx__tool_try_dir(const char *dir, const char *fname,
                            char *out, int out_len)
{
    if (!dir || !dir[0]) return -1;
    size_t dlen = strlen(dir), flen = strlen(fname);
    char cand[NEXUS_MAX_PATH * 2 + 192];
    if (dlen + flen + 2 > sizeof(cand)) return -1;   /* would not fit */

    nx_path_join(cand, sizeof(cand), dir, fname);
#ifdef _WIN32
    wchar_t wcand[NEXUS_MAX_PATH * 2 + 192];
    if (nx_utf8_to_utf16(cand, wcand,
                         (int)(sizeof(wcand) / sizeof(wcand[0]))) < 0)
        return -1;
    DWORD attr = GetFileAttributesW(wcand);
    if (attr == INVALID_FILE_ATTRIBUTES ||
        (attr & FILE_ATTRIBUTE_DIRECTORY))
        return -1;                          /* missing or not a file */
#else
    struct stat st;
    if (stat(cand, &st) != 0 || S_ISDIR(st.st_mode))
        return -1;                          /* missing or not a file */
#endif
    if ((int)strlen(cand) >= out_len) return -1;     /* caller buffer small */
    nx_strlcpy(out, cand, (size_t)out_len);
    return 0;
}

int nx_tool_find(const char *name, char *out, int out_len)
{
    if (!name || !name[0] || !out || out_len < 2)
        return -1;
    out[0] = '\0';

    /* Candidate file name: "<name>.exe" on Windows unless it already ends
     * with .exe; plain <name> everywhere else. */
    char fname[192];
    size_t nlen = strlen(name);
#ifdef _WIN32
    int have_exe = (nlen >= 4) &&
                   tolower((unsigned char)name[nlen - 4]) == '.' &&
                   tolower((unsigned char)name[nlen - 3]) == 'e' &&
                   tolower((unsigned char)name[nlen - 2]) == 'x' &&
                   tolower((unsigned char)name[nlen - 1]) == 'e';
    if (!have_exe) {
        if (nlen + 5 > sizeof(fname)) return -1;
        snprintf(fname, sizeof(fname), "%s.exe", name);
    } else
#endif
    {
        if (nlen + 1 > sizeof(fname)) return -1;
        snprintf(fname, sizeof(fname), "%s", name);
    }

    /* 1a. Specific env hint: NEXUS_<NAME>_DIR (e.g. NEXUS_ADB_DIR,
     *     NEXUS_QEMU_SYSTEM_X86_64_DIR). */
    {
        char envname[96];
        if (nx__tool_env_name(name, envname, (int)sizeof(envname)) == 0) {
            char *dir = nx__getenv_dup(envname);
            if (dir != NULL) {
                int rc = nx__tool_try_dir(dir, fname, out, out_len);
                free(dir);
                if (rc == 0) return 0;
            }
        }
    }

    /* 1b. Generic tools dir hint. */
    {
        char *dir = nx__getenv_dup("NEXUS_TOOLS_DIR");
        if (dir != NULL) {
            int rc = nx__tool_try_dir(dir, fname, out, out_len);
            free(dir);
            if (rc == 0) return 0;
        }
    }

    /* 2. <data_dir>/tools/<name>[.exe] */
    {
        const char *dd = nx_util_data_dir_raw();
        if (dd != NULL && dd[0] != '\0') {
            char tools[NEXUS_MAX_PATH];
            nx_path_join(tools, sizeof(tools), dd, "tools");
            if (nx__tool_try_dir(tools, fname, out, out_len) == 0)
                return 0;
        }
    }

#ifdef _WIN32
    /* 3. Directory of the manager executable (portable layout). */
    {
        wchar_t wself[NEXUS_MAX_PATH];
        DWORD wn = GetModuleFileNameW(NULL, wself, NEXUS_MAX_PATH);
        if (wn > 0 && wn < NEXUS_MAX_PATH) {
            char self[NEXUS_MAX_PATH];
            if (WideCharToMultiByte(CP_UTF8, 0, wself, -1, self,
                                    NEXUS_MAX_PATH, NULL, NULL) > 0) {
                char *slash = strrchr(self, '\\');
                if (slash == NULL) slash = strrchr(self, '/');
                if (slash != NULL) {
                    *slash = '\0';
                    if (nx__tool_try_dir(self, fname, out, out_len) == 0)
                        return 0;
                }
            }
        }
    }
#endif

    /* 4. Manual PATH scan -- plain directory listing checks, no execvp,
     *    no shell: iterate entries and test nx_file_exists(dir/<name>). */
    {
        char *penv = nx__getenv_dup("PATH");
        if (penv != NULL) {
            char dirbuf[NEXUS_MAX_PATH * 2];
#ifdef _WIN32
            const char sepch = ';';
#else
            const char sepch = ':';
#endif
            const char *pp = penv;
            while (pp != NULL && *pp != '\0') {
                const char *end = strchr(pp, sepch);
                size_t len = (end != NULL) ? (size_t)(end - pp) : strlen(pp);
                if (len > 0 && len + 1 <= sizeof(dirbuf)) {
                    memcpy(dirbuf, pp, len);
                    dirbuf[len] = '\0';
                    if (nx__tool_try_dir(dirbuf, fname, out, out_len) == 0) {
                        free(penv);
                        return 0;
                    }
                }
                pp = (end != NULL) ? end + 1 : NULL;
            }
            free(penv);
        }
    }

    return -1;
}
