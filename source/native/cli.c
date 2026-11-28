/*
 * Nexus Android Emulator v3.0.0 - CLI v3 (dual backend: Hyper-V native + QEMU)
 * ==============================================================================
 *
 * This is the honest rewrite of the v1 CLI. The v1 binary documented
 * --delete/--install/--adb flags that never existed and printed success
 * unconditionally. v2 maps every subcommand onto a real call into the
 * public engine API (source/core/nexus_core.h), checks every return code,
 * prints the engine's reason (instance last_error) on failure, and never
 * claims success unless the engine confirmed it.
 *
 * v3 keeps that contract and adds the dual-backend world: instances run
 * either on the native Windows Hyper-V hypervisor (no QEMU download) or
 * on QEMU (Linux default / optional Windows fallback). New commands:
 * backend, hyperv, console, iso-eject, adb-rescan; 'create' grows
 * --backend/--adb-ip; list/info/doctor report the backend in use.
 *
 * v3.1 (smoothness) surfaces: 'screenshot --fast' (raw BMP capture via
 * nexus_screenshot_fast, 2-4x faster than the PNG path) and
 * 'turbo <id> [on|off]' (sendevent fast input, ~10x faster taps; the
 * status view shows the probed evdev device and coordinate bounds).
 *
 * Entry point (exported for the whole program):
 *
 *     extern int cli_main(int argc, char **argv);   <- declare like this
 *                                                      in main.c / gui_win.c
 *
 * The GUI binary routes console-style invocations to cli_main().
 * cli_main() returns the process exit code:
 *
 *     0   success
 *     1   runtime error  (engine failure, instance not found, missing file)
 *     2   usage error    (unknown command/flag, missing or malformed arg)
 *
 * The standalone `nexus` console binary is built from this file alone, so
 * this file also provides main() - unless NEXUS_CONSOLE_GUI is defined
 * (the combined GUI/console build where main.c provides main() and calls
 * cli_main(); see CMakeLists.txt).
 *
 * Rules honored in this file:
 *   - C11, cross-platform Windows (MinGW) + Linux, UTF-8 output.
 *   - Plain console output, no ANSI colors (safe for Windows cmd.exe).
 *   - Only the public nexus_* API + util.h helpers are used here;
 *     no engine-internal headers, no system()/popen().
 *   - Usage/errors are in English with a one-line Vietnamese hint
 *     printed under each error message.
 *   - The binary is always called "nexus" in usage text (argv[0] may vary).
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 199309L /* nanosleep / getcwd / isatty under -std=c11 */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>

#include "nexus_core.h"
#include "util.h"

#ifdef _WIN32
#  include <windows.h>        /* Sleep()                                 */
#  include <direct.h>         /* _getcwd()                               */
#  include <io.h>             /* _isatty(), _fileno()                    */
#  define CLI_ISATTY(f)   (_isatty(_fileno(f)))
#  define CLI_GETCWD(b,n) (_getcwd((b), (n)))
#else
#  include <unistd.h>         /* getcwd(), isatty(); nanosleep via time.h */
#  define CLI_ISATTY(f)   (isatty(fileno(f)))
#  define CLI_GETCWD(b,n) (getcwd((b), (n)))
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

#define CLI_EXIT_OK     0
#define CLI_EXIT_ERROR  1
#define CLI_EXIT_USAGE  2

#define CLI_ADB_OUT_BUF  16384   /* nexus_adb_command output buffer     */
#define CLI_EVENTS_BUF   16384   /* nexus_read_events output buffer     */
#define CLI_DOCTOR_BUF   8192    /* nexus_doctor report buffer          */
#define CLI_HYPERV_BUF   8192    /* nexus_hyperv_status/enable buffers  */
#define CLI_CMD_MAX      2048    /* joined adb command / text length    */
#define CLI_NOTE_BUF     8192    /* macro recording note file buffer    */
#define CLI_IMG_MAX      64      /* images listed at once               */
#define CLI_MAX_ID       2147483647L /* ids are ints; a long > INT_MAX
                                          * truncated via (int)v and hit the
                                          * WRONG instance (4294967297 -> 1) */

/* ------------------------------------------------------------------ */
/* Vietnamese one-line hints (UTF-8). Printed under every error.       */
/* ------------------------------------------------------------------ */

static const char *VI_USAGE     = "Cú pháp sai. Gõ 'nexus help' để xem hướng dẫn sử dụng.";
static const char *VI_UNKNOWN   = "Lệnh không tồn tại. Gõ 'nexus help' để xem danh sách lệnh.";
static const char *VI_MISSING   = "Thiếu tham số. Gõ 'nexus help' để xem cú pháp đầy đủ.";
static const char *VI_NUMBER    = "Tham số phải là một số hợp lệ.";
static const char *VI_RANGE     = "Giá trị nằm ngoài khoảng cho phép.";
static const char *VI_NOTFOUND  = "Không tìm thấy máy ảo. Dùng 'nexus list' để xem danh sách ID.";
static const char *VI_ENGINE    = "Thao tác thất bại. Xem chi tiết lỗi ở phần tiếng Anh phía trên.";
static const char *VI_INIT      = "Không khởi tạo được engine. Hãy kiểm tra quyền ghi vào thư mục dữ liệu.";
static const char *VI_CREATE    = "Không tạo được máy ảo. Kiểm tra tên (chỉ gồm chữ, số, khoảng trắng, . _ -), dung lượng đĩa và giới hạn số máy.";
static const char *VI_NAME      = "Tên không hợp lệ (chỉ gồm chữ, số, khoảng trắng, . _ - ; tối đa 63 ký tự).";
static const char *VI_START     = "Không khởi động được máy ảo. Chạy 'nexus doctor' để kiểm tra QEMU.";
static const char *VI_STOP      = "Không dừng được máy ảo. Xem chi tiết lỗi ở phần tiếng Anh.";
static const char *VI_DELETE    = "Không xóa được máy ảo. Xem chi tiết lỗi ở phần tiếng Anh.";
static const char *VI_ADB       = "Lệnh adb thất bại. Máy ảo phải đang ở trạng thái RUNNING và ADB phải hoạt động.";
static const char *VI_INSTALL   = "Cài APK thất bại. Kiểm tra đường dẫn file APK và trạng thái máy ảo.";
static const char *VI_INPUT     = "Gửi thao tác thất bại. Máy ảo phải đang chạy (RUNNING).";
static const char *VI_LOCATION  = "Đặt vị trí GPS thất bại (engine hoặc ADB có thể không hỗ trợ tính năng này).";
static const char *VI_MACRO     = "Thao tác macro thất bại. Xem chi tiết lỗi ở phần tiếng Anh.";
static const char *VI_SHOT      = "Chụp màn hình thất bại. Máy ảo phải đang chạy và QMP phải hoạt động.";
static const char *VI_IMAGE     = "Thao tác image thất bại. Kiểm tra đường dẫn file ISO.";
static const char *VI_EVENTS    = "Không đọc được nhật ký sự kiện của máy ảo.";
static const char *VI_DOCTOR    = "Doctor phát hiện vấn đề với môi trường. Xem chi tiết ở phần tiếng Anh.";
static const char *VI_NOARGS    = "Chưa nhập lệnh. Gõ 'nexus help' để xem hướng dẫn.";

/* ------------------------------------------------------------------ */
/* Small parsing / formatting helpers                                  */
/* ------------------------------------------------------------------ */

/* Strict integer parse: the whole string must be a number. */
static bool parse_long_arg(const char *s, long *out)
{
    if (!s || !*s) return false;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || end == NULL || *end != '\0') return false;
    if (errno == ERANGE) return false;
    *out = v;
    return true;
}

/* Strict double parse. */
static bool parse_double_arg(const char *s, double *out)
{
    if (!s || !*s) return false;
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || end == NULL || *end != '\0') return false;
    if (errno == ERANGE) return false;
    *out = v;
    return true;
}

/* Case-insensitive equality (portable, no strings.h dependency). */
static bool ci_eq(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

/* Clip a string to a fixed width with a "..." suffix for table cells. */
static void clip_str(const char *in, char *out, size_t outsz)
{
    if (!in) in = "";
    if (outsz == 0) return;
    size_t n = strlen(in);
    if (n < outsz) { memcpy(out, in, n + 1); return; }
    if (outsz <= 4) { memcpy(out, in, outsz - 1); out[outsz - 1] = '\0'; return; }
    memcpy(out, in, outsz - 4);
    out[outsz - 4] = '.'; out[outsz - 3] = '.'; out[outsz - 2] = '.'; out[outsz - 1] = '\0';
}

/* Human readable byte size. */
static void format_bytes(uint64_t b, char *buf, size_t len)
{
    if (b >= 1024ULL * 1024 * 1024)
        snprintf(buf, len, "%.2f GB", (double)b / (1024.0 * 1024.0 * 1024.0));
    else if (b >= 1024ULL * 1024)
        snprintf(buf, len, "%.1f MB", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024ULL)
        snprintf(buf, len, "%.1f KB", (double)b / 1024.0);
    else
        snprintf(buf, len, "%llu B", (unsigned long long)b);
}

/* Uptime: "3d 04:12:36" or "04:12:36"; "-" when zero. */
static void format_uptime(uint64_t s, char *buf, size_t len)
{
    if (s == 0) { snprintf(buf, len, "-"); return; }
    uint64_t d = s / 86400ULL;
    uint64_t h = (s % 86400ULL) / 3600ULL;
    uint64_t m = (s % 3600ULL) / 60ULL;
    uint64_t sec = s % 60ULL;
    if (d > 0)
        snprintf(buf, len, "%llud %02llu:%02llu:%02llu",
                 (unsigned long long)d, (unsigned long long)h,
                 (unsigned long long)m, (unsigned long long)sec);
    else
        snprintf(buf, len, "%02llu:%02llu:%02llu",
                 (unsigned long long)h, (unsigned long long)m, (unsigned long long)sec);
}

/* Wall clock "YYYY-MM-DD HH:MM:SS" from a time_t ("-" when unset). */
static void format_timeval(time_t t, char *buf, size_t len)
{
    if (t <= 0) { snprintf(buf, len, "-"); return; }
    struct tm *tmv = localtime(&t);
    if (!tmv) { snprintf(buf, len, "-"); return; }
    strftime(buf, len, "%Y-%m-%d %H:%M:%S", tmv);
}

static const char *state_name(NexusInstanceState s)
{
    switch (s) {
    case NEXUS_STATE_STOPPED:    return "STOPPED";
    case NEXUS_STATE_STARTING:   return "STARTING";
    case NEXUS_STATE_RUNNING:    return "RUNNING";
    case NEXUS_STATE_PAUSED:     return "PAUSED";
    case NEXUS_STATE_STOPPING:   return "STOPPING";
    case NEXUS_STATE_ERROR:      return "ERROR";
    case NEXUS_STATE_RESTARTING: return "RESTARTING";
    default:                     return "UNKNOWN";
    }
}

/* Lowercase state for JSON (the GUI expects "running", not "RUNNING"). */
static const char *state_name_json(NexusInstanceState s)
{
    switch (s) {
    case NEXUS_STATE_STOPPED:    return "stopped";
    case NEXUS_STATE_STARTING:   return "starting";
    case NEXUS_STATE_RUNNING:    return "running";
    case NEXUS_STATE_PAUSED:     return "paused";
    case NEXUS_STATE_STOPPING:   return "stopping";
    case NEXUS_STATE_ERROR:      return "error";
    case NEXUS_STATE_RESTARTING: return "restarting";
    default:                     return "unknown";
    }
}

static const char *profile_name(NexusPerfProfile p)
{
    switch (p) {
    case NEXUS_PROFILE_ECO:         return "eco";
    case NEXUS_PROFILE_BALANCED:    return "balanced";
    case NEXUS_PROFILE_PERFORMANCE: return "performance";
    case NEXUS_PROFILE_TREO:        return "treo";
    default:                        return "balanced";
    }
}

static bool profile_from_str(const char *s, NexusPerfProfile *out)
{
    if (!s) return false;
    if (strcmp(s, "eco") == 0)              *out = NEXUS_PROFILE_ECO;
    else if (strcmp(s, "balanced") == 0)    *out = NEXUS_PROFILE_BALANCED;
    else if (strcmp(s, "performance") == 0) *out = NEXUS_PROFILE_PERFORMANCE;
    else if (strcmp(s, "treo") == 0)        *out = NEXUS_PROFILE_TREO;
    else return false;
    return true;
}

/* Backend selection (v3): map a CLI string to a NexusBackend value. */
static bool backend_from_str(const char *s, int *out)
{
    if (!s) return false;
    if (strcmp(s, "auto") == 0)        *out = NEXUS_BACKEND_AUTO;
    else if (strcmp(s, "qemu") == 0)   *out = NEXUS_BACKEND_QEMU;
    else if (strcmp(s, "hyperv") == 0) *out = NEXUS_BACKEND_HYPERV;
    else return false;
    return true;
}

/* Short column label for the 'nexus list' table ("hyper"/"qemu"). */
static const char *backend_short(int backend)
{
    return (backend == NEXUS_BACKEND_HYPERV) ? "hyper" : "qemu";
}

/* Strict IPv4 parse: dotted quad, each octet 0-255, nothing else. When
 * out is non-NULL the normalized address is written there. */
static bool parse_ipv4_arg(const char *s, char *out, size_t outsz)
{
    int o1, o2, o3, o4;
    char tail;

    if (!s || !*s) return false;
    for (const char *p = s; *p; p++)
        if (!isdigit((unsigned char)*p) && *p != '.')
            return false;
    /* the trailing %c makes trailing garbage fail the == 4 match */
    if (sscanf(s, "%d.%d.%d.%d%c", &o1, &o2, &o3, &o4, &tail) != 4)
        return false;
    if (o1 < 0 || o1 > 255 || o2 < 0 || o2 > 255 ||
        o3 < 0 || o3 > 255 || o4 < 0 || o4 > 255)
        return false;
    if (out && outsz > 0)
        snprintf(out, outsz, "%d.%d.%d.%d", o1, o2, o3, o4);
    return true;
}

static void cli_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* Join argv-style args [first..nargs) with single spaces. -1 if it does not fit. */
static int join_args(char *dst, size_t dstsz, int first, int nargs, char **args)
{
    size_t used = 0;
    if (dstsz == 0) return -1;
    dst[0] = '\0';
    for (int i = first; i < nargs; i++) {
        size_t al = strlen(args[i]);
        if (used > 0) {
            if (used + 1 >= dstsz) return -1;
            dst[used++] = ' ';
        }
        if (used + al >= dstsz) return -1;
        memcpy(dst + used, args[i], al);
        used += al;
        dst[used] = '\0';
    }
    return (int)used;
}

/* ------------------------------------------------------------------ */
/* JSON output helpers (hand-rolled, strings escaped via util)         */
/* ------------------------------------------------------------------ */

static void json_str_out(FILE *f, const char *s)
{
    /* worst case each byte expands to 6 chars (\uXXXX) */
    char esc[NEXUS_MAX_PATH * 6 + 64];
    fputc('"', f);
    if (s && *s) {
        if (nx_json_escape(s, esc, (int)sizeof(esc)) > 0)
            fputs(esc, f);
        else
            fputc('?', f); /* pathologically long string; should not happen */
    }
    fputc('"', f);
}

static const char *json_bool(bool b) { return b ? "true" : "false"; }

/* Emit one NexusInstanceInfo as a pretty-printed JSON object.
 * pad = indentation of the object itself ("" or "  "). */
static void json_write_instance(FILE *f, const NexusInstanceInfo *inf, const char *pad)
{
    char pad2[16], pad3[16];
    snprintf(pad2, sizeof(pad2), "%s  ", pad);
    snprintf(pad3, sizeof(pad3), "%s    ", pad);
    double cpu = (inf->cpu_usage == inf->cpu_usage) ? inf->cpu_usage : 0.0; /* NaN guard */

    fprintf(f, "%s{\n", pad);
    fprintf(f, "%s\"id\": %d,\n", pad2, inf->id);
    fprintf(f, "%s\"state\": \"%s\",\n", pad2, state_name_json(inf->state));
    fprintf(f, "%s\"state_code\": %d,\n", pad2, (int)inf->state);
    fprintf(f, "%s\"backend\": \"%s\",\n", pad2, nexus_backend_name(inf->config.backend));

    fprintf(f, "%s\"config\": {\n", pad2);
    fprintf(f, "%s\"name\": ", pad3);            json_str_out(f, inf->config.name);            fputc(',', f); fputc('\n', f);
    fprintf(f, "%s\"android_version\": ", pad3); json_str_out(f, inf->config.android_version); fputc(',', f); fputc('\n', f);
    fprintf(f, "%s\"cpu_cores\": %d,\n", pad3, inf->config.cpu_cores);
    fprintf(f, "%s\"ram_mb\": %d,\n", pad3, inf->config.ram_mb);
    fprintf(f, "%s\"storage_gb\": %d,\n", pad3, inf->config.storage_gb);
    fprintf(f, "%s\"width\": %d,\n", pad3, inf->config.width);
    fprintf(f, "%s\"height\": %d,\n", pad3, inf->config.height);
    fprintf(f, "%s\"dpi\": %d,\n", pad3, inf->config.dpi);
    fprintf(f, "%s\"profile\": \"%s\",\n", pad3, profile_name(inf->config.profile));
    fprintf(f, "%s\"headless\": %s,\n", pad3, json_bool(inf->config.headless));
    fprintf(f, "%s\"enable_adb\": %s,\n", pad3, json_bool(inf->config.enable_adb));
    fprintf(f, "%s\"treo_mode\": %s,\n", pad3, json_bool(inf->config.treo_mode));
    fprintf(f, "%s\"auto_restart\": %s,\n", pad3, json_bool(inf->config.auto_restart));
    fprintf(f, "%s\"keep_alive\": %s,\n", pad3, json_bool(inf->config.keep_alive));
    fprintf(f, "%s\"low_priority\": %s,\n", pad3, json_bool(inf->config.low_priority));
    fprintf(f, "%s\"keep_alive_interval_sec\": %d,\n", pad3, inf->config.keep_alive_interval_sec);
    fprintf(f, "%s\"daily_restart_hour\": %d,\n", pad3, inf->config.daily_restart_hour);
    fprintf(f, "%s\"max_restarts\": %d\n", pad3, inf->config.max_restarts);
    fprintf(f, "%s},\n", pad2);

    fprintf(f, "%s\"pid\": %llu,\n", pad2, (unsigned long long)inf->pid);
    fprintf(f, "%s\"adb_port\": %d,\n", pad2, inf->adb_port);
    fprintf(f, "%s\"vnc_port\": %d,\n", pad2, inf->vnc_port);
    fprintf(f, "%s\"qmp_port\": %d,\n", pad2, inf->qmp_port);
    fprintf(f, "%s\"vm_guid\": ", pad2); json_str_out(f, inf->vm_guid); fputc(',', f); fputc('\n', f);
    fprintf(f, "%s\"guest_ip\": ", pad2); json_str_out(f, inf->guest_ip); fputc(',', f); fputc('\n', f);
    fprintf(f, "%s\"cpu_usage\": %.2f,\n", pad2, cpu);
    fprintf(f, "%s\"ram_usage_mb\": %llu,\n", pad2, (unsigned long long)inf->ram_usage_mb);
    fprintf(f, "%s\"uptime_seconds\": %llu,\n", pad2, (unsigned long long)inf->uptime_seconds);
    fprintf(f, "%s\"started_at\": %lld,\n", pad2, (long long)inf->started_at);
    fprintf(f, "%s\"restart_count\": %d,\n", pad2, inf->restart_count);
    fprintf(f, "%s\"last_keep_alive\": %lld,\n", pad2, (long long)inf->last_keep_alive);
    fprintf(f, "%s\"next_restart_ok\": %lld,\n", pad2, (long long)inf->next_restart_ok);
    fprintf(f, "%s\"last_error\": ", pad2); json_str_out(f, inf->last_error); fputc('\n', f);
    fprintf(f, "%s}", pad);
}

/* ------------------------------------------------------------------ */
/* Error reporting (English + one-line Vietnamese hint)                */
/* ------------------------------------------------------------------ */

/* Usage error: prints reason + Vietnamese hint + help pointer. Returns 2. */
static int usage_err(const char *en, const char *vi)
{
    fflush(stdout);
    fprintf(stderr, "nexus: %s\n", en);
    if (vi && *vi) fprintf(stderr, "  > Tiếng Việt: %s\n", vi);
    fprintf(stderr, "Run 'nexus help' for the full command list.\n");
    return CLI_EXIT_USAGE;
}

/* Runtime error: prints reason + Vietnamese hint. Returns 1. */
static int fail_err(const char *en, const char *vi)
{
    fflush(stdout);
    fprintf(stderr, "nexus: error: %s\n", en);
    if (vi && *vi) fprintf(stderr, "  > Tiếng Việt: %s\n", vi);
    return CLI_EXIT_ERROR;
}

/* Runtime error with extra engine detail. Returns 1. */
static int fail_detail(const char *en, const char *detail, const char *vi)
{
    fflush(stdout);
    if (detail && detail[0])
        fprintf(stderr, "nexus: error: %s: %s\n", en, detail);
    else
        fprintf(stderr, "nexus: error: %s\n", en);
    if (vi && *vi) fprintf(stderr, "  > Tiếng Việt: %s\n", vi);
    return CLI_EXIT_ERROR;
}

/* Engine call failed: pull the reason from the instance's last_error.
 * Returns 1. */
static int fail_engine(int id, const char *what, const char *vi)
{
    NexusInstanceInfo inf;
    char why[NEXUS_MAX_ERR];
    why[0] = '\0';
    if (id > 0 && nexus_get_instance_info(id, &inf) == 0)
        nx_strlcpy(why, inf.last_error, sizeof(why));
    if (why[0])
        return fail_detail(what, why, vi);
    {
        /* The engine only surfaces last_error while the instance has a
         * pid, but it ALWAYS writes the reason to the per-instance
         * event log - point the user there instead of a dead end. */
        char fb[192];
        if (id > 0)
            snprintf(fb, sizeof(fb),
                     "engine gave no detail (the reason is in 'nexus events %d'; "
                     "also try 'nexus doctor' to check the environment)", id);
        else
            snprintf(fb, sizeof(fb),
                     "engine gave no detail (run 'nexus doctor' to check the environment)");
        return fail_detail(what, fb, vi);
    }
}

/* Fetch instance info or report "not found". Returns 0 ok / 1 reported. */
static int require_info(int id, NexusInstanceInfo *inf)
{
    if (nexus_get_instance_info(id, inf) == 0)
        return 0;
    {
        char en[128];
        snprintf(en, sizeof(en), "instance %d not found (run 'nexus list' to see ids)", id);
        return fail_err(en, VI_NOTFOUND);
    }
}

/* ------------------------------------------------------------------ */
/* Banner / usage text                                                 */
/* ------------------------------------------------------------------ */

static void print_banner(void)
{
    printf("Nexus Android Emulator v%s — ultra-light Android manager (Hyper-V native + QEMU)\n",
           nexus_get_version());
}

typedef struct { const char *cmd; const char *desc; } HelpRow;

static const HelpRow HELP_CORE[] = {
    { "help | --help | -h", "Show this help text" },
    { "version",            "Show version information" },
    { "doctor",             "Check the environment (QEMU, qemu-img, ADB, KVM/WHPX)" },
};

static const HelpRow HELP_INST[] = {
    { "create <name> [options]", "Create a new instance (options below)" },
    { "list [--json]",           "List all instances (table, or JSON with --json)" },
    { "info <id> [--json]",      "Show one instance in detail" },
    { "start <id>",              "Start an instance" },
    { "stop <id> [--force]",     "Stop an instance (graceful, or force-kill)" },
    { "restart <id>",            "Restart an instance" },
    { "pause <id>",               "Freeze the VM (QMP stop / Suspend-VM)" },
    { "resume <id>",              "Unfreeze a paused VM" },
    { "delete <id> [-y]",        "Delete an instance (asks for confirmation, or -y)" },
    { "clone <id> <new_name>",   "Clone an instance under a new name" },
    { "treo <id> on|off",        "Toggle treo (AFK) stability mode" },
};

static const HelpRow HELP_BATCH[] = {
    { "batch start [--delay ms]", "Start all stopped instances (staggered, default 3000 ms)" },
    { "batch stop [--force]",     "Stop all running instances" },
};

static const HelpRow HELP_BACKEND[] = {
    { "backend [auto|qemu|hyperv]",     "Show or set the default backend for new instances" },
    { "hyperv <status|enable|cleanup>", "Hyper-V environment check, enablement (UAC), orphan cleanup" },
    { "console <id>",                   "Open the console (Hyper-V: vmconnect; QEMU: prints the VNC address)" },
    { "iso-eject <id>",                 "Eject the install ISO from a Hyper-V instance" },
    { "adb-rescan <id>",                "Re-discover the Hyper-V guest ADB endpoint and reconnect" },
};

static const HelpRow HELP_CTRL[] = {
    { "screenshot <id> [--fast] [out]",  "Capture the screen: PNG, or BMP with --fast (2-4x faster, no PNG encode)" },
    { "adb <id> <args...>",              "Run an adb command against the instance" },
    { "install <id> <apk>",              "Install an APK through ADB" },
    { "uninstall <id> <package>",        "Uninstall an app by package name" },
    { "tap <id> <x> <y>",                "Tap the screen at (x, y)" },
    { "swipe <id> x1 y1 x2 y2 [dur_ms]", "Swipe gesture (duration default 300 ms)" },
    { "key <id> <keycode>",              "Send an Android key event (4 = BACK, 3 = HOME)" },
    { "text <id> <text>",                "Type text into the focused field" },
    { "turbo <id> [on|off]",             "Show or toggle turbo input (sendevent, ~10x faster taps)" },
    { "boost <id> [on|off]",             "Game Boost: host HIGH priority + guest tweaks (animations off, no Doze)" },
    { "perf <id>",                       "Live perf snapshot: host CPU/RAM, uptime, guest load & free memory" },
    { "location <id> <lat> <lng>",       "Set GPS location (may be unsupported by the engine)" },
};

static const HelpRow HELP_SNAP[] = {
    { "snapshot save <id> <tag>",    "Save the whole VM state now (qcow2 savevm / Hyper-V checkpoint)" },
    { "snapshot load <id> <tag>",    "Restore a snapshot (QEMU: instant; Hyper-V: ~1 boot)" },
    { "snapshot list <id>",          "List saved snapshots" },
    { "snapshot delete <id> <tag>",  "Delete one snapshot and reclaim disk space" },
};

static const HelpRow HELP_MACRO[] = {
    { "macro record <id> [name]",   "Start recording input commands on an instance" },
    { "macro stop <id> <name>",     "Stop recording and save the macro (also: macro stop <name>)" },
    { "macro play <id> <name> [N]", "Play a macro N times (also: --repeat N)" },
};

static const HelpRow HELP_IMAGE[] = {
    { "image list [--json]",     "List imported ISO images" },
    { "image import <iso_path>", "Import an ISO and make it the default image" },
    { "image install-boot <id>", "Boot the installer ISO on the next start" },
    { "install-boot <id>",       "Same as 'image install-boot <id>'" },
};

static const HelpRow HELP_DIAG[] = {
    { "events <id> [N|--tail N]", "Show the last N event-log lines (default 20)" },
    { "keepalive <id>",           "Inject one keep-alive input now (manual test)" },
    { "watch",                    "Run as treo daemon: supervise instances until Ctrl+C" },
};

static const HelpRow HELP_OPTS[] = {
    { "--name <n>",         "Instance name (alternative to the positional <name>)" },
    { "--cpu N",            "CPU cores, 1-8 (default 2)" },
    { "--ram MB",           "RAM in MB, 512-8192 (default 2048)" },
    { "--disk GB",          "Disk size in GB, 4-128 (default 16; alias: --storage)" },
    { "--res WxH",          "Resolution, e.g. 1280x720 (default 1280x720)" },
    { "--width W",          "Resolution width (alternative to --res; default 1280)" },
    { "--height H",         "Resolution height (alternative to --res; default 720)" },
    { "--dpi N",            "Screen density, 120-640 (default 160)" },
    { "--android <ver>",    "Android version string (default 9.0)" },
    { "--profile P",        "eco | balanced | performance | treo (default balanced)" },
    { "--backend B",        "auto | qemu | hyperv (default auto: hyperv on Windows, qemu elsewhere)" },
    { "--adb-ip <ip>",      "Manual ADB endpoint for Hyper-V guests, e.g. 192.168.77.50" },
    { "--headless",         "Run without a VNC window" },
    { "--adb",              "Enable ADB port forwarding (default)" },
    { "--no-adb",           "Disable ADB port forwarding" },
    { "--treo",             "Treo stability mode (shorthand for --profile treo)" },
    { "--no-treo",          "Disable treo mode (default)" },
    { "--keep-alive [sec]", "Anti-idle input every sec, 10-3600 (default 60)" },
    { "--daily-restart H",  "Restart daily at hour H (0-23), -1 disables (default -1; treo: 4)" },
    { "--max-restarts N",   "Crash-restart cap, 0 = unlimited (default 0; treo: 10)" },
    { "--install",          "Boot the installer ISO on the first start" },
    { "--json",             "Print the created instance as JSON" },
};

static void print_help_rows(size_t n, const HelpRow *rows)
{
    for (size_t i = 0; i < n; i++)
        printf("  %-35s %s\n", rows[i].cmd, rows[i].desc);
}

static void print_usage_full(void)
{
    printf("Usage: nexus <command> [options]\n");
    printf("\n");
    printf("Core commands:\n");
    print_help_rows(sizeof(HELP_CORE) / sizeof(HELP_CORE[0]), HELP_CORE);
    printf("\n");
    printf("Instance commands:\n");
    print_help_rows(sizeof(HELP_INST) / sizeof(HELP_INST[0]), HELP_INST);
    printf("\n");
    printf("Batch commands:\n");
    print_help_rows(sizeof(HELP_BATCH) / sizeof(HELP_BATCH[0]), HELP_BATCH);
    printf("\n");
    printf("Backend commands (v3 - Hyper-V native or QEMU):\n");
    print_help_rows(sizeof(HELP_BACKEND) / sizeof(HELP_BACKEND[0]), HELP_BACKEND);
    printf("\n");
    printf("Device control and capture:\n");
    print_help_rows(sizeof(HELP_CTRL) / sizeof(HELP_CTRL[0]), HELP_CTRL);
    printf("\n");
    printf("Snapshot commands (v3.2 - save the whole VM, restore later):\n");
    print_help_rows(sizeof(HELP_SNAP) / sizeof(HELP_SNAP[0]), HELP_SNAP);
    printf("\n");
    printf("Macro commands:\n");
    print_help_rows(sizeof(HELP_MACRO) / sizeof(HELP_MACRO[0]), HELP_MACRO);
    printf("\n");
    printf("Image commands:\n");
    print_help_rows(sizeof(HELP_IMAGE) / sizeof(HELP_IMAGE[0]), HELP_IMAGE);
    printf("\n");
    printf("Diagnostics:\n");
    print_help_rows(sizeof(HELP_DIAG) / sizeof(HELP_DIAG[0]), HELP_DIAG);
    printf("\n");
    printf("Create options:\n");
    print_help_rows(sizeof(HELP_OPTS) / sizeof(HELP_OPTS[0]), HELP_OPTS);
    printf("\n");
    printf("Treo mode (--treo or --profile treo) enables: auto-restart, keep-alive every\n");
    printf("60 s, low process priority, a cap of 10 restarts and a daily restart at 04:00\n");
    printf("(each of these can be overridden with the flags above).\n");
    printf("\n");
    printf("Exit codes: 0 = success, 1 = error, 2 = usage error.\n");
    printf("\n");
    printf("Run 'nexus help <command>' is NOT supported; see examples.\n");
    printf("\n");
    printf("Examples:\n");
    printf("  nexus create Pixel --cpu 4 --ram 4096 --disk 32 --res 1920x1080\n");
    printf("  nexus create Farm01 --treo --headless --keep-alive 120 --install\n");
    printf("  nexus create HV01 --backend hyperv --adb-ip 192.168.77.50\n");
    printf("  nexus start 1\n");
    printf("  nexus list --json\n");
    printf("  nexus info 1\n");
    printf("  nexus adb 1 shell input keyevent 4\n");
    printf("  nexus tap 1 500 800\n");
    printf("  nexus swipe 1 100 100 400 400 300\n");
    printf("  nexus text 1 \"hello world\"\n");
    printf("  nexus turbo 1 on\n");
    printf("  nexus boost 1 on\n");
    printf("  nexus perf 1\n");
    printf("  nexus snapshot save 1 before-boss\n");
    printf("  nexus snapshot load 1 before-boss\n");
    printf("  nexus screenshot 1\n");
    printf("  nexus macro record 1 login\n");
    printf("  nexus macro stop 1 login\n");
    printf("  nexus macro play 1 login --repeat 3\n");
    printf("  nexus treo 1 on\n");
    printf("  nexus console 1\n");
    printf("  nexus batch start --delay 2000\n");
    printf("  nexus image import ~/iso/android-x86_64-9.0-r2.iso\n");
    printf("  nexus backend hyperv\n");
    printf("  nexus hyperv status\n");
    printf("  nexus iso-eject 1\n");
    printf("  nexus adb-rescan 1\n");
    printf("  nexus delete 1 -y\n");
    printf("  nexus doctor\n");
}

/* Short usage shown when `nexus` is run with no arguments. */
static void print_usage_summary(void)
{
    printf("\n");
    printf("Usage: nexus <command> [options]\n");
    printf("\n");
    printf("Common commands:\n");
    printf("  nexus create <name> [options]   Create a new instance\n");
    printf("  nexus list [--json]             List instances\n");
    printf("  nexus info <id>                 Show instance details\n");
    printf("  nexus start <id>                Start an instance\n");
    printf("  nexus stop <id>                 Stop an instance\n");
    printf("  nexus delete <id> [-y]          Delete an instance\n");
    printf("  nexus treo <id> on|off          Toggle treo stability mode\n");
    printf("  nexus doctor                    Check the environment\n");
    printf("\n");
    printf("Run 'nexus help' for the full command list (all commands, options, examples).\n");
}

/* ------------------------------------------------------------------ */
/* macro recording notes (tiny state file under <data>/macros)         */
/*                                                                     */
/* The engine API is nexus_macro_record_start(id) +                    */
/* nexus_macro_record_stop(id, name). 'macro stop <name>' (1-arg form) */
/* needs to know WHICH instance is recording, so the CLI keeps a       */
/* private note file with one line per recording instance: "<id>\n".   */
/* ------------------------------------------------------------------ */

static void recording_note_path(char *buf, size_t len)
{
    nx_path_join3(buf, len, nx_util_data_dir_raw(), "macros", ".cli_recordings");
}

/* Remember that <id> is recording (one line per instance). 0 ok. */
static int recording_note_add(int id)
{
    char path[NEXUS_MAX_PATH];
    static char buf[CLI_NOTE_BUF];
    char out[CLI_NOTE_BUF];
    size_t olen = 0;
    char *p;
    size_t used;
    int w;

    recording_note_path(path, sizeof(path));
    if (nx_read_file(path, buf, sizeof(buf) - 64) < 0)
        buf[0] = '\0';

    /* drop any previous line for this id */
    out[0] = '\0';
    p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        char line[32];
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll);
        line[ll] = '\0';
        if (atoi(line) != id && line[0]) {
            size_t l2 = strlen(line);
            if (olen + l2 + 1 < sizeof(out)) {
                memcpy(out + olen, line, l2);
                olen += l2;
                out[olen++] = '\n';
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    out[olen] = '\0';
    memcpy(buf, out, olen + 1);

    used = strlen(buf);
    w = snprintf(buf + used, sizeof(buf) - used, "%d\n", id);
    if (w < 0 || used + (size_t)w >= sizeof(buf)) return -1;
    return nx_write_file_atomic(path, buf, used + (size_t)w);
}

/* Find the most recently started recording instance. */
static bool recording_note_last(int *out_id)
{
    char path[NEXUS_MAX_PATH];
    static char buf[CLI_NOTE_BUF];
    char *p;
    int found = 0;

    recording_note_path(path, sizeof(path));
    if (nx_read_file(path, buf, sizeof(buf)) <= 0)
        return false;

    p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        char line[32];
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        int v;
        if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll);
        line[ll] = '\0';
        v = atoi(line);
        if (v > 0) found = v;   /* keep the last one */
        if (!nl) break;
        p = nl + 1;
    }
    if (found <= 0) return false;
    *out_id = found;
    return true;
}

static void recording_note_remove(int id)
{
    char path[NEXUS_MAX_PATH];
    static char buf[CLI_NOTE_BUF];
    char out[CLI_NOTE_BUF];
    size_t olen = 0;
    char *p;

    recording_note_path(path, sizeof(path));
    if (nx_read_file(path, buf, sizeof(buf)) <= 0)
        return;

    out[0] = '\0';
    p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        char line[32];
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll);
        line[ll] = '\0';
        if (atoi(line) != id && line[0]) {
            size_t l2 = strlen(line);
            if (olen + l2 + 1 < sizeof(out)) {
                memcpy(out + olen, line, l2);
                olen += l2;
                out[olen++] = '\n';
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    out[olen] = '\0';
    (void)nx_write_file_atomic(path, out, olen);
}

/* ------------------------------------------------------------------ */
/* Commands: core                                                      */
/* ------------------------------------------------------------------ */

static int cmd_doctor(int nargs, char **args)
{
    char report[CLI_DOCTOR_BUF];
    int mask;

    (void)args;
    if (nargs > 0)
        return usage_err("nexus doctor takes no arguments", VI_USAGE);

    report[0] = '\0';
    /*
     * Engine returns a bitmask: bit0 qemu, bit1 qemu-img, bit2 adb,
     * bit3 accel. Only qemu + qemu-img are REQUIRED to run instances
     * (adb is optional input control, accel falls back to TCG).
     */
    mask = nexus_doctor(report, (int)sizeof(report));
    {
        size_t n = strlen(report);
        while (n > 0 && (report[n - 1] == '\n' || report[n - 1] == '\r' || report[n - 1] == ' '))
            report[--n] = '\0';
        if (n > 0) printf("%s\n\n", report);
    }

    /* Backend section (v3): which hypervisor new instances will use.
     * The QEMU checks above stay relevant for qemu-backend instances. */
    {
        int cur = nexus_get_default_backend();
        int osdef = nexus_backend_default_for_os();
        printf("Backend:\n");
        if ((cur == NEXUS_BACKEND_QEMU || cur == NEXUS_BACKEND_HYPERV) && cur != osdef)
            printf("  default backend: %s\n", nexus_backend_name(cur));
        else
            printf("  default backend: %s (auto)\n", nexus_backend_name(osdef));
#ifdef _WIN32
        {
            char hv[CLI_HYPERV_BUF];
            hv[0] = '\0';
            /* the mask only tells which pieces are missing; the report
             * text is what matters here - append it line by line */
            if (nexus_hyperv_status(hv, (int)sizeof(hv)) >= 0) {
                nx_trim(hv);
                if (hv[0]) {
                    char *p = hv;
                    while (*p) {
                        char *nl = strchr(p, '\n');
                        char line[256];
                        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
                        if (ll >= sizeof(line)) ll = sizeof(line) - 1;
                        memcpy(line, p, ll);
                        line[ll] = '\0';
                        nx_trim(line);
                        if (line[0]) printf("  %s\n", line);
                        if (!nl) break;
                        p = nl + 1;
                    }
                }
            }
        }
#endif
        printf("\n");
    }
    if ((mask & 0x3) != 0x3) {
        /* v3: QEMU tools are only REQUIRED when new instances default to
         * the QEMU backend (Linux default, or an explicit 'nexus backend
         * qemu'). With the Hyper-V default a missing QEMU is a note -
         * hyper-v instances never spawn it ("zero QEMU download"); it is
         * still needed for existing qemu-backend instances. */
        if (nexus_get_default_backend() == NEXUS_BACKEND_HYPERV) {
            fprintf(stderr, "note: QEMU and/or qemu-img not found - only "
                    "needed for qemu-backend instances (the default "
                    "backend on this machine is hyper-v)\n");
        } else {
            return fail_err("doctor: QEMU and/or qemu-img missing - install "
                            "QEMU, ensure both are on PATH or set "
                            "NEXUS_TOOLS_DIR", VI_DOCTOR);
        }
    }
    if ((mask & 0x4) == 0)
        fprintf(stderr, "note: adb not found - input/APK commands will "
                "not work until platform-tools is installed\n");
    if ((mask & 0x8) == 0)
        fprintf(stderr, "note: hardware acceleration not detected - "
                "instances will run on TCG (slower)\n");
    return CLI_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Commands: instances                                                 */
/* ------------------------------------------------------------------ */

static int cmd_create(int nargs, char **args)
{
    const char *name = NULL;
    int cpu = NEXUS_DEFAULT_CPUS;
    int ram = NEXUS_DEFAULT_RAM_MB;
    int disk = NEXUS_DEFAULT_STORAGE_GB;
    int width = 1280, height = 720;
    int dpi = 160;
    const char *android = "9.0";
    NexusPerfProfile profile = NEXUS_PROFILE_BALANCED;
    int backend = NEXUS_BACKEND_AUTO;
    bool backend_auto = false;
    char adb_ip[64] = "";
    bool treo = false;
    bool headless = false;
    bool adb_on = true;
    bool ka_explicit = false;
    int ka_interval = 60;
    bool daily_set = false;
    int daily = -1;
    bool maxr_set = false;
    int maxr = 0;
    bool install = false;
    bool json = false;
    NexusInstanceConfig cfg;
    NexusInstanceInfo inf;
    long v;
    int id;

    if (nargs < 1)
        return usage_err("usage: nexus create <name> [options]", VI_MISSING);

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];

        /* positionals: the first bare argument is the instance name */
        if (a[0] != '-' || a[1] == '\0') {
            if (name)
                return usage_err("nexus create: instance name given twice "
                                 "(use either '<name>' or '--name <n>', not both)", VI_USAGE);
            name = a;
            continue;
        }

        if (strcmp(a, "--name") == 0) {
            if (i + 1 >= nargs)
                return usage_err("nexus create: --name expects a value", VI_MISSING);
            if (name)
                return usage_err("nexus create: instance name given twice "
                                 "(use either '<name>' or '--name <n>', not both)", VI_USAGE);
            name = args[++i];
        } else if (strcmp(a, "--cpu") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < 1 || v > 8)
                return usage_err("nexus create: --cpu expects a value 1-8", VI_RANGE);
            cpu = (int)v; i++;
        } else if (strcmp(a, "--ram") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < 512 || v > 8192)
                return usage_err("nexus create: --ram expects a value 512-8192 (MB)", VI_RANGE);
            ram = (int)v; i++;
        } else if (strcmp(a, "--disk") == 0 || strcmp(a, "--storage") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < 4 || v > 128)
                return usage_err("nexus create: --disk expects a value 4-128 (GB)", VI_RANGE);
            disk = (int)v; i++;
        } else if (strcmp(a, "--res") == 0) {
            char wbuf[16];
            const char *s, *x;
            size_t wl;
            long wv, hv;
            if (i + 1 >= nargs)
                return usage_err("nexus create: --res expects WxH (e.g. 1280x720)", VI_RANGE);
            s = args[i + 1];
            x = strchr(s, 'x');
            if (!x) x = strchr(s, 'X');
            if (!x || x == s || x[1] == '\0')
                return usage_err("nexus create: --res expects WxH (e.g. 1280x720)", VI_RANGE);
            wl = (size_t)(x - s);
            if (wl == 0 || wl >= sizeof(wbuf))
                return usage_err("nexus create: --res expects WxH (e.g. 1280x720)", VI_RANGE);
            memcpy(wbuf, s, wl);
            wbuf[wl] = '\0';
            if (!parse_long_arg(wbuf, &wv) || !parse_long_arg(x + 1, &hv) ||
                wv < 240 || wv > 4096 || hv < 240 || hv > 4096)
                return usage_err("nexus create: --res expects WxH with each side 240-4096", VI_RANGE);
            width = (int)wv;
            height = (int)hv;
            i++;
        } else if (strcmp(a, "--width") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < 240 || v > 4096)
                return usage_err("nexus create: --width expects a value 240-4096", VI_RANGE);
            width = (int)v; i++;
        } else if (strcmp(a, "--height") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < 240 || v > 4096)
                return usage_err("nexus create: --height expects a value 240-4096", VI_RANGE);
            height = (int)v; i++;
        } else if (strcmp(a, "--dpi") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < 120 || v > 640)
                return usage_err("nexus create: --dpi expects a value 120-640", VI_RANGE);
            dpi = (int)v; i++;
        } else if (strcmp(a, "--android") == 0) {
            if (i + 1 >= nargs || strlen(args[i + 1]) == 0 || strlen(args[i + 1]) > 15)
                return usage_err("nexus create: --android expects a version like 9.0", VI_RANGE);
            android = args[++i];
        } else if (strcmp(a, "--profile") == 0) {
            if (i + 1 >= nargs || !profile_from_str(args[i + 1], &profile))
                return usage_err("nexus create: --profile expects eco | balanced | performance | treo", VI_USAGE);
            treo = (profile == NEXUS_PROFILE_TREO);
            i++;
        } else if (strcmp(a, "--backend") == 0) {
            if (i + 1 >= nargs || !backend_from_str(args[i + 1], &backend))
                return usage_err("nexus create: --backend expects auto | qemu | hyperv", VI_USAGE);
            i++;
        } else if (strcmp(a, "--adb-ip") == 0) {
            if (i + 1 >= nargs || !parse_ipv4_arg(args[i + 1], adb_ip, sizeof(adb_ip)))
                return usage_err("nexus create: --adb-ip expects an IPv4 address (e.g. 192.168.77.50)",
                                 VI_NUMBER);
            i++;
        } else if (strcmp(a, "--headless") == 0) {
            headless = true;
        } else if (strcmp(a, "--adb") == 0) {
            adb_on = true;
        } else if (strcmp(a, "--no-adb") == 0) {
            adb_on = false;
        } else if (strcmp(a, "--treo") == 0) {
            treo = true;
            profile = NEXUS_PROFILE_TREO;
        } else if (strcmp(a, "--no-treo") == 0) {
            treo = false;
            profile = NEXUS_PROFILE_BALANCED;
        } else if (strcmp(a, "--keep-alive") == 0) {
            ka_explicit = true;
            /* optional interval: only consumed when the next arg is a plain number */
            if (i + 1 < nargs && parse_long_arg(args[i + 1], &v)) {
                if (v < 10 || v > 3600)
                    return usage_err("nexus create: --keep-alive interval must be 10-3600 seconds", VI_RANGE);
                ka_interval = (int)v;
                i++;
            }
        } else if (strcmp(a, "--daily-restart") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < -1 || v > 23)
                return usage_err("nexus create: --daily-restart expects hour 0-23, or -1 to disable", VI_RANGE);
            daily_set = true; daily = (int)v; i++;
        } else if (strcmp(a, "--max-restarts") == 0) {
            if (i + 1 >= nargs || !parse_long_arg(args[i + 1], &v) || v < 0 || v > 10000)
                return usage_err("nexus create: --max-restarts expects 0-10000 (0 = unlimited)", VI_RANGE);
            maxr_set = true; maxr = (int)v; i++;
        } else if (strcmp(a, "--install") == 0) {
            install = true;
        } else if (strcmp(a, "--json") == 0) {
            json = true;
        } else {
            char en[160];
            snprintf(en, sizeof(en), "nexus create: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
    }

    if (!name)
        return usage_err("nexus create: missing <name> (or use --name <n>)", VI_MISSING);
    if (name[0] == '-')
        return usage_err("nexus create: <name> must not start with '-'", VI_NAME);
    if (nx_name_valid(name) != 0) {
        char en[128];
        snprintf(en, sizeof(en), "nexus create: invalid instance name '%s' "
                                 "(allowed: letters, digits, space . _ - ; max 63 chars)", name);
        return usage_err(en, VI_NAME);
    }

    /* Resolve the backend now: the persisted config always carries a
     * concrete value (AUTO is never stored; v2 instances without the
     * field stay on QEMU). An explicit 'nexus backend <x>' wins over
     * the OS default; nexus_backend_default_for_os() is the fallback. */
    if (backend == NEXUS_BACKEND_AUTO) {
        backend = nexus_get_default_backend();
        if (backend != NEXUS_BACKEND_QEMU && backend != NEXUS_BACKEND_HYPERV)
            backend = nexus_backend_default_for_os();
        backend_auto = true;
    }
    if (adb_ip[0] && backend == NEXUS_BACKEND_QEMU) {
        fprintf(stderr, "note: --adb-ip only applies to the Hyper-V backend\n");
        adb_ip[0] = '\0';   /* ignored by the QEMU backend: do not persist */
    }

    memset(&cfg, 0, sizeof(cfg));
    nx_strlcpy(cfg.name, name, sizeof(cfg.name));
    nx_strlcpy(cfg.android_version, android, sizeof(cfg.android_version));
    cfg.cpu_cores = cpu;
    cfg.ram_mb = ram;
    cfg.storage_gb = disk;
    cfg.width = width;
    cfg.height = height;
    cfg.dpi = dpi;
    cfg.profile = profile;
    cfg.backend = backend;
    if (adb_ip[0])
        nx_strlcpy(cfg.adb_ip, adb_ip, sizeof(cfg.adb_ip));
    cfg.headless = headless;
    cfg.enable_adb = adb_on;
    cfg.treo_mode = treo;
    cfg.auto_restart = treo;
    cfg.keep_alive = treo || ka_explicit;
    cfg.low_priority = treo;
    cfg.keep_alive_interval_sec = ka_interval;
    cfg.daily_restart_hour = daily_set ? daily : (treo ? 4 : -1);
    cfg.max_restarts = maxr_set ? maxr : (treo ? 10 : 0);

    id = nexus_create_instance(&cfg);
    if (id < 1) {
        char en[256];
        snprintf(en, sizeof(en),
                 "creating instance '%s' failed (check the name, disk space and the "
                 "limit of %d instances)", name, NEXUS_MAX_INSTANCES);
        return fail_err(en, VI_CREATE);
    }

    if (!json) {
        printf("Created instance %d '%s'\n", id, name);
        printf("  cpu %d, ram %d MB, disk %d GB, res %dx%d, dpi %d, android %s, profile %s\n",
               cfg.cpu_cores, cfg.ram_mb, cfg.storage_gb, cfg.width, cfg.height,
               cfg.dpi, cfg.android_version, profile_name(cfg.profile));
        printf("  backend: %s%s\n", nexus_backend_name(cfg.backend),
               backend_auto ? " (auto)" : "");
        if (cfg.adb_ip[0])
            printf("  adb ip: %s (manual Hyper-V endpoint)\n", cfg.adb_ip);
        if (cfg.treo_mode) {
            printf("  treo: on (auto-restart, keep-alive every %d s, low priority, "
                   "max restarts %d, daily restart %02d:00)\n",
                   cfg.keep_alive_interval_sec, cfg.max_restarts, cfg.daily_restart_hour);
        } else if (cfg.keep_alive) {
            printf("  keep-alive: on (every %d s)\n", cfg.keep_alive_interval_sec);
        }
        if (cfg.headless) printf("  headless: on (no VNC window)\n");
        if (!cfg.enable_adb) printf("  adb: disabled\n");
    }

    if (install) {
        if (nexus_image_install_boot(id) != 0) {
            fflush(stdout);
            fprintf(stderr, "nexus: error: scheduling the installer boot failed for instance %d "
                            "(the instance was created; run 'nexus install-boot %d' again, or start "
                            "it normally once an image is imported)\n", id, id);
            fprintf(stderr, "  > Tiếng Việt: %s\n", VI_IMAGE);
            return CLI_EXIT_ERROR;
        }
        if (!json) printf("  installer ISO will boot on the first start\n");
    }

    if (json) {
        if (nexus_get_instance_info(id, &inf) == 0) {
            json_write_instance(stdout, &inf, "");
            printf("\n");
        } else {
            printf("{\n  \"id\": %d,\n  \"name\": ", id);
            json_str_out(stdout, name);
            printf("\n}\n");
        }
        return CLI_EXIT_OK;
    }
    printf("Start it with: nexus start %d\n", id);
    return CLI_EXIT_OK;
}

static int cmd_list(int nargs, char **args)
{
    bool json = false;
    NexusInstanceInfo list[NEXUS_MAX_INSTANCES];
    int n;

    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--json") == 0) {
            json = true;
        } else {
            char en[160];
            snprintf(en, sizeof(en), "nexus list: unknown option '%s'", args[i]);
            return usage_err(en, VI_USAGE);
        }
    }

    n = nexus_list_instances(list, NEXUS_MAX_INSTANCES);
    if (n < 0)
        return fail_err("listing instances failed (engine error)", VI_ENGINE);

    if (json) {
        if (n == 0) {
            printf("[]\n");
            return CLI_EXIT_OK;
        }
        printf("[\n");
        for (int i = 0; i < n; i++) {
            json_write_instance(stdout, &list[i], "  ");
            fputs(i + 1 < n ? "," : "", stdout);
            fputc('\n', stdout);
        }
        printf("]\n");
        return CLI_EXIT_OK;
    }

    if (n == 0) {
        printf("No instances found.\n");
        printf("Create one with: nexus create <name>\n");
        return CLI_EXIT_OK;
    }

    printf("%-4s %-24s %-9s %-7s %6s %8s %-13s %-8s %s\n",
           "ID", "NAME", "STATE", "BACKEND", "CPU%", "RAM MB", "UPTIME", "RESTARTS", "ADB PORT");
    printf("%-4s %-24s %-9s %-7s %6s %8s %-13s %-8s %s\n",
           "----", "------------------------", "---------",
           "-------", "------", "--------", "-------------", "--------", "--------");
    for (int i = 0; i < n; i++) {
        const NexusInstanceInfo *inf = &list[i];
        char namebuf[28];
        char upbuf[20];
        char portbuf[16];
        clip_str(inf->config.name, namebuf, sizeof(namebuf));
        format_uptime(inf->uptime_seconds, upbuf, sizeof(upbuf));
        if (inf->adb_port > 0)
            snprintf(portbuf, sizeof(portbuf), "%d", inf->adb_port);
        else
            snprintf(portbuf, sizeof(portbuf), "-");
        printf("%-4d %-24s %-9s %-7s %6.1f %8llu %-13s %-8d %s\n",
               inf->id, namebuf, state_name(inf->state),
               backend_short(inf->config.backend), inf->cpu_usage,
               (unsigned long long)inf->ram_usage_mb, upbuf,
               inf->restart_count, portbuf);
    }
    return CLI_EXIT_OK;
}

static int cmd_info(int nargs, char **args)
{
    int id = -1;
    int pos = 0;
    bool json = false;
    long v;
    NexusInstanceInfo inf;

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (strcmp(a, "--json") == 0) { json = true; continue; }
        if (a[0] == '-' && a[1] != '\0') {
            char en[160];
            snprintf(en, sizeof(en), "nexus info: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
        if (pos == 0) {
            if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID)
                return usage_err("nexus info: <id> must be a positive integer", VI_NUMBER);
            id = (int)v; pos++;
        } else {
            return usage_err("nexus info: too many arguments (usage: nexus info <id> [--json])", VI_USAGE);
        }
    }
    if (pos == 0)
        return usage_err("usage: nexus info <id> [--json]", VI_MISSING);

    if (nexus_get_instance_info(id, &inf) != 0) {
        char en[128];
        snprintf(en, sizeof(en), "instance %d not found (run 'nexus list' to see ids)", id);
        return fail_err(en, VI_NOTFOUND);
    }

    if (json) {
        json_write_instance(stdout, &inf, "");
        printf("\n");
        return CLI_EXIT_OK;
    }

    {
        char tbuf[32], dbuf[32];
        printf("Instance %d: '%s'\n", inf.id, inf.config.name);
        printf("  State:          %s", state_name(inf.state));
        if (inf.pid > 0) printf(" (pid %llu)", (unsigned long long)inf.pid);
        printf("\n");
        printf("  Backend:        %s\n", nexus_backend_name(inf.config.backend));
        if (inf.config.backend == NEXUS_BACKEND_HYPERV) {
            if (inf.vm_guid[0])
                printf("  vm guid:        %s\n", inf.vm_guid);
            if (inf.guest_ip[0])
                printf("  guest ip:       %s\n", inf.guest_ip);
            if (inf.config.adb_ip[0])
                printf("  adb ip:         %s (manual endpoint)\n", inf.config.adb_ip);
        }
        printf("  Android:        %s\n", inf.config.android_version);
        printf("  Hardware:       %d CPU, %d MB RAM, %d GB disk\n",
               inf.config.cpu_cores, inf.config.ram_mb, inf.config.storage_gb);
        printf("  Display:        %dx%d @ %d dpi\n",
               inf.config.width, inf.config.height, inf.config.dpi);
        printf("  Profile:        %s\n", profile_name(inf.config.profile));
        printf("  Headless:       %s\n", inf.config.headless ? "yes" : "no");
        printf("  ADB:            %s%s\n", inf.config.enable_adb ? "enabled" : "disabled",
               inf.adb_port > 0 ? ", port active" : "");
        printf("  Ports:          adb %d, vnc %d, qmp %d\n",
               inf.adb_port, inf.vnc_port, inf.qmp_port);
        printf("  Treo mode:      %s (auto-restart %s, keep-alive %s, low priority %s)\n",
               inf.config.treo_mode ? "on" : "off",
               inf.config.auto_restart ? "on" : "off",
               inf.config.keep_alive ? "on" : "off",
               inf.config.low_priority ? "on" : "off");
        if (inf.config.keep_alive) {
            if (inf.last_keep_alive > 0) {
                format_timeval(inf.last_keep_alive, tbuf, sizeof(tbuf));
                printf("  Keep-alive:     every %d s (last %s)\n",
                       inf.config.keep_alive_interval_sec, tbuf);
            } else {
                printf("  Keep-alive:     every %d s (not yet injected)\n",
                       inf.config.keep_alive_interval_sec);
            }
        }
        if (inf.config.daily_restart_hour < 0)
            snprintf(dbuf, sizeof(dbuf), "off");
        else
            snprintf(dbuf, sizeof(dbuf), "at %02d:00", inf.config.daily_restart_hour);
        printf("  Daily restart:  %s\n", dbuf);
        printf("  Max restarts:   %d%s\n", inf.config.max_restarts,
               inf.config.max_restarts == 0 ? " (unlimited)" : "");
        printf("  CPU usage:      %.1f %%\n", inf.cpu_usage);
        printf("  RAM usage:      %llu MB\n", (unsigned long long)inf.ram_usage_mb);
        format_uptime(inf.uptime_seconds, tbuf, sizeof(tbuf));
        printf("  Uptime:         %s\n", tbuf);
        if (inf.started_at > 0) {
            format_timeval(inf.started_at, tbuf, sizeof(tbuf));
            printf("  Started at:     %s\n", tbuf);
        }
        printf("  Restarts:       %d\n", inf.restart_count);
        printf("  Last error:     %s\n", inf.last_error[0] ? inf.last_error : "(none)");
    }
    return CLI_EXIT_OK;
}

/* Shared "<id> [+ one optional flag]" scanner for the simple lifecycle
 * commands. Returns 0 ok (id/flag filled), or 1 with *rc set to exit code. */
static int scan_id_only(const char *cmdusage, const char *flagname,
                        int nargs, char **args, int *out_id, bool *flag,
                        int *rc)
{
    int pos = 0;
    long v;

    *flag = false;
    *out_id = -1;
    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (flagname && strcmp(a, flagname) == 0) { *flag = true; continue; }
        if (a[0] == '-' && a[1] != '\0') {
            char en[200];
            snprintf(en, sizeof(en), "%s: unknown option '%s'%s", cmdusage, a,
                     flagname ? "" : " (this command takes no options)");
            *rc = usage_err(en, VI_USAGE);
            return 1;
        }
        if (pos == 0) {
            if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID) {
                char en[200];
                snprintf(en, sizeof(en), "%s: <id> must be a positive integer", cmdusage);
                *rc = usage_err(en, VI_NUMBER);
                return 1;
            }
            *out_id = (int)v; pos++;
        } else {
            char en[200];
            snprintf(en, sizeof(en), "%s: too many arguments", cmdusage);
            *rc = usage_err(en, VI_USAGE);
            return 1;
        }
    }
    if (pos == 0) {
        *rc = usage_err(cmdusage, VI_MISSING);
        return 1;
    }
    return 0;
}

static int cmd_start(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus start <id>", NULL, nargs, args, &id, &dummy, &rc))
        return rc;

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_start_instance(id) != 0)
        return fail_engine(id, "starting instance failed", VI_START);

    if (nexus_get_instance_info(id, &inf) == 0) {
        printf("Instance %d started (state: %s", id, state_name(inf.state));
        if (inf.adb_port > 0) printf(", adb port %d", inf.adb_port);
        if (inf.vnc_port > 0) printf(", vnc port %d", inf.vnc_port);
        printf(")\n");
    } else {
        printf("Instance %d started\n", id);
    }
    return CLI_EXIT_OK;
}

static int cmd_stop(int nargs, char **args)
{
    int id, rc;
    bool force;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus stop <id> [--force]", "--force", nargs, args, &id, &force, &rc))
        return rc;

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    {
        int r = force ? nexus_force_stop_instance(id) : nexus_stop_instance(id);
        if (r != 0)
            return fail_engine(id, force ? "force stop failed" : "stop failed", VI_STOP);
    }
    printf("Instance %d stopped (%s)\n", id, force ? "forced" : "graceful");
    return CLI_EXIT_OK;
}

static int cmd_restart(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus restart <id>", NULL, nargs, args, &id, &dummy, &rc))
        return rc;

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_restart_instance(id) != 0)
        return fail_engine(id, "restarting instance failed", VI_STOP);

    if (nexus_get_instance_info(id, &inf) == 0)
        printf("Instance %d restarted (state: %s)\n", id, state_name(inf.state));
    else
        printf("Instance %d restarted\n", id);
    return CLI_EXIT_OK;
}

/* v3.2: pause/resume reach the engine APIs that already existed for
 * the GUI (QMP stop/cont on QEMU, Suspend/Resume-VM on Hyper-V). */
static int cmd_pause(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus pause <id>", NULL, nargs, args,
                     &id, &dummy, &rc))
        return rc;
    if (nexus_pause_instance(id) != 0)
        return fail_engine(id, "pausing instance failed (is it running?)",
                           VI_ENGINE);
    if (nexus_get_instance_info(id, &inf) == 0)
        printf("Instance %d paused (state: %s)\n", id, state_name(inf.state));
    else
        printf("Instance %d paused\n", id);
    return CLI_EXIT_OK;
}

static int cmd_resume(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus resume <id>", NULL, nargs, args,
                     &id, &dummy, &rc))
        return rc;
    if (nexus_resume_instance(id) != 0)
        return fail_engine(id, "resuming instance failed (is it paused?)",
                           VI_ENGINE);
    if (nexus_get_instance_info(id, &inf) == 0)
        printf("Instance %d resumed (state: %s)\n", id, state_name(inf.state));
    else
        printf("Instance %d resumed\n", id);
    return CLI_EXIT_OK;
}

static int cmd_delete(int nargs, char **args)
{
    int id = -1;
    bool yes = false;
    long v;
    NexusInstanceInfo inf;

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (strcmp(a, "-y") == 0 || strcmp(a, "--yes") == 0) { yes = true; continue; }
        if (a[0] == '-' && a[1] != '\0') {
            char en[160];
            snprintf(en, sizeof(en), "nexus delete: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
        if (id != -1)
            return usage_err("nexus delete: too many arguments (usage: nexus delete <id> [-y])", VI_USAGE);
        if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID)
            return usage_err("nexus delete: <id> must be a positive integer", VI_NUMBER);
        id = (int)v;
    }
    if (id == -1)
        return usage_err("usage: nexus delete <id> [-y]", VI_MISSING);

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (!yes) {
        if (CLI_ISATTY(stdin)) {
            char line[64];
            printf("Delete instance %d '%s' (state: %s)? This cannot be undone. [y/N] ",
                   id, inf.config.name, state_name(inf.state));
            fflush(stdout);
            if (!fgets(line, sizeof(line), stdin)) {
                printf("\nAborted (no confirmation).\n");
                return CLI_EXIT_OK;
            }
            nx_trim(line);
            if (!ci_eq(line, "y") && !ci_eq(line, "yes")) {
                printf("Aborted (nothing deleted).\n");
                return CLI_EXIT_OK;
            }
        } else {
            /* Non-interactive caller (script / GUI): a prompt would hang. */
            printf("Non-interactive input: auto-confirming delete of instance %d '%s'.\n",
                   id, inf.config.name);
        }
    }

    if (nexus_delete_instance(id) != 0)
        return fail_engine(id, "deleting instance failed", VI_DELETE);

    printf("Deleted instance %d '%s'\n", id, inf.config.name);
    return CLI_EXIT_OK;
}

static int cmd_clone(int nargs, char **args)
{
    int src = -1;
    const char *name = NULL;
    long v;
    NexusInstanceInfo inf;
    int nid;

    if (nargs < 2)
        return usage_err("usage: nexus clone <id> <new_name>", VI_MISSING);

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (a[0] == '-' && a[1] != '\0' && i > 0) {
            char en[160];
            snprintf(en, sizeof(en), "nexus clone: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
        if (i == 0) {
            if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID)
                return usage_err("nexus clone: <id> must be a positive integer", VI_NUMBER);
            src = (int)v;
        } else if (name == NULL) {
            if (a[0] == '-')
                return usage_err("nexus clone: <new_name> must not start with '-'", VI_NAME);
            name = a;
        } else {
            return usage_err("nexus clone: too many arguments (usage: nexus clone <id> <new_name>)", VI_USAGE);
        }
    }
    if (src < 1 || !name)
        return usage_err("usage: nexus clone <id> <new_name>", VI_MISSING);

    if (nx_name_valid(name) != 0) {
        char en[128];
        snprintf(en, sizeof(en), "nexus clone: invalid new name '%s' "
                                 "(allowed: letters, digits, space . _ - ; max 63 chars)", name);
        return usage_err(en, VI_NAME);
    }

    if (require_info(src, &inf) != 0)
        return CLI_EXIT_ERROR;

    nid = nexus_clone_instance(src, name);
    if (nid < 1)
        return fail_engine(src, "cloning instance failed", VI_ENGINE);

    printf("Cloned instance %d '%s' -> new instance %d '%s'\n",
           src, inf.config.name, nid, name);
    printf("Start it with: nexus start %d\n", nid);
    return CLI_EXIT_OK;
}

static int cmd_treo(int nargs, char **args)
{
    int id = -1;
    bool on = false;
    bool have_on = false;
    long v;
    NexusInstanceInfo inf;
    NexusInstanceConfig cfg;

    if (nargs < 2)
        return usage_err("usage: nexus treo <id> on|off", VI_MISSING);

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (a[0] == '-' && a[1] != '\0' && i > 0) {
            char en[160];
            snprintf(en, sizeof(en), "nexus treo: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
        if (i == 0) {
            if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID)
                return usage_err("nexus treo: <id> must be a positive integer", VI_NUMBER);
            id = (int)v;
        } else if (!have_on) {
            if (ci_eq(a, "on"))       { on = true;  have_on = true; }
            else if (ci_eq(a, "off")) { on = false; have_on = true; }
            else return usage_err("nexus treo: expected 'on' or 'off'", VI_USAGE);
        } else {
            return usage_err("nexus treo: too many arguments (usage: nexus treo <id> on|off)", VI_USAGE);
        }
    }
    if (id < 1 || !have_on)
        return usage_err("usage: nexus treo <id> on|off", VI_MISSING);

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    cfg = inf.config;
    cfg.treo_mode = on;
    cfg.auto_restart = on;
    cfg.keep_alive = on;
    cfg.low_priority = on;
    if (on) {
        if (cfg.profile == NEXUS_PROFILE_TREO || cfg.profile == NEXUS_PROFILE_BALANCED)
            cfg.profile = NEXUS_PROFILE_TREO;
        if (cfg.keep_alive_interval_sec < 10) cfg.keep_alive_interval_sec = 60;
        if (cfg.max_restarts == 0) cfg.max_restarts = 10;
        if (cfg.daily_restart_hour == -1) cfg.daily_restart_hour = 4;
    } else {
        if (cfg.profile == NEXUS_PROFILE_TREO)
            cfg.profile = NEXUS_PROFILE_BALANCED;
    }

    if (nexus_set_config(id, &cfg) != 0)
        return fail_engine(id, "applying treo settings failed", VI_ENGINE);

    if (on) {
        char dbuf[32];
        if (cfg.daily_restart_hour < 0)
            snprintf(dbuf, sizeof(dbuf), "off");
        else
            snprintf(dbuf, sizeof(dbuf), "at %02d:00", cfg.daily_restart_hour);
        printf("Treo mode ENABLED on instance %d '%s'\n", id, inf.config.name);
        printf("  auto-restart: on (max %d restarts), keep-alive: every %d s, "
               "low priority: on, daily restart: %s\n",
               cfg.max_restarts, cfg.keep_alive_interval_sec, dbuf);
    } else {
        printf("Treo mode DISABLED on instance %d '%s' (auto-restart off, keep-alive off, "
               "low priority off)\n", id, inf.config.name);
    }
    if (inf.state == NEXUS_STATE_RUNNING || inf.state == NEXUS_STATE_STARTING ||
        inf.state == NEXUS_STATE_RESTARTING)
        printf("Note: the instance is running; low-priority and headless changes apply "
               "on the next start.\n");
    return CLI_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Commands: batch                                                     */
/* ------------------------------------------------------------------ */

static int cmd_batch(int nargs, char **args)
{
    if (nargs < 1)
        return usage_err("usage: nexus batch start [--delay ms] | nexus batch stop [--force]", VI_MISSING);

    if (strcmp(args[0], "start") == 0) {
        long delay = 3000;
        int rc;
        for (int i = 1; i < nargs; i++) {
            if (strcmp(args[i], "--delay") == 0) {
                if (i + 1 >= nargs)
                    return usage_err("nexus batch start: --delay expects a value (milliseconds)", VI_MISSING);
                if (!parse_long_arg(args[++i], &delay) || delay < 0 || delay > 600000)
                    return usage_err("nexus batch start: --delay expects milliseconds (0-600000)", VI_RANGE);
            } else if (strncmp(args[i], "--delay=", 8) == 0) {
                if (!parse_long_arg(args[i] + 8, &delay) || delay < 0 || delay > 600000)
                    return usage_err("nexus batch start: --delay expects milliseconds (0-600000)", VI_RANGE);
            } else {
                char en[160];
                snprintf(en, sizeof(en), "nexus batch start: unknown option '%s'", args[i]);
                return usage_err(en, VI_USAGE);
            }
        }
        rc = nexus_batch_start((int)delay);
        if (rc < 0)
            return fail_err("batch start failed (engine error)", VI_START);
        if (rc == 0)
            printf("Batch start: 0 instances were started (nothing stopped, or no instances exist)\n");
        else
            printf("Batch start: %d instance(s) started (staggered by %ld ms)\n", rc, delay);
        return CLI_EXIT_OK;
    }

    if (strcmp(args[0], "stop") == 0) {
        bool force = false;
        int rc;
        for (int i = 1; i < nargs; i++) {
            if (strcmp(args[i], "--force") == 0) {
                force = true;
            } else {
                char en[160];
                snprintf(en, sizeof(en), "nexus batch stop: unknown option '%s'", args[i]);
                return usage_err(en, VI_USAGE);
            }
        }
        rc = nexus_batch_stop(force ? 1 : 0);
        if (rc < 0)
            return fail_err("batch stop failed (engine error)", VI_STOP);
        printf("Batch stop: %d instance(s) stopped%s\n", rc, force ? " (forced)" : "");
        return CLI_EXIT_OK;
    }

    return usage_err("nexus batch: unknown subcommand (expected start | stop)", VI_UNKNOWN);
}

/* ------------------------------------------------------------------ */
/* Commands: backend (v3 - Hyper-V native + QEMU)                      */
/* ------------------------------------------------------------------ */

static int cmd_backend(int nargs, char **args)
{
    if (nargs > 1)
        return usage_err("usage: nexus backend [auto|qemu|hyperv]", VI_USAGE);

    if (nargs == 0) {
        int cur = nexus_get_default_backend();
        int osdef = nexus_backend_default_for_os();
        /* The engine resolves AUTO to the OS default, so a stored default
         * that EQUALS the OS default is indistinguishable from auto -
         * show the friendlier "auto (...)" form for both cases. */
        if ((cur == NEXUS_BACKEND_QEMU || cur == NEXUS_BACKEND_HYPERV) && cur != osdef)
            printf("default backend: %s\n", nexus_backend_name(cur));
        else
            printf("default backend: auto (new instances on this OS use: %s)\n",
                   nexus_backend_name(osdef));
        return CLI_EXIT_OK;
    }

    {
        int want;
        if (!backend_from_str(args[0], &want))
            return usage_err("nexus backend: expected auto | qemu | hyperv", VI_USAGE);

        if (nexus_set_default_backend(want) != 0)
            return fail_err("setting the default backend failed (engine error)", VI_ENGINE);

        if (want == NEXUS_BACKEND_AUTO)
            printf("Default backend set to: auto (new instances on this OS use: %s)\n",
                   nexus_backend_name(nexus_backend_default_for_os()));
        else
            printf("Default backend set to: %s\n", nexus_backend_name(want));
        printf("Applies to instances created without --backend.\n");
    }
    return CLI_EXIT_OK;
}

static int cmd_hyperv(int nargs, char **args)
{
    char buf[CLI_HYPERV_BUF];

    if (nargs < 1)
        return usage_err("usage: nexus hyperv <status|enable|cleanup>", VI_MISSING);

    if (strcmp(args[0], "status") == 0) {
        if (nargs > 1)
            return usage_err("nexus hyperv status takes no arguments", VI_USAGE);
        buf[0] = '\0';
        /* the return is a bitmask of findings; a non-zero mask is a valid
         * report here - only a failed call is an error */
        if (nexus_hyperv_status(buf, (int)sizeof(buf)) < 0)
            return fail_err("querying the Hyper-V environment failed (engine error)", VI_ENGINE);
        nx_trim(buf);
        if (buf[0])
            printf("%s\n", buf);
        else
            printf("(the engine returned no Hyper-V report)\n");
        return CLI_EXIT_OK;
    }

    if (strcmp(args[0], "enable") == 0) {
        int rc;
        if (nargs > 1)
            return usage_err("nexus hyperv enable takes no arguments", VI_USAGE);
        buf[0] = '\0';
        rc = nexus_hyperv_enable(buf, (int)sizeof(buf));
        nx_trim(buf);
        if (buf[0])
            printf("%s\n", buf);
        if (rc != 0)
            return fail_err("launching the Hyper-V enablement failed (UAC declined?)",
                            VI_ENGINE);
        return CLI_EXIT_OK;
    }

    if (strcmp(args[0], "cleanup") == 0) {
        int removed;
        if (nargs > 1)
            return usage_err("nexus hyperv cleanup takes no arguments", VI_USAGE);
        removed = nexus_hyperv_cleanup();
        if (removed < 0)
            return fail_err("removing orphan Hyper-V VMs failed (engine error)", VI_ENGINE);
        printf("removed %d orphan VM(s)\n", removed);
        return CLI_EXIT_OK;
    }

    return usage_err("nexus hyperv: unknown subcommand (expected status | enable | cleanup)",
                     VI_UNKNOWN);
}

static int cmd_console(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus console <id>", NULL, nargs, args, &id, &dummy, &rc))
        return rc;

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    /* The engine opens vmconnect (Hyper-V) or prints the VNC endpoint
     * (QEMU) itself; there is nothing to add on success. */
    if (nexus_console_open(id) != 0)
        return fail_engine(id, "opening the console failed", VI_ENGINE);

    return CLI_EXIT_OK;
}

static int cmd_iso_eject(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus iso-eject <id>", NULL, nargs, args, &id, &dummy, &rc))
        return rc;

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_iso_eject(id) != 0)
        return fail_engine(id, "ejecting the install ISO failed", VI_IMAGE);

    if (inf.config.backend == NEXUS_BACKEND_HYPERV)
        printf("Install ISO ejected from instance %d '%s'\n", id, inf.config.name);
    else
        printf("Instance %d '%s' uses the %s backend: no install ISO to eject\n",
               id, inf.config.name, nexus_backend_name(inf.config.backend));
    return CLI_EXIT_OK;
}

static int cmd_adb_rescan(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    NexusInstanceInfo inf;

    if (scan_id_only("usage: nexus adb-rescan <id>", NULL, nargs, args, &id, &dummy, &rc))
        return rc;

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_adb_rescan(id) != 0)
        return fail_engine(id, "re-scanning the ADB endpoint failed", VI_ADB);

    /* the engine refreshed guest_ip during the re-scan: show it */
    if (nexus_get_instance_info(id, &inf) == 0 && inf.guest_ip[0])
        printf("ADB re-connected on instance %d (guest ip: %s)\n", id, inf.guest_ip);
    else
        printf("ADB re-scan finished on instance %d\n", id);
    return CLI_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Commands: control & capture                                         */
/* ------------------------------------------------------------------ */

static int cmd_screenshot(int nargs, char **args)
{
    int id = -1;
    bool fast = false;
    const char *out = NULL;
    long v;
    char ts[32], stamp[32], fname[128];
    char dirbuf[NEXUS_MAX_PATH], path[NEXUS_MAX_PATH];
    const char *cwd;
    NexusInstanceInfo inf;

    if (nargs < 1)
        return usage_err("usage: nexus screenshot <id> [--fast] [out]", VI_MISSING);

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "--fast") == 0) {
                fast = true;    /* v3.1: BMP via nexus_screenshot_fast */
                continue;
            }
            char en[160];
            snprintf(en, sizeof(en), "nexus screenshot: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
        if (id == -1) {
            if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID)
                return usage_err("nexus screenshot: <id> must be a positive integer", VI_NUMBER);
            id = (int)v;
        } else if (out == NULL) {
            out = a;
        } else {
            return usage_err("nexus screenshot: too many arguments (usage: nexus screenshot <id> [--fast] [out])", VI_USAGE);
        }
    }
    if (id < 1)
        return usage_err("usage: nexus screenshot <id> [--fast] [out]", VI_MISSING);

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (out == NULL) {
        /* default: <cwd>/nexus_screenshot_<id>_<timestamp>.png, or .bmp
         * with --fast. The timestamp has second resolution, so rapid
         * captures inside the same second would all write the SAME file
         * and silently overwrite each other - bump a _2/_3/... suffix
         * when the name is already taken (only for the generated default
         * name; a user-supplied path is the user's explicit choice). */
        int k = 0, seq = 1;
        const char *ext = fast ? ".bmp" : ".png";
        nx_time_now_str(ts, sizeof(ts));
        for (const char *p = ts; *p && k < 15; p++)
            if (isdigit((unsigned char)*p)) stamp[k++] = *p;
        stamp[k] = '\0';
        cwd = CLI_GETCWD(dirbuf, (int)sizeof(dirbuf));
        do {
            if (seq == 1)
                snprintf(fname, sizeof(fname), "nexus_screenshot_%d_%s%s", id, stamp, ext);
            else
                snprintf(fname, sizeof(fname), "nexus_screenshot_%d_%s_%d%s", id, stamp, seq, ext);
            if (cwd && dirbuf[0])
                nx_path_join(path, sizeof(path), dirbuf, fname);
            else
                nx_strlcpy(path, fname, sizeof(path));
            seq++;
        } while (nx_file_exists(path) && seq < 100);
        out = path;
    }

    printf("Requesting screenshot from instance %d ...\n", id);
    fflush(stdout);

    if (fast) {
        /* v3.1 fast path: raw screencap pulled over ADB and repacked into
         * a BMP on the host - no guest PNG encode, 2-4x faster. */
        if (nexus_screenshot_fast(id, out) != 0)
            return fail_engine(id, "screenshot request failed", VI_SHOT);
    } else {
        if (nexus_screenshot(id, out) != 0)
            return fail_engine(id, "screenshot request failed", VI_SHOT);
    }

    /* The engine returns after issuing the capture; the PNG file is
     * written asynchronously by QEMU (the fast BMP path is usually on
     * disk before the call returns). Poll for the file for up to 5 s. */
    for (int i = 0; i < 50; i++) {
        if (nx_file_exists(out)) {
            printf("Screenshot saved: %s\n", out);
            if (fast)
                printf("  (fast mode: BMP, no PNG encode)\n");
            return CLI_EXIT_OK;
        }
        cli_sleep_ms(100);
    }
    fflush(stdout);
    {
        char en[NEXUS_MAX_PATH + 192];
        snprintf(en, sizeof(en),
                 "screenshot file did not appear within 5 s: %s "
                 "(the engine accepted the request; the guest may be very slow)", out);
        return fail_err(en, VI_SHOT);
    }
}

static int cmd_adb(int nargs, char **args)
{
    long id;
    char cmd[CLI_CMD_MAX];
    static char out[CLI_ADB_OUT_BUF];
    int rc;
    NexusInstanceInfo inf;

    if (nargs < 2)
        return usage_err("usage: nexus adb <id> <args...>  (e.g. nexus adb 1 shell getprop)", VI_MISSING);

    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus adb: <id> must be a positive integer", VI_NUMBER);

    if (join_args(cmd, sizeof(cmd), 1, nargs, args) < 0)
        return usage_err("nexus adb: command too long (max 2047 characters)", VI_USAGE);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    rc = nexus_adb_command((int)id, cmd, out, (int)sizeof(out));
    if (rc != 0) {
        nx_trim(out);
        if (out[0])
            return fail_detail("adb command failed", out, VI_ADB);
        return fail_engine((int)id, "adb command failed", VI_ADB);
    }
    nx_trim(out);
    if (out[0])
        printf("%s\n", out);
    else
        printf("(adb returned no output)\n");
    return CLI_EXIT_OK;
}

static int cmd_install(int nargs, char **args)
{
    long id;
    const char *apk;
    NexusInstanceInfo inf;

    if (nargs != 2)
        return usage_err("usage: nexus install <id> <apk>", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus install: <id> must be a positive integer", VI_NUMBER);
    apk = args[1];

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;
    if (!nx_file_exists(apk)) {
        char en[NEXUS_MAX_PATH + 64];
        snprintf(en, sizeof(en), "APK file not found: %s", apk);
        return fail_err(en, VI_INSTALL);
    }

    if (nexus_install_apk((int)id, apk) != 0)
        return fail_engine((int)id, "APK installation failed", VI_INSTALL);

    printf("Installed APK '%s' on instance %d\n", apk, (int)id);
    return CLI_EXIT_OK;
}

static int cmd_uninstall(int nargs, char **args)
{
    long id;
    const char *pkg;
    NexusInstanceInfo inf;

    if (nargs != 2)
        return usage_err("usage: nexus uninstall <id> <package>", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus uninstall: <id> must be a positive integer", VI_NUMBER);
    pkg = args[1];

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_uninstall_app((int)id, pkg) != 0)
        return fail_engine((int)id, "app uninstall failed", VI_INSTALL);

    printf("Uninstalled package '%s' from instance %d\n", pkg, (int)id);
    return CLI_EXIT_OK;
}

static int cmd_tap(int nargs, char **args)
{
    long id, x, y;
    NexusInstanceInfo inf;

    if (nargs != 3)
        return usage_err("usage: nexus tap <id> <x> <y>", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus tap: <id> must be a positive integer", VI_NUMBER);
    if (!parse_long_arg(args[1], &x) || x < 0 || x > 100000)
        return usage_err("nexus tap: <x> must be a coordinate 0-100000", VI_NUMBER);
    if (!parse_long_arg(args[2], &y) || y < 0 || y > 100000)
        return usage_err("nexus tap: <y> must be a coordinate 0-100000", VI_NUMBER);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_input_tap((int)id, (int)x, (int)y) != 0)
        return fail_engine((int)id, "tap injection failed", VI_INPUT);

    printf("Tap (%ld, %ld) sent to instance %d\n", x, y, (int)id);
    return CLI_EXIT_OK;
}

static int cmd_swipe(int nargs, char **args)
{
    long id, x1, y1, x2, y2, dur = 300;
    NexusInstanceInfo inf;

    if (nargs != 5 && nargs != 6)
        return usage_err("usage: nexus swipe <id> <x1> <y1> <x2> <y2> [dur_ms]", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus swipe: <id> must be a positive integer", VI_NUMBER);
    if (!parse_long_arg(args[1], &x1) || x1 < 0 || x1 > 100000 ||
        !parse_long_arg(args[2], &y1) || y1 < 0 || y1 > 100000 ||
        !parse_long_arg(args[3], &x2) || x2 < 0 || x2 > 100000 ||
        !parse_long_arg(args[4], &y2) || y2 < 0 || y2 > 100000)
        return usage_err("nexus swipe: coordinates must be 0-100000", VI_NUMBER);
    if (nargs == 6 && (!parse_long_arg(args[5], &dur) || dur < 0 || dur > 60000))
        return usage_err("nexus swipe: [dur_ms] must be 0-60000", VI_RANGE);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_input_swipe((int)id, (int)x1, (int)y1, (int)x2, (int)y2, (int)dur) != 0)
        return fail_engine((int)id, "swipe injection failed", VI_INPUT);

    printf("Swipe (%ld,%ld)->(%ld,%ld) %ld ms sent to instance %d\n",
           x1, y1, x2, y2, dur, (int)id);
    return CLI_EXIT_OK;
}

static int cmd_key(int nargs, char **args)
{
    long id, key;
    NexusInstanceInfo inf;

    if (nargs != 2)
        return usage_err("usage: nexus key <id> <keycode>", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus key: <id> must be a positive integer", VI_NUMBER);
    if (!parse_long_arg(args[1], &key) || key < 0 || key > 9999)
        return usage_err("nexus key: <keycode> must be 0-9999 (e.g. 4 = BACK, 3 = HOME)", VI_NUMBER);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_input_key((int)id, (int)key) != 0)
        return fail_engine((int)id, "key injection failed", VI_INPUT);

    printf("Key %ld sent to instance %d\n", key, (int)id);
    return CLI_EXIT_OK;
}

static int cmd_text(int nargs, char **args)
{
    long id;
    char text[CLI_CMD_MAX];
    int tlen;
    NexusInstanceInfo inf;

    if (nargs < 2)
        return usage_err("usage: nexus text <id> <text>  (quote text containing spaces)", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus text: <id> must be a positive integer", VI_NUMBER);

    tlen = join_args(text, sizeof(text), 1, nargs, args);
    if (tlen < 0)
        return usage_err("nexus text: text too long (max 2047 characters)", VI_USAGE);
    if (tlen == 0)
        return usage_err("nexus text: <text> must not be empty", VI_MISSING);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_input_text((int)id, text) != 0)
        return fail_engine((int)id, "text injection failed", VI_INPUT);

    printf("Text sent to instance %d (%d chars)\n", (int)id, tlen);
    return CLI_EXIT_OK;
}

/* v3.1: turbo input (sendevent fast path). 'nexus turbo <id>' shows the
 * current state plus the probed evdev device; 'on|off' toggles it. Off
 * falls back to the classic 'adb shell input' path: slower, but works
 * on every guest. */
static int cmd_turbo(int nargs, char **args)
{
    int id = -1;
    bool on = false;
    bool have_on = false;
    long v;
    NexusInstanceInfo inf;

    if (nargs < 1)
        return usage_err("usage: nexus turbo <id> [on|off]", VI_MISSING);

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (a[0] == '-' && a[1] != '\0' && i > 0) {
            char en[160];
            snprintf(en, sizeof(en), "nexus turbo: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
        if (i == 0) {
            if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID)
                return usage_err("nexus turbo: <id> must be a positive integer", VI_NUMBER);
            id = (int)v;
        } else if (!have_on) {
            if (ci_eq(a, "on"))       { on = true;  have_on = true; }
            else if (ci_eq(a, "off")) { on = false; have_on = true; }
            else return usage_err("nexus turbo: expected 'on' or 'off'", VI_USAGE);
        } else {
            return usage_err("nexus turbo: too many arguments (usage: nexus turbo <id> [on|off])", VI_USAGE);
        }
    }
    if (id < 1)
        return usage_err("usage: nexus turbo <id> [on|off]", VI_MISSING);

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (have_on) {
        if (nexus_set_turbo(id, on ? 1 : 0) != 0)
            return fail_engine(id, "toggling turbo input failed", VI_ENGINE);
        if (on)
            printf("Turbo input ENABLED on instance %d '%s' (sendevent fast path, ~10x faster taps)\n",
                   id, inf.config.name);
        else
            printf("Turbo input DISABLED on instance %d '%s' (falls back to classic 'adb shell "
                   "input'; slower but maximum compatibility)\n", id, inf.config.name);
        return CLI_EXIT_OK;
    }

    /* no on/off argument: show the current status */
    {
        int turbo = nexus_get_turbo(id);
        if (turbo != 0 && turbo != 1)
            turbo = inf.config.input_turbo ? 1 : 0;  /* engine unsure -> persisted config */
        printf("Turbo input: %s (sendevent fast path)\n", turbo ? "ON" : "OFF");
        if (inf.turbo_dev[0])
            printf("Device: %s (max %dx%d, screen %dx%d)\n",
                   inf.turbo_dev, inf.turbo_max_x, inf.turbo_max_y,
                   inf.screen_w, inf.screen_h);
        else
            printf("Device: not probed yet (probes automatically on first input after start)\n");
    }
    return CLI_EXIT_OK;
}

/* v3.2: Game Boost. 'nexus boost <id> [on|off]' - no arg = status. */
static int cmd_boost(int nargs, char **args)
{
    int id = -1;
    bool on = false;
    bool have_on = false;
    long v;
    NexusInstanceInfo inf;

    if (nargs < 1)
        return usage_err("usage: nexus boost <id> [on|off]", VI_MISSING);

    for (int i = 0; i < nargs; i++) {
        const char *a = args[i];
        if (a[0] == '-' && a[1] != '\0' && i > 0) {
            char en[160];
            snprintf(en, sizeof(en), "nexus boost: unknown option '%s'", a);
            return usage_err(en, VI_USAGE);
        }
        if (i == 0) {
            if (!parse_long_arg(a, &v) || v < 1 || v > CLI_MAX_ID)
                return usage_err("nexus boost: <id> must be a positive integer", VI_NUMBER);
            id = (int)v;
        } else if (!have_on) {
            if (ci_eq(a, "on"))       { on = true;  have_on = true; }
            else if (ci_eq(a, "off")) { on = false; have_on = true; }
            else return usage_err("nexus boost: expected 'on' or 'off'", VI_USAGE);
        } else {
            return usage_err("nexus boost: too many arguments (usage: nexus boost <id> [on|off])", VI_USAGE);
        }
    }
    if (id < 1)
        return usage_err("usage: nexus boost <id> [on|off]", VI_MISSING);

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (have_on) {
        if (nexus_set_boost(id, on ? 1 : 0) != 0)
            return fail_engine(id, "toggling game boost failed", VI_ENGINE);
        if (on) {
            printf("Game Boost ON for instance %d '%s'\n", id, inf.config.name);
            printf("  host : VM process priority raised (HIGH on Windows, nice -5 on Linux)\n");
            printf("  guest: animations off, Doze off, sustained performance mode, screen stays awake\n");
            printf("  note : guest tweaks need Android + ADB up; non-Android guests keep the host boost\n");
        } else {
            printf("Game Boost OFF for instance %d '%s' (priority and guest settings restored)\n",
                   id, inf.config.name);
        }
        return CLI_EXIT_OK;
    }

    {
        int boost = nexus_get_boost(id);
        if (boost != 0 && boost != 1)
            boost = inf.config.game_boost ? 1 : 0;
        printf("Game Boost: %s\n", boost ? "ON" : "OFF");
        if (boost)
            printf("Applied on every start (host priority high + guest tweaks)\n");
        else
            printf("Enable with: nexus boost %d on\n", id);
    }
    return CLI_EXIT_OK;
}

/* v3.2: perf snapshot. */
static int cmd_perf(int nargs, char **args)
{
    int id, rc;
    bool dummy;
    char report[2048];

    if (scan_id_only("usage: nexus perf <id>", NULL, nargs, args, &id, &dummy, &rc))
        return rc;

    if (nexus_perf_report(id, report, (int)sizeof(report)) != 0)
        return fail_engine(id, "perf report failed (is the instance known?)",
                           VI_ENGINE);
    printf("%s", report);
    return CLI_EXIT_OK;
}

/* v3.2: snapshots. 'nexus snapshot <save|load|list|delete> <id> [tag]' */
static int cmd_snapshot(int nargs, char **args)
{
    NexusInstanceInfo inf;
    long v;
    int id = -1;
    const char *sub = NULL, *tag = NULL;

    if (nargs < 2)
        return usage_err("usage: nexus snapshot <save|load|list|delete> <id> [tag]",
                         VI_MISSING);

    sub = args[0];
    if (!ci_eq(sub, "save") && !ci_eq(sub, "load") &&
        !ci_eq(sub, "list") && !ci_eq(sub, "delete") &&
        !ci_eq(sub, "del")  && !ci_eq(sub, "rm"))
        return usage_err("nexus snapshot: expected save | load | list | delete",
                         VI_USAGE);

    if (!parse_long_arg(args[1], &v) || v < 1 || v > CLI_MAX_ID)
        return usage_err("nexus snapshot: <id> must be a positive integer",
                         VI_NUMBER);
    id = (int)v;

    if (ci_eq(sub, "list")) {
        if (nargs > 2)
            return usage_err("nexus snapshot list takes no tag argument", VI_USAGE);
    } else {
        if (nargs < 3)
            return usage_err("usage: nexus snapshot <save|load|delete> <id> <tag>",
                             VI_MISSING);
        if (nargs > 3)
            return usage_err("nexus snapshot: too many arguments", VI_USAGE);
        tag = args[2];
    }

    if (require_info(id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (ci_eq(sub, "list")) {
        char out[4096];
        int count = nexus_snapshot_list(id, out, (int)sizeof(out));
        if (count < 0)
            return fail_engine(id, "listing snapshots failed (is the VM running?)",
                               VI_ENGINE);
        if (count == 0 || !out[0]) {
            printf("No snapshots on instance %d '%s' yet\n", id, inf.config.name);
            printf("Create one: nexus snapshot save %d <tag>\n", id);
            return CLI_EXIT_OK;
        }
        printf("Snapshots on instance %d '%s' (%d):\n", id, inf.config.name, count);
        printf("%s\n", out);
        return CLI_EXIT_OK;
    }

    if (ci_eq(sub, "save")) {
        if (nexus_snapshot_save(id, tag) != 0)
            return fail_engine(id, "saving snapshot failed (VM running? tag [A-Za-z0-9._-] max 32?)",
                               VI_ENGINE);
        printf("Snapshot '%s' saved on instance %d '%s'\n", tag, id, inf.config.name);
        return CLI_EXIT_OK;
    }
    if (ci_eq(sub, "load")) {
        if (nexus_snapshot_load(id, tag) != 0)
            return fail_engine(id, "restoring snapshot failed (snapshot exists?)",
                               VI_ENGINE);
        printf("Snapshot '%s' restored on instance %d '%s'\n", tag, id, inf.config.name);
        return CLI_EXIT_OK;
    }
    /* delete */
    if (nexus_snapshot_delete(id, tag) != 0)
        return fail_engine(id, "deleting snapshot failed", VI_ENGINE);
    printf("Snapshot '%s' deleted on instance %d '%s'\n", tag, id, inf.config.name);
    return CLI_EXIT_OK;
}

static int cmd_location(int nargs, char **args)
{
    long id;
    double lat, lng;
    NexusInstanceInfo inf;

    if (nargs != 3)
        return usage_err("usage: nexus location <id> <lat> <lng>", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus location: <id> must be a positive integer", VI_NUMBER);
    if (!parse_double_arg(args[1], &lat) || lat < -90.0 || lat > 90.0)
        return usage_err("nexus location: <lat> must be a number -90..90", VI_NUMBER);
    if (!parse_double_arg(args[2], &lng) || lng < -180.0 || lng > 180.0)
        return usage_err("nexus location: <lng> must be a number -180..180", VI_NUMBER);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_set_location((int)id, lat, lng) != 0)
        return fail_engine((int)id, "setting the location failed", VI_LOCATION);

    printf("Location set on instance %d: lat %.6f, lng %.6f\n", (int)id, lat, lng);
    return CLI_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Commands: macros                                                    */
/* ------------------------------------------------------------------ */

static int cmd_macro(int nargs, char **args)
{
    if (nargs < 1)
        return usage_err("usage: nexus macro record <id> [name] | nexus macro stop <id> <name> | "
                         "nexus macro play <id> <name> [N]", VI_MISSING);

    if (strcmp(args[0], "record") == 0) {
        long id;
        char defname[32];
        const char *name;
        NexusInstanceInfo inf;

        if (nargs < 2 || nargs > 3)
            return usage_err("usage: nexus macro record <id> [name]", VI_MISSING);
        if (!parse_long_arg(args[1], &id) || id < 1 || id > CLI_MAX_ID)
            return usage_err("nexus macro record: <id> must be a positive integer", VI_NUMBER);
        if (nargs == 3) {
            name = args[2];
            if (name[0] == '-')
                return usage_err("nexus macro record: <name> must not start with '-'", VI_NAME);
            if (nx_name_valid(name) != 0)
                return usage_err("nexus macro record: invalid macro name "
                                 "(letters, digits, space . _ - ; max 63 chars)", VI_NAME);
        } else {
            snprintf(defname, sizeof(defname), "macro_%d", (int)id);
            name = defname;
        }

        if (require_info((int)id, &inf) != 0)
            return CLI_EXIT_ERROR;

        if (nexus_macro_record_start((int)id) != 0)
            return fail_engine((int)id, "starting macro recording failed", VI_MACRO);

        /* remember which instance is recording (for 'macro stop <name>') */
        if (recording_note_add((int)id) != 0) {
            /* stay consistent: cancel the recording we cannot track */
            (void)nexus_macro_record_stop((int)id, name);
            return fail_err("could not save the recording note (data dir not writable?)", VI_INIT);
        }

        printf("Recording input on instance %d as macro '%s'\n", (int)id, name);
        printf("While recording, nexus input commands (tap, swipe, key, text) on "
               "instance %d are captured.\n", (int)id);
        printf("Stop and save with: nexus macro stop %d %s\n", (int)id, name);
        return CLI_EXIT_OK;
    }

    if (strcmp(args[0], "stop") == 0) {
        long id = -1;
        const char *name;
        int rid = 0;
        NexusInstanceInfo inf;

        if (nargs == 3) {
            /* nexus macro stop <id> <name>  (GUI / README form) */
            if (!parse_long_arg(args[1], &id) || id < 1 || id > CLI_MAX_ID)
                return usage_err("nexus macro stop: <id> must be a positive integer", VI_NUMBER);
            name = args[2];
        } else if (nargs == 2) {
            /* nexus macro stop <name>  (find the recording instance) */
            name = args[1];
            if (!recording_note_last(&rid))
                return fail_err("no active CLI recording found "
                                "(start one with: nexus macro record <id> [name])", VI_MACRO);
            id = rid;
        } else {
            return usage_err("usage: nexus macro stop <id> <name>  (or: nexus macro stop <name>)",
                             VI_MISSING);
        }
        if (name[0] == '-')
            return usage_err("nexus macro stop: <name> must not start with '-'", VI_NAME);
        if (nx_name_valid(name) != 0)
            return usage_err("nexus macro stop: invalid macro name "
                             "(letters, digits, space . _ - ; max 63 chars)", VI_NAME);

        if (require_info((int)id, &inf) != 0)
            return CLI_EXIT_ERROR;

        if (nexus_macro_record_stop((int)id, name) != 0)
            return fail_engine((int)id, "stopping/saving the macro failed", VI_MACRO);

        recording_note_remove((int)id);
        printf("Macro '%s' saved (instance %d)\n", name, (int)id);
        printf("Play it with: nexus macro play %d %s\n", (int)id, name);
        return CLI_EXIT_OK;
    }

    if (strcmp(args[0], "play") == 0) {
        long id, v, repeat = 1;
        const char *name;
        NexusInstanceInfo inf;

        if (nargs < 3)
            return usage_err("usage: nexus macro play <id> <name> [N | --repeat N]", VI_MISSING);
        if (!parse_long_arg(args[1], &id) || id < 1 || id > CLI_MAX_ID)
            return usage_err("nexus macro play: <id> must be a positive integer", VI_NUMBER);
        name = args[2];

        for (int i = 3; i < nargs; i++) {
            if (strcmp(args[i], "--repeat") == 0 && i + 1 < nargs) {
                if (!parse_long_arg(args[++i], &repeat) || repeat < 1 || repeat > 1000)
                    return usage_err("nexus macro play: --repeat expects 1-1000", VI_RANGE);
            } else if (strncmp(args[i], "--repeat=", 9) == 0) {
                if (!parse_long_arg(args[i] + 9, &repeat) || repeat < 1 || repeat > 1000)
                    return usage_err("nexus macro play: --repeat expects 1-1000", VI_RANGE);
            } else if (args[i][0] != '-') {
                if (!parse_long_arg(args[i], &v) || v < 1 || v > 1000)
                    return usage_err("nexus macro play: repeat count must be 1-1000", VI_RANGE);
                repeat = v;
            } else {
                char en[160];
                snprintf(en, sizeof(en), "nexus macro play: unknown option '%s'", args[i]);
                return usage_err(en, VI_USAGE);
            }
        }

        if (require_info((int)id, &inf) != 0)
            return CLI_EXIT_ERROR;

        if (nexus_macro_play((int)id, name, (int)repeat) != 0)
            return fail_engine((int)id, "playing the macro failed", VI_MACRO);

        printf("Played macro '%s' on instance %d (repeat %ld)\n", name, (int)id, repeat);
        return CLI_EXIT_OK;
    }

    return usage_err("nexus macro: unknown subcommand (expected record | stop | play)", VI_UNKNOWN);
}

/* ------------------------------------------------------------------ */
/* Commands: images                                                    */
/* ------------------------------------------------------------------ */

static int cmd_install_boot(int nargs, char **args)
{
    long id;
    NexusInstanceInfo inf;

    if (nargs != 1)
        return usage_err("usage: nexus install-boot <id>  (same as: nexus image install-boot <id>)",
                         VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus install-boot: <id> must be a positive integer", VI_NUMBER);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_image_install_boot((int)id) != 0)
        return fail_engine((int)id, "scheduling the installer boot failed", VI_IMAGE);

    printf("Instance %d will boot the installer ISO on the next start "
           "(run: nexus start %d)\n", (int)id, (int)id);
    return CLI_EXIT_OK;
}

static int cmd_image(int nargs, char **args)
{
    if (nargs < 1)
        return usage_err("usage: nexus image list [--json] | nexus image import <iso_path> | "
                         "nexus image install-boot <id>", VI_MISSING);

    if (strcmp(args[0], "list") == 0) {
        bool json = false;
        NexusImageInfo imgs[CLI_IMG_MAX];
        int n;

        for (int i = 1; i < nargs; i++) {
            if (strcmp(args[i], "--json") == 0) {
                json = true;
            } else {
                char en[160];
                snprintf(en, sizeof(en), "nexus image list: unknown option '%s'", args[i]);
                return usage_err(en, VI_USAGE);
            }
        }

        n = nexus_image_list(imgs, CLI_IMG_MAX);
        if (n < 0)
            return fail_err("listing images failed (engine error)", VI_IMAGE);

        if (json) {
            if (n == 0) {
                printf("[]\n");
                return CLI_EXIT_OK;
            }
            printf("[\n");
            for (int i = 0; i < n; i++) {
                printf("  {\n");
                printf("    \"path\": ");       json_str_out(stdout, imgs[i].path);  printf(",\n");
                printf("    \"name\": ");       json_str_out(stdout, imgs[i].name);  printf(",\n");
                printf("    \"size_bytes\": %llu\n", (unsigned long long)imgs[i].size_bytes);
                printf("  }%s\n", i + 1 < n ? "," : "");
            }
            printf("]\n");
            return CLI_EXIT_OK;
        }

        if (n == 0) {
            char imgdir[NEXUS_MAX_PATH];
            nx_path_join(imgdir, sizeof(imgdir), nx_util_data_dir_raw(), "images");
            printf("No ISO images imported yet.\n");
            printf("Images directory: %s\n", imgdir);
            printf("Import one with: nexus image import <iso_path>\n");
            printf("Hint: the recommended ISO is android-x86_64-9.0-r2.iso from https://www.android-x86.org\n");
            return CLI_EXIT_OK;
        }

        printf("%-30s %-12s %s\n", "NAME", "SIZE", "PATH");
        printf("%-30s %-12s %s\n", "------------------------------", "------------", "----");
        for (int i = 0; i < n; i++) {
            char nb[34], sb[32];
            clip_str(imgs[i].name, nb, sizeof(nb));
            format_bytes(imgs[i].size_bytes, sb, sizeof(sb));
            printf("%-30s %-12s %s\n", nb, sb, imgs[i].path);
        }
        return CLI_EXIT_OK;
    }

    if (strcmp(args[0], "import") == 0) {
        const char *iso;
        char imgdir[NEXUS_MAX_PATH];

        if (nargs != 2)
            return usage_err("usage: nexus image import <iso_path>", VI_MISSING);
        iso = args[1];

        if (!nx_file_exists(iso)) {
            char en[NEXUS_MAX_PATH + 64];
            snprintf(en, sizeof(en), "ISO file not found: %s", iso);
            return fail_err(en, VI_IMAGE);
        }

        /* The engine copies the file into its images dir itself; we pass
         * the original path as instructed by the public API contract. */
        if (nexus_image_set_default(iso) != 0)
            return fail_err("importing the image failed (engine rejected the file; is it a valid ISO?)",
                            VI_IMAGE);

        printf("Imported image and set it as the default boot/install source:\n  %s\n", iso);
        nx_path_join(imgdir, sizeof(imgdir), nx_util_data_dir_raw(), "images");
        printf("The engine keeps its images under: %s\n", imgdir);
        printf("Hint: the recommended ISO is android-x86_64-9.0-r2.iso from https://www.android-x86.org\n");
        return CLI_EXIT_OK;
    }

    if (strcmp(args[0], "install-boot") == 0)
        return cmd_install_boot(nargs - 1, args + 1);

    return usage_err("nexus image: unknown subcommand (expected list | import | install-boot)", VI_UNKNOWN);
}

/* ------------------------------------------------------------------ */
/* Commands: diagnostics                                               */
/* ------------------------------------------------------------------ */

static int cmd_events(int nargs, char **args)
{
    long id, tail = 20;
    static char buf[CLI_EVENTS_BUF];
    NexusInstanceInfo inf;

    if (nargs < 1)
        return usage_err("usage: nexus events <id> [N]  (or: nexus events <id> --tail N)", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus events: <id> must be a positive integer", VI_NUMBER);

    for (int i = 1; i < nargs; i++) {
        if (strcmp(args[i], "--tail") == 0 && i + 1 < nargs) {
            if (!parse_long_arg(args[++i], &tail) || tail < 1 || tail > 1000)
                return usage_err("nexus events: --tail expects 1-1000", VI_RANGE);
        } else if (strncmp(args[i], "--tail=", 7) == 0) {
            if (!parse_long_arg(args[i] + 7, &tail) || tail < 1 || tail > 1000)
                return usage_err("nexus events: --tail expects 1-1000", VI_RANGE);
        } else if (args[i][0] != '-') {
            if (!parse_long_arg(args[i], &tail) || tail < 1 || tail > 1000)
                return usage_err("nexus events: [N] must be 1-1000", VI_NUMBER);
        } else {
            char en[160];
            snprintf(en, sizeof(en), "nexus events: unknown option '%s'", args[i]);
            return usage_err(en, VI_USAGE);
        }
    }

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_read_events((int)id, buf, (int)sizeof(buf), (int)tail) != 0)
        return fail_engine((int)id, "reading the event log failed", VI_EVENTS);

    nx_trim(buf);
    printf("Last %ld event lines for instance %d:\n", tail, (int)id);
    if (buf[0])
        printf("%s\n", buf);
    else
        printf("  (no events recorded yet)\n");
    return CLI_EXIT_OK;
}

static int cmd_watch(int nargs, char **args)
{
    (void)nargs; (void)args;
    printf("Nexus watch mode (treo daemon) - engine v%s\n",
           nexus_get_version());
    printf("Supervising instances: crash auto-restart, keep-alive, daily "
           "restart.\nPress Ctrl+C to stop watching (instances keep "
           "running).\n\n");
    fflush(stdout);

    /* Infinite supervision loop. Default SIGINT simply terminates the
     * process, so the nexus_shutdown() call in cli_main() is never
     * reached from here - and that is intentional and safe: QEMU
     * children are detached at start (nx_proc_close defused the job
     * kill-on-close limit), so they survive the manager's death and are
     * re-adopted on the next run; the watchdog thread dies with the
     * process. No state is lost that nexus_init() does not rebuild. */
    for (;;) {
#ifdef _WIN32
        Sleep(2000);
#else
        sleep(2);
#endif
    }
    /* unreachable */
    return CLI_EXIT_OK;
}

static int cmd_keepalive(int nargs, char **args)
{
    long id;
    NexusInstanceInfo inf;

    if (nargs != 1)
        return usage_err("usage: nexus keepalive <id>", VI_MISSING);
    if (!parse_long_arg(args[0], &id) || id < 1 || id > CLI_MAX_ID)
        return usage_err("nexus keepalive: <id> must be a positive integer", VI_NUMBER);

    if (require_info((int)id, &inf) != 0)
        return CLI_EXIT_ERROR;

    if (nexus_keep_alive_now((int)id) != 0)
        return fail_engine((int)id, "keep-alive injection failed", VI_INPUT);

    printf("Keep-alive input injected on instance %d (manual anti-idle test)\n", (int)id);
    return CLI_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* cli_main - subcommand dispatch                                      */
/*                                                                     */
/*     extern int cli_main(int argc, char **argv);                     */
/*                                                                     */
/* (main.c / gui_win.c declare it like this when they route console    */
/* input here; the definition below is the single source of truth.)    */
/* ------------------------------------------------------------------ */

int cli_main(int argc, char **argv)
{
    const char *cmd;
    int n;
    char **a;
    int rc;

    if (!argv || argc < 2 || !argv[1] || !argv[1][0]) {
        print_banner();
        print_usage_summary();
        fflush(stdout);
        fprintf(stderr, "nexus: no command given (exit code 2)\n");
        fprintf(stderr, "  > Tiếng Việt: %s\n", VI_NOARGS);
        return CLI_EXIT_USAGE;
    }

    cmd = argv[1];
    n = argc - 2;
    a = argv + 2;

    /* help / version do not need the engine */
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        if (n > 0) {
            fflush(stdout);
            fprintf(stderr, "nexus: Run 'nexus help <command>' is NOT supported; see examples.\n");
            fprintf(stderr, "  > Tiếng Việt: 'nexus help' chỉ dùng khi không có tham số; "
                            "xem ví dụ ở cuối 'nexus help'.\n");
            fprintf(stderr, "Run 'nexus help' (no arguments) for the full help text.\n");
            return CLI_EXIT_USAGE;
        }
        print_banner();
        printf("\n");
        print_usage_full();
        return CLI_EXIT_OK;
    }
    if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0) {
        if (n > 0)
            return usage_err("nexus version takes no arguments", VI_USAGE);
        printf("nexus %s\n", nexus_get_version());
        return CLI_EXIT_OK;
    }

    if (nexus_init() != 0)
        return fail_err("failed to initialize the Nexus engine (nexus_init)", VI_INIT);

    if      (strcmp(cmd, "doctor") == 0)        rc = cmd_doctor(n, a);
    else if (strcmp(cmd, "create") == 0)        rc = cmd_create(n, a);
    else if (strcmp(cmd, "list") == 0)          rc = cmd_list(n, a);
    else if (strcmp(cmd, "info") == 0)          rc = cmd_info(n, a);
    else if (strcmp(cmd, "start") == 0)         rc = cmd_start(n, a);
    else if (strcmp(cmd, "stop") == 0)          rc = cmd_stop(n, a);
    else if (strcmp(cmd, "restart") == 0)       rc = cmd_restart(n, a);
    else if (strcmp(cmd, "pause") == 0)         rc = cmd_pause(n, a);
    else if (strcmp(cmd, "resume") == 0)        rc = cmd_resume(n, a);
    else if (strcmp(cmd, "delete") == 0)        rc = cmd_delete(n, a);
    else if (strcmp(cmd, "clone") == 0)         rc = cmd_clone(n, a);
    else if (strcmp(cmd, "treo") == 0)          rc = cmd_treo(n, a);
    else if (strcmp(cmd, "batch") == 0)         rc = cmd_batch(n, a);
    else if (strcmp(cmd, "screenshot") == 0)    rc = cmd_screenshot(n, a);
    else if (strcmp(cmd, "adb") == 0)           rc = cmd_adb(n, a);
    else if (strcmp(cmd, "install") == 0)       rc = cmd_install(n, a);
    else if (strcmp(cmd, "uninstall") == 0)     rc = cmd_uninstall(n, a);
    else if (strcmp(cmd, "tap") == 0)           rc = cmd_tap(n, a);
    else if (strcmp(cmd, "swipe") == 0)         rc = cmd_swipe(n, a);
    else if (strcmp(cmd, "key") == 0)           rc = cmd_key(n, a);
    else if (strcmp(cmd, "text") == 0)          rc = cmd_text(n, a);
    else if (strcmp(cmd, "turbo") == 0)         rc = cmd_turbo(n, a);
    else if (strcmp(cmd, "boost") == 0)         rc = cmd_boost(n, a);
    else if (strcmp(cmd, "perf") == 0)          rc = cmd_perf(n, a);
    else if (strcmp(cmd, "snapshot") == 0)      rc = cmd_snapshot(n, a);
    else if (strcmp(cmd, "location") == 0)      rc = cmd_location(n, a);
    else if (strcmp(cmd, "macro") == 0)         rc = cmd_macro(n, a);
    else if (strcmp(cmd, "image") == 0)         rc = cmd_image(n, a);
    else if (strcmp(cmd, "install-boot") == 0)  rc = cmd_install_boot(n, a);
    else if (strcmp(cmd, "backend") == 0)       rc = cmd_backend(n, a);
    else if (strcmp(cmd, "hyperv") == 0)        rc = cmd_hyperv(n, a);
    else if (strcmp(cmd, "console") == 0)       rc = cmd_console(n, a);
    else if (strcmp(cmd, "iso-eject") == 0)     rc = cmd_iso_eject(n, a);
    else if (strcmp(cmd, "adb-rescan") == 0)    rc = cmd_adb_rescan(n, a);
    else if (strcmp(cmd, "events") == 0)        rc = cmd_events(n, a);
    else if (strcmp(cmd, "keepalive") == 0)     rc = cmd_keepalive(n, a);
    else if (strcmp(cmd, "watch") == 0)         rc = cmd_watch(n, a);
    else {
        fflush(stdout);
        fprintf(stderr, "nexus: unknown command '%s'\n", cmd);
        fprintf(stderr, "  > Tiếng Việt: %s\n", VI_UNKNOWN);
        fprintf(stderr, "Run 'nexus help' for the full command list.\n");
        rc = CLI_EXIT_USAGE;
    }

    nexus_shutdown();
    return rc;
}

/* ------------------------------------------------------------------ */
/* main() for the standalone console binary.                           */
/* In the combined GUI/console build (-DNEXUS_CONSOLE_GUI, see         */
/* CMakeLists.txt) main.c provides main() and routes console          */
/* invocations to cli_main(), so ours is compiled out.                */
/* ------------------------------------------------------------------ */

#ifndef NEXUS_CONSOLE_GUI
int main(int argc, char **argv)
{
    return cli_main(argc, argv);
}
#endif /* !NEXUS_CONSOLE_GUI */
