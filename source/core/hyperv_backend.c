/*
 * Nexus - Hyper-V Backend (v3)
 * Native Windows Hyper-V Android VMs: ZERO QEMU DOWNLOAD.
 *
 * Every Hyper-V operation runs through powershell.exe spawned with an
 * explicit argv array (CreateProcessW under the hood) - there is NO
 * system()/popen() and no shell in between. Dynamic values (VM names,
 * paths, MACs) are embedded as PowerShell single-quoted literals produced
 * by nx_hv_ps_escape(), so nothing can ever break out of the quoting, and
 * no script ever contains a double-quote character.
 *
 * VM naming: all Nexus-owned VMs are named "NEXUS-<id>-<sanitized>" and
 * Nexus only ever mutates VMs with that prefix.
 *
 * Crash supervision contract (the "treo" glue): the Hyper-V worker
 * process (vmwp.exe, one per VM) is resolved after Start-VM and published
 * to the engine as the instance "pid". vmwp.exe dies whenever the VM
 * stops or crashes, so the existing pid-based watchdog detects Hyper-V
 * crashes with zero changes.
 *
 * Platform policy: the module COMPILES on Linux (pure helpers are unit
 * tested there), but every runtime call returns NX_HV_ERR_UNSUPPORTED.
 *
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

#include "hyperv_backend.h"
#include "util.h"
#include "process_manager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <inttypes.h>

#ifdef _WIN32
/* winsock2 BEFORE windows.h (MinGW warns otherwise) */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

/* ================================================================== */
/* Pure helpers (every platform; unit tested)                          */
/* ================================================================== */

const char *nx_hv_vm_name(char *dst, int dst_len, int id, const char *name)
{
    if (!dst || dst_len <= 0) return dst;

    /* Contract: the total never exceeds 79 chars (NxHvVmInfo.name is 80
     * incl. NUL), whatever the caller's buffer size. */
    int cap = dst_len - 1;
    if (cap > 79) cap = 79;

    int o = 0;
    o += nx_snfmt(dst + o, cap - o + 1, "NEXUS-%d-", id);
    if (o > cap) o = cap;

    if (name) {
        for (const unsigned char *p = (const unsigned char *)name;
             *p != '\0' && o < cap; p++) {
            unsigned char c = *p;
            dst[o++] = (isalnum(c) || c == '.' || c == '_' || c == '-')
                           ? (char)c : '-';
        }
    }
    /* never end on '-' (empty or all-invalid names collapse to the id) */
    while (o > 0 && dst[o - 1] == '-')
        o--;
    dst[o] = '\0';
    return dst;
}

void nx_hv_mac_for(int id, char *dst17)
{
    if (!dst17) return;
    unsigned v = (unsigned)id;
    nx_snfmt(dst17, 18, "02-50-4E-%02X-%02X-%02X",
             (v >> 16) & 0xFFu, (v >> 8) & 0xFFu, v & 0xFFu);
}

int nx_hv_ps_escape(const char *in, char *out, int out_len)
{
    if (!in || !out || out_len <= 0) return -1;
    int o = 0;
    for (const char *p = in; *p != '\0'; p++) {
        int need = (*p == '\'') ? 2 : 1;
        if (o + need > out_len - 1) return -1;
        out[o++] = *p;
        if (*p == '\'') out[o++] = '\'';
    }
    out[o] = '\0';
    return o;
}

int nx_hv_state_from_str(const char *s)
{
    if (!s || !s[0]) return NX_HV_STATE_OTHER;

#ifdef _WIN32
#define HV_STR_EQ(a, b) (_stricmp((a), (b)) == 0)
#else
#define HV_STR_EQ(a, b) (strcasecmp((a), (b)) == 0)
#endif
    if (HV_STR_EQ(s, "Off") || HV_STR_EQ(s, "OffCritical"))
        return NX_HV_STATE_OFF;
    if (HV_STR_EQ(s, "Starting") || HV_STR_EQ(s, "Resuming"))
        return NX_HV_STATE_STARTING;
    if (HV_STR_EQ(s, "Running") || HV_STR_EQ(s, "RunningCritical"))
        return NX_HV_STATE_RUNNING;
    if (HV_STR_EQ(s, "Paused"))
        return NX_HV_STATE_PAUSED;
    if (HV_STR_EQ(s, "Saved"))
        return NX_HV_STATE_SAVED;
    if (HV_STR_EQ(s, "Stopping") || HV_STR_EQ(s, "Pausing") ||
        HV_STR_EQ(s, "Saving"))
        return NX_HV_STATE_STOPPING;
#undef HV_STR_EQ
    return NX_HV_STATE_OTHER;
}

int nx_hv_parse_kv(const char *line, const char *key, char *out, int out_len)
{
    if (!line || !key || !key[0] || !out || out_len <= 0) return -1;
    size_t klen = strlen(key);

    const char *p = line;
    while (p) {
        /* candidate must start at line start or after a '|' */
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1;
            const char *e = strchr(v, '|');
            size_t n = e ? (size_t)(e - v) : strlen(v);
            if (n >= (size_t)out_len) n = (size_t)out_len - 1;
            memcpy(out, v, n);
            out[n] = '\0';
            return 0;
        }
        const char *next = strchr(p, '|');
        p = next ? next + 1 : NULL;
    }
    return -1;
}

int nx_hv_subnet_range(const char *cidr, uint32_t *net_ip,
                       uint32_t *first_host, uint32_t *last_host)
{
    if (!cidr) return -1;
    unsigned a, b, c, d, p;
    char extra;
    if (sscanf(cidr, "%u.%u.%u.%u/%u%c", &a, &b, &c, &d, &p, &extra) != 5)
        return -1;                          /* missing/garbage parts */
    if (a > 255u || b > 255u || c > 255u || d > 255u || p > 32u)
        return -1;

    uint32_t ip = (a << 24) | (b << 16) | (c << 8) | d;
    uint32_t mask = (p == 0) ? 0u : (0xFFFFFFFFu << (32u - p));
    uint32_t net = ip & mask;
    uint32_t first = net + 1u;              /* skip network address */
    uint32_t last = (net | ~mask);          /* broadcast */
    if (last > 0u) last -= 1u;              /* skip broadcast; /31 /32 end
                                               up first>last = "no scan" */

    if (net_ip) *net_ip = net;
    if (first_host) *first_host = first;
    if (last_host) *last_host = last;
    return 0;
}

/* ================================================================== */
/* Everything below touches the outside world and is Windows-only.     */
/* ================================================================== */

#ifndef _WIN32

/* POSIX build: pure helpers above work; runtime is unsupported. */

int nx_hv_env_probe(NxHvEnv *out)
{
    if (out) memset(out, 0, sizeof *out);
    return NX_HV_ERR_UNSUPPORTED;
}

const char *nx_hv_last_error(void)
{
    return "";
}

int nx_hv_doctor(char *report, int report_len)
{
    if (report && report_len > 0)
        nx_snfmt(report, report_len,
                 "Hyper-V backend: not supported on this platform "
                 "(Windows only)\r\n");
    return 0;
}

int nx_hv_enable(char *out, int out_len)
{
    if (out && out_len > 0)
        nx_snfmt(out, out_len,
                 "Hyper-V is only available on Windows.\r\n");
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_ensure_switch(char *switch_out, int switch_len,
                        char *veth_out, int veth_len)
{
    (void)switch_out; (void)switch_len; (void)veth_out; (void)veth_len;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_provision_disk(const char *vhdx_path, int storage_gb)
{
    (void)vhdx_path; (void)storage_gb;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_exists(const char *vm_name) { (void)vm_name; return -1; }

int nx_hv_vm_create(const char *vm_name, const char *vhdx_path,
                    const char *switch_name, int cpu, int ram_mb,
                    int width, int height, NexusPerfProfile profile,
                    char *guid_out, int guid_len)
{
    (void)vm_name; (void)vhdx_path; (void)switch_name; (void)cpu;
    (void)ram_mb; (void)width; (void)height; (void)profile;
    (void)guid_out; (void)guid_len;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_tune(const char *vm_name, int cpu, int ram_mb,
                  int width, int height, NexusPerfProfile profile)
{
    (void)vm_name; (void)cpu; (void)ram_mb; (void)width; (void)height;
    (void)profile;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_set_static_mac(const char *vm_name, const char *mac)
{
    (void)vm_name; (void)mac;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_start(const char *vm_name, uint64_t *vmwp_pid_out)
{
    (void)vm_name;
    if (vmwp_pid_out) *vmwp_pid_out = 0;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_stop(const char *vm_name, int timeout_s)
{
    (void)vm_name; (void)timeout_s;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_force_off(const char *vm_name)
{
    (void)vm_name;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_pause(const char *vm_name)
{
    (void)vm_name;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_resume(const char *vm_name)
{
    (void)vm_name;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_save(const char *vm_name)
{
    (void)vm_name;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_restore(const char *vm_name, uint64_t *vmwp_pid_out)
{
    (void)vm_name;
    if (vmwp_pid_out) *vmwp_pid_out = 0;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_attach_iso(const char *vm_name, const char *iso_path)
{
    (void)vm_name; (void)iso_path;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_detach_iso(const char *vm_name)
{
    (void)vm_name;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_snap_save(const char *vm_name, const char *tag)
{
    (void)vm_name; (void)tag;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_snap_restore(const char *vm_name, const char *tag)
{
    (void)vm_name; (void)tag;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_snap_delete(const char *vm_name, const char *tag)
{
    (void)vm_name; (void)tag;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_snap_list(const char *vm_name, char *out, int out_len)
{
    (void)vm_name;
    if (out && out_len > 0) out[0] = '\0';
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_delete(const char *vm_name, bool force)
{
    (void)vm_name; (void)force;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_info(const char *vm_name, NxHvVmInfo *out, int max_age_ms)
{
    (void)vm_name; (void)out; (void)max_age_ms;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vm_info_cached(const char *vm_name, NxHvVmInfo *out)
{
    (void)vm_name; (void)out;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_vmwp_pid(const char *vm_name, uint64_t *pid_out) { (void)vm_name; (void)pid_out; return NX_HV_ERR_UNSUPPORTED; }

int nx_hv_vm_list_all(NxHvVmInfo *out, int max)
{
    (void)out; (void)max;
    return -1;
}

int nx_hv_guest_ip(const char *mac, const char *veth_alias, int adb_port,
                   char *ip_out, int ip_len)
{
    (void)mac; (void)veth_alias; (void)adb_port; (void)ip_out; (void)ip_len;
    return NX_HV_ERR_UNSUPPORTED;
}

int nx_hv_open_console(const char *vm_name, const char *guid)
{
    (void)vm_name; (void)guid;
    return NX_HV_ERR_UNSUPPORTED;
}

#else /* ============================================================= */
/* Windows implementation                                              */
/* ================================================================== */

/* ---------------- locking (SRWLOCK, zeroed == init) ---------------- */

static SRWLOCK g_hv_lock;

static void hv_lock(void)   { AcquireSRWLockExclusive(&g_hv_lock); }
static void hv_unlock(void) { ReleaseSRWLockExclusive(&g_hv_lock); }

static void hv_sleep_ms(int ms)
{
    Sleep((DWORD)(ms > 0 ? ms : 0));
}

/* ---------------- powershell spawn + capture ----------------------- */

#define HV_PS_TIMEOUT_MS  25000
#define HV_PS_OUT_MAX     8192
#define HV_ARG_MAX        4096
#define HV_CMDLINE_MAX    16384

static char s_ps_exe[NEXUS_MAX_PATH];   /* cached once */

static const char *hv_ps_exe(void)
{
    if (s_ps_exe[0])
        return s_ps_exe;
    const char *root = getenv("SystemRoot");
    if (!root || !root[0])
        root = "C:\\Windows";
    char path[NEXUS_MAX_PATH];
    nx_snfmt(path, (int)sizeof(path),
             "%s\\System32\\WindowsPowerShell\\v1.0\\powershell.exe", root);
    if (!nx_file_exists(path))
        return NULL;
    nx_strlcpy(s_ps_exe, path, sizeof(s_ps_exe));
    return s_ps_exe;
}

/* Append one argv element as a quoted UTF-16 token (the standard
 * backslash/quote doubling rules; mirrors adb_integration.c). */
static bool hv_append_arg(wchar_t *buf, size_t cap, size_t *pos,
                          const wchar_t *arg)
{
    if (*pos + 2 >= cap) return false;
    buf[(*pos)++] = L'"';
    size_t bs = 0;
    for (const wchar_t *p = arg; *p != L'\0'; p++) {
        if (*p == L'\\') { bs++; continue; }
        if (*p == L'"') {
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
    for (size_t i = 0; i < bs * 2; i++) {
        if (*pos + 1 >= cap) return false;
        buf[(*pos)++] = L'\\';
    }
    if (*pos + 1 >= cap) return false;
    buf[(*pos)++] = L'"';
    return true;
}

static int hv_build_cmdline(const char *exe, char *const argv[],
                            wchar_t *wcmd, size_t wcap)
{
    wchar_t w[HV_ARG_MAX];
    size_t pos = 0;
    wcmd[0] = L'\0';

    if (nx_utf8_to_utf16(exe, w, HV_ARG_MAX) < 0) return -1;
    if (!hv_append_arg(wcmd, wcap, &pos, w)) return -1;

    for (int i = 1; argv[i] != NULL; i++) {
        if (nx_utf8_to_utf16(argv[i], w, HV_ARG_MAX) < 0) return -1;
        if (pos + 2 >= wcap) return -1;
        wcmd[pos++] = L' ';
        if (!hv_append_arg(wcmd, wcap, &pos, w)) return -1;
    }
    if (pos >= wcap) return -1;
    wcmd[pos] = L'\0';
    return 0;
}

static volatile LONG s_tmp_seq = 0;

/* Run a PowerShell script (argv spawn, stdout+stderr captured, timeout).
 * Returns the powershell exit code, -100 timeout, -101 spawn failure.
 * The script must fit in HV_ARG_MAX-1 bytes. */
static int hv_ps(const char *script, char *out, int out_len, int timeout_ms)
{
    if (out && out_len > 0) out[0] = '\0';
    const char *exe = hv_ps_exe();
    if (!exe) return -101;

    int eff = (timeout_ms > 0) ? timeout_ms : HV_PS_TIMEOUT_MS;

    /* temp capture file under <data>/logs */
    char dir[NEXUS_MAX_PATH];
    const char *dd = nx_util_data_dir_raw();
    if (dd && dd[0]) {
        nx_path_join(dir, sizeof(dir), dd, "logs");
        nx_mkdir_p(dir);
    } else {
        nx_strlcpy(dir, ".", sizeof(dir));
    }
    char fname[96];
    nx_snfmt(fname, (int)sizeof(fname), "hv_out_%lu_%ld.tmp",
             (unsigned long)GetCurrentProcessId(),
             (long)InterlockedIncrement(&s_tmp_seq));
    char tmp[NEXUS_MAX_PATH];
    nx_path_join(tmp, sizeof(tmp), dir, fname);
    wchar_t wtmp[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(tmp, wtmp, NEXUS_MAX_PATH) < 0) return -101;

    char *ps_argv[10];
    int n = 0;
    ps_argv[n++] = (char *)"powershell";
    ps_argv[n++] = (char *)"-NoProfile";
    ps_argv[n++] = (char *)"-NonInteractive";
    ps_argv[n++] = (char *)"-ExecutionPolicy";
    ps_argv[n++] = (char *)"Bypass";
    ps_argv[n++] = (char *)"-OutputFormat";
    ps_argv[n++] = (char *)"Text";
    ps_argv[n++] = (char *)"-Command";
    ps_argv[n++] = (char *)script;
    ps_argv[n] = NULL;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = (DWORD)sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE hOut = CreateFileW(wtmp, GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_DELETE,
                              &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY,
                              NULL);
    HANDLE hIn = CreateFileW(L"NUL", GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, 0, NULL);

    int rc = -101;
    HANDLE hProc = NULL, hThread = NULL;
    do {
        if (hOut == INVALID_HANDLE_VALUE) break;

        wchar_t wcmd[HV_CMDLINE_MAX], wexe[NEXUS_MAX_PATH];
        if (hv_build_cmdline(exe, ps_argv, wcmd, HV_CMDLINE_MAX) != 0)
            break;
        if (nx_utf8_to_utf16(exe, wexe, NEXUS_MAX_PATH) < 0) break;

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

        if (hIn != INVALID_HANDLE_VALUE) {
            CloseHandle(hIn);
            hIn = INVALID_HANDLE_VALUE;
        }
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
}

/* Find the first line containing prefix; copy the REST of that line. */
static int hv_out_find(const char *out, const char *prefix,
                       char *val, int val_len)
{
    if (!out || !prefix || !val || val_len <= 0) return -1;
    size_t plen = strlen(prefix);
    const char *p = out;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        if (linelen >= plen && strncmp(p, prefix, plen) == 0) {
            const char *v = p + plen;
            size_t n = linelen - plen;
            while (n > 0 && (v[n - 1] == '\r' || v[n - 1] == ' '))
                n--;
            if (n >= (size_t)val_len) n = (size_t)val_len - 1;
            memcpy(val, v, n);
            val[n] = '\0';
            return 0;
        }
        p = eol ? eol + 1 : NULL;
    }
    return -1;
}

/* Map a hv_ps result to the NX_HV_* code family. */
static int hv_map_rc(int rc, const char *out)
{
    if (rc == -100) return NX_HV_ERR_TIMEOUT;
    if (rc == -101) return NX_HV_ERR_UNSUPPORTED;
    if (rc == 0 && out && strstr(out, "HVRES|OK|"))
        return NX_HV_OK;
    if (out) {
        char low[512];
        nx_strlcpy(low, out, sizeof(low));
        for (char *q = low; *q; q++)
            *q = (char)tolower((unsigned char)*q);
        if (strstr(low, "hvres|err|novm"))
            return NX_HV_ERR_NOTFOUND;
        if (strstr(low, "access is denied") ||
            strstr(low, "administrator") ||
            strstr(low, "insufficient privileges") ||
            strstr(low, "requires elevation") ||
            strstr(low, "canceled by the user")) /* UAC declined */
            return NX_HV_ERR_ACCESS;
        if (strstr(low, "hvres|ok|"))
            return NX_HV_OK;               /* success without the marker */
    }
    return NX_HV_ERR;
}

/* ---------------- v3.4 last-error detail ---------------------------- */
/* The generic "Hyper-V VM creation failed" message hid the REAL reason
 * (VMMS down, switch missing, path rejected, ...) because hv_map_rc()
 * collapsed the captured PowerShell stderr into a bare code. This buffer
 * keeps the first meaningful stderr line of the last FAILED operation so
 * the engine and the GUI can show it (see nx_hv_last_error). */

#define NX_HV_LAST_ERR_MAX 512
static char s_last_err[NX_HV_LAST_ERR_MAX];

/* Extract the first useful line: skip empty lines and HVRES| markers,
 * stop at "At line:" position noise. Returns 0 when found. */
static int hv_extract_detail(const char *out, char *line, int line_len)
{
    if (!out || !line || line_len <= 0) return -1;
    line[0] = '\0';
    const char *p = out;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t n = eol ? (size_t)(eol - p) : strlen(p);
        while (n > 0 && (p[n-1] == '\r' || p[n-1] == ' ' || p[n-1] == '\t'))
            n--;
        if (n > 0 && strncmp(p, "HVRES|", 6) != 0) {
            if (n >= (size_t)line_len) n = (size_t)line_len - 1;
            memcpy(line, p, n);
            line[n] = '\0';
            return 0;
        }
        p = eol ? eol + 1 : NULL;
    }
    return -1;
}

/* Record why an operation failed; an empty detail CLEARS the record. */
static void hv_set_last_error(const char *detail)
{
    hv_lock();
    if (detail && detail[0])
        nx_strlcpy(s_last_err, detail, sizeof(s_last_err));
    else
        s_last_err[0] = '\0';
    hv_unlock();
}

const char *nx_hv_last_error(void)
{
    const char *r;
    hv_lock();
    r = s_last_err;
    hv_unlock();
    return r;
}

/* hv_map_rc + detail capture in one call: every nx_hv_* runtime function
 * reports through this so the GUI/CLI can show the true reason. */
static int hv_map_rc_detail(int rc, const char *out)
{
    int mrc = hv_map_rc(rc, out);
    if (mrc == NX_HV_OK) {
        hv_set_last_error("");
        return mrc;
    }
    char detail[NX_HV_LAST_ERR_MAX];
    if (rc == -100)
        nx_snfmt(detail, (int)sizeof(detail),
                 "powershell timed out");
    else if (rc == -101)
        nx_snfmt(detail, (int)sizeof(detail),
                 "powershell.exe could not be started");
    else if (hv_extract_detail(out, detail, (int)sizeof(detail)) != 0)
        nx_snfmt(detail, (int)sizeof(detail),
                 "powershell exited with code %d", rc);
    hv_set_last_error(detail);
    return mrc;
}

/* Escape a value into PS single quotes inside a growing script buffer. */
static int hv_cat_lit(char *script, int cap, int *o, const char *value)
{
    char esc[NEXUS_MAX_PATH + 8];
    if (nx_hv_ps_escape(value, esc, (int)sizeof(esc)) < 0) return -1;
    if (*o + (int)strlen(esc) + 3 > cap) return -1;
    script[(*o)++] = '\'';
    memcpy(script + *o, esc, strlen(esc));
    *o += (int)strlen(esc);
    script[(*o)++] = '\'';
    return 0;
}

static int hv_cat(char *script, int cap, int *o, const char *text)
{
    size_t n = strlen(text);
    if (*o + (int)n + 1 > cap) return -1;
    memcpy(script + *o, text, n);
    *o += (int)n;
    script[*o] = '\0';
    return 0;
}

/* ---------------- environment probe + cache ------------------------ */

#define HV_ENV_CACHE_MS 30000

static NxHvEnv s_env;
static uint64_t s_env_stamp = 0;
static bool s_env_valid = false;

static void hv_env_from_output(const char *out, NxHvEnv *e)
{
    char val[256];
    if (hv_out_find(out, "HVRES|PS|", val, (int)sizeof(val)) == 0)
        nx_strlcpy(e->ps_version, val, sizeof(e->ps_version));
    if (hv_out_find(out, "HVRES|MODULE|", val, (int)sizeof(val)) == 0)
        e->module_present = (strcmp(val, "True") == 0);
    if (hv_out_find(out, "HVRES|HYPERVISOR|", val, (int)sizeof(val)) == 0)
        e->hypervisor_present = (strcmp(val, "True") == 0);
    if (hv_out_find(out, "HVRES|ADMIN|", val, (int)sizeof(val)) == 0)
        e->is_admin = (strcmp(val, "True") == 0);
    if (hv_out_find(out, "HVRES|SWITCH|", val, (int)sizeof(val)) == 0)
        e->switch_present = (strcmp(val, "True") == 0);
    /* v3.4: the VM Management service can be stopped even when the
     * module + hypervisor + admin are all fine (e.g. service set to
     * Manual, or crashed) - then EVERY Get-VM/New-VM call fails and the
     * old code reported a useless generic "creation failed". */
    if (hv_out_find(out, "HVRES|VMMS|", val, (int)sizeof(val)) == 0)
        e->vmms_running = (strcmp(val, "True") == 0);
    if (hv_out_find(out, "HVRES|EDITION|", val, (int)sizeof(val)) == 0)
        e->is_windows_home = (strstr(val, "Home") != NULL);
    if (hv_out_find(out, "HVRES|VMCONNECT|", val, (int)sizeof(val)) == 0 &&
        val[0])
        nx_strlcpy(e->vmconnect, val, sizeof(e->vmconnect));

    /* C-side fallbacks for vmconnect when PS could not resolve it. */
    if (!e->vmconnect[0]) {
        const char *cands[3];
        const char *root = getenv("SystemRoot");
        if (!root || !root[0]) root = "C:\\Windows";
        const char *pf = getenv("ProgramFiles");
        if (!pf || !pf[0]) pf = "C:\\Program Files";
        char p1[NEXUS_MAX_PATH], p2[NEXUS_MAX_PATH];
        nx_snfmt(p1, (int)sizeof(p1), "%s\\System32\\vmconnect.exe", root);
        nx_snfmt(p2, (int)sizeof(p2), "%s\\Hyper-V\\Snapshots\\vmconnect.exe",
                 pf);
        cands[0] = p1; cands[1] = p2; cands[2] = NULL;
        for (int i = 0; cands[i]; i++) {
            if (nx_file_exists(cands[i])) {
                nx_strlcpy(e->vmconnect, cands[i], sizeof(e->vmconnect));
                break;
            }
        }
        if (!e->vmconnect[0]) {
            char f[NEXUS_MAX_PATH];
            if (nx_tool_find("vmconnect", f, (int)sizeof(f)) == 0)
                nx_strlcpy(e->vmconnect, f, sizeof(e->vmconnect));
        }
    }
}

/* Classify a cache snapshot (no powershell round-trip for this call). */
static int hv_env_classify_cached(const NxHvEnv *e)
{
    if (e->module_present && e->hypervisor_present && e->is_admin)
        return NX_HV_OK;
    if (!e->module_present && !e->hypervisor_present && !e->ps_version[0])
        return NX_HV_ERR_UNSUPPORTED;
    if (!e->is_admin)
        return NX_HV_ERR_ACCESS;
    return NX_HV_ERR;
}

int nx_hv_env_probe(NxHvEnv *out)
{
    /* The lock guards ONLY the cache snapshot/commit - never the hv_ps()
     * call itself: the probe takes seconds and must not block every other
     * Hyper-V operation behind the global SRWLOCK. A racing duplicate
     * probe is harmless (idempotent); the commit keeps the first result
     * that is still fresh. */
    uint64_t now = nx_time_ms();
    hv_lock();
    bool fresh = s_env_valid && now - s_env_stamp < HV_ENV_CACHE_MS;
    NxHvEnv snap = s_env;
    hv_unlock();
    if (fresh) {
        if (out) *out = snap;
        return hv_env_classify_cached(&snap);
    }

    static const char *script =
        "$ErrorActionPreference='SilentlyContinue';"
        "'HVRES|PS|'+$PSVersionTable.PSVersion.ToString();"
        "$m=Get-Command Get-VM;"
        "'HVRES|MODULE|'+[string][bool]$m;"
        "$cs=Get-CimInstance Win32_ComputerSystem;"
        "'HVRES|HYPERVISOR|'+[string]$cs.HypervisorPresent;"
        "$wp=[Security.Principal.WindowsPrincipal]"
        "[Security.Principal.WindowsIdentity]::GetCurrent();"
        "'HVRES|ADMIN|'+[string]$wp.IsInRole"
        "([Security.Principal.WindowsBuiltInRole]::Administrator);"
        "$os=Get-CimInstance Win32_OperatingSystem;"
        "'HVRES|EDITION|'+$os.Caption;"
        "$vc=Get-Command vmconnect.exe;"
        "'HVRES|VMCONNECT|'+$(if($vc){$vc.Source}else{''});"
        "$sw=Get-VMSwitch|Select-Object -First 1;"
        "'HVRES|SWITCH|'+[string][bool]$sw;"
        "$vmms=Get-Service vmms -ErrorAction SilentlyContinue;"
        "'HVRES|VMMS|'+[string]($vmms -and $vmms.Status -eq 'Running')";

    char outbuf[HV_PS_OUT_MAX];
    int rc = hv_ps(script, outbuf, (int)sizeof(outbuf), 20000);
    NxHvEnv e;
    memset(&e, 0, sizeof(e));
    if (rc == 0 || rc == -101)
        hv_env_from_output(outbuf, &e);

    hv_lock();
    if (!s_env_valid || nx_time_ms() - s_env_stamp >= HV_ENV_CACHE_MS) {
        s_env = e;
        s_env_stamp = nx_time_ms();
        s_env_valid = true;
    }
    snap = s_env;              /* may be a racing thread's newer snapshot */
    hv_unlock();

    if (out) *out = snap;
    if (!snap.ps_version[0] && rc != 0)
        return NX_HV_ERR_UNSUPPORTED;
    if (!snap.module_present || !snap.hypervisor_present)
        return NX_HV_ERR;
    if (!snap.is_admin)
        return NX_HV_ERR_ACCESS;
    return NX_HV_OK;
}

int nx_hv_doctor(char *report, int report_len)
{
    if (report && report_len > 0) report[0] = '\0';
    NxHvEnv e;
    int prc = nx_hv_env_probe(&e);
    if (!report || report_len <= 0) return 0;

    int mask = 0;
    if (e.ps_version[0])    mask |= 0x40;
    if (e.module_present)   mask |= 0x01;
    if (e.hypervisor_present) mask |= 0x02;
    if (e.is_admin)         mask |= 0x04;
    if (e.vmconnect[0])     mask |= 0x08;
    if (e.switch_present)   mask |= 0x10;
    if (!e.is_windows_home) mask |= 0x20;
    if (e.vmms_running)     mask |= 0x80;

    char b[1024];
    nx_snfmt(b, (int)sizeof(b),
             "Hyper-V backend (Windows):\r\n"
             "  [%s] powershell      : %s%s%s\r\n"
             "  [%s] Hyper-V module  : %s\r\n"
             "  [%s] hypervisor      : %s\r\n"
             "  [%s] vmms service    : %s\r\n"
             "  [%s] administrator   : %s%s%s\r\n"
             "  [%s] vmconnect       : %s\r\n"
             "  [%s] virtual switch  : %s\r\n"
             "  [%s] windows edition : %s\r\n",
             (mask & 0x40) ? "OK " : "X  ",
             e.ps_version[0] ? e.ps_version : "powershell.exe not found",
             prc == NX_HV_ERR_UNSUPPORTED ? " (UNSUPPORTED)" : "",
             "",
             (mask & 0x01) ? "OK " : "X  ",
             e.module_present ? "present" : "missing (run: nexus hyperv enable)",
             (mask & 0x02) ? "OK " : "X  ",
             e.hypervisor_present ? "running" : "not running (enable in BIOS + feature)",
             (mask & 0x80) ? "OK " : "X  ",
             e.vmms_running ? "running"
                            : "STOPPED (admin cmd: net start vmms)",
             (mask & 0x04) ? "OK " : "X  ",
             e.is_admin ? "elevated" : "NOT elevated (run terminal as Administrator)",
             "", "",
             (mask & 0x08) ? "OK " : "X  ",
             e.vmconnect[0] ? e.vmconnect : "not found (console unavailable)",
             (mask & 0x10) ? "OK " : "X  ",
             e.switch_present ? "at least one present" : "none (created on first start)",
             (mask & 0x20) ? "OK " : "X  ",
             e.is_windows_home ? "Home edition - Hyper-V backend unsupported (use --backend qemu)"
                               : "supported");
    nx_strlcat(report, b, (size_t)report_len);
    return mask;
}

int nx_hv_enable(char *out, int out_len)
{
    if (out && out_len > 0) out[0] = '\0';
    const char *exe = hv_ps_exe();
    if (!exe) {
        if (out && out_len > 0)
            nx_snfmt(out, out_len,
                     "powershell.exe not found - cannot enable Hyper-V.\r\n");
        return NX_HV_ERR_UNSUPPORTED;
    }

    static const char *script =
        "$ErrorActionPreference='Stop';"
        "$inner='Enable-WindowsOptionalFeature -Online "
        "-FeatureName Microsoft-Hyper-V -All -NoRestart; "
        "bcdedit /set hypervisorlaunchtype auto';"
        "Start-Process powershell -Verb RunAs "
        "-ArgumentList @('-NoProfile','-Command',$inner);"
        "'HVRES|OK|elevated'";

    char outbuf[HV_PS_OUT_MAX];
    int rc = hv_ps(script, outbuf, (int)sizeof(outbuf), 20000);
    int mrc = hv_map_rc_detail(rc, outbuf);
    if (out && out_len > 0) {
        if (mrc == NX_HV_OK)
            nx_snfmt(out, out_len,
                     "Elevation requested - accept the UAC prompt, wait for "
                     "the feature install to finish, then REBOOT.\r\n"
                     "After reboot verify with: nexus hyperv status\r\n");
        else if (mrc == NX_HV_ERR_ACCESS)
            nx_snfmt(out, out_len,
                     "Elevation declined or failed - accept the UAC prompt "
                     "to enable Hyper-V.\r\n");
        else
            nx_snfmt(out, out_len,
                     "Failed to launch the Hyper-V enablement (rc=%d).\r\n"
                     "Manual: run as Administrator:\r\n"
                     "  Enable-WindowsOptionalFeature -Online "
                     "-FeatureName Microsoft-Hyper-V -All\r\n", rc);
    }
    return mrc;
}

/* ---------------- switch (cached once per process) ----------------- */

static char s_switch[64];
static char s_veth[80];
static bool s_switch_ok = false;

int nx_hv_ensure_switch(char *switch_out, int switch_len,
                        char *veth_out, int veth_len)
{
    hv_lock();
    if (s_switch_ok) {
        if (switch_out && switch_len > 0)
            nx_strlcpy(switch_out, s_switch, (size_t)switch_len);
        if (veth_out && veth_len > 0)
            nx_strlcpy(veth_out, s_veth, (size_t)veth_len);
        hv_unlock();
        return NX_HV_OK;
    }
    hv_unlock();

    static const char *script =
        "$ErrorActionPreference='SilentlyContinue';"
        "$d=Get-VMSwitch -Name 'Default Switch';"
        "if($d){'HVRES|SW|Default Switch|vEthernet (Default Switch)';"
        "exit 0};"
        "$e=Get-VMSwitch|Where-Object{$_.SwitchType -eq 'External'}|"
        "Select-Object -First 1;"
        "if($e){'HVRES|SW|'+$e.Name+'|vEthernet ('+$e.Name+')';exit 0};"
        "$i=Get-VMSwitch -Name 'NexusNAT';"
        "if(-not $i){New-VMSwitch -SwitchName 'NexusNAT' -SwitchType "
        "Internal|Out-Null};"
        "$i=Get-VMSwitch -Name 'NexusNAT';"
        "if(-not $i){'HVRES|ERR|noswitch';exit 1};"
        "$ia=Get-NetIPAddress -InterfaceAlias 'vEthernet (NexusNAT)' "
        "-AddressFamily IPv4|Select-Object -First 1;"
        "if(-not $ia){New-NetIPAddress -IPAddress 192.168.77.1 "
        "-PrefixLength 24 -InterfaceAlias 'vEthernet (NexusNAT)'|Out-Null};"
        "$n=Get-NetNat -Name NexusNAT;"
        "if(-not $n){New-NetNat -Name NexusNAT "
        "-InternalIPInterfaceAddressPrefix 192.168.77.0/24|Out-Null};"
        "'HVRES|SW|NexusNAT|vEthernet (NexusNAT)'";

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 30000);
    if (rc != 0)
        return hv_map_rc_detail(rc, out);

    char sw[64] = "", ve[80] = "";
    /* HVRES|SW|<switch>|<veth> - parse manually (two fields) */
    const char *p = strstr(out, "HVRES|SW|");
    if (p) {
        p += strlen("HVRES|SW|");
        const char *eol = strchr(p, '\n');
        const char *bar = strchr(p, '|');
        if (bar && (!eol || bar < eol)) {
            size_t n1 = (size_t)(bar - p);
            if (n1 >= sizeof(sw)) n1 = sizeof(sw) - 1;
            memcpy(sw, p, n1); sw[n1] = '\0';
            const char *v = bar + 1;
            size_t n2 = eol ? (size_t)(eol - v) : strlen(v);
            while (n2 > 0 && (v[n2-1] == '\r' || v[n2-1] == ' ')) n2--;
            if (n2 >= sizeof(ve)) n2 = sizeof(ve) - 1;
            memcpy(ve, v, n2); ve[n2] = '\0';
        }
    }

    if (!sw[0] || !ve[0])
        return NX_HV_ERR;

    hv_lock();
    nx_strlcpy(s_switch, sw, sizeof(s_switch));
    nx_strlcpy(s_veth, ve, sizeof(s_veth));
    s_switch_ok = true;
    hv_unlock();

    if (switch_out && switch_len > 0)
        nx_strlcpy(switch_out, sw, (size_t)switch_len);
    if (veth_out && veth_len > 0)
        nx_strlcpy(veth_out, ve, (size_t)veth_len);
    return NX_HV_OK;
}

/* ---------------- VM batch state cache ----------------------------- */

#define HV_VM_CACHE_MS 5000
#define HV_VM_MAX      64

static NxHvVmInfo s_vms[HV_VM_MAX];
static int s_vm_count = 0;
static uint64_t s_vm_stamp = 0;

static int hv_vm_list_refresh(void)
{
    static const char *script =
        "$ErrorActionPreference='SilentlyContinue';"
        "Get-VM|Where-Object{$_.Name -like 'NEXUS-*'}|ForEach-Object{"
        "'HVRES|VM|'+$_.Name+'|'+[string]$_.State+'|'+"
        "[string][uint64]$_.UptimeTotalSeconds+'|'+$_.VMId.Guid+'|'+"
        "[string][uint64]($_.MemoryAssigned/1MB)+'|'+"
        "[string]$_.ProcessorCount}";

    char *out = (char *)malloc(HV_PS_OUT_MAX * 4);
    if (!out) return -1;
    int rc = hv_ps(script, out, HV_PS_OUT_MAX * 4, 20000);
    if (rc != 0) {
        free(out);
        return -1;
    }

    NxHvVmInfo vms[HV_VM_MAX];
    int count = 0;
    const char *p = out;
    while (p && *p && count < HV_VM_MAX) {
        const char *line = p;
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        char buf[512];
        if (linelen >= sizeof(buf)) linelen = sizeof(buf) - 1;
        memcpy(buf, line, linelen);
        buf[linelen] = '\0';

        char *nl = strchr(buf, '\r');
        if (nl) *nl = '\0';

        if (strncmp(buf, "HVRES|VM|", 9) == 0) {
            char *rest = buf + 9;
            char *f[7];
            int nf = 0;
            char *tok = rest;
            for (char *q = rest; ; q++) {
                if (*q == '|' || *q == '\0') {
                    char saved = *q;
                    *q = '\0';
                    if (nf < 7) f[nf] = tok;
                    nf++;
                    if (saved == '\0') break;
                    tok = q + 1;
                }
            }
            if (nf >= 6) {
                memset(&vms[count], 0, sizeof(vms[count]));
                nx_strlcpy(vms[count].name, f[0], sizeof(vms[0].name));
                vms[count].state = nx_hv_state_from_str(f[1]);
                vms[count].uptime_s = (uint64_t)_strtoui64(f[2], NULL, 10);
                nx_strlcpy(vms[count].guid, f[3], sizeof(vms[0].guid));
                vms[count].mem_mb = (uint64_t)_strtoui64(f[4], NULL, 10);
                vms[count].cpus = atoi(f[5]);
                count++;
            }
        }
        p = eol ? eol + 1 : NULL;
    }
    free(out);

    hv_lock();
    memcpy(s_vms, vms, sizeof(vms[0]) * (size_t)count);
    s_vm_count = count;
    s_vm_stamp = nx_time_ms();
    hv_unlock();
    return count;
}

int nx_hv_vm_list_all(NxHvVmInfo *out, int max)
{
    int n = hv_vm_list_refresh();
    if (n < 0) return -1;
    if (!out || max <= 0) return n;
    hv_lock();
    int c = (n < max) ? n : max;
    for (int i = 0; i < c; i++)
        out[i] = s_vms[i];
    hv_unlock();
    return c;
}

static int hv_vm_from_cache(const char *vm_name, NxHvVmInfo *out)
{
    int rc = -1;
    hv_lock();
    for (int i = 0; i < s_vm_count; i++) {
        if (strcmp(s_vms[i].name, vm_name) == 0) {
            if (out) *out = s_vms[i];
            rc = 0;
            break;
        }
    }
    hv_unlock();
    return rc;
}

int nx_hv_vm_info(const char *vm_name, NxHvVmInfo *out, int max_age_ms)
{
    if (!vm_name) return NX_HV_ERR;
    if (max_age_ms > 0) {
        hv_lock();
        bool fresh = s_vm_stamp != 0 &&
                     nx_time_ms() - s_vm_stamp < (uint64_t)max_age_ms;
        hv_unlock();
        if (fresh && hv_vm_from_cache(vm_name, out) == 0)
            return NX_HV_OK;
    }
    if (hv_vm_list_refresh() < 0)
        return NX_HV_ERR;
    return hv_vm_from_cache(vm_name, out) == 0 ? NX_HV_OK : NX_HV_ERR_NOTFOUND;
}

int nx_hv_vm_info_cached(const char *vm_name, NxHvVmInfo *out)
{
    if (!vm_name) return NX_HV_ERR;
    if (hv_vm_list_refresh() < 0)
        return NX_HV_ERR;
    return hv_vm_from_cache(vm_name, out) == 0 ? NX_HV_OK : NX_HV_ERR_NOTFOUND;
}

int nx_hv_vm_exists(const char *vm_name)
{
    if (!vm_name) return -1;
    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "if(Get-VM -Name ") != 0) return -1;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0) return -1;
    if (hv_cat(script, sizeof(script), &o,
               "){'HVRES|OK|exists'}else{'HVRES|ERR|novm'}") != 0) return -1;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 15000);
    if (rc != 0)
        return (hv_map_rc_detail(rc, out) == NX_HV_ERR_NOTFOUND) ? 0 : -1;
    return strstr(out, "HVRES|OK|exists") ? 1 : 0;
}

/* ---------------- disk / create / tune ------------------------------ */

int nx_hv_provision_disk(const char *vhdx_path, int storage_gb)
{
    if (!vhdx_path || storage_gb <= 0) return NX_HV_ERR;
    char script[NEXUS_MAX_PATH + 256];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='Stop';"
               "New-VHD -Path ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vhdx_path) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -SizeBytes ") != 0) return NX_HV_ERR;
    char num[24];
    nx_snfmt(num, (int)sizeof(num), "%dGB", storage_gb);
    if (hv_cat(script, sizeof(script), &o, num) != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -Dynamic|Out-Null;"
               "'HVRES|OK|vhdx'") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 60000);
    return hv_map_rc_detail(rc, out);
}

int nx_hv_vm_create(const char *vm_name, const char *vhdx_path,
                    const char *switch_name, int cpu, int ram_mb,
                    int width, int height, NexusPerfProfile profile,
                    char *guid_out, int guid_len)
{
    if (!vm_name || !vhdx_path) return NX_HV_ERR;
    if (guid_out && guid_len > 0) guid_out[0] = '\0';

    char script[NEXUS_MAX_PATH * 2 + 256];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='Stop';"
               "New-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -Generation 1 -MemoryStartupBytes ") != 0) return NX_HV_ERR;
    char num[24];
    nx_snfmt(num, (int)sizeof(num), "%dMB", ram_mb > 0 ? ram_mb : 2048);
    if (hv_cat(script, sizeof(script), &o, num) != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, " -VHDPath ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vhdx_path) != 0)
        return NX_HV_ERR;
    if (switch_name && switch_name[0]) {
        if (hv_cat(script, sizeof(script), &o, " -SwitchName ") != 0)
            return NX_HV_ERR;
        if (hv_cat_lit(script, sizeof(script), &o, switch_name) != 0)
            return NX_HV_ERR;
    }
    if (hv_cat(script, sizeof(script), &o,
               "|Out-Null;"
               "'HVRES|GUID|'+(Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, ").VMId.Guid") != 0)
        return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 45000);
    int mrc = hv_map_rc_detail(rc, out);
    if (mrc != NX_HV_OK)
        return mrc;

    char guid[48] = "";
    hv_out_find(out, "HVRES|GUID|", guid, (int)sizeof(guid));

    (void)nx_hv_vm_tune(vm_name, cpu, ram_mb, width, height, profile);

    if (guid_out && guid_len > 0)
        nx_strlcpy(guid_out, guid, (size_t)guid_len);
    return NX_HV_OK;
}

int nx_hv_vm_tune(const char *vm_name, int cpu, int ram_mb,
                  int width, int height, NexusPerfProfile profile)
{
    if (!vm_name) return NX_HV_ERR;

    int weight = 100, reserve = 0;
    switch (profile) {
        case NEXUS_PROFILE_ECO:         weight = 50;  reserve = 0;  break;
        case NEXUS_PROFILE_PERFORMANCE: weight = 200; reserve = 10; break;
        case NEXUS_PROFILE_BALANCED:
        case NEXUS_PROFILE_TREO:
        default:                        weight = 100; reserve = 0;  break;
    }

    /* Script budget: 8 escaped VM-name literals (contract worst case is
     * a 79-char name -> 81 bytes per literal; a pathological all-quotes
     * name doubles to 160 each = 1280) plus ~760 bytes of fixed cmdlet
     * text => 2043 chars measured worst case.  The old NEXUS_MAX_PATH
     * + 512 (1536) did NOT fit the v3.1 additions, hence +1024 (2048).
     * hv_cat()/hv_cat_lit() still fail clean (NX_HV_ERR) if a caller
     * exceeds the budget, and hv_ps() enforces HV_ARG_MAX (4096). */
    char script[NEXUS_MAX_PATH + 1024];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "try{Set-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -AutomaticCheckpointsEnabled $false "
               "-CheckpointType Disabled}catch{};"
               "try{Set-VMMemory -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -DynamicMemoryEnabled $false}catch{};"
               "try{Set-VMProcessor -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    /* 128, not 96: the formatted processor clause is 103-104 chars for
     * every profile (" -Count .. -Reserve .. -Maximum 100
     * -RelativeWeight .. -CompatibilityForMigrationEnabled $false}catch{}").
     * The old 96-byte buffer silently truncated the trailing catch{},
     * leaving an unbalanced try{} - a PowerShell PARSE error that killed
     * the whole tune script.  Same reasoning for vids below. */
    char nums[128];
    nx_snfmt(nums, (int)sizeof(nums),
             " -Count %d -Reserve %d -Maximum 100 -RelativeWeight %d "
             "-CompatibilityForMigrationEnabled $false}catch{}",
             cpu > 0 ? cpu : 2, reserve, weight);
    if (hv_cat(script, sizeof(script), &o, nums) != 0) return NX_HV_ERR;
    char vids[128];
    nx_snfmt(vids, (int)sizeof(vids),
             ";try{Set-VMVideo -VMName ");
    if (hv_cat(script, sizeof(script), &o, vids) != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    nx_snfmt(vids, (int)sizeof(vids),
             " -HorizontalResolution %d -VerticalResolution %d "
             "-ResolutionType Single}catch{}",
             width > 0 ? width : 1280, height > 0 ? height : 720);
    if (hv_cat(script, sizeof(script), &o, vids) != 0) return NX_HV_ERR;

    /* v3.1 smoothness additions, appended after the v3.0 tuning so the
     * SAME script upgrades an existing v3.0 VM: the engine re-tunes a
     * pre-existing VM on every start (emulation_engine.c calls
     * nx_hv_vm_tune() before Start-VM) and nx_hv_vm_create() calls it
     * right after New-VM, so both fresh and upgraded VMs get these. */

    /* Legacy-OS compatibility mode forces slow APIC/timer hypervisor
     * paths; a modern Android-x86 kernel wants the fast path, so it is
     * explicitly OFF. */
    if (hv_cat(script, sizeof(script), &o,
               ";try{Set-VMProcessor -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -CompatibilityForOlderOperatingSystemsEnabled "
               "$false}catch{}") != 0) return NX_HV_ERR;

    /* Unneeded integration services run pointless vmic* guest agents
     * for a Linux/Android guest; VSS snapshots and the file-copy guest
     * service are pure overhead.  Heartbeat, Key-Value Pair, Shutdown
     * and Time Synchronization stay ENABLED - the watchdog, metadata
     * and clean-stop paths depend on them.  (Disable-VMIntegrationService
     * exists since Server 2012 / Windows 8.) */
    if (hv_cat(script, sizeof(script), &o,
               ";try{Disable-VMIntegrationService -VMName ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -Name 'VSS'}catch{};"
               "try{Disable-VMIntegrationService -VMName ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -Name 'Guest Service Interface'}catch{}") != 0)
        return NX_HV_ERR;

    /* Rogue-DHCP/router packet inspection is pointless on a host-managed
     * NAT switch; clearing the guards skips that inspection on some
     * builds. */
    if (hv_cat(script, sizeof(script), &o,
               ";try{Set-VMNetworkAdapter -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -DhcpGuard $false -RouterGuard $false}catch{};"
               "'HVRES|OK|tuned'") != 0) return NX_HV_ERR;
    (void)ram_mb;   /* set at New-VM time; changing RAM live is not wanted */

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 30000);
    return hv_map_rc_detail(rc, out);
}

int nx_hv_set_static_mac(const char *vm_name, const char *mac)
{
    if (!vm_name || !mac || !mac[0]) return NX_HV_ERR;
    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='Stop';"
               "try{Set-VMNetworkAdapter -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, " -StaticMacAddress ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, mac) != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               "}catch{'HVRES|ERR|mac';exit 1};"
               "'HVRES|OK|mac'") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 20000);
    return hv_map_rc_detail(rc, out);
}

/* ---------------- lifecycle ----------------------------------------- */

int nx_hv_vmwp_pid(const char *vm_name, uint64_t *pid_out)
{
    if (pid_out) *pid_out = 0;
    if (!vm_name) return NX_HV_ERR;

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$v=Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $v){'HVRES|ERR|novm'}else{$g=$v.VMId.Guid;"
               "$p=Get-CimInstance Win32_Process -Filter "
               "'Name=''vmwp.exe'''|"
               "Where-Object{$_.CommandLine -like ('*'+$g+'*')}|"
               "Select-Object -First 1;"
               "if($p){'HVRES|PID|'+$p.ProcessId}else{'HVRES|NOPID'}}")
        != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 15000);
    if (rc != 0)
        return hv_map_rc_detail(rc, out);

    char val[64];
    if (hv_out_find(out, "HVRES|PID|", val, (int)sizeof(val)) == 0) {
        if (pid_out) *pid_out = (uint64_t)_strtoui64(val, NULL, 10);
        return NX_HV_OK;
    }
    if (strstr(out, "HVRES|NOPID"))
        return NX_HV_ERR_NOTFOUND;          /* VM up, pid not resolvable */
    return hv_map_rc_detail(rc, out);
}

int nx_hv_vm_start(const char *vm_name, uint64_t *vmwp_pid_out)
{
    if (vmwp_pid_out) *vmwp_pid_out = 0;
    if (!vm_name) return NX_HV_ERR;

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$v=Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $v){'HVRES|ERR|novm';exit 1};"
               "if($v.State -eq 'Off' -or $v.State -eq 'Saved')"
               "{Start-VM -VM $v};"   /* Saved: restore after Save-VM */
               "'HVRES|OK|started'") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 30000);
    int mrc = hv_map_rc_detail(rc, out);
    if (mrc != NX_HV_OK)
        return mrc;

    /* vmwp.exe appears a moment after Start-VM: retry ~10 s. */
    uint64_t pid = 0;
    for (int i = 0; i < 20; i++) {
        if (nx_hv_vmwp_pid(vm_name, &pid) == NX_HV_OK && pid != 0)
            break;
        pid = 0;
        hv_sleep_ms(500);
    }
    if (vmwp_pid_out) *vmwp_pid_out = pid;
    return NX_HV_OK;
}

int nx_hv_vm_stop(const char *vm_name, int timeout_s)
{
    if (!vm_name) return NX_HV_ERR;
    if (timeout_s <= 0) timeout_s = 20;

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$v=Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $v){'HVRES|ERR|novm';exit 1};"
               "if($v.State -eq 'Off'){'HVRES|OK|off'}else{"
               "Stop-VM -VM $v -Force;"
               "'HVRES|OK|stopping'}") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 15000);
    int mrc = hv_map_rc_detail(rc, out);
    if (mrc == NX_HV_ERR_NOTFOUND)
        return NX_HV_OK;                    /* already gone */
    if (mrc != NX_HV_OK)
        return mrc;
    if (strstr(out, "HVRES|OK|off"))
        return NX_HV_OK;

    /* poll for the guest to power down, then enforce a hard off */
    for (int i = 0; i < timeout_s; i++) {
        NxHvVmInfo info;
        if (nx_hv_vm_info(vm_name, &info, 1000) == NX_HV_OK) {
            if (info.state == NX_HV_STATE_OFF)
                return NX_HV_OK;
        }
        hv_sleep_ms(1000);
    }
    return nx_hv_vm_force_off(vm_name);
}

int nx_hv_vm_force_off(const char *vm_name)
{
    if (!vm_name) return NX_HV_ERR;

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$v=Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $v){'HVRES|OK|gone'}else{"
               "if($v.State -ne 'Off'){Stop-VM -VM $v -TurnOff -Force};"
               "'HVRES|OK|off'}") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 20000);
    return hv_map_rc_detail(rc, out);
}

static int hv_simple_cmd(const char *vm_name, const char *ps_cmd,
                         const char *ok_tag)
{
    if (!vm_name || !ps_cmd) return NX_HV_ERR;
    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$v=Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, ";if(-not $v){'HVRES|ERR|novm';"
               "exit 1};") != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, ps_cmd) != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, ";'") != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, "HVRES|OK|") != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, ok_tag) != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, "'") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 30000);
    return hv_map_rc_detail(rc, out);
}

int nx_hv_vm_pause(const char *vm_name)
{
    return hv_simple_cmd(vm_name, "Suspend-VM -VM $v", "paused");
}

int nx_hv_vm_resume(const char *vm_name)
{
    return hv_simple_cmd(vm_name, "Resume-VM -VM $v", "resumed");
}

int nx_hv_vm_save(const char *vm_name)
{
    return hv_simple_cmd(vm_name, "Save-VM -VM $v", "saved");
}

int nx_hv_vm_restore(const char *vm_name, uint64_t *vmwp_pid_out)
{
    return nx_hv_vm_start(vm_name, vmwp_pid_out);
}

int nx_hv_attach_iso(const char *vm_name, const char *iso_path)
{
    if (!vm_name || !iso_path || !iso_path[0]) return NX_HV_ERR;

    char script[NEXUS_MAX_PATH + 512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$d=Get-VMDvdDrive -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if($d){Set-VMDvdDrive -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -ControllerNumber $d.ControllerNumber "
               "-ControllerLocation $d.ControllerLocation -Path ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, iso_path) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, "}else{Add-VMDvdDrive -VMName ")
        != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, " -Path ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, iso_path) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               "};'HVRES|OK|iso'") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 20000);
    return hv_map_rc_detail(rc, out);
}

int nx_hv_detach_iso(const char *vm_name)
{
    if (!vm_name) return NX_HV_ERR;

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$d=Get-VMDvdDrive -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if($d){Set-VMDvdDrive -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -ControllerNumber $d.ControllerNumber "
               "-ControllerLocation $d.ControllerLocation "
               "-Path $null};"
               "'HVRES|OK|ejected'") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 20000);
    return hv_map_rc_detail(rc, out);
}

/* ---- v3.2 snapshots (Checkpoints) -----------------------------------
 * Tag charset is re-validated here (engine already checked): a tag is
 * pasted into a PowerShell single-quoted literal via hv_cat_lit, and a
 * hostile charset (quote, backtick, $) would break out of the quoting. */

static int hv_snap_tag_ok(const char *tag)
{
    if (!tag || !tag[0]) return 0;
    size_t n = strlen(tag);
    if (n > 32 || tag[0] == '-') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = tag[i];
        if (c >= 'a' && c <= 'z') continue;
        if (c >= 'A' && c <= 'Z') continue;
        if (c >= '0' && c <= '9') continue;
        if (c == '.' || c == '_' || c == '-') continue;
        return 0;
    }
    return 1;
}

int nx_hv_snap_save(const char *vm_name, const char *tag)
{
    if (!vm_name || !hv_snap_tag_ok(tag)) return NX_HV_ERR;

    char script[600];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$v=Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $v){'HVRES|ERR|novm';exit 1};"
               "Checkpoint-VM -VM $v -SnapshotName ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, tag) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, ";'HVRES|OK|saved'") != 0)
        return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 60000);
    return hv_map_rc_detail(rc, out);
}

int nx_hv_snap_restore(const char *vm_name, const char *tag)
{
    if (!vm_name || !hv_snap_tag_ok(tag)) return NX_HV_ERR;

    /* Caller (engine) stops the VM first: Restore-VMSnapshot refuses a
     * running VM. */
    char script[600];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$s=Get-VMSnapshot -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, " -Name ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, tag) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $s){'HVRES|ERR|novm';exit 1};"
               "Restore-VMSnapshot -VMSnapshot $s -Confirm:$false;"
               "'HVRES|OK|restored'") != 0)
        return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 120000);
    return hv_map_rc_detail(rc, out);
}

int nx_hv_snap_delete(const char *vm_name, const char *tag)
{
    if (!vm_name || !hv_snap_tag_ok(tag)) return NX_HV_ERR;

    char script[600];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$s=Get-VMSnapshot -VMName ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o, " -Name ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, tag) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $s){'HVRES|OK|gone';exit 0};"
               "Remove-VMSnapshot -VMSnapshot $s -Confirm:$false;"
               "'HVRES|OK|deleted'") != 0)
        return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 60000);
    return hv_map_rc_detail(rc, out);
}

int nx_hv_snap_list(const char *vm_name, char *out, int out_len)
{
    if (!vm_name || !out || out_len < 1) return -1;
    out[0] = '\0';

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$s=Get-VMSnapshot -VMName ") != 0) return -1;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return -1;
    if (hv_cat(script, sizeof(script), &o,
               ";if($s){$s | ForEach-Object { $_.Name }}") != 0)
        return -1;

    char ps_out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, ps_out, (int)sizeof(ps_out), 30000);
    if (rc != 0) return -1;

    /* One name per line; skip blanks. Bounded copy, always NUL-ended. */
    int count = 0, w = 0;
    char *save = NULL;
    for (char *line = strtok_r(ps_out, "\r\n", &save); line;
         line = strtok_r(NULL, "\r\n", &save)) {
        if (!line[0]) continue;
        size_t len = strlen(line);
        if (w + (int)len + 2 > out_len) break;
        if (w > 0) out[w++] = '\n';
        memcpy(out + w, line, len);
        w += (int)len;
        out[w] = '\0';
        count++;
    }
    return count;
}

int nx_hv_vm_delete(const char *vm_name, bool force)
{
    if (!vm_name) return NX_HV_ERR;

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$v=Get-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               ";if(-not $v){'HVRES|OK|gone'}else{") != 0)
        return NX_HV_ERR;
    if (force && hv_cat(script, sizeof(script), &o,
                        "if($v.State -ne 'Off'){"
                        "Stop-VM -VM $v -TurnOff -Force};") != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               "Remove-VM -Name ") != 0) return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, vm_name) != 0)
        return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               " -Force;'HVRES|OK|removed'}") != 0) return NX_HV_ERR;

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 30000);
    return hv_map_rc_detail(rc, out);
}

/* ---------------- guest IP discovery -------------------------------- */

static bool hv_ip4_valid(const char *s)
{
    unsigned a, b, c, d;
    char extra;
    if (!s || sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4)
        return false;
    return a <= 255u && b <= 255u && c <= 255u && d <= 255u;
}

/* Winsock needs a one-time WSAStartup before socket()/select() work at
 * all - without it every socket() fails with WSANOTINITIALISED and the
 * subnet scan can never find the guest. Lazy single-shot guarded by
 * InterlockedCompareExchange; the stack stays up for the whole process
 * lifetime (no WSACleanup). */
static volatile LONG s_wsa_state = 0;    /* 0 = new, 1 = starting, 2 = up */

static bool hv_wsa_up(void)
{
    if (s_wsa_state == 2) return true;
    if (s_wsa_state == 1) return false;  /* another thread is starting it */
    if (InterlockedCompareExchange(&s_wsa_state, 1, 0) != 0)
        return s_wsa_state == 2;
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
        s_wsa_state = 0;                 /* failed: retry on next probe */
        return false;
    }
    s_wsa_state = 2;
    return true;
}

/* Non-blocking TCP probe of one host:port. 1 open, 0 closed/err. */
static int hv_tcp_open(uint32_t ip_hostorder, int port, int timeout_ms)
{
    if (!hv_wsa_up())
        return 0;

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((u_short)port);
    sa.sin_addr.s_addr = htonl(ip_hostorder);

    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET)
        return 0;

    /* non-blocking connect */
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    connect(s, (struct sockaddr *)&sa, sizeof(sa));   /* WSAEWOULDBLOCK */

    fd_set wset;
    FD_ZERO(&wset);
    FD_SET(s, &wset);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int open = 0;
    int r = select((int)s + 1, NULL, &wset, NULL, &tv);
    if (r > 0) {
        int err = 0;
        int len = sizeof(err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &len);
        open = (err == 0);
    }
    closesocket(s);
    return open;
}

static int hv_scan_subnet(const char *cidr, int adb_port,
                          char *ip_out, int ip_len)
{
    uint32_t net, first, last;
    if (nx_hv_subnet_range(cidr, &net, &first, &last) != 0)
        return NX_HV_ERR;
    if (first > last)
        return NX_HV_ERR_NOTFOUND;          /* /31 /32: nothing to scan */

    /* budget: ~10 s total, 250 ms per probe, host part low-to-high */
    uint64_t deadline = nx_time_ms() + 10000;
    for (uint32_t h = first; h <= last; h++) {
        if (h == 0 || h == 0xFFFFFFFFu) continue;
        char ip[32];
        nx_snfmt(ip, (int)sizeof(ip), "%u.%u.%u.%u",
                 (h >> 24) & 0xFFu, (h >> 16) & 0xFFu,
                 (h >> 8) & 0xFFu, h & 0xFFu);
        if (hv_tcp_open(h, adb_port, 250) == 1) {
            nx_strlcpy(ip_out, ip, (size_t)ip_len);
            return NX_HV_OK;
        }
        if (nx_time_ms() >= deadline)
            break;
    }
    return NX_HV_ERR_NOTFOUND;
}

int nx_hv_guest_ip(const char *mac, const char *veth_alias, int adb_port,
                   char *ip_out, int ip_len)
{
    if (ip_out && ip_len > 0) ip_out[0] = '\0';
    if (!mac || !mac[0] || !ip_out || ip_len <= 0) return NX_HV_ERR;
    if (adb_port <= 0) adb_port = 5555;

    char script[512];
    int o = 0;
    if (hv_cat(script, sizeof(script), &o,
               "$ErrorActionPreference='SilentlyContinue';"
               "$ip=Get-NetNeighbor -LinkLayerAddress ") != 0)
        return NX_HV_ERR;
    if (hv_cat_lit(script, sizeof(script), &o, mac) != 0) return NX_HV_ERR;
    if (hv_cat(script, sizeof(script), &o,
               "|Where-Object{$_.IPAddress -notlike '*:*' "
               "-and $_.State -ne 'Unreachable' "
               "-and $_.State -ne 'Incomplete'}|"
               "Select-Object -First 1;"
               "if($ip){'HVRES|IP|'+$ip.IPAddress}else{") != 0)
        return NX_HV_ERR;
    if (!veth_alias || !veth_alias[0]) {
        if (hv_cat(script, sizeof(script), &o, "'HVRES|NONET'}") != 0)
            return NX_HV_ERR;
    } else {
        if (hv_cat(script, sizeof(script), &o,
                   "$net=Get-NetIPAddress -InterfaceAlias ") != 0)
            return NX_HV_ERR;
        if (hv_cat_lit(script, sizeof(script), &o, veth_alias) != 0)
            return NX_HV_ERR;
        if (hv_cat(script, sizeof(script), &o,
                   " -AddressFamily IPv4|Select-Object -First 1;"
                   "if($net){'HVRES|NET|'+$net.IPAddress+'/'+"
                   "$net.PrefixLength}else{'HVRES|NONET'}}") != 0)
            return NX_HV_ERR;
    }

    char out[HV_PS_OUT_MAX];
    int rc = hv_ps(script, out, (int)sizeof(out), 20000);
    if (rc != 0)
        return hv_map_rc_detail(rc, out);

    char val[128];
    if (hv_out_find(out, "HVRES|IP|", val, (int)sizeof(val)) == 0 &&
        hv_ip4_valid(val)) {
        nx_strlcpy(ip_out, val, (size_t)ip_len);
        return NX_HV_OK;
    }
    if (veth_alias && veth_alias[0] &&
        hv_out_find(out, "HVRES|NET|", val, (int)sizeof(val)) == 0) {
        int rcs = hv_scan_subnet(val, adb_port, ip_out, ip_len);
        if (rcs == NX_HV_OK)
            return NX_HV_OK;
    }
    return NX_HV_ERR_NOTFOUND;
}

/* ---------------- console ------------------------------------------- */

int nx_hv_open_console(const char *vm_name, const char *guid)
{
    if (!vm_name) return NX_HV_ERR;

    NxHvEnv e;
    if (nx_hv_env_probe(&e) != NX_HV_OK || !e.vmconnect[0])
        return NX_HV_ERR_NOTFOUND;

    char *argv[5];
    int n = 0;
    argv[n++] = (char *)"vmconnect";
    if (guid && guid[0]) {
        argv[n++] = (char *)"-G";
        argv[n++] = (char *)guid;
    } else {
        argv[n++] = (char *)"localhost";
        argv[n++] = (char *)vm_name;
    }
    argv[n] = NULL;

    NxProcess proc;
    memset(&proc, 0, sizeof(proc));
    int rc = nx_proc_spawn(e.vmconnect, argv, NX_SPAWN_DETACHED, &proc);
    if (rc != 0)
        return NX_HV_ERR;
    nx_proc_close(&proc);                   /* window keeps running */
    return NX_HV_OK;
}

#endif /* _WIN32 */
