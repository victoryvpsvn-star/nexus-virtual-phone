/*
 * Nexus Android Emulator - QEMU Launcher (v2 rewrite)
 * Copyright (c) 2026 Nexus Android Team - MIT License
 *
 * Builds the REAL QEMU command line for Android-x86 guests.  This is the
 * piece the v1 emulator got fatally wrong: it never attached a disk image,
 * so Android could never actually boot.  The v2 template is:
 *
 *   qemu-system-x86_64
 *     -name nexus-<id>-<name>
 *     -machine q35,accel=<whpx:tcg | kvm:tcg>,vmport=off,hpet=off
 *     -cpu <max | host>                     (host = Linux + usable KVM)
 *     -smp <cpu_cores>
 *     -m <ram_mb>
 *     -drive file=<instance>/disk.qcow2,if=virtio,format=qcow2,
 *            cache=<writethrough | writeback>         (writeback: PERFORMANCE)
 *            [,aio=io_uring]                 (Linux + KVM + QEMU >= 5.0 only)
 *     [-cdrom <iso> -boot once=d]                    (first install boot only)
 *     -device virtio-gpu-pci
 *     -device virtio-tablet-pci
 *     -device virtio-keyboard-pci
 *     -device virtio-balloon-pci
 *     -device virtio-rng-pci                 (Linux only - entropy, no jank)
 *     -netdev user,id=net0[,hostfwd=tcp:127.0.0.1:<adb_port>-:5555]
 *     -device virtio-net-pci,netdev=net0,mac=52:54:00:<id_hi>:<id_lo>:01
 *     -display none                (headless)
 *       -- or --
 *     -vnc 127.0.0.1:<vnc_port-5900>
 *     -qmp tcp:127.0.0.1:<qmp_port>,server=on,wait=off
 *     -pidfile <instance>/qemu.pid
 *     -rtc base=localtime
 *     -serial file:<instance>/logs/serial.log
 *
 * Machine/device choices (verified against BlissOS / Android-x86 docs):
 *   - q35: i440fx is broken for Android-x86 graphics on modern QEMU.
 *   - vmport=off: avoids a known slowdown/hang with the VMware port.
 *   - -cpu max: works under WHPX, KVM and TCG alike.
 *   - v3.1 "mượt" (smoothness) perf knobs:
 *       hpet=off       q35's emulated HPET is slow and Android-x86 uses the
 *                      TSC anyway; the extra timer only burns VM exits;
 *       -cpu host      Linux + writable /dev/kvm: bare-metal model, fastest
 *                      under KVM ("max" kept for WHPX/TCG - it is refused
 *                      there);
 *       virtio-rng-pci host entropy so Android boot does not stall on
 *                      getrandom() (Linux only: Windows QEMU builds lack
 *                      the rng-random backend and would refuse to start);
 *       cache=         PERFORMANCE profile -> writeback (fewer host fsync
 *                      stalls, smoother app installs/loading); every other
 *                      profile keeps crash-safe writethrough because
 *                      watchdog kill-restarts must never corrupt the qcow2
 *                      (treo farms depend on that);
 *       aio=io_uring   Linux + KVM + QEMU >= 5.0: kernel async disk I/O
 *                      instead of QEMU's default thread pool (version
 *                      probed once per process, silently omitted when the
 *                      probe fails - no qemu binary / old version).
 *   - virtio-gpu-pci (2D only, no virgl: virgl is broken in Windows QEMU builds).
 *   - virtio-blk (if=virtio) for the disk: fast, stable, cross-platform.
 *   - virtio-net with a DETERMINISTIC MAC derived from the instance id, so
 *     Android keeps its identity / DHCP lease across restarts.
 *   - virtio-tablet-pci/keyboard-pci/balloon-pci for input + memory management.
 *
 * Security invariants (never regress these):
 *   - NO system()/popen: every child is spawned from an argv array.
 *   - Every network endpoint (VNC, QMP, ADB hostfwd) binds to 127.0.0.1
 *     ONLY.  v1 bound 0.0.0.0 and exposed root ADB to the whole LAN.
 */

#include "qemu_launcher.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#else
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <poll.h>                          /* QEMU -version stdout probe  */
#  include <signal.h>                        /* SIGKILL a hung probe child  */
#  include <unistd.h>                        /* access/fork/execvp for KVM  */
#endif

/* util.c owns the data dir but deliberately does not export the raw accessor
 * through util.h; the engine surfaces it as nexus_get_data_dir().  We try the
 * public getter first and fall back to the raw symbol so this unit also
 * works before the engine is fully up.  (Compatible redeclaration is fine
 * if util.h grows a prototype later.) */
extern const char *nx_util_data_dir_raw(void);

/* Hard cap on argv slots.  Worst case after the v3.1 perf pass: 41 argv
 * strings (37 base + 4 install-boot + 2 Linux-only virtio-rng) + NULL =
 * 42 slots, so the cap of 48 still leaves 6 slots of headroom and does
 * NOT need a bump. */
#define LAUNCH_ARG_MAX 48

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Layered data-dir lookup: public getter -> init -> raw accessor. */
static const char *launch_data_dir(void)
{
    const char *d = nexus_get_data_dir();
    if (d && d[0])
        return d;
    if (nx_util_init_data_dir() == 0) {
        d = nexus_get_data_dir();
        if (d && d[0])
            return d;
        d = nx_util_data_dir_raw();
        if (d && d[0])
            return d;
    }
    return NULL;
}

/* malloc'd copy of s (NULL in -> NULL out, NULL on OOM).  Every string we
 * hand to argv[] or to the process spawner is allocated through this so the
 * whole array can be released by nx_launch_free_argv(). */
static char *strdup_or_null(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

/* File size in bytes, -1 if missing/unreadable. */
static long long file_size_bytes(const char *path)
{
    if (!path || !path[0])
        return -1;
#ifdef _WIN32
    struct _stati64 st;
    wchar_t wpath[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(path, wpath, NEXUS_MAX_PATH) < 0)
        return -1;
    if (_wstati64(wpath, &st) != 0)
        return -1;
    return (long long)st.st_size;
#else
    struct stat st;
    if (stat(path, &st) != 0)
        return -1;
    return (long long)st.st_size;
#endif
}

/* Does path look like a real qcow2 image?  A valid qcow2 always starts
 * with the magic "QFI\xfb" and needs at least header + refcount table +
 * refcount block + L1 table, one cluster each.  Even at the minimum
 * cluster size of 512 bytes that is 4*512 = 2048 bytes, so anything
 * <= 512 bytes can never be a valid qcow2.  We only ever boot these
 * disks with an explicit format=qcow2, so a file failing this check is
 * a failed/interrupted create or a stray file -- never bootable data. */
static bool disk_looks_valid_qcow2(const char *path)
{
    if (file_size_bytes(path) <= 512)
        return false;
    char magic[5] = {0};
    if (nx_read_file(path, magic, sizeof(magic)) != 4)
        return false;
    return memcmp(magic, "QFI\xfb", 4) == 0;
}

/* Replace every char outside [A-Za-z0-9._-] with '_' so the value is safe
 * to embed in the QEMU process name.  The engine already validates names
 * (nx_name_valid allows spaces); this is defense in depth. */
static void sanitize_name(const char *in, char *out, size_t outsz)
{
    if (!outsz)
        return;
    size_t o = 0;
    if (!in)
        in = "";
    for (const unsigned char *p = (const unsigned char *)in;
         *p && o + 1 < outsz; p++) {
        unsigned char c = *p;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out[o++] = ok ? (char)c : '_';
    }
    out[o] = '\0';
    if (o == 0)
        nx_strlcpy(out, "vm", outsz);   /* never emit an empty -name */
}

/* Recover the numeric instance id from <data>/instances/<id>.  Returns -1
 * if the basename is not a plain decimal number. */
static int instance_id_from_dir(const char *dir)
{
    if (!dir || !dir[0])
        return -1;
    const char *base = dir + strlen(dir);
    while (base > dir && base[-1] != '/' && base[-1] != '\\')
        base--;
    if (*base < '0' || *base > '9')
        return -1;
    long v = 0;
    for (const char *q = base; *q >= '0' && *q <= '9'; q++) {
        v = v * 10 + (*q - '0');
        if (v > 0xFFFFFF)
            return -1;
    }
    return (int)v;
}

/* qemu_exe / img_exe are documented out-param caches ("Writes resolved exe
 * into p->qemu_exe" per qemu_launcher.h).  The const on NxLaunchPaths *p
 * protects the *path* fields; callers always pass a mutable stack struct,
 * so writing the cache through this helper is safe in practice.  (Writing
 * through the const-cast is defined behavior per C11 6.7.3p7 as long as the
 * pointed-to object is NOT itself defined const -- char bytes accessed via
 * char*, so no strict-aliasing concern either.) */
static void launch_cache_exe(const char *dst_in, const char *src)
{
    if (!dst_in || !src)
        return;
    nx_strlcpy((char *)dst_in, src, NEXUS_MAX_PATH);
}

/* Append one malloc'd string to argv; false on OOM / overflow. */
static bool argv_push(char **argv, int *n, int cap, const char *s)
{
    if (!argv || !n || *n >= cap - 1)
        return false;
    char *d = strdup_or_null(s);
    if (!d)
        return false;
    argv[(*n)++] = d;
    return true;
}

/* Bounds-safe line append for the doctor report. */
static void report_append(char *report, int report_len, const char *line)
{
    if (!report || report_len <= 1 || !line)
        return;
    size_t cur = strlen(report);        /* report is always NUL-terminated */
    if ((int)cur >= report_len - 2)     /* keep room for "\n\0" */
        return;
    nx_strlcat(report, line, (size_t)report_len);
    nx_strlcat(report, "\n", (size_t)report_len);
}

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

int nx_launch_paths(int id, NxLaunchPaths *out)
{
    if (!out || id < 1)
        return -1;

    const char *data = launch_data_dir();
    if (!data || !data[0])
        return -1;

    memset(out, 0, sizeof(*out));

    char ids[16];
    nx_snfmt(ids, sizeof(ids), "%d", id);

    char inst_root[NEXUS_MAX_PATH];
    nx_path_join(inst_root, sizeof(inst_root), data, "instances");

    nx_path_join(out->instance_dir, NEXUS_MAX_PATH, inst_root, ids);
    nx_path_join(out->disk_path, NEXUS_MAX_PATH, out->instance_dir, "disk.qcow2");
    nx_path_join(out->pid_path, NEXUS_MAX_PATH, out->instance_dir, "qemu.pid");
    nx_path_join3(out->serial_log, NEXUS_MAX_PATH, out->instance_dir, "logs",
                  "serial.log");

    /* qemu_exe / img_exe stay empty here; they are filled as caches by
     * nx_launch_build_argv / nx_launch_provision. */
    return 0;
}

/* ------------------------------------------------------------------ */
/* Provisioning (qemu-img create)                                      */
/* ------------------------------------------------------------------ */

/* Resolve qemu-img honoring a pre-filled p->img_exe cache from the caller.
 * Returns 0 and fills img on success. */
static int find_img_tool(const NxLaunchPaths *p, char *img, size_t imgsz)
{
    if (p && p->img_exe[0] != '\0' && nx_file_exists(p->img_exe)) {
        nx_strlcpy(img, p->img_exe, imgsz);
        return 0;
    }
    if (nx_tool_find("qemu-img", img, (int)imgsz) != 0)
        return -1;
    if (p && p->img_exe[0] == '\0')
        launch_cache_exe(p->img_exe, img);   /* document out-param cache */
    return 0;
}

int nx_launch_provision(const NxLaunchPaths *p, const NexusInstanceConfig *cfg)
{
    if (!p || !cfg)
        return -1;
    if (!p->instance_dir[0] || !p->disk_path[0])
        return -1;

    /* 1. Resolve qemu-img. */
    char img[NEXUS_MAX_PATH] = {0};
    if (find_img_tool(p, img, sizeof(img)) != 0)
        return -1;                          /* qemu-img missing            */

    /* 2. Create <instance_dir> and <instance_dir>/logs. */
    if (nx_mkdir_p(p->instance_dir) != 0)
        return -2;
    char logs[NEXUS_MAX_PATH];
    nx_path_join(logs, sizeof(logs), p->instance_dir, "logs");
    if (nx_mkdir_p(logs) != 0)
        return -2;

    /* 3. Already provisioned?  Only a VALID qcow2 (magic + sane size)
     *    counts: accepting any non-empty file (v1 of this check) let a
     *    0-byte/partial/garbage leftover brick every later boot because
     *    QEMU is handed format=qcow2 and rejects the file.  Anything that
     *    fails disk_looks_valid_qcow2 is discarded so qemu-img create
     *    starts clean.  This matches nx_launch_disk_state's verdict, so
     *    provisioning can never "succeed" with a disk it would call
     *    invalid one call later. */
    if (disk_looks_valid_qcow2(p->disk_path))
        return 0;
    if (nx_file_exists(p->disk_path))
        nx_delete_file(p->disk_path);

    /* 4. Build argv: qemu-img create -f qcow2 <disk> <storage_gb>G
     *    (writable stack buffers: nx_proc_spawn takes char*const[]) */
    int gb = cfg->storage_gb;
    if (gb < 1)
        gb = NEXUS_DEFAULT_STORAGE_GB;
    if (gb > 128)
        gb = 128;                           /* store validates 4..128      */

    char a0[NEXUS_MAX_PATH];
    char a1[] = "create";
    char a2[] = "-f";
    char a3[] = "qcow2";
    char a4[NEXUS_MAX_PATH];
    char a5[24];

    nx_strlcpy(a0, img, sizeof(a0));
    nx_strlcpy(a4, p->disk_path, sizeof(a4));
    nx_snfmt(a5, sizeof(a5), "%dG", gb);

    char *argv[7];
    argv[0] = a0;                           /* program name                */
    argv[1] = a1;
    argv[2] = a2;
    argv[3] = a3;
    argv[4] = a4;
    argv[5] = a5;
    argv[6] = NULL;

    NxProcess proc;
    memset(&proc, 0, sizeof(proc));
    if (nx_proc_spawn(img, argv, NX_SPAWN_NONE, &proc) != 0)
        return -2;                          /* spawn failed                */

    /* 5. Wait up to 30 s (qcow2 creation is fast, but AV scans or network
     *    home directories can stall qemu-img on Windows). */
    bool exited = false;
    for (int waited_ms = 0; waited_ms < 30000; ) {
        int r = nx_proc_wait(&proc, 500);
        if (r == 1) {                       /* exited                      */
            exited = true;
            break;
        }
        if (r < 0)                          /* wait error: treat as stuck  */
            break;
        waited_ms += 500;                   /* r == 0: still running       */
    }

    /* 6. Best-effort exit status (the nx_proc API has no exit-code field).
     *    -1 = unknown; the file check below is the authoritative verdict. */
    int img_status = -1;
    if (exited) {
#ifdef _WIN32
        if (proc.h_process) {
            DWORD code = 0;
            if (GetExitCodeProcess((HANDLE)proc.h_process, &code) &&
                code != STILL_ACTIVE)
                img_status = (int)code;
        }
#else
        int st = 0;
        pid_t wp = (pid_t)proc.pid;
        if (wp > 0 && waitpid(wp, &st, WNOHANG) == wp)
            img_status = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
        /* ECHILD (already reaped inside nx_proc_wait) -> stays unknown. */
#endif
    }

    if (!exited) {
        nx_proc_terminate(&proc, 3000);     /* stuck: kill qemu-img        */
        nx_proc_close(&proc);
        return -3;
    }
    nx_proc_close(&proc);

    if (img_status > 0)
        return -3;                          /* qemu-img itself failed      */

    /* 7. Authoritative success check: the create must have produced a
     *    non-empty file (a real qcow2 is always a few hundred KB; 0 bytes
     *    means the create never wrote anything).  Kept lenient on purpose:
     *    strict qcow2 validation happens on the NEXT provision via
     *    disk_looks_valid_qcow2, which would recreate a bad disk. */
    if (file_size_bytes(p->disk_path) <= 0)
        return -3;

    return 0;
}

/* ------------------------------------------------------------------ */
/* v3.1 perf probes (Linux only)                                       */
/* ------------------------------------------------------------------ */
/* Everything in this section is gated to non-Windows builds: io_uring
 * does not exist on MinGW/Windows QEMU, and the rng-random backend is
 * missing there too, so the probes would be dead weight. */

#ifndef _WIN32

/* Cache for qemu_version_major(): probed ONCE per process per exe path.
 * s_ver_major == -1 means "never probed"; 0 means "probed and unknown".
 * Both outcomes cache, so a missing qemu binary can never cause a spawn
 * storm.  (Single-threaded start path by design; the engine builds argv
 * from its control thread only.  A hypothetical race would at worst
 * re-probe or skip the aio knob - never produce a bad guest flag.) */
static int  s_ver_major = -1;
static char s_ver_exe[NEXUS_MAX_PATH];

/* KVM is only worth optimizing for when /dev/kvm is actually WRITABLE by
 * us: the node is usually 0660 root:kvm, so a mere existence check (or
 * F_OK) would lie to users outside the kvm group, hand them -cpu host
 * and then have QEMU die under the TCG fallback. */
static bool kvm_usable(void)
{
    return access("/dev/kvm", W_OK) == 0;
}

/* Parse the major number out of a first line like
 *     "QEMU emulator version 8.2.0 (Debian 1:8.2.0+ds-2)"
 * Returns the major (e.g. 8), or 0 when the line is unrecognized. */
static int parse_qemu_version_major(const char *s)
{
    const char *v = strstr(s, "version");
    if (!v)
        return 0;
    for (; *v; v++) {
        if (*v >= '0' && *v <= '9') {
            int major = 0;
            while (*v >= '0' && *v <= '9') {
                major = major * 10 + (*v - '0');
                if (major > 999)
                    return 0;            /* garbage, not a version      */
                v++;
            }
            return major;
        }
    }
    return 0;
}

/* Run "<exe> -version", capture the first stdout line and return QEMU's
 * major version (0 = unknown/failed).  Used to decide whether
 * aio=io_uring (needs QEMU >= 5.0) can be added to -drive.
 *
 * Project rule compliance and robustness notes:
 *   - NO system()/popen anywhere: the child is fork+pipe+execvp'd from an
 *     argv array, so a hostile NEXUS_QEMU_DIR can never inject a shell.
 *   - 3 s poll deadline bounds a hung or foreign "qemu"; on timeout the
 *     child is SIGKILLed - process group wide, so wrapper scripts cannot
 *     leave orphaned helpers - and reaped, so the probe leaks no zombies.
 *   - Every failure (missing exe, exec error, timeout, unparsable output)
 *     returns 0, which callers treat as "feature unavailable".  That is
 *     what keeps nx_launch_build_argv usable in unit tests / CI sandboxes
 *     without a qemu binary: the first probe fails fast (execvp error ->
 *     child exits 127 -> EOF), gets cached, and no later call respawns.
 *     Deliberately silent - this is a hot path, no log spam. */
static int qemu_version_major(const char *exe)
{
    if (!exe || !exe[0])
        return 0;

    /* Cache hit for this exact exe path (success AND failure both cache;
     * re-probe only when the resolved exe changes). */
    if (s_ver_major >= 0 && strcmp(s_ver_exe, exe) == 0)
        return s_ver_major;

    int major = 0;                          /* pessimistic default        */

    /* execvp wants char *const argv[]; "-version" lives in a writable
     * local so no string literal is poked. */
    char vopt[] = "-version";
    char *av[3];
    av[0] = (char *)exe;                    /* program name               */
    av[1] = vopt;
    av[2] = NULL;

    int fds[2];
    if (pipe(fds) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            /* Child: stdout -> pipe, own process group, then exec.  Only
             * async-signal-safe calls (close/dup2/setpgid/execvp/_exit)
             * between fork and exec.  The own pgrp means a wrapper script
             * that forks helpers can later be killed wholesale. */
            close(fds[0]);
            dup2(fds[1], STDOUT_FILENO);
            close(fds[1]);
            setpgid(0, 0);
            execvp(exe, av);
            _exit(127);                     /* exec failed                */
        }
        if (pid > 0) {
            /* Mirror setpgid in the parent: it closes the race where we
             * would kill(-pid) before the child managed to create its
             * group (that would leave the blocking waitpid waiting on an
             * unkilled hung child).  Failure here is fine - it means the
             * child-side call already ran. */
            (void)setpgid(pid, pid);
            close(fds[1]);                  /* parent keeps the read end  */

            char buf[256];
            size_t len = 0;
            buf[0] = '\0';

            /* Read the first line under a 3 s deadline; poll() doubles as
             * the sleep.  Stop at EOF (child gone), first newline (we have
             * the version line), full buffer or deadline. */
            uint64_t deadline = nx_time_ms() + 3000;
            for (;;) {
                int64_t left = (int64_t)(deadline - nx_time_ms());
                if (left <= 0)
                    break;                  /* deadline hit               */
                struct pollfd pfd;
                pfd.fd = fds[0];
                pfd.events = POLLIN;
                pfd.revents = 0;
                int pr = poll(&pfd, 1, (int)left);
                if (pr < 0)
                    continue;               /* EINTR & friends: retry     */
                if (pr == 0)
                    break;                  /* deadline hit               */
                ssize_t got = read(fds[0], buf + len, sizeof(buf) - 1 - len);
                if (got < 0)
                    continue;               /* EINTR: retry (bounded)     */
                if (got == 0)
                    break;                  /* EOF: child exited          */
                len += (size_t)got;
                buf[len] = '\0';
                if (strchr(buf, '\n') || len >= sizeof(buf) - 1)
                    break;                  /* first line complete        */
            }
            close(fds[0]);

            major = parse_qemu_version_major(buf);

            /* Reap the probe child.  If it is somehow still alive (hung
             * -version), SIGKILL its WHOLE process group - the child runs
             * in its own pgrp, so even a wrapper that forked helpers can
             * not leave orphans behind - then reap the leader.  SIGKILL
             * acts immediately, so the blocking waitpid cannot stick. */
            int st = 0;
            if (waitpid(pid, &st, WNOHANG) == 0) {
                kill(-pid, SIGKILL);        /* whole probe group          */
                waitpid(pid, &st, 0);
            }
        } else {
            /* fork failed (EAGAIN/ENOMEM): close both ends, report 0. */
            close(fds[0]);
            close(fds[1]);
        }
    }

    /* Cache the verdict for this exe whatever it was, so we probe at most
     * once per process per path. */
    s_ver_major = major;
    nx_strlcpy(s_ver_exe, exe, sizeof(s_ver_exe));
    return major;
}

#endif /* !_WIN32 */

/* ------------------------------------------------------------------ */
/* argv construction                                                   */
/* ------------------------------------------------------------------ */

char **nx_launch_build_argv(const NxLaunchPaths *p,
                            const NexusInstanceConfig *cfg,
                            int adb_port, int vnc_port, int qmp_port,
                            bool install_boot, const char *iso_path,
                            char mac_last[6])
{
    if (!p || !cfg)
        return NULL;
    if (!p->disk_path[0] || !p->pid_path[0] || !p->serial_log[0])
        return NULL;
    if (!p->instance_dir[0])
        return NULL;
    if (qmp_port < 1 || qmp_port > 65535)
        return NULL;                        /* QMP is mandatory for control */

    /* ---- executable: engine cache -> tool search -> plain name.
     *      The engine is expected to check tool availability before it
     *      ever calls start, so the plain-name fallback is safe. -------- */
    char exe[NEXUS_MAX_PATH];
    if (p->qemu_exe[0] != '\0' && nx_file_exists(p->qemu_exe)) {
        nx_strlcpy(exe, p->qemu_exe, sizeof(exe));
    } else if (nx_tool_find("qemu-system-x86_64", exe, sizeof(exe)) != 0) {
        nx_strlcpy(exe, "qemu-system-x86_64", sizeof(exe));
    }
    launch_cache_exe(p->qemu_exe, exe);     /* documented out-param cache  */

    /* ---- instance id + sanitized name ---- */
    int id = instance_id_from_dir(p->instance_dir);
    if (id < 0)
        id = 0;

    char safe[NEXUS_MAX_NAME];
    sanitize_name(cfg->name, safe, sizeof(safe));

    char name_arg[NEXUS_MAX_NAME + 32];
    nx_snfmt(name_arg, sizeof(name_arg), "nexus-%d-%s", id, safe);

    /* ---- machine: q35, accel with TCG fallback, vmport off.
     *      hpet=off (v3.1): q35's emulated HPET is slow (every guest
     *      timer read is a VM exit) and Android-x86 clocks itself off the
     *      TSC anyway, so the extra emulated timer only costs us.  q35
     *      supports hpet=off on both platforms. ------------------------- */
    char machine_arg[64];
#ifdef _WIN32
    nx_strlcpy(machine_arg, "q35,accel=whpx:tcg,vmport=off,hpet=off",
               sizeof(machine_arg));
#else
    nx_strlcpy(machine_arg, "q35,accel=kvm:tcg,vmport=off,hpet=off",
               sizeof(machine_arg));
#endif

    /* ---- cpu / memory (light sanity clamping; store validates) ----
     *      -cpu max everywhere (v3.1.1): under KVM, "max" resolves to the
     *      host model plus all KVM-enabled features - within noise of
     *      "-cpu host" - but unlike "host" it is ALSO valid on the TCG
     *      fallback. v3.1.0 used "host" when /dev/kvm was writable; a
     *      machine with a writable-but-broken KVM (broken module, nested
     *      virt restriction) silently fell back to TCG where QEMU REFUSES
     *      "host" and the instance failed to start at all. One rare
     *      failure mode traded away for zero measurable performance. */
    const char *cpu_model = "max";

    int cpus = cfg->cpu_cores;
    if (cpus < 1)
        cpus = NEXUS_DEFAULT_CPUS;
    if (cpus > 8)
        cpus = 8;
    char smp_arg[16];
    nx_snfmt(smp_arg, sizeof(smp_arg), "%d", cpus);

    int ram = cfg->ram_mb;
    if (ram < 128)
        ram = NEXUS_DEFAULT_RAM_MB;
    if (ram > 32768)
        ram = 32768;
    char m_arg[16];
    nx_snfmt(m_arg, sizeof(m_arg), "%d", ram);

    /* ---- disk: THE fix vs v1 - a real qcow2 on virtio-blk.
     *      Cache mode by perf profile (v3.1):
     *        PERFORMANCE -> writeback (QEMU default): the host no longer
     *          fsyncs on every guest flush, so app installs / asset loads
     *          stop stalling the guest = smoother;
     *        all others   -> writethrough, crash-safe: a watchdog
     *          kill-restart can never corrupt the qcow2 (treo farms run
     *          for weeks and DEPEND on that guarantee).
     *      detect-zeroes stays off on purpose: the zero-pattern scan costs
     *      more than it ever saves on an Android image.
     *      Buffer: +80 because the worst case is now
     *      "file=" + path(1023) + ",if=virtio,format=qcow2,cache=writethrough"
     *      + ",aio=io_uring" + NUL = 1084 bytes (+64 would leave only 4). */
    char drive_arg[NEXUS_MAX_PATH + 80];
    const char *cache_mode =
        (cfg->profile == NEXUS_PROFILE_PERFORMANCE) ? "writeback"
                                                    : "writethrough";
    nx_snfmt(drive_arg, sizeof(drive_arg),
             "file=%s,if=virtio,format=qcow2,cache=%s",
             p->disk_path, cache_mode);
#ifndef _WIN32
    /* aio=io_uring (v3.1, Linux only): kernel async disk I/O instead of
     * QEMU's default thread pool = lower latency under load.  Added only
     * when ALL hold: (a) Linux, (b) KVM usable, (c) QEMU >= 5.0 (probed
     * once per process via "<exe> -version").  Probe failure / missing
     * qemu / old qemu -> silently keep the default AIO so this builder
     * stays usable in tests and CI without a real QEMU install. */
    if (kvm_usable() && qemu_version_major(exe) >= 5)
        nx_strlcat(drive_arg, ",aio=io_uring", sizeof(drive_arg));
#endif

    /* ---- network: always on, but ADB forward only when enabled and the
     *      port is sane.  hostfwd binds 127.0.0.1 ONLY (never 0.0.0.0). -- */
    bool fwd_adb = cfg->enable_adb && adb_port >= 1 && adb_port <= 65535;
    char netdev_arg[NEXUS_MAX_PATH];
    if (fwd_adb)
        nx_snfmt(netdev_arg, sizeof(netdev_arg),
                 "user,id=net0,hostfwd=tcp:127.0.0.1:%d-:5555", adb_port);
    else
        nx_strlcpy(netdev_arg, "user,id=net0", sizeof(netdev_arg));

    /* deterministic MAC 52:54:00:<id_hi>:<id_lo>:01 (QEMU/KVM OUI prefix);
     * reported back to the caller through mac_last[6] */
    unsigned char mac[6] = {
        0x52, 0x54, 0x00,
        (unsigned char)((id >> 8) & 0xFF),
        (unsigned char)(id & 0xFF),
        0x01
    };
    if (mac_last)
        memcpy(mac_last, mac, 6);

    char netpci_arg[64];   /* "virtio-net-pci,netdev=net0,mac=" (32) +
                            * "52:54:00:xx:xx:01" (17) + NUL = 50 bytes  */
    nx_snfmt(netpci_arg, sizeof(netpci_arg),
             "virtio-net-pci,netdev=net0,mac=%02x:%02x:%02x:%02x:%02x:%02x",
             (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2],
             (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]);

    /* ---- display: headless or localhost-only VNC ---- */
    int display = vnc_port - 5900;          /* 5901 -> "1", 5900 -> "0"    */
    if (display < 0 || display > 99) {
        if (!cfg->headless)
            return NULL;                    /* invalid VNC port, fail fast */
        display = 1;                        /* unused in headless mode     */
    }
    char vnc_arg[32];
    nx_snfmt(vnc_arg, sizeof(vnc_arg), "127.0.0.1:%d", display);

    /* ---- QMP control channel (localhost only) ---- */
    char qmp_arg[96];
    nx_snfmt(qmp_arg, sizeof(qmp_arg),
             "tcp:127.0.0.1:%d,server=on,wait=off", qmp_port);

    /* ---- serial log ---- */
    char serial_arg[NEXUS_MAX_PATH + 16];
    nx_snfmt(serial_arg, sizeof(serial_arg), "file:%s", p->serial_log);

    /* ---- assemble (every string malloc'd) ---- */
    char **argv = (char **)calloc((size_t)LAUNCH_ARG_MAX, sizeof(char *));
    if (!argv)
        return NULL;
    int n = 0;

#define PUSH(s) do { if (!argv_push(argv, &n, LAUNCH_ARG_MAX, (s))) goto fail; } while (0)

    PUSH(exe);
    PUSH("-name");      PUSH(name_arg);
    PUSH("-machine");   PUSH(machine_arg);
    PUSH("-cpu");       PUSH(cpu_model);   /* host under KVM, max else    */
    PUSH("-smp");       PUSH(smp_arg);
    PUSH("-m");         PUSH(m_arg);
    PUSH("-drive");     PUSH(drive_arg);

    if (install_boot && iso_path && iso_path[0]) {
        PUSH("-cdrom"); PUSH(iso_path);
        PUSH("-boot");  PUSH("once=d");     /* CD once, then disk boots    */
    }

    /* v3.2.1 (CI VM test catch): QEMU 10 removed the short "virtio-gpu"
     * style aliases - only the canonical *-pci model names work across
     * QEMU 6..10. The mock-QEMU unit tests cannot catch this (it does
     * not validate device names); the real-VM CI job does. */
    PUSH("-device");    PUSH("virtio-gpu-pci");         /* 2D, no virgl    */
    PUSH("-device");    PUSH("virtio-tablet-pci");
    PUSH("-device");    PUSH("virtio-keyboard-pci");
    PUSH("-device");    PUSH("virtio-balloon-pci");
#ifndef _WIN32
    /* v3.1: entropy for the guest (Linux only).  Android boot blocks
     * badly on getrandom() when entropy sources are few; virtio-rng feeds
     * it from the host (default /dev/urandom backend) and removes that
     * boot jank.  Compile-time gated: Windows QEMU builds ship without
     * the rng-random backend and would refuse to start with the device. */
    PUSH("-device");    PUSH("virtio-rng-pci");
#endif
    PUSH("-netdev");    PUSH(netdev_arg);
    PUSH("-device");    PUSH(netpci_arg);

    if (cfg->headless) {
        PUSH("-display"); PUSH("none");     /* screendump still works      */
    } else {
        PUSH("-vnc");    PUSH(vnc_arg);     /* 127.0.0.1 only              */
    }

    PUSH("-qmp");       PUSH(qmp_arg);
    PUSH("-pidfile");   PUSH(p->pid_path);
    PUSH("-rtc");       PUSH("base=localtime");
    PUSH("-serial");    PUSH(serial_arg);

#undef PUSH

    argv[n] = NULL;
    return argv;

fail:
    nx_launch_free_argv(argv);
    return NULL;
}

void nx_launch_free_argv(char **argv)
{
    if (!argv)
        return;
    for (char **a = argv; *a; a++)
        free(*a);
    free(argv);
}

/* ------------------------------------------------------------------ */
/* Disk state                                                          */
/* ------------------------------------------------------------------ */

int nx_launch_disk_state(const NxLaunchPaths *p)
{
    if (!p || !p->disk_path[0])
        return -1;

    char img[NEXUS_MAX_PATH] = {0};
    if (find_img_tool(p, img, sizeof(img)) != 0)
        return -1;                          /* qemu-img missing            */

    if (!nx_file_exists(p->disk_path))
        return 0;                           /* no disk yet                 */

    /* nx_proc_spawn has no output capture, so instead of parsing
     * "qemu-img info" we use the cheap, honest check shared with
     * nx_launch_provision: a valid qcow2 carries the "QFI\xfb" magic and
     * is well over 512 bytes (header + refcount/L1 tables), while a
     * failed/interrupted create does not. */
    return disk_looks_valid_qcow2(p->disk_path) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Environment doctor                                                  */
/* ------------------------------------------------------------------ */

int nx_launch_doctor(char *report, int report_len)
{
    int mask = 0;

    if (report && report_len > 0)
        report[0] = '\0';

    char qemu_exe[NEXUS_MAX_PATH] = {0};
    char img_exe[NEXUS_MAX_PATH]  = {0};
    char adb_exe[NEXUS_MAX_PATH]  = {0};

    bool have_qemu = nx_tool_find("qemu-system-x86_64", qemu_exe,
                                  sizeof(qemu_exe)) == 0;
    bool have_img  = nx_tool_find("qemu-img", img_exe, sizeof(img_exe)) == 0;
    bool have_adb  = nx_tool_find("adb", adb_exe, sizeof(adb_exe)) == 0;

    if (have_qemu) mask |= 0x01;            /* bit0 qemu                   */
    if (have_img)  mask |= 0x02;            /* bit1 qemu-img               */
    if (have_adb)  mask |= 0x04;            /* bit2 adb                    */

    bool accel_ok = false;
#ifdef _WIN32
    /* WHPX cannot be probed reliably without spawning QEMU ("-accel help"
     * would need output capture we do not have).  We always launch with
     * accel=whpx:tcg, which degrades to TCG automatically, so report the
     * feature as available and tell the user how to verify. */
    accel_ok = true;
#else
    accel_ok = nx_file_exists("/dev/kvm") && access("/dev/kvm", W_OK) == 0;
#endif
    if (accel_ok) mask |= 0x08;             /* bit3 accel                  */

    char line[NEXUS_MAX_PATH + 128];

    report_append(report, report_len, "Nexus Environment Doctor");
    report_append(report, report_len, "========================");

    nx_snfmt(line, sizeof(line), "[%s] qemu-system-x86_64 : %s",
             have_qemu ? "OK" : "MISSING",
             have_qemu ? qemu_exe : "not found");
    report_append(report, report_len, line);

    nx_snfmt(line, sizeof(line), "[%s] qemu-img : %s",
             have_img ? "OK" : "MISSING",
             have_img ? img_exe : "not found (required to create disks)");
    report_append(report, report_len, line);

    nx_snfmt(line, sizeof(line), "[%s] adb : %s",
             have_adb ? "OK" : "MISSING",
             have_adb ? adb_exe : "not found (optional: input & apk control)");
    report_append(report, report_len, line);

#ifdef _WIN32
    nx_snfmt(line, sizeof(line),
             "[%s] accel (WHPX) : assumed available - check 'systeminfo' "
             "Hyper-V Requirements; QEMU falls back to TCG automatically "
             "(accel=whpx:tcg)",
             accel_ok ? "OK" : "MISSING");
#else
    if (accel_ok) {
        nx_strlcpy(line, "[OK] accel (KVM) : /dev/kvm present and writable",
                   sizeof(line));
    } else if (nx_file_exists("/dev/kvm")) {
        nx_strlcpy(line,
                   "[MISSING] accel (KVM) : /dev/kvm not writable - add your "
                   "user to the 'kvm' group (TCG fallback used, slower)",
                   sizeof(line));
    } else {
        nx_strlcpy(line,
                   "[MISSING] accel (KVM) : /dev/kvm not present - enable "
                   "VT-x/AMD-V and load the kvm module (TCG fallback, slower)",
                   sizeof(line));
    }
#endif
    report_append(report, report_len, line);

    const char *data = launch_data_dir();
    nx_snfmt(line, sizeof(line), "Data dir: %s",
             (data && data[0]) ? data
                               : "unavailable (call nexus_init first)");
    report_append(report, report_len, line);

    report_append(report, report_len, "");
    report_append(report, report_len, "Tips:");
    report_append(report, report_len,
        "  * Put qemu-system-x86_64 and qemu-img in one folder and point "
        "NEXUS_QEMU_DIR at it (or install them on PATH).");
    report_append(report, report_len,
        "  * adb ships with Android 'platform-tools'; point NEXUS_ADB_DIR "
        "at its folder.");
#ifndef _WIN32
    report_append(report, report_len,
        "  * No /dev/kvm? Enable virtualization (VT-x/AMD-V) in the BIOS, "
        "run 'sudo modprobe kvm_intel' (or kvm_amd) and add your user to "
        "the 'kvm' group.");
#else
    report_append(report, report_len,
        "  * WHPX needs the 'Windows Hypervisor Platform' optional feature "
        "(Turn Windows features on or off).");
#endif

    return mask;
}
