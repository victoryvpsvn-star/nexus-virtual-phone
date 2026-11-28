/*
 * Nexus Android Emulator - Platform utilities
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <libgen.h>
#endif

/* ------------------------------------------------------------------ */
/* Data dir                                                            */
/* ------------------------------------------------------------------ */

static char g_data_dir[NEXUS_MAX_PATH] = {0};

int nx_util_init_data_dir(void)
{
    if (g_data_dir[0])
        return 0;

#ifdef _WIN32
    if (GetEnvironmentVariableA("NEXUS_PORTABLE", g_data_dir, 2) > 0) {
        /* Portable mode: data next to current executable */
        wchar_t wexe[NEXUS_MAX_PATH];
        DWORD n = GetModuleFileNameW(NULL, wexe, NEXUS_MAX_PATH);
        if (n == 0 || n >= NEXUS_MAX_PATH) return -1;
        char exe[NEXUS_MAX_PATH];
        if (WideCharToMultiByte(CP_UTF8, 0, wexe, -1, exe, NEXUS_MAX_PATH,
                                NULL, NULL) == 0) return -1;
        char *slash = strrchr(exe, '\\');
        if (!slash) slash = strrchr(exe, '/');
        if (slash) *slash = '\0';
        nx_strlcpy(g_data_dir, exe, sizeof(g_data_dir));
    } else {
        char local[NEXUS_MAX_PATH];
        if (GetEnvironmentVariableA("LOCALAPPDATA", local, sizeof(local)) == 0) {
            /* Fallback: user profile */
            if (GetEnvironmentVariableA("USERPROFILE", local, sizeof(local)) == 0)
                return -1;
            nx_strlcat(local, "\\AppData\\Local", sizeof(local));
        }
        nx_snfmt(g_data_dir, sizeof(g_data_dir), "%s\\NexusAndroidEmulator",
                 local);
    }
#else
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/tmp";
    snprintf(g_data_dir, sizeof(g_data_dir), "%s/.nexus-android", home);
#endif

    if (nx_mkdir_p(g_data_dir) != 0)
        return -1;

    /* Standard subdirs */
    char sub[NEXUS_MAX_PATH];
    nx_path_join(sub, sizeof(sub), g_data_dir, "instances");
    if (nx_mkdir_p(sub) != 0) return -1;
    nx_path_join(sub, sizeof(sub), g_data_dir, "images");
    if (nx_mkdir_p(sub) != 0) return -1;
    nx_path_join(sub, sizeof(sub), g_data_dir, "macros");
    if (nx_mkdir_p(sub) != 0) return -1;
    nx_path_join(sub, sizeof(sub), g_data_dir, "logs");
    if (nx_mkdir_p(sub) != 0) return -1;

    return 0;
}

const char *nx_util_data_dir_raw(void) { return g_data_dir; }

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

char *nx_path_join(char *dst, size_t len, const char *a, const char *b)
{
    if (!dst || len == 0) return dst;
    if (!a) a = "";
    if (!b) b = "";
    size_t alen = strlen(a);
    char sep = '/';
#ifdef _WIN32
    sep = '\\';
#endif
    /* b absolute -> just copy b */
#ifdef _WIN32
    if ((b[0] >= 'A' && b[0] <= 'Z' && b[1] == ':') || b[0] == '\\' || b[0] == '/') {
        nx_strlcpy(dst, b, len);
        return dst;
    }
#else
    if (b[0] == '/') {
        nx_strlcpy(dst, b, len);
        return dst;
    }
#endif
    if (alen >= len) { nx_strlcpy(dst, a, len); return dst; }
    if (dst != a)
        memmove(dst, a, alen); /* overlap-safe when dst == a */
    dst[alen] = '\0';
    if (alen > 0 && dst[alen - 1] != sep && b[0] != sep) {
        if (alen + 1 < len) {
            dst[alen] = sep;
            dst[alen + 1] = '\0';
            alen++;
        }
    } else if (alen > 0 && dst[alen - 1] == sep && b[0] == sep) {
        b++; /* avoid double separator */
    }
    nx_strlcat(dst, b, len);
    return dst;
}

char *nx_path_join3(char *dst, size_t len, const char *a, const char *b, const char *c)
{
    char tmp[NEXUS_MAX_PATH];
    nx_path_join(tmp, sizeof(tmp), a, b);
    return nx_path_join(dst, len, tmp, c);
}

int nx_mkdir_p(const char *path)
{
    if (!path || !path[0]) return -1;
    char buf[NEXUS_MAX_PATH];
    nx_strlcpy(buf, path, sizeof(buf));
    size_t n = strlen(buf);
    while (n > 1 && (buf[n - 1] == '/' || buf[n - 1] == '\\')) buf[--n] = '\0';

#ifdef _WIN32
    wchar_t w[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(buf, w, NEXUS_MAX_PATH) < 0) return -1;
    DWORD attr = GetFileAttributesW(w);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
        return 0;
#else
    struct stat st;
    if (stat(buf, &st) == 0)
        return S_ISDIR(st.st_mode) ? 0 : -1;
#endif

    /* Create parents */
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char save = *p;
            *p = '\0';
            if (buf[0]) {
#ifdef _WIN32
                nx_utf8_to_utf16(buf, w, NEXUS_MAX_PATH);
                CreateDirectoryW(w, NULL);
#else
                mkdir(buf, 0755);
#endif
            }
            *p = save;
        }
    }
#ifdef _WIN32
    if (nx_utf8_to_utf16(buf, w, NEXUS_MAX_PATH) < 0) return -1;
    if (!CreateDirectoryW(w, NULL)) {
        if (GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES)
            return -1;
    }
#else
    if (mkdir(buf, 0755) != 0 && errno != EEXIST)
        return -1;
#endif
    return 0;
}

int nx_utf8_to_utf16(const char *in, wchar_t *out, int out_max)
{
    if (!in || !out || out_max <= 0) return -1;
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, in, -1, out, out_max);
    return n > 0 ? n : -1;
#else
    /* POSIX: wchar_t is 4 bytes; do a minimal UTF-8 -> UTF-32 conversion */
    size_t i = 0, o = 0;
    unsigned char c;
    while ((c = (unsigned char)in[i]) != 0 && (int)(o + 1) < out_max) {
        uint32_t cp = 0;
        int extra = 0;
        if (c < 0x80) cp = c;
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else cp = 0xFFFD; /* invalid byte -> replacement */
        for (int k = 0; k < extra && in[i + 1]; k++) {
            i++;
            cp = (cp << 6) | ((unsigned char)in[i] & 0x3F);
        }
        out[o++] = (wchar_t)cp;
        i++;
    }
    out[o] = 0;
    return (int)o;
#endif
}

/* ------------------------------------------------------------------ */
/* Strings                                                             */
/* ------------------------------------------------------------------ */

size_t nx_strlcpy(char *dst, const char *src, size_t dstsz)
{
    if (!dst || dstsz == 0) return 0;
    if (!src) { dst[0] = '\0'; return 0; }
    size_t slen = strlen(src);
    if (slen >= dstsz) {
        memcpy(dst, src, dstsz - 1);
        dst[dstsz - 1] = '\0';
    } else {
        memcpy(dst, src, slen + 1);
    }
    return slen;
}

size_t nx_strlcat(char *dst, const char *src, size_t dstsz)
{
    if (!dst || dstsz == 0) return 0;
    size_t dlen = strnlen(dst, dstsz);
    if (dlen == dstsz) return dlen + (src ? strlen(src) : 0); /* no room */
    size_t slen = src ? strlen(src) : 0;
    size_t room = dstsz - dlen - 1;
    size_t copy = slen < room ? slen : room;
    memcpy(dst + dlen, src, copy);
    dst[dlen + copy] = '\0';
    return dlen + slen;
}

int nx_name_valid(const char *name)
{
    if (!name) return -1;
    size_t n = strlen(name);
    if (n == 0 || n > NEXUS_MAX_NAME - 1) return -1;
    /* First char must be alphanumeric (documented contract regex). This
     * also rejects "." / ".." / ".hidden" / "-x" / "_x", which would
     * escape or shadow the instance directory when joined into paths. */
    {
        char c0 = name[0];
        if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') ||
              (c0 >= '0' && c0 <= '9')))
            return -1;
    }
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == ' ' || c == '.' ||
                  c == '_' || c == '-';
        if (!ok) return -1;
    }
    if (name[0] == ' ' || name[n - 1] == ' ') return -1;
    return 0;
}

int nx_json_escape(const char *in, char *out, int out_max)
{
    if (!in || !out || out_max <= 0) return -1;
    int o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        unsigned char c = *p;
        const char *rep = NULL;
        char buf[8];
        switch (c) {
            case '"':  rep = "\\\""; break;
            case '\\': rep = "\\\\"; break;
            case '\n': rep = "\\n"; break;
            case '\r': rep = "\\r"; break;
            case '\t': rep = "\\t"; break;
            default:
                if (c < 0x20) {
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    rep = buf;
                }
                break;
        }
        if (rep) {
            int rl = (int)strlen(rep);
            if (o + rl >= out_max) return -1;
            memcpy(out + o, rep, rl);
            o += rl;
        } else {
            if (o + 1 >= out_max) return -1;
            out[o++] = (char)c;
        }
    }
    out[o] = '\0';
    return o;
}

char *nx_trim(char *s)
{
    if (!s) return s;
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    size_t n = strlen(p);
    while (n > 0 && isspace((unsigned char)p[n - 1])) p[--n] = '\0';
    if (p != s) memmove(s, p, n + 1);
    return s;
}

int nx_snfmt(char *dst, int len, const char *fmt, ...)
{
    if (!dst || len <= 0) return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(dst, (size_t)len, fmt, ap);
    va_end(ap);
    if (n < 0) { dst[0] = '\0'; return 0; }
    if (n >= len) { dst[len - 1] = '\0'; return n; }
    return n;
}

/* ------------------------------------------------------------------ */
/* Files                                                               */
/* ------------------------------------------------------------------ */

int nx_write_file_atomic(const char *path, const char *data, size_t len)
{
    if (!path || !data) return -1;
    char tmp[NEXUS_MAX_PATH];
    nx_snfmt(tmp, sizeof(tmp), "%s.tmp", path);

#ifdef _WIN32
    wchar_t wtmp[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(tmp, wtmp, NEXUS_MAX_PATH) < 0) return -1;
    FILE *f = _wfopen(wtmp, L"wb");
#else
    FILE *f = fopen(tmp, "wb");
#endif
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    int flush_ok = (fflush(f) == 0);
    fclose(f);
    if (w != len || !flush_ok) { remove(tmp); return -1; }

#ifdef _WIN32
    wchar_t wpath[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(path, wpath, NEXUS_MAX_PATH) < 0) return -1;
    /* MoveFileEx with REPLACE_EXISTING = atomic-ish on same volume */
    if (!MoveFileExW(wtmp, wpath, MOVEFILE_REPLACE_EXISTING)) {
        /* fallback: delete then rename (still near-atomic) */
        _wremove(wpath);
        return _wrename(wtmp, wpath) == 0 ? 0 : -1;
    }
    return 0;
#else
    if (rename(tmp, path) != 0) {
        remove(path);
        return rename(tmp, path) == 0 ? 0 : -1;
    }
    return 0;
#endif
}

long nx_read_file(const char *path, char *buf, size_t buf_len)
{
    if (!path || !buf || buf_len == 0) return -1;
#ifdef _WIN32
    wchar_t wpath[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(path, wpath, NEXUS_MAX_PATH) < 0) return -1;
    FILE *f = _wfopen(wpath, L"rb");
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) return -1;
    size_t r = fread(buf, 1, buf_len - 1, f);
    fclose(f);
    buf[r] = '\0';
    return (long)r;
}

int nx_log_append(const char *path, const char *line)
{
    if (!path || !line) return -1;
    /* Rotate at ~2MB */
    if (nx_file_exists(path)) {
#ifdef _WIN32
        struct _stati64 st;
        wchar_t wpath[NEXUS_MAX_PATH];
        if (nx_utf8_to_utf16(path, wpath, NEXUS_MAX_PATH) >= 0 &&
            _wstati64(wpath, &st) == 0 && st.st_size > 2 * 1024 * 1024) {
            char old[NEXUS_MAX_PATH];
            nx_snfmt(old, sizeof(old), "%s.1", path);
            wchar_t wold[NEXUS_MAX_PATH];
            nx_utf8_to_utf16(old, wold, NEXUS_MAX_PATH);
            _wremove(wold);
            _wrename(wpath, wold);
        }
#else
        struct stat st;
        if (stat(path, &st) == 0 && st.st_size > 2 * 1024 * 1024) {
            char old[NEXUS_MAX_PATH];
            nx_snfmt(old, sizeof(old), "%s.1", path);
            remove(old);
            rename(path, old);
        }
#endif
    }
    char stamped[NEXUS_MAX_PATH * 2];
    char ts[32];
    nx_time_now_str(ts, sizeof(ts));
    nx_snfmt(stamped, sizeof(stamped), "[%s] %s\n", ts, line);
#ifdef _WIN32
    wchar_t wpath[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(path, wpath, NEXUS_MAX_PATH) < 0) return -1;
    FILE *f = _wfopen(wpath, L"ab");
#else
    FILE *f = fopen(path, "ab");
#endif
    if (!f) return -1;
    size_t n = strlen(stamped);
    int ok = fwrite(stamped, 1, n, f) == n;
    fclose(f);
    return ok ? 0 : -1;
}

bool nx_file_exists(const char *path)
{
    if (!path || !path[0]) return false;
#ifdef _WIN32
    wchar_t wpath[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(path, wpath, NEXUS_MAX_PATH) < 0) return false;
    return GetFileAttributesW(wpath) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

int nx_copy_file(const char *src, const char *dst)
{
    if (!src || !dst) return -1;
#ifdef _WIN32
    wchar_t wsrc[NEXUS_MAX_PATH], wdst[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(src, wsrc, NEXUS_MAX_PATH) < 0) return -1;
    if (nx_utf8_to_utf16(dst, wdst, NEXUS_MAX_PATH) < 0) return -1;
    if (!CopyFileW(wsrc, wdst, FALSE)) return -1;
    return 0;
#else
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[65536];
    size_t r;
    int ok = 1;
    while ((r = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, r, out) != r) { ok = 0; break; }
    }
    /* A read error (not EOF) must not surface as success with a silently
     * truncated destination: disk images are cloned through here. */
    if (ferror(in)) ok = 0;
    fclose(in);
    fclose(out);
    return ok ? 0 : -1;
#endif
}

int nx_delete_file(const char *path)
{
    if (!path) return -1;
    if (!nx_file_exists(path)) return 0;
#ifdef _WIN32
    wchar_t wpath[NEXUS_MAX_PATH];
    if (nx_utf8_to_utf16(path, wpath, NEXUS_MAX_PATH) < 0) return -1;
    return DeleteFileW(wpath) ? 0 : -1;
#else
    return remove(path) == 0 ? 0 : -1;
#endif
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

uint64_t nx_time_ms(void)
{
#ifdef _WIN32
    /* QueryPerformanceFrequency is constant per boot; fetch it once. The
     * CAS publish makes concurrent first calls safe (aligned 64-bit loads
     * are atomic on all supported archs; only complete values are stored)
     * and replaces the racy bool flag. */
    static LARGE_INTEGER freq;
    if (freq.QuadPart == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        InterlockedCompareExchange64((volatile LONG64 *)&freq.QuadPart,
                                     (LONG64)f.QuadPart, 0);
    }
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    /* (c.QuadPart * 1000) overflows 64-bit after days of uptime when QPC
     * ticks at TSC/HPET frequency (~GHz); divide first so it never does. */
    {
        uint64_t q = (uint64_t)c.QuadPart;
        uint64_t f = (uint64_t)freq.QuadPart;
        return (q / f) * 1000ULL + ((q % f) * 1000ULL) / f;
    }
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
#endif
}

char *nx_time_now_str(char *buf, int len)
{
    if (!buf || len <= 0) return buf;
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    strftime(buf, (size_t)len, "%Y-%m-%d %H:%M:%S", &tmv);
    return buf;
}

int nx_time_local_hour(void)
{
    time_t t = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    return tmv.tm_hour;
}

/* ------------------------------------------------------------------ */
/* Command line splitting (v3.3)                                      */
/* ------------------------------------------------------------------ */

int nx_cmdline_to_argv(const char *cmdline, char *argv[], int max_args,
                       char *buf, size_t buf_sz)
{
    size_t w = 0;                 /* write cursor into buf            */
    int    argc = 0;
    int    in_quote = 0;
    int    has_token = 0;         /* buf[0..w) holds a partial token  */
    const char *p;

    if (!argv || max_args <= 0 || !buf || buf_sz == 0) {
        return -1;
    }
    p = (cmdline != NULL) ? cmdline : "";

    while (*p != '\0') {
        if (*p == ' ' || *p == '\t') {
            if (in_quote) {
                /* whitespace inside quotes is literal */
                if (w + 1 >= buf_sz) return -1;
                buf[w++] = *p++;
                has_token = 1;
            } else if (has_token) {
                /* end of token */
                if (w + 1 >= buf_sz) return -1;
                buf[w++] = '\0';
                if (argc >= max_args) return -1;
                argv[argc++] = NULL;   /* patched below */
                has_token = 0;
            } else {
                p++;                   /* skip separator */
            }
            continue;
        }

        if (*p == '\\') {
            /* count backslashes */
            size_t n = 0;
            while (p[n] == '\\') n++;
            if (p[n] == '"') {
                size_t emit = n / 2;
                if (w + emit + 1 >= buf_sz) return -1;
                for (size_t i = 0; i < emit; i++) buf[w++] = '\\';
                if (n % 2 == 1) {
                    /* odd: last backslash quotes the quote */
                    if (w + 1 >= buf_sz) return -1;
                    buf[w++] = '"';
                    p += n + 1;
                } else {
                    /* even: the quote toggles quoting mode */
                    p += n + 1;
                    in_quote = !in_quote;
                }
            } else {
                if (w + n + 1 >= buf_sz) return -1;
                for (size_t i = 0; i < n; i++) buf[w++] = '\\';
                p += n;
            }
            has_token = 1;
            continue;
        }

        if (*p == '"') {
            in_quote = !in_quote;
            p++;
            has_token = 1;         /* "" produces an empty argument */
            continue;
        }

        /* ordinary character */
        if (w + 1 >= buf_sz) return -1;
        buf[w++] = *p++;
        has_token = 1;
    }

    if (has_token) {
        if (w + 1 >= buf_sz) return -1;
        buf[w++] = '\0';
        if (argc >= max_args) return -1;
        argv[argc++] = NULL;
    }

    /* second pass: fix argv pointers by walking the NUL-separated tokens */
    {
        char *q = buf;
        int i;
        for (i = 0; i < argc; i++) {
            argv[i] = q;
            while (*q != '\0') q++;
            q++;                    /* skip NUL */
        }
    }
    return argc;
}
