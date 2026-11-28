/*
 * Nexus - ADB integration + input injection + macros (implementation)
 * Copyright (c) 2026 Nexus Android Team - MIT License
 *
 * WHY THIS FILE EXISTS (v2 rewrite)
 * ---------------------------------
 * The v1 implementation faked ADB in three ways:
 *   1. `adb connect` exit code was trusted even though adb returns exit 0
 *      after "cannot connect to 127.0.0.1:5556" -- now every connect is
 *      VERIFIED with `adb -s <serial> get-state` (see nx_adb_connect).
 *   2. Commands were built with sprintf into popen()/system() strings --
 *      textbook RCE. Now every adb invocation is an argv-array spawn with
 *      NO shell anywhere in the path.
 *   3. Macros were written to /tmp with a playback stub -- now macros are
 *      recorded into a bounded in-memory buffer and played back with real
 *      timing against the input wrappers (see "Macros" below).
 *
 * STDOUT CAPTURE DESIGN (the interesting part)
 * --------------------------------------------
 * process_manager.h has no stdout-capture facility (by design: QEMU never
 * needs it), so this module implements its own spawn-with-redirect locally
 * in nx__spawn_capture(). It must NOT touch process_manager.c.
 *
 *   Windows:
 *     - Output goes to an inheritable temp file:
 *         <data>/logs/adb_out_<pid>_<seq>.tmp
 *       (the extra <seq> is an atomic counter so two concurrent
 *       nx_adb_run() calls -- e.g. watchdog + CLI -- never clobber each
 *       other's capture file; deviation from the plain <pid> name is
 *       deliberate and documented here.)
 *       The file is opened with FILE_SHARE_READ|FILE_SHARE_DELETE so a
 *       sibling adb child that inherited the handle cannot block our
 *       DeleteFileW cleanup.
 *     - CreateProcessW(exe, quoted-cmdline, ..., bInheritHandles=TRUE,
 *       CREATE_NO_WINDOW, STARTUPINFO with STARTF_USESTDHANDLES).
 *       hStdOutput = hStdError = temp file (adb prints diagnostics such as
 *       "error: device offline" on stderr -- merging it into the capture is
 *       required for honest connect verification). hStdInput = NUL device
 *       so adb never blocks on our console.
 *     - WaitForSingleObject up to timeout -> WAIT_TIMEOUT means
 *       TerminateProcess + exit code -100. GetExitCodeProcess otherwise.
 *     - Temp file is read into `out`, then deleted, on EVERY path
 *       (success, timeout, spawn failure) -- no temp litter.
 *
 *   POSIX:
 *     - pipe() + fork() + execv(g_adb_exe, argv). In the child: stdin <-
 *       /dev/null, stdout+stderr -> pipe write end (same stderr-merge
 *       rationale as Windows), SIGPIPE restored to SIG_DFL, then execv;
 *       exec failure -> _exit(127). Only async-signal-safe calls happen
 *       between fork and exec (safe in the threaded engine).
 *     - Parent runs one combined deadline loop: waitpid(WNOHANG) + poll()
 *       on the read end in 20 ms slices, appending data to `out` (capped
 *       at out_len-1; extra output is drained into a scratch buffer and
 *       discarded so a chatty adb can never block on a full pipe).
 *     - Deadline hit with the child still alive -> kill(SIGKILL) +
 *       blocking waitpid -> -100. Child reaped normally ->
 *       WEXITSTATUS (or 128+signal). If the child is reaped but the pipe
 *       is still held open by a grandchild (an adb-server daemon that
 *       inherited the fd), we stop after a 250 ms drain grace instead of
 *       burning the whole timeout -- the exit code is already known.
 *
 * argv convention: argv[0] = "adb" (display name), real exec path is the
 * resolved g_adb_exe from nx_tool_find(). No popen/system/posix_spawn_file_actions
 * anywhere.
 *
 * KEEP-ALIVE CHOICES (documented, per contract review)
 * ----------------------------------------------------
 *   action 0: "input swipe 640 360 642 360 300" -- a 2px, 300ms swipe near
 *             screen center. Registers as real touch activity, harmless in
 *             games and menus. This is what standard AFK tools do.
 *   action 1: "input keyevent 20" -- KEYCODE_DPAD_DOWN. Chosen because:
 *             WAKEUP(224)/UNKNOWN(0) are no-ops that may not count as user
 *             activity, APP_SWITCH(187) and BACK(4) are disruptive, while
 *             DPAD_DOWN is harmless in most games (moves a selection by one
 *             step at most) yet is a genuine input event.
 *
 * LOCATION (honest behavior)
 * --------------------------
 * `adb emu geo fix <lon> <lat>` talks to the emulator console -- it exists
 * on Google AVDs only. It is attempted first (note: the console takes
 * LONGITUDE first). On Android-x86 (no console) it fails and we return -1:
 * there is deliberately NO fake setprop fallback. GPS spoofing there
 * requires a mock-location app inside the guest; callers document this.
 *
 * MACRO FORMAT (<data>/macros/<name>.nxs, one event per line)
 * -----------------------------------------------------------
 *   # nexus macro v1            <- required first line
 *   <delta_ms> tap <x> <y>
 *   <delta_ms> swipe <x1> <y1> <x2> <y2> <dur_ms>
 *   <delta_ms> key <keycode>
 *   <delta_ms> text <utf8...>
 * Recording is engine-driven: while g_rec_active, every input the engine
 * injects is also appended via nx_macro_save_event("<delta> tap x y").
 * This module only stores, persists and replays.
 *
 * STATIC STATE (kept minimal + documented)
 * ----------------------------------------
 *   g_adb_exe[]     - resolved adb path. Written by the FIRST nx_adb_init()
 *                     call only (s_adb_scanned latches it); the engine calls
 *                     that from nexus_init() on the main thread BEFORE the
 *                     watchdog thread is created, so every later access --
 *                     including concurrent nx_adb_run() from the watchdog
 *                     keep-alive and the CLI/GUI thread -- is a read of
 *                     immutable data. No lock needed.
 *   s_adb_scanned   - one-shot guard: resolution is attempted exactly once
 *                     per process. Without it, a missing adb made every
 *                     watchdog keep-alive tick and every CLI input op
 *                     re-walk env + <data>/tools + PATH (a stat() storm)
 *                     and two threads could race inside nx_tool_find's
 *                     write into g_adb_exe (benign-looking, still C11 UB).
 *                     Env, PATH and the data dir are all fixed by the time
 *                     the engine's single init call runs, so retrying the
 *                     scan later can never find anything new.
 *   g_rec_*         - single recorder state (active flag, port, growable
 *                     buffer 4KB..1MB, start timestamp). Single-recorder by
 *                     design and SINGLE-THREAD by construction: the only
 *                     writers are the engine's nexus_input_* / macro entry
 *                     points, which the engine serializes (CLI/GUI are one
 *                     command at a time). The watchdog keep-alive path
 *                     (wd_keep_alive -> nexus_keep_alive_now) calls
 *                     nx_input_keep_alive() DIRECTLY and never records, so
 *                     it cannot touch g_rec_* -- verified: recording a
 *                     keep-alive would poison every macro anyway.
 *   s_tmp_seq       - Windows only, InterlockedIncrement'd temp-name counter
 *                     (atomic: two concurrent nx_adb_run() calls are legal
 *                     and must not share a capture file).
 */

#ifndef _WIN32
#  ifndef _POSIX_C_SOURCE
#    define _POSIX_C_SOURCE 200809L   /* must precede every system header */
#  endif
#endif

#include "adb_integration.h"
#include "util.h"
#include "process_manager.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0601
#  endif
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <wchar.h>
#else
#  include <unistd.h>
#  include <fcntl.h>
#  include <signal.h>
#  include <time.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <poll.h>
#endif

/* ------------------------------------------------------------------ */
/* Limits                                                              */
/* ------------------------------------------------------------------ */

#define NX_ADB_MAX_ARGS          64      /* argv slots incl. "adb -s ser" */
#define NX_ADB_SERIAL_MAX        128
#define NX_ADB_DEFAULT_TIMEOUT   30000   /* ms, used when timeout_ms <= 0 */
#define NX_ADB_INPUT_TIMEOUT     8000    /* ms, input wrappers            */
#define NX_ADB_CONNECT_TIMEOUT   10000   /* ms, per connect/get-state     */
#define NX_ADB_CONNECT_ATTEMPTS  5
#define NX_ADB_INSTALL_OUT       8192
#define NX_ADB_TEXT_MAX          4096    /* escaped text cap (see below)  */
#define NX_ADB_TEXT_RAW_MAX      1024    /* raw text cap (4x worst case)  */

#define NX_MACRO_CAP             (1024u * 1024u)  /* 1MB recording cap    */
#define NX_MACRO_HDR             "# nexus macro v1"
#define NX_MACRO_SLEEP_CAP_MS    5000    /* single inter-event sleep cap  */
#define NX_MACRO_SLEEP_SLICE_MS  50      /* portable sleep slice          */
#define NX_MACRO_MAX_REPEAT      1000    /* runaway guard                 */
#define NX_MACRO_MAX_EVENTS      500000

#ifdef _WIN32
#  define NX_ADB_ARG_MAX         8192    /* wchar per converted argument  */
#  define NX_ADB_CMDLINE_MAX     16384   /* wchar command line            */
#endif

/* ------------------------------------------------------------------ */
/* Static state (see file header)                                      */
/* ------------------------------------------------------------------ */

static char g_adb_exe[NEXUS_MAX_PATH] = {0};
static bool s_adb_scanned = false;  /* one-shot resolution guard (header) */

static bool     g_rec_active   = false;  /* recording in progress          */
static char     g_rec_key[NX_ADB_SERIAL_MAX]; /* serial being recorded     */
static char    *g_rec_buf      = NULL;   /* growable event buffer          */
static size_t   g_rec_len      = 0;      /* bytes used                     */
static size_t   g_rec_cap      = 0;      /* bytes allocated                */
static uint64_t g_rec_start_ms = 0;      /* diagnostics only               */

#ifdef _WIN32
static LONG s_tmp_seq = 0;               /* temp-file uniqueness counter   */
#endif

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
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

/* "127.0.0.1:<port>" or -1 on bad port. */
static int nx__serial_from_port(int port, char *buf, size_t len)
{
    if (!buf || len < 16) return -1;
    buf[0] = '\0';
    if (port <= 0 || port > 65535) return -1;
    nx_snfmt(buf, (int)len, "127.0.0.1:%d", port);
    return 0;
}

/* Escape text for `adb shell input text '<...>'` (the ANDROID shell parses
 * the single quotes, not us): ' -> '\''  (close quote, escaped quote,
 * reopen quote -- the classic safe pattern). Newlines become spaces so a
 * multi-line value can never inject extra shell commands.
 * Returns bytes written or -1 if it does not fit. */
static int nx__escape_shell_text(const char *in, char *out, int out_max)
{
    if (!in || !out || out_max <= 0) return -1;
    int o = 0;
    for (const char *p = in; *p != '\0'; p++) {
        char c = *p;
        const char *rep = NULL;
        if (c == '\'')
            rep = "'\\''";
        else if (c == '\n' || c == '\r')
            rep = " ";
        if (rep) {
            int rl = (int)strlen(rep);
            if (o + rl >= out_max) return -1;
            memcpy(out + o, rep, (size_t)rl);
            o += rl;
        } else {
            if (o + 1 >= out_max) return -1;
            out[o++] = c;
        }
    }
    out[o] = '\0';
    return o;
}

/* get-state output considered a usable device? Must contain "device" and
 * none of the failure words. */
static bool nx__state_ok(const char *s)
{
    if (!s) return false;
    if (!strstr(s, "device")) return false;
    if (strstr(s, "offline")) return false;
    if (strstr(s, "unknown")) return false;
    if (strstr(s, "error"))   return false;
    return true;
}

/* ------------------------------------------------------------------ */
/* Windows: quoted UTF-16 command line builder                         */
/* ------------------------------------------------------------------ */

#ifdef _WIN32

/* Append one argument to a UTF-16 command line using the MSDN
 * "Parsing C Command-Line Arguments" quoting rules. Returns false when the
 * buffer would overflow. */
static bool nx__win_append_arg(wchar_t *buf, size_t cap, size_t *pos,
                               const wchar_t *arg)
{
    bool need = (arg[0] == L'\0') || (wcspbrk(arg, L" \t\"") != NULL);
    if (*pos + 1 >= cap) return false;

    if (!need) {
        for (const wchar_t *p = arg; *p != L'\0'; p++) {
            if (*pos + 1 >= cap) return false;
            buf[(*pos)++] = *p;
        }
        return true;
    }

    buf[(*pos)++] = L'"';
    size_t bs = 0;                          /* pending backslashes */
    for (const wchar_t *p = arg; *p != L'\0'; p++) {
        if (*p == L'\\') { bs++; continue; }
        if (*p == L'"') {
            /* 2n backslashes + \" represents n backslashes + quote */
            for (size_t i = 0; i < bs * 2 + 1; i++) {
                if (*pos + 1 >= cap) return false;
                buf[(*pos)++] = L'\\';
            }
            if (*pos + 1 >= cap) return false;
            buf[(*pos)++] = L'"';
            bs = 0;
            continue;
        }
        for (size_t i = 0; i < bs; i++) {
            if (*pos + 1 >= cap) return false;
            buf[(*pos)++] = L'\\';
        }
        bs = 0;
        if (*pos + 1 >= cap) return false;
        buf[(*pos)++] = *p;
    }
    /* trailing backslashes before the closing quote must be doubled */
    for (size_t i = 0; i < bs * 2; i++) {
        if (*pos + 1 >= cap) return false;
        buf[(*pos)++] = L'\\';
    }
    if (*pos + 1 >= cap) return false;
    buf[(*pos)++] = L'"';
    return true;
}

/* Build "<quoted exe> <arg> <arg> ..." (argv[0] is skipped -- the exe path
 * is the command-line token, which is what the child should see).
 * Returns 0 ok, -1 overflow/conversion failure. */
static int nx__win_build_cmdline(const char *exe, char *const argv[],
                                 wchar_t *wcmd, size_t wcap)
{
    wchar_t w[NX_ADB_ARG_MAX];
    size_t pos = 0;
    wcmd[0] = L'\0';

    if (nx_utf8_to_utf16(exe, w, NX_ADB_ARG_MAX) < 0) return -1;
    if (!nx__win_append_arg(wcmd, wcap, &pos, w)) return -1;

    for (int i = 1; argv[i] != NULL; i++) {
        if (nx_utf8_to_utf16(argv[i], w, NX_ADB_ARG_MAX) < 0) return -1;
        if (pos + 2 >= wcap) return -1;
        wcmd[pos++] = L' ';
        if (!nx__win_append_arg(wcmd, wcap, &pos, w)) return -1;
    }
    if (pos >= wcap) return -1;
    wcmd[pos] = L'\0';
    return 0;
}

#endif /* _WIN32 */

/* ------------------------------------------------------------------ */
/* nx__spawn_capture: run g_adb_exe with argv, capture stdout(+stderr), */
/* enforce a timeout. Returns exit code, -100 timeout, -101 spawn fail. */
/* ------------------------------------------------------------------ */

static int nx__spawn_capture(char *const argv[], char *out, int out_len,
                             int timeout_ms)
{
    if (!argv || !argv[0]) return -101;
    if (out && out_len > 0) out[0] = '\0';

    /* lazy resolve if nx_adb_init() was skipped by a caller */
    if (!g_adb_exe[0])
        (void)nx_adb_init();
    if (!g_adb_exe[0]) return -101;

    int eff = (timeout_ms > 0) ? timeout_ms : NX_ADB_DEFAULT_TIMEOUT;

#ifdef _WIN32
    /* ---- Windows: CreateProcessW with stdout redirected to temp file -- */

    /* <data>/logs must exist for the capture file (idempotent). */
    char dir[NEXUS_MAX_PATH];
    const char *dd = nx_util_data_dir_raw();
    if (dd && dd[0]) {
        nx_path_join(dir, sizeof(dir), dd, "logs");
        nx_mkdir_p(dir);
    } else {
        nx_strlcpy(dir, ".", sizeof(dir));
    }
    char fname[96];
    nx_snfmt(fname, (int)sizeof(fname), "adb_out_%lu_%ld.tmp",
             (unsigned long)GetCurrentProcessId(),
             (long)InterlockedIncrement(&s_tmp_seq));
    char tmp[NEXUS_MAX_PATH];
    nx_path_join(tmp, sizeof(tmp), dir, fname);

    wchar_t wtmp[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(tmp, wtmp, NEXUS_MAX_PATH) < 0) return -101;

    /* Inheritable temp file. FILE_SHARE_DELETE lets our cleanup succeed
     * even if a concurrently spawned sibling adb inherited this handle. */
    SECURITY_ATTRIBUTES sa;
    sa.nLength = (DWORD)sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE hOut = CreateFileW(wtmp, GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_DELETE,
                              &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY,
                              NULL);

    /* stdin from NUL so adb never touches our console */
    HANDLE hIn = CreateFileW(L"NUL", GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, 0, NULL);

    int rc = -101;
    HANDLE hProc = NULL, hThread = NULL;

    do {
        if (hOut == INVALID_HANDLE_VALUE) break;

        wchar_t wcmd[NX_ADB_CMDLINE_MAX];
        if (nx__win_build_cmdline(g_adb_exe, argv, wcmd,
                                  NX_ADB_CMDLINE_MAX) != 0)
            break;

        wchar_t wexe[NEXUS_MAX_PATH];
        if (nx_utf8_to_utf16(g_adb_exe, wexe, NEXUS_MAX_PATH) < 0) break;

        STARTUPINFOW si;
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput  = (hIn != INVALID_HANDLE_VALUE) ? hIn : NULL;
        si.hStdOutput = hOut;
        si.hStdError  = hOut;

        PROCESS_INFORMATION pi;
        memset(&pi, 0, sizeof(pi));
        if (!CreateProcessW(wexe, wcmd, NULL, NULL, TRUE,
                            CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
            break;
        hProc = pi.hProcess;
        hThread = pi.hThread;

        /* Child has its own inherited copies now. */
        if (hIn != INVALID_HANDLE_VALUE) { CloseHandle(hIn); hIn = INVALID_HANDLE_VALUE; }
        CloseHandle(hOut);
        hOut = INVALID_HANDLE_VALUE;

        DWORD w = WaitForSingleObject(hProc, (DWORD)eff);
        if (w == WAIT_OBJECT_0) {
            DWORD ec = 0;
            if (GetExitCodeProcess(hProc, &ec))
                rc = (int)ec;
            else
                rc = -101;
        } else if (w == WAIT_TIMEOUT) {
            TerminateProcess(hProc, 1);
            WaitForSingleObject(hProc, 3000);
            rc = -100;
        } else {
            rc = -101;                       /* WAIT_FAILED */
        }
    } while (0);

    if (hThread) CloseHandle(hThread);
    if (hProc) CloseHandle(hProc);
    if (hIn != INVALID_HANDLE_VALUE) CloseHandle(hIn);
    if (hOut != INVALID_HANDLE_VALUE) CloseHandle(hOut);

    /* read whatever was captured, then always clean the temp file up.
     * Pure Win32 (no _wfopen): its declaration is hidden by
     * __STRICT_ANSI__ (-std=c11) in some MinGW headers. */
    if (out && out_len > 0) {
        HANDLE hRd = CreateFileW(wtmp, GENERIC_READ, FILE_SHARE_READ, NULL,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hRd != INVALID_HANDLE_VALUE) {
            DWORD got = 0;
            if (ReadFile(hRd, out, (DWORD)out_len - 1, &got, NULL))
                out[got] = '\0';
            else
                out[0] = '\0';
            CloseHandle(hRd);
        } else {
            out[0] = '\0';
        }
    }
    DeleteFileW(wtmp);
    return rc;

#else  /* POSIX: pipe + fork + execv with poll()ed read */

    int fds[2];
    if (pipe(fds) != 0) return -101;

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -101;
    }
    if (pid == 0) {
        /* child: only async-signal-safe calls before execv */
        close(fds[0]);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            if (dn != STDIN_FILENO) close(dn);
        }
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        if (fds[1] != STDOUT_FILENO && fds[1] != STDERR_FILENO)
            close(fds[1]);
        signal(SIGPIPE, SIG_DFL);            /* exec keeps ignores; undo */
        execv(g_adb_exe, argv);
        _exit(127);                          /* exec failed */
    }

    close(fds[1]);
    int rfd = fds[0];

    const size_t out_cap = (out && out_len > 0) ? (size_t)out_len - 1 : 0;
    size_t filled = 0;
    bool exited = false, eof = false;
    uint64_t grace_start = 0;
    int status = 0;
    const uint64_t deadline = nx_time_ms() + (uint64_t)eff;

    while (!exited || !eof) {
        if (!exited) {
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid) {
                exited = true;
            } else if (r < 0 && errno != EINTR) {
                exited = true;               /* ECHILD etc. */
                status = -1;
            }
        }

        if (!eof) {
            struct pollfd pfd;
            pfd.fd = rfd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, 20);
            if (pr < 0) {
                if (errno != EINTR) {
                    close(rfd); rfd = -1; eof = true;
                }
            } else if (pr > 0 || pfd.revents != 0) {
                char drain[4096];
                ssize_t n = read(rfd, drain, sizeof(drain));
                if (n > 0) {
                    /* cap into out, keep draining the rest so adb never
                     * blocks on a full pipe */
                    if (filled < out_cap) {
                        size_t room = out_cap - filled;
                        size_t cp = ((size_t)n < room) ? (size_t)n : room;
                        memcpy(out + filled, drain, cp);
                        filled += cp;
                    }
                } else if (n == 0) {
                    close(rfd); rfd = -1; eof = true;
                } else if (errno != EINTR) {
                    close(rfd); rfd = -1; eof = true;
                }
            }
        } else if (!exited) {
            /* pipe drained; pace the waitpid(WNOHANG) loop */
            nx__sleep_ms(NX_MACRO_SLEEP_SLICE_MS);
        }

        if (exited && !eof) {
            /* child reaped but write end still open somewhere (e.g. an
             * adb-server daemon inherited it): exit code is already known,
             * allow a short drain grace instead of burning the timeout. */
            if (grace_start == 0)
                grace_start = nx_time_ms();
            else if (nx_time_ms() - grace_start >= 250)
                break;
        }

        if (nx_time_ms() >= deadline)
            break;
    }

    if (rfd >= 0) close(rfd);

    if (out && out_len > 0) {
        if (filled >= (size_t)out_len)
            filled = (size_t)out_len - 1;
        out[filled] = '\0';
    }

    if (!exited) {
        /* timed out: hard kill, reap, report */
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
        return -100;
    }
    if (status == -1)
        return -101;                         /* waitpid itself failed */
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return -101;
#endif
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

int nx_adb_init(void)
{
    /* One-shot: resolve exactly once per process, then freeze g_adb_exe.
     * The first call happens on the engine's main thread before the
     * watchdog exists (nexus_init), which makes every later concurrent
     * read race-free without a lock; see the STATIC STATE notes above. */
    if (!s_adb_scanned) {
        s_adb_scanned = true;
        (void)nx_tool_find("adb", g_adb_exe, (int)sizeof(g_adb_exe));
    }
    /* Always 0: availability is queried via nx_adb_available(). */
    return 0;
}

bool nx_adb_available(char *exe_out, int len)
{
    bool ok = (g_adb_exe[0] != '\0');
    if (exe_out && len > 0)
        nx_strlcpy(exe_out, g_adb_exe, (size_t)len);
    return ok;
}

int nx_adb_start_server(void)
{
    if (!g_adb_exe[0])
        (void)nx_adb_init();
    if (!g_adb_exe[0])
        return -1;

    char *argv[3];
    argv[0] = (char *)"adb";
    argv[1] = (char *)"start-server";
    argv[2] = NULL;

    NxProcess proc;
    memset(&proc, 0, sizeof(proc));
    if (nx_proc_spawn(g_adb_exe, argv, NX_SPAWN_NONE, &proc) != 0)
        return -1;

    (void)nx_proc_wait(&proc, 3000);         /* best effort, result ignored */
    nx_proc_close(&proc);                    /* no kill: adb server lives on */
    return 0;
}

/* ------------------------------------------------------------------ */
/* Core runner                                                         */
/* ------------------------------------------------------------------ */

int nx_adb_run(const char *serial, char *const adb_args[], char *out,
               int out_len, int timeout_ms)
{
    if (out && out_len > 0) out[0] = '\0';
    if (!serial || !serial[0] || !adb_args) return -101;

    char ser[NX_ADB_SERIAL_MAX];
    if (strlen(serial) >= sizeof(ser)) return -101;
    nx_strlcpy(ser, serial, sizeof(ser));

    int argc = 0;
    while (argc < NX_ADB_MAX_ARGS - 4 && adb_args[argc] != NULL)
        argc++;
    if (adb_args[argc] != NULL)
        return -101;                         /* not NULL-terminated / too many */

    char *full[NX_ADB_MAX_ARGS];
    int n = 0;
    full[n++] = (char *)"adb";
    full[n++] = (char *)"-s";
    full[n++] = ser;                         /* local copy: no const cast */
    for (int i = 0; i < argc; i++)
        full[n++] = adb_args[i];
    full[n] = NULL;

    return nx__spawn_capture(full, out, out_len, timeout_ms);
}

/* ------------------------------------------------------------------ */
/* Connect (the v1 lie, fixed)                                         */
/* ------------------------------------------------------------------ */

int nx_adb_connect(int port, char *serial_out, int serial_len)
{
    if (serial_out && serial_len > 0) serial_out[0] = '\0';

    char addr[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, addr, sizeof(addr)) != 0)
        return -1;
    if (!g_adb_exe[0])
        (void)nx_adb_init();
    if (!g_adb_exe[0])
        return -1;

    for (int attempt = 0; attempt < NX_ADB_CONNECT_ATTEMPTS; attempt++) {
        /* 1. adb connect 127.0.0.1:<port>  (host command, no -s) */
        char *cargv[4];
        cargv[0] = (char *)"adb";
        cargv[1] = (char *)"connect";
        cargv[2] = addr;
        cargv[3] = NULL;
        char cout[512];
        (void)nx__spawn_capture(cargv, cout, (int)sizeof(cout),
                                NX_ADB_CONNECT_TIMEOUT);

        /* 2. VERIFY: adb connect exits 0 even on failure, so ask the
         *    device itself what it is. */
        char *gargs[2];
        gargs[0] = (char *)"get-state";
        gargs[1] = NULL;
        char vout[256];
        int rc = nx_adb_run(addr, gargs, vout, (int)sizeof(vout),
                            NX_ADB_CONNECT_TIMEOUT);
        if (rc == 0 && nx__state_ok(vout)) {
            if (serial_out && serial_len > 0)
                nx_strlcpy(serial_out, addr, (size_t)serial_len);
            return 0;
        }

        /* adb/VM may need a moment to finish booting adbd */
        if (attempt < NX_ADB_CONNECT_ATTEMPTS - 1)
            nx__sleep_ms(1000);
    }
    return -1;
}

int nx_adb_connect_host(const char *host, int port, char *serial_out,
                        int serial_len)
{
    if (serial_out && serial_len > 0) serial_out[0] = '\0';
    if (!host || !host[0]) return -1;

    char addr[NX_ADB_SERIAL_MAX];
    if (nx_snfmt(addr, (int)sizeof(addr), "%s:%d", host, port) >=
        (int)sizeof(addr))
        return -1;
    if (!g_adb_exe[0])
        (void)nx_adb_init();
    if (!g_adb_exe[0])
        return -1;

    for (int attempt = 0; attempt < NX_ADB_CONNECT_ATTEMPTS; attempt++) {
        char *cargv[4];
        cargv[0] = (char *)"adb";
        cargv[1] = (char *)"connect";
        cargv[2] = addr;
        cargv[3] = NULL;
        char cout[512];
        (void)nx__spawn_capture(cargv, cout, (int)sizeof(cout),
                                NX_ADB_CONNECT_TIMEOUT);

        char *gargs[2];
        gargs[0] = (char *)"get-state";
        gargs[1] = NULL;
        char vout[256];
        int rc = nx_adb_run(addr, gargs, vout, (int)sizeof(vout),
                            NX_ADB_CONNECT_TIMEOUT);
        if (rc == 0 && nx__state_ok(vout)) {
            if (serial_out && serial_len > 0)
                nx_strlcpy(serial_out, addr, (size_t)serial_len);
            return 0;
        }

        if (attempt < NX_ADB_CONNECT_ATTEMPTS - 1)
            nx__sleep_ms(1000);
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Convenience wrappers                                                */
/* ------------------------------------------------------------------ */

int nx_adb_shell_serial(const char *serial, const char *shell_cmd,
                        char *out, int out_len, int timeout_ms)
{
    if (out && out_len > 0) out[0] = '\0';
    if (!serial || !serial[0] || !shell_cmd || !shell_cmd[0]) return -101;

    /* cast is safe: the child gets its own copy of the argv strings */
    char *args[3];
    args[0] = (char *)"shell";
    args[1] = (char *)shell_cmd;
    args[2] = NULL;
    return nx_adb_run(serial, args, out, out_len, timeout_ms);
}

int nx_adb_shell(int port, const char *shell_cmd, char *out, int out_len,
                 int timeout_ms)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_adb_shell_serial(serial, shell_cmd, out, out_len, timeout_ms);
}

int nx_adb_install_serial(const char *serial, const char *apk_path,
                          int timeout_ms)
{
    if (!serial || !serial[0] || !apk_path || !apk_path[0]) return -101;

    char *args[4];
    args[0] = (char *)"install";
    args[1] = (char *)"-r";
    args[2] = (char *)apk_path;
    args[3] = NULL;

    char out[NX_ADB_INSTALL_OUT];
    int rc = nx_adb_run(serial, args, out, (int)sizeof(out), timeout_ms);
    if (rc != 0)
        return rc;                           /* exit code / -100 / -101 */
    if (strstr(out, "Failure"))
        return -3;                           /* e.g. INSTALL_FAILED_* */
    return 0;
}

int nx_adb_install(int port, const char *apk_path, int timeout_ms)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_adb_install_serial(serial, apk_path, timeout_ms);
}

int nx_adb_uninstall_serial(const char *serial, const char *package)
{
    if (!serial || !serial[0] || !package || !package[0]) return -101;

    char *args[3];
    args[0] = (char *)"uninstall";
    args[1] = (char *)package;
    args[2] = NULL;

    char out[2048];
    int rc = nx_adb_run(serial, args, out, (int)sizeof(out), 30000);
    if (rc == -100 || rc == -101)
        return rc;                           /* infrastructure failure */
    if (rc == 0 && !strstr(out, "Failure"))
        return 0;
    return -1;
}

int nx_adb_uninstall(int port, const char *package)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_adb_uninstall_serial(serial, package);
}

/* ------------------------------------------------------------------ */
/* Input injection                                                     */
/* ------------------------------------------------------------------ */

/* Uniform wrapper result: 0 ok; pass -100/-101 through; exit code -> -1. */
static int nx__input_rc(int rc)
{
    if (rc == 0) return 0;
    return (rc < 0) ? rc : -1;
}

int nx_input_tap_serial(const char *serial, int x, int y)
{
    char cmd[96];
    nx_snfmt(cmd, (int)sizeof(cmd), "input tap %d %d", x, y);
    return nx__input_rc(nx_adb_shell_serial(serial, cmd, NULL, 0,
                                            NX_ADB_INPUT_TIMEOUT));
}

int nx_input_tap_port(int port, int x, int y)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_input_tap_serial(serial, x, y);
}

int nx_input_swipe_serial(const char *serial, int x1, int y1, int x2, int y2,
                          int dur_ms)
{
    char cmd[160];
    nx_snfmt(cmd, (int)sizeof(cmd), "input swipe %d %d %d %d %d",
             x1, y1, x2, y2, dur_ms);
    return nx__input_rc(nx_adb_shell_serial(serial, cmd, NULL, 0,
                                            NX_ADB_INPUT_TIMEOUT));
}

int nx_input_swipe_port(int port, int x1, int y1, int x2, int y2, int dur_ms)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_input_swipe_serial(serial, x1, y1, x2, y2, dur_ms);
}

int nx_input_key_serial(const char *serial, int keycode)
{
    char cmd[64];
    nx_snfmt(cmd, (int)sizeof(cmd), "input keyevent %d", keycode);
    return nx__input_rc(nx_adb_shell_serial(serial, cmd, NULL, 0,
                                            NX_ADB_INPUT_TIMEOUT));
}

int nx_input_key_port(int port, int keycode)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_input_key_serial(serial, keycode);
}

int nx_input_text_serial(const char *serial, const char *text)
{
    if (!serial || !serial[0]) return -101;
    if (!text || !text[0]) return -1;
    if (strlen(text) > NX_ADB_TEXT_RAW_MAX) return -1;  /* 4x worst case */

    char esc[NX_ADB_TEXT_MAX];
    if (nx__escape_shell_text(text, esc, (int)sizeof(esc)) < 0)
        return -1;

    char cmd[NX_ADB_TEXT_MAX + 32];
    nx_snfmt(cmd, (int)sizeof(cmd), "input text '%s'", esc);
    return nx__input_rc(nx_adb_shell_serial(serial, cmd, NULL, 0,
                                            NX_ADB_INPUT_TIMEOUT));
}

int nx_input_text_port(int port, const char *text)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_input_text_serial(serial, text);
}

int nx_input_keep_alive_serial(const char *serial, int action)
{
    if (action == 0)
        return nx_input_swipe_serial(serial, 640, 360, 642, 360, 300);
    /* action 1: KEYCODE_DPAD_DOWN (20) -- see "KEEP-ALIVE CHOICES" in the
     * file header for why this and not WAKEUP/APP_SWITCH. */
    return nx_input_key_serial(serial, 20);
}

int nx_input_keep_alive(int port, int action)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -101;
    return nx_input_keep_alive_serial(serial, action);
}

/* ------------------------------------------------------------------ */
/* Location (honest: only the emulator console works)                  */
/* ------------------------------------------------------------------ */

int nx_adb_set_location_serial(const char *serial, double lat, double lon)
{
    if (!serial || !serial[0]) return -1;
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0)
        return -1;

    char slat[32], slon[32];
    nx_snfmt(slat, (int)sizeof(slat), "%.6f", lat);
    nx_snfmt(slon, (int)sizeof(slon), "%.6f", lon);

    /* NOTE: the emulator console takes LONGITUDE first. */
    char *args[6];
    args[0] = (char *)"emu";
    args[1] = (char *)"geo";
    args[2] = (char *)"fix";
    args[3] = slon;
    args[4] = slat;
    args[5] = NULL;

    char out[512];
    int rc = nx_adb_run(serial, args, out, (int)sizeof(out),
                        NX_ADB_INPUT_TIMEOUT);
    if (rc == 0 && !strstr(out, "KO"))
        return 0;
    /* No fake fallback: on Android-x86 there is no emulator console and
     * GPS spoofing requires a mock-location app inside the guest. */
    return -1;
}

int nx_adb_set_location(int port, double lat, double lon)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -1;
    return nx_adb_set_location_serial(serial, lat, lon);
}

/* ------------------------------------------------------------------ */
/* Screenshot (Hyper-V path: adb exec-out screencap -p)                */
/* ------------------------------------------------------------------ */

int nx_adb_screencap_serial(const char *serial, const char *png_path,
                            int timeout_ms)
{
    if (!serial || !serial[0] || !png_path || !png_path[0]) return -101;
    if (!g_adb_exe[0])
        (void)nx_adb_init();
    if (!g_adb_exe[0]) return -101;

    int eff = (timeout_ms > 0) ? timeout_ms : NX_ADB_DEFAULT_TIMEOUT;

    char *args[4];
    args[0] = (char *)"exec-out";
    args[1] = (char *)"screencap";
    args[2] = (char *)"-p";
    args[3] = NULL;

    /* Build "adb -s <serial> exec-out screencap -p" (7 slots incl. NULL). */
    char *full[7];
    int n = 0;
    full[n++] = (char *)"adb";
    full[n++] = (char *)"-s";
    full[n++] = (char *)serial;
    full[n++] = args[0];
    full[n++] = args[1];
    full[n++] = args[2];
    full[n] = NULL;

#ifdef _WIN32
    /* stdout straight into the target file (PNG can be MBs - never a
     * memory buffer). Same CreateProcessW pattern as nx__spawn_capture. */
    wchar_t wtmp[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(png_path, wtmp, NEXUS_MAX_PATH) < 0) return -101;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = (DWORD)sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE hOut = CreateFileW(wtmp, GENERIC_WRITE,
                              FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) return -101;

    wchar_t wcmd[NX_ADB_CMDLINE_MAX];
    wchar_t wexe[NEXUS_MAX_PATH];
    int rc = -101;
    HANDLE hProc = NULL, hThread = NULL, hIn = INVALID_HANDLE_VALUE;
    do {
        if (nx__win_build_cmdline(g_adb_exe, full, wcmd,
                                  NX_ADB_CMDLINE_MAX) != 0)
            break;
        if (nx_utf8_to_utf16(g_adb_exe, wexe, NEXUS_MAX_PATH) < 0) break;

        hIn = CreateFileW(L"NUL", GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          &sa, OPEN_EXISTING, 0, NULL);

        STARTUPINFOW si;
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput  = (hIn != INVALID_HANDLE_VALUE) ? hIn : NULL;
        si.hStdOutput = hOut;
        si.hStdError  = hOut;

        PROCESS_INFORMATION pi;
        memset(&pi, 0, sizeof(pi));
        if (!CreateProcessW(wexe, wcmd, NULL, NULL, TRUE,
                            CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
            break;
        hProc = pi.hProcess;
        hThread = pi.hThread;
        CloseHandle(hOut);
        hOut = INVALID_HANDLE_VALUE;

        DWORD w = WaitForSingleObject(hProc, (DWORD)eff);
        if (w == WAIT_OBJECT_0) {
            DWORD ec = 0;
            rc = GetExitCodeProcess(hProc, &ec) ? (int)ec : -101;
        } else if (w == WAIT_TIMEOUT) {
            TerminateProcess(hProc, 1);
            WaitForSingleObject(hProc, 3000);
            rc = -100;
        }
    } while (0);

    if (hThread) CloseHandle(hThread);
    if (hProc) CloseHandle(hProc);
    if (hIn != INVALID_HANDLE_VALUE) CloseHandle(hIn);
    if (hOut != INVALID_HANDLE_VALUE) CloseHandle(hOut);
    if (rc != 0) DeleteFileW(wtmp);       /* half-written PNG is worse */
    return rc;
#else  /* POSIX */
    int fd = open(png_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -101;

    int fds_err[2];
    if (pipe(fds_err) != 0) { close(fd); return -101; }

    pid_t pid = fork();
    if (pid < 0) {
        close(fd); close(fds_err[0]); close(fds_err[1]);
        return -101;
    }
    if (pid == 0) {
        close(fds_err[0]);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, STDIN_FILENO); if (dn != STDIN_FILENO) close(dn); }
        dup2(fd, STDOUT_FILENO);
        dup2(fds_err[1], STDERR_FILENO);
        if (fd != STDOUT_FILENO) close(fd);
        close(fds_err[1]);
        execv(g_adb_exe, full);
        _exit(127);
    }
    close(fd);
    close(fds_err[1]);

    /* drain stderr so adb can never block on a full pipe, then reap with
     * a slice-based timeout (WNOHANG + 20ms sleeps). */
    char sink[512];
    uint64_t deadline = nx_time_ms() + (uint64_t)(eff > 0 ? eff : 0);
    int status = 0;
    int rc = -101;
    for (;;) {
        char sink2[512];
        ssize_t r2 = read(fds_err[0], sink2, sizeof sink2);
        (void)r2;                              /* drain; EAGAIN is fine  */
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            rc = WIFEXITED(status) ? WEXITSTATUS(status)
                                   : 128 + WTERMSIG(status);
            break;
        }
        if (r < 0) {                          /* EINTR/other: give up    */
            rc = -101;
            break;
        }
        if (nx_time_ms() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            rc = -100;
            break;
        }
        nx__sleep_ms(20);
    }
    while (read(fds_err[0], sink, sizeof sink) > 0) { /* final drain */ }
    close(fds_err[0]);
    if (rc != 0) unlink(png_path);
    return rc;
#endif
}

/* ------------------------------------------------------------------ */
/* Macros: recording                                                   */
/* ------------------------------------------------------------------ */

int nx_macro_save_start_serial(const char *serial)
{
    if (!serial || !serial[0]) return -1;

    /* starting a new recording discards an unfinished one */
    free(g_rec_buf);
    g_rec_cap = 4096;
    g_rec_buf = (char *)malloc(g_rec_cap);
    if (!g_rec_buf) {
        g_rec_active = false;
        g_rec_len = g_rec_cap = 0;
        g_rec_key[0] = '\0';
        return -1;
    }
    nx_strlcpy(g_rec_buf, NX_MACRO_HDR "\n", g_rec_cap);
    g_rec_len = strlen(g_rec_buf);
    g_rec_active = true;
    nx_strlcpy(g_rec_key, serial, sizeof g_rec_key);
    g_rec_start_ms = nx_time_ms();
    return 0;
}

int nx_macro_save_start(int port)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -1;
    return nx_macro_save_start_serial(serial);
}

int nx_macro_save_event_serial(const char *serial, const char *line)
{
    if (!g_rec_active || !serial || strcmp(serial, g_rec_key) != 0)
        return -1;                          /* not ours */
    if (!line || !line[0]) return -1;
    if (strchr(line, '\n')) return -1;      /* one event per line, caller */

    size_t ll = strlen(line);
    if (ll > 4096) return -1;               /* sanity: single event cap */
    if (g_rec_len + ll + 2 > NX_MACRO_CAP) return -1;  /* 1MB cap reached */

    if (g_rec_len + ll + 2 > g_rec_cap) {
        size_t ncap = g_rec_cap * 2;
        while (ncap < g_rec_len + ll + 2) ncap *= 2;
        if (ncap > NX_MACRO_CAP) ncap = NX_MACRO_CAP;   /* fits, checked above */
        char *nb = (char *)realloc(g_rec_buf, ncap);
        if (!nb) return -1;
        g_rec_buf = nb;
        g_rec_cap = ncap;
    }

    memcpy(g_rec_buf + g_rec_len, line, ll);
    g_rec_len += ll;
    g_rec_buf[g_rec_len++] = '\n';
    g_rec_buf[g_rec_len] = '\0';
    return 0;
}

int nx_macro_save_event(int port, const char *line)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -1;
    return nx_macro_save_event_serial(serial, line);
}

int nx_macro_record_stop(const char *save_name)
{
    if (!g_rec_active) return -1;
    g_rec_active = false;

    if (!save_name || nx_name_valid(save_name) != 0) {
        free(g_rec_buf);
        g_rec_buf = NULL; g_rec_len = g_rec_cap = 0; g_rec_key[0] = '\0';
        return -2;
    }

    const char *dd = nx_util_data_dir_raw();
    if (!dd || !dd[0]) {
        free(g_rec_buf);
        g_rec_buf = NULL; g_rec_len = g_rec_cap = 0; g_rec_key[0] = '\0';
        return -3;
    }

    char fname[NEXUS_MAX_NAME + 8];
    nx_snfmt(fname, (int)sizeof(fname), "%s.nxs", save_name);
    char path[NEXUS_MAX_PATH];
    nx_path_join3(path, sizeof(path), dd, "macros", fname);

    int rc = nx_write_file_atomic(path, g_rec_buf, g_rec_len);

    free(g_rec_buf);
    g_rec_buf = NULL; g_rec_len = g_rec_cap = 0; g_rec_key[0] = '\0';
    return (rc == 0) ? 0 : -3;
}

/* ------------------------------------------------------------------ */
/* Macros: playback                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    long delta_ms;      /* gap before this event                        */
    int  kind;          /* 0=tap 1=swipe 2=key 3=text                   */
    int  v[5];          /* coords / keycode                             */
    char *text;         /* points into the file buffer (kind 3 only)    */
} NxMacroEvent;

static int nx__macro_path(const char *name, char *path, size_t plen)
{
    if (!name || nx_name_valid(name) != 0) return -3;
    const char *dd = nx_util_data_dir_raw();
    if (!dd || !dd[0]) return -3;
    char fname[NEXUS_MAX_NAME + 8];
    nx_snfmt(fname, (int)sizeof(fname), "%s.nxs", name);
    nx_path_join3(path, plen, dd, "macros", fname);
    return 0;
}

int nx_macro_play_serial(const char *serial, const char *macro_name,
                          int repeat_count)
{
    char path[NEXUS_MAX_PATH];
    int prc = nx__macro_path(macro_name, path, sizeof(path));
    if (prc != 0) return prc;

    if (!serial || !serial[0]) return -3;

    /* +2 so a file larger than the 1MB budget is DETECTED (nread > cap)
     * instead of silently playing a truncated prefix: a cut-final-line can
     * still parse as a valid event, which would replay data the recorder
     * never wrote in that form. Legit recordings are <= cap by construction
     * (nx_macro_save_event enforces the same budget). */
    char *buf = (char *)malloc((size_t)NX_MACRO_CAP + 2);
    NxMacroEvent *ev = NULL;
    size_t ev_n = 0, ev_cap = 0;
    int rc = 0;

    if (!buf) return -3;
    long nread = nx_read_file(path, buf, (size_t)NX_MACRO_CAP + 2);
    if (nread < 0) { free(buf); return -3; }        /* missing/unreadable */
    if (nread > (long)NX_MACRO_CAP) {               /* over budget: reject */
        free(buf);
        return -3;
    }

    /* --- validate + parse everything BEFORE executing anything ------- */
    char *p = buf;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, NX_MACRO_HDR, sizeof(NX_MACRO_HDR) - 1) != 0) {
        free(buf);
        return -3;                                  /* bad/missing header */
    }
    char *nl = strchr(p, '\n');
    p = nl ? nl + 1 : p + strlen(p);                /* empty macro is ok */

    while (*p) {
        char *line = p;
        char *e = strchr(p, '\n');
        if (e) { *e = '\0'; p = e + 1; }
        else   { p = line + strlen(line); }

        nx_trim(line);                              /* CR + whitespace */
        if (!line[0] || line[0] == '#') continue;   /* blank / comment */

        long delta = 0;
        char kind[16];
        int pos = 0;
        if (sscanf(line, "%ld %15s%n", &delta, kind, &pos) != 2) {
            rc = -3; break;
        }
        const char *rest = line + pos;

        if (ev_n == ev_cap) {
            if (ev_n >= NX_MACRO_MAX_EVENTS) { rc = -3; break; }
            ev_cap = ev_cap ? ev_cap * 2 : 32;
            NxMacroEvent *ne = (NxMacroEvent *)realloc(ev, ev_cap * sizeof(*ne));
            if (!ne) { rc = -3; break; }
            ev = ne;
        }
        NxMacroEvent *c = &ev[ev_n];
        memset(c, 0, sizeof(*c));
        c->delta_ms = delta;

        if (strcmp(kind, "tap") == 0) {
            if (sscanf(rest, "%d %d", &c->v[0], &c->v[1]) != 2) { rc = -3; break; }
            c->kind = 0;
        } else if (strcmp(kind, "swipe") == 0) {
            if (sscanf(rest, "%d %d %d %d %d",
                       &c->v[0], &c->v[1], &c->v[2], &c->v[3],
                       &c->v[4]) != 5) { rc = -3; break; }
            c->kind = 1;
        } else if (strcmp(kind, "key") == 0) {
            if (sscanf(rest, "%d", &c->v[0]) != 1) { rc = -3; break; }
            c->kind = 2;
        } else if (strcmp(kind, "text") == 0) {
            while (*rest == ' ' || *rest == '\t') rest++;
            c->kind = 3;
            c->text = (*rest) ? (char *)rest : NULL;
        } else {
            rc = -3; break;                         /* unknown event kind */
        }
        ev_n++;
    }

    /* --- execute ----------------------------------------------------- */
    if (rc == 0) {
        int reps = (repeat_count <= 1) ? 1 : repeat_count;
        if (reps > NX_MACRO_MAX_REPEAT) reps = NX_MACRO_MAX_REPEAT;

        for (int rep = 0; rep < reps && rc == 0; rep++) {
            for (size_t i = 0; i < ev_n && rc == 0; i++) {
                /* sleep the inter-event gap (capped) in 50ms slices */
                long slp = ev[i].delta_ms;
                if (slp < 0) slp = 0;
                if (slp > NX_MACRO_SLEEP_CAP_MS) slp = NX_MACRO_SLEEP_CAP_MS;
                while (slp > 0) {
                    int chunk = (slp > NX_MACRO_SLEEP_SLICE_MS)
                              ? NX_MACRO_SLEEP_SLICE_MS : (int)slp;
                    nx__sleep_ms(chunk);
                    slp -= chunk;
                }

                int irc = 0;
                switch (ev[i].kind) {
                    case 0:
                        irc = nx_input_tap_serial(serial, ev[i].v[0], ev[i].v[1]);
                        break;
                    case 1:
                        irc = nx_input_swipe_serial(serial, ev[i].v[0], ev[i].v[1],
                                                    ev[i].v[2], ev[i].v[3],
                                                    ev[i].v[4]);
                        break;
                    case 2:
                        irc = nx_input_key_serial(serial, ev[i].v[0]);
                        break;
                    case 3:
                        if (ev[i].text)
                            irc = nx_input_text_serial(serial, ev[i].text);
                        break;
                    default:
                        break;
                }
                if (irc != 0)
                    rc = -4;         /* input failed (adb/device gone) -> abort */
            }
        }
    }

    free(ev);
    free(buf);
    return rc;
}

int nx_macro_play(int port, const char *macro_name, int repeat_count)
{
    char serial[NX_ADB_SERIAL_MAX];
    if (nx__serial_from_port(port, serial, sizeof(serial)) != 0)
        return -3;
    return nx_macro_play_serial(serial, macro_name, repeat_count);
}
