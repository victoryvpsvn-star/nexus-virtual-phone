/*
 * Nexus - Instance Store (persistence + port allocation + manager lock)
 *
 * Owns <data_dir>/instances.json - the single source of truth for the
 * instance registry.  The on-disk format is deliberately FLAT (no nested
 * objects) so a hand-rolled tolerant parser is enough:
 *
 *  {"next_id":3,
 *   "default_iso":"images/android-x86_64-9.0-r2.iso",
 *   "instances":[
 *     {"id":1,"name":"Farm 1","android_version":"9.0","cpu_cores":2,
 *      "ram_mb":2048,"storage_gb":16,"width":1280,"height":720,"dpi":160,
 *      "profile":3,"headless":true,"enable_adb":true,"treo_mode":true,
 *      "auto_restart":true,"keep_alive":true,"low_priority":true,
 *      "keep_alive_interval_sec":60,"daily_restart_hour":4,
 *      "max_restarts":10,"adb_port":5556,"vnc_port":5901,"qmp_port":4444,
 *      "restart_count":0,"install_pending":false}]}
 *
 * Parser strategy (tolerant, lineal, ~250 lines):
 *   - scan for the top-level "instances" key, require ':' then '[';
 *   - iterate {...} objects at depth 1 with string-aware brace matching
 *     (quoted text is skipped so braces inside strings cannot confuse us);
 *   - inside each object, each known key is located by an anchored search
 *     for  "key"  followed by ':'  and its value parsed until , or }
 *     (strings honour \" escapes incl. \uXXXX, numbers via strtol,
 *     true/false booleans);
 *   - unknown keys / malformed single fields keep their defaults; only
 *     structural corruption (no '{' at start, missing "instances":[,
 *     unbalanced braces) marks the file as corrupt, which triggers the
 *     instances.json.bak fallback and, failing that, an empty store.
 *
 * Writes rotate the previous file to instances.json.bak and then go through
 * nx_write_file_atomic (tmp + rename), so the store is never torn.
 *
 * Loads repair hand-edited damage in memory (duplicate/out-of-range ids,
 * colliding ports) and, when anything had to change, immediately persist
 * the repaired store, so a damaged instances.json self-heals on the next
 * manager start.
 *
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

/* POSIX/BSD APIs (flock, ftruncate, inet_pton, ...) are hidden by glibc when
 * the compiler runs in strict -std=c11 mode; request them explicitly.  This
 * must precede every system header (also on MinGW, where it is a no-op). */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1

#include "instance_store.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <stddef.h>
#include <limits.h>

/* Raw data-dir accessor implemented in util.c (kept out of util.h). */
extern const char *nx_util_data_dir_raw(void);

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#else
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <sys/file.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

#define STORE_FILE_NAME  "instances.json"
#define STORE_BAK_NAME   "instances.json.bak"
#define LOCK_FILE_NAME   "nexus.lock"

/* Hard cap on how much of instances.json we are willing to read.  A legal
 * store (64 instances x ~1 KB) is ~70 KB, so 512 KB is a 7x margin. */
#define STORE_READ_MAX   (512u * 1024u)

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

/* Build <data>/instances.json and <data>/instances.json.bak. 0 ok. */
static int store_paths(char *main_path, size_t main_sz,
                       char *bak_path, size_t bak_sz)
{
    const char *dir = nx_util_data_dir_raw();
    if (!dir || !dir[0]) return -1;
    nx_path_join(main_path, main_sz, dir, STORE_FILE_NAME);
    nx_path_join(bak_path, bak_sz, dir, STORE_BAK_NAME);
    return 0;
}

/* ================================================================== */
/* Tolerant JSON parser                                                */
/* ================================================================== */

enum { F_INT = 0, F_BOOL = 1, F_STR = 2 };

typedef struct {
    const char *key;   /* JSON key                                        */
    int         type;  /* F_INT / F_BOOL / F_STR                          */
    size_t      off;   /* offset of the field inside NxStoredInstance     */
    size_t      cap;   /* byte capacity for F_STR, else 0                 */
} KeyDef;

static const KeyDef k_keys[] = {
    { "id",                      F_INT,  offsetof(NxStoredInstance, id),                          0 },
    { "name",                    F_STR,  offsetof(NxStoredInstance, config.name),                  NEXUS_MAX_NAME },
    { "android_version",         F_STR,  offsetof(NxStoredInstance, config.android_version),       16 },
    { "cpu_cores",               F_INT,  offsetof(NxStoredInstance, config.cpu_cores),             0 },
    { "ram_mb",                  F_INT,  offsetof(NxStoredInstance, config.ram_mb),                0 },
    { "storage_gb",              F_INT,  offsetof(NxStoredInstance, config.storage_gb),            0 },
    { "width",                   F_INT,  offsetof(NxStoredInstance, config.width),                 0 },
    { "height",                  F_INT,  offsetof(NxStoredInstance, config.height),                0 },
    { "dpi",                     F_INT,  offsetof(NxStoredInstance, config.dpi),                   0 },
    { "profile",                 F_INT,  offsetof(NxStoredInstance, config.profile),               0 },
    { "backend",                 F_INT,  offsetof(NxStoredInstance, config.backend),               0 },
    { "adb_ip",                  F_STR,  offsetof(NxStoredInstance, config.adb_ip),                 64 },
    { "headless",                F_BOOL, offsetof(NxStoredInstance, config.headless),              0 },
    { "enable_adb",              F_BOOL, offsetof(NxStoredInstance, config.enable_adb),            0 },
    { "treo_mode",               F_BOOL, offsetof(NxStoredInstance, config.treo_mode),             0 },
    { "auto_restart",            F_BOOL, offsetof(NxStoredInstance, config.auto_restart),          0 },
    { "keep_alive",              F_BOOL, offsetof(NxStoredInstance, config.keep_alive),            0 },
    { "low_priority",            F_BOOL, offsetof(NxStoredInstance, config.low_priority),          0 },
    { "keep_alive_interval_sec", F_INT,  offsetof(NxStoredInstance, config.keep_alive_interval_sec), 0 },
    { "daily_restart_hour",      F_INT,  offsetof(NxStoredInstance, config.daily_restart_hour),    0 },
    { "max_restarts",            F_INT,  offsetof(NxStoredInstance, config.max_restarts),          0 },
    { "adb_port",                F_INT,  offsetof(NxStoredInstance, adb_port),                     0 },
    { "vnc_port",                F_INT,  offsetof(NxStoredInstance, vnc_port),                     0 },
    { "qmp_port",                F_INT,  offsetof(NxStoredInstance, qmp_port),                     0 },
    { "restart_count",           F_INT,  offsetof(NxStoredInstance, restart_count),                0 },
    { "install_pending",         F_BOOL, offsetof(NxStoredInstance, install_pending),              0 },
    { "vm_guid",                 F_STR,  offsetof(NxStoredInstance, vm_guid),                      48 },
    { "guest_ip",                F_STR,  offsetof(NxStoredInstance, guest_ip),                     64 },
    /* v3.1 turbo probe cache (absent on v3.0 files = "not probed") */
    { "turbo_dev",               F_STR,  offsetof(NxStoredInstance, turbo_dev),   NX_TURBO_DEV_MAX },
    { "turbo_max_x",             F_INT,  offsetof(NxStoredInstance, turbo_max_x),                   0 },
    { "turbo_max_y",             F_INT,  offsetof(NxStoredInstance, turbo_max_y),                   0 },
    { "screen_w",                F_INT,  offsetof(NxStoredInstance, screen_w),                      0 },
    { "screen_h",                F_INT,  offsetof(NxStoredInstance, screen_h),                      0 },
    { "input_turbo",             F_BOOL, offsetof(NxStoredInstance, config.input_turbo),            0 },
    { "game_boost",               F_BOOL, offsetof(NxStoredInstance, config.game_boost),              0 },
};

static const char *jp_skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    return p;
}

static int jp_hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Encode one code point as UTF-8. Returns byte count (1..4). */
static size_t jp_utf8(uint32_t cp, char out[4])
{
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* p points at an opening '"'. Return pointer past the closing quote
 * (escape aware) or NULL if unterminated before end. */
static const char *jp_skip_string(const char *p, const char *end)
{
    p++;
    while (p < end) {
        if (*p == '\\') { p += 2; continue; }
        if (*p == '"') return p + 1;
        p++;
    }
    return NULL;
}

/* Anchored search for "key"<ws>*: inside [s,end). Returns a pointer to the
 * VALUE (just past ':'), or NULL when the key is not present. */
static const char *jp_find_key(const char *s, const char *end, const char *key)
{
    size_t klen = strlen(key);
    if (klen == 0 || (size_t)(end - s) < klen + 3) return NULL;
    for (const char *p = s; p + klen + 2 < end; p++) {
        if (*p != '"') continue;
        if (p[1 + klen] != '"') continue;
        if (memcmp(p + 1, key, klen) != 0) continue;
        const char *v = jp_skip_ws(p + klen + 2, end);
        if (v < end && *v == ':') return v + 1;
    }
    return NULL;
}

/* Parse a JSON string value at v (must start with '"'). Unescapes into out
 * (always NUL-terminated, truncated if longer than outsz). Returns pointer
 * past the closing quote, or NULL on malformed input. */
static const char *jp_string(const char *v, const char *end,
                             char *out, size_t outsz)
{
    v = jp_skip_ws(v, end);
    if (v >= end || *v != '"' || outsz == 0) return NULL;
    v++;                                        /* past opening quote */
    size_t o = 0;                               /* virtual output length */
    while (v < end) {
        unsigned char c = (unsigned char)*v;
        if (c == '"') {                         /* closing quote */
            out[o < outsz ? o : outsz - 1] = '\0';
            return v + 1;
        }
        if (c == '\\') {                        /* escape sequence */
            v++;
            if (v >= end) return NULL;          /* dangling backslash */
            char e = *v;
            if (e == 'u') {                     /* \uXXXX (+surrogate pair) */
                if (end - v < 5) return NULL;
                uint32_t cp = 0;
                int bad = 0;
                for (int i = 1; i <= 4; i++) {
                    int h = jp_hex(v[i]);
                    if (h < 0) { bad = 1; break; }
                    cp = (cp << 4) | (uint32_t)h;
                }
                v += 5;
                if (bad) cp = 0xFFFDu;          /* lenient: replace */
                if (cp >= 0xD800u && cp <= 0xDBFFu && (end - v) >= 6 &&
                    v[0] == '\\' && v[1] == 'u') {
                    uint32_t lo = 0;
                    int ok2 = 1;
                    for (int i = 2; i <= 5; i++) {
                        int h = jp_hex(v[i]);
                        if (h < 0) { ok2 = 0; break; }
                        lo = (lo << 4) | (uint32_t)h;
                    }
                    if (ok2 && lo >= 0xDC00u && lo <= 0xDFFFu) {
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                        v += 6;
                    }
                }
                if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
                char ub[4];
                size_t un = jp_utf8(cp, ub);
                for (size_t i = 0; i < un; i++) {
                    if (o + 1 < outsz) out[o] = ub[i];
                    o++;
                }
                continue;
            }
            char raw;
            switch (e) {                        /* standard escapes */
                case 'b':  raw = '\b'; break;
                case 'f':  raw = '\f'; break;
                case 'n':  raw = '\n'; break;
                case 'r':  raw = '\r'; break;
                case 't':  raw = '\t'; break;
                default:   raw = e;   break;    /* lenient: literal */
            }
            if (o + 1 < outsz) out[o] = raw;
            o++;
            v++;
            continue;
        }
        /* plain byte (UTF-8 payload passes through untouched) */
        if (o + 1 < outsz) out[o] = (char)c;
        o++;
        v++;
    }
    return NULL;                                /* unterminated string */
}

/* Parse an integer value (strtol; stops at , } ] or any non-digit).
 * Returns pointer past the number, or NULL if no digits. */
static const char *jp_int(const char *v, const char *end, long *out)
{
    v = jp_skip_ws(v, end);
    if (v >= end) return NULL;
    char *endp = NULL;
    long l = strtol(v, &endp, 10);
    if (endp == v) return NULL;
    if (l > (long)INT_MAX || l < (long)INT_MIN) return NULL;   /* garbage */
    *out = l;
    return (const char *)endp;
}

/* Parse a boolean (true/false; leniently accepts 1/0 as well). */
static const char *jp_bool(const char *v, const char *end, bool *out)
{
    v = jp_skip_ws(v, end);
    if (end - v >= 4 && memcmp(v, "true", 4) == 0) { *out = true;  return v + 4; }
    if (end - v >= 5 && memcmp(v, "false", 5) == 0) { *out = false; return v + 5; }
    long l = 0;
    const char *r = jp_int(v, end, &l);
    if (!r) return NULL;
    *out = (l != 0);
    return r;
}

/* from points just past an '{'. Return pointer at the matching '}' with
 * string-aware depth counting, or NULL if unbalanced / array ended early. */
static const char *jp_match_brace(const char *from, const char *end)
{
    int depth = 1;
    const char *p = from;
    while (p < end) {
        char c = *p;
        if (c == '"') {
            p = jp_skip_string(p, end);
            if (!p) return NULL;
            continue;
        }
        if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}') {
            if (--depth == 0) return p;
        } else if (c == ']') {
            if (--depth == 0) return NULL;      /* array closed mid-object */
        }
        p++;
    }
    return NULL;
}

/* Fill one NxStoredInstance from the object body [s,end) (braces excluded).
 * Missing / malformed fields keep their defaults; never fails. */
static void jp_instance(const char *s, const char *end, NxStoredInstance *it)
{
    memset(it, 0, sizeof *it);
    it->config.daily_restart_hour = -1;         /* safe default when absent */
    /* v2 files have no backend field: their qcow2 disks are QEMU-only, so
     * missing backend -> QEMU (never auto-upgrade an old instance to
     * Hyper-V; only NEW instances get the resolved default). */
    it->config.backend = NEXUS_BACKEND_QEMU;

    for (size_t k = 0; k < sizeof k_keys / sizeof k_keys[0]; k++) {
        const KeyDef *kd = &k_keys[k];
        const char *v = jp_find_key(s, end, kd->key);
        if (!v) continue;
        char *field = (char *)it + kd->off;
        switch (kd->type) {
            case F_INT: {
                long l = 0;
                if (jp_int(v, end, &l)) *(int *)field = (int)l;
                break;
            }
            case F_BOOL: {
                bool b = false;
                if (jp_bool(v, end, &b)) *(bool *)field = b;
                break;
            }
            case F_STR:
            default: {
                (void)jp_string(v, end, field, kd->cap);
                break;
            }
        }
    }
}

/* Parse the whole document into st. Returns 0 on structural success,
 * -1 when the document is corrupt (then the caller falls back to .bak). */
static int jp_document(const char *json, size_t len, NxStore *st)
{
    memset(st, 0, sizeof *st);
    st->next_id = 1;

    /* tolerate a UTF-8 BOM from hand-edited files */
    if (len >= 3 && (unsigned char)json[0] == 0xEF &&
        (unsigned char)json[1] == 0xBB && (unsigned char)json[2] == 0xBF) {
        json += 3;
        len -= 3;
    }
    const char *end = json + len;

    /* top level must be an object */
    const char *p = jp_skip_ws(json, end);
    if (p >= end || *p != '{') return -1;

    /* top-level scalars (anchored search across the document) */
    const char *v = jp_find_key(json, end, "next_id");
    if (v) {
        long l = 0;
        if (jp_int(v, end, &l) && l > 0) st->next_id = (int)l;
    }
    v = jp_find_key(json, end, "default_backend");
    if (v) {
        long l = 0;
        if (jp_int(v, end, &l) && (l == NEXUS_BACKEND_AUTO ||
                                   l == NEXUS_BACKEND_QEMU ||
                                   l == NEXUS_BACKEND_HYPERV))
            st->default_backend = (int)l;
    }
    v = jp_find_key(json, end, "default_iso");
    if (v) (void)jp_string(v, end, st->default_iso, sizeof st->default_iso);

    /* the instances array is required - without it the file is corrupt */
    v = jp_find_key(json, end, "instances");
    if (!v) return -1;
    v = jp_skip_ws(v, end);
    if (v >= end || *v != '[') return -1;
    v++;

    for (;;) {
        v = jp_skip_ws(v, end);
        if (v >= end) return -1;                /* ran off the buffer */
        if (*v == ']') break;                   /* end of array */
        if (*v == ',') { v++; continue; }       /* tolerate stray commas */
        if (*v != '{') return -1;               /* not an object -> corrupt */
        const char *close = jp_match_brace(v + 1, end);
        if (!close) return -1;                  /* unbalanced -> corrupt */
        if (st->count < NEXUS_MAX_INSTANCES) {
            jp_instance(v + 1, close, &st->items[st->count]);
            st->count++;
        }
        /* instances beyond NEXUS_MAX_INSTANCES are skipped silently */
        v = close + 1;
    }
    return 0;
}

/* Repair invariants after a (possibly hand-edited) parse.  Returns true
 * when anything had to be changed (the caller then re-persists the
 * store so the repaired state survives the next load).
 *
 * Ids:   must be unique, >= 1 and leave headroom below INT_MAX so that
 *        minting fresh ids (here and in nexus_create_instance) can
 *        never overflow.  The first of every duplicate keeps its id;
 *        later duplicates and out-of-range ids are re-ided; items that
 *        cannot be re-ided (id space exhausted) are dropped.
 * Ports: no two fields (across or within instances) may claim the same
 *        port - two QEMUs told to bind the same port is a real conflict
 *        (second start fails / adb crosses instances).  First
 *        occurrence wins; later ones are re-allocated from their
 *        canonical range via the probe-aware allocator.
 * Out-of-range but non-colliding ports are left alone: the QEMU
 * launcher validates them and fails loudly (harmless-ish by design). */
static bool store_repair(NxStore *st)
{
    bool changed = false;
    if (st->count < 0) { st->count = 0; changed = true; }
    if (st->count > NEXUS_MAX_INSTANCES) {
        st->count = NEXUS_MAX_INSTANCES;
        changed = true;
    }

    const int id_ceiling = INT_MAX - NEXUS_MAX_INSTANCES;

    /* --- ids ------------------------------------------------------- */
    int max_id = 0;                       /* highest sane id in the file */
    for (int i = 0; i < st->count; i++)
        if (st->items[i].id > max_id && st->items[i].id <= id_ceiling)
            max_id = st->items[i].id;

    int cursor = st->next_id;             /* next fresh id to mint      */
    if (cursor < 1 || cursor <= max_id)   /* covers max_id == INT_MAX    */
        cursor = max_id + 1;              /* max_id <= ceiling: no UB   */
    if (cursor < 1) cursor = 1;           /* empty store                */

    for (int i = 0; i < st->count; i++) {
        int id = st->items[i].id;
        bool bad = (id < 1 || id > id_ceiling);
        for (int j = 0; j < i && !bad; j++)
            bad = (st->items[j].id == id);         /* earlier duplicate */
        if (!bad) continue;
        if (cursor > id_ceiling) {
            /* cannot mint a fresh unique id: drop the redundant item */
            memmove(&st->items[i], &st->items[i + 1],
                    (size_t)(st->count - i - 1) * sizeof st->items[0]);
            st->count--;
            i--;
        } else {
            st->items[i].id = cursor++;
        }
        changed = true;
    }

    max_id = 0;
    for (int i = 0; i < st->count; i++)
        if (st->items[i].id > max_id) max_id = st->items[i].id;
    if (st->next_id < 1 || st->next_id > id_ceiling ||
        st->next_id <= max_id) {
        st->next_id = (max_id < id_ceiling) ? max_id + 1 : id_ceiling;
        changed = true;
    }

    /* --- backends ---------------------------------------------------- */
    /* Two DIFFERENT rules here:
     *   store default_backend: AUTO(0) is a legal persisted value (it
     *     means "resolve per OS at create time"), so it is never touched;
     *     only garbage -> AUTO.
     *   instance backend: AUTO is a creation-time value only and must
     *     never sit in a persisted instance (a hand-edited 0 or garbage
     *     would be re-resolved on every load, flipping the instance
     *     between engines). Invalid -> QEMU. */
    if (st->default_backend != NEXUS_BACKEND_AUTO &&
        st->default_backend != NEXUS_BACKEND_QEMU &&
        st->default_backend != NEXUS_BACKEND_HYPERV) {
        st->default_backend = NEXUS_BACKEND_AUTO;
        changed = true;
    }
    for (int i = 0; i < st->count; i++) {
        int *be = &st->items[i].config.backend;
        if (*be != NEXUS_BACKEND_QEMU && *be != NEXUS_BACKEND_HYPERV) {
            *be = NEXUS_BACKEND_QEMU;
            changed = true;
        }
    }

    /* --- ports ------------------------------------------------------ */
    static const int pbase[3] = {
        NEXUS_ADB_PORT_BASE, NEXUS_VNC_PORT_BASE, NEXUS_QMP_PORT_BASE
    };
    static const int pmax[3] = {
        NEXUS_ADB_PORT_MAX, NEXUS_VNC_PORT_MAX, NEXUS_QMP_PORT_MAX
    };
    for (int i = 0; i < st->count; i++) {
        NxStoredInstance *it = &st->items[i];
        int *field[3] = { &it->adb_port, &it->vnc_port, &it->qmp_port };
        for (int f = 0; f < 3; f++) {
            int port = *field[f];
            bool dup = false;
            for (int j = 0; j < i && !dup; j++)      /* earlier items */
                dup = (port == st->items[j].adb_port ||
                       port == st->items[j].vnc_port  ||
                       port == st->items[j].qmp_port);
            for (int g = 0; g < f && !dup; g++)      /* own earlier fields */
                dup = (port == *field[g]);
            if (!dup) continue;
            int np = nx_store_alloc_port(st, pbase[f], pmax[f]);
            if (np >= 1) {
                *field[f] = np;
                changed = true;
            }
            /* range exhausted: keep the duplicate - the conflicting
             * start fails loudly on bind instead of silently losing
             * the configured port. */
        }
    }
    return changed;
}

/* ================================================================== */
/* JSON emitter                                                        */
/* ================================================================== */

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} SB;

static int sb_putn(SB *sb, const char *s, size_t n)
{
    if (!s || sb->len + n + 1 > sb->cap) return -1;
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
    return 0;
}

static int sb_puts(SB *sb, const char *s)
{
    return sb_putn(sb, s, strlen(s));
}

static int sb_puti(SB *sb, long val)
{
    char t[24];
    snprintf(t, sizeof t, "%ld", val);
    return sb_puts(sb, t);
}

static int sb_putesc(SB *sb, const char *s)
{
    char esc[NEXUS_MAX_PATH * 6 + 8];           /* worst-case expansion */
    if (!s) s = "";
    if (nx_json_escape(s, esc, (int)sizeof esc) < 0) return -1;
    return sb_puts(sb, esc);
}

/* Emit helpers: key must be a string literal. */
#define EMIT_INT(sb, key, val)                                        \
    do {                                                              \
        if (sb_puts(sb, ",\"" key "\":") < 0 ||                       \
            sb_puti(sb, (long)(val)) < 0) return -1;                  \
    } while (0)

#define EMIT_BOOL(sb, key, val)                                       \
    do {                                                              \
        if (sb_puts(sb, ",\"" key "\":") < 0 ||                       \
            sb_puts(sb, (val) ? "true" : "false") < 0) return -1;     \
    } while (0)

#define EMIT_STR(sb, key, val)                                        \
    do {                                                              \
        if (sb_puts(sb, ",\"" key "\":\"") < 0 ||                     \
            sb_putesc(sb, (val)) < 0 ||                               \
            sb_puts(sb, "\"") < 0) return -1;                         \
    } while (0)

static int emit_instance(SB *sb, const NxStoredInstance *it)
{
    const NexusInstanceConfig *c = &it->config;

    if (sb_puts(sb, "{\"id\":") < 0 || sb_puti(sb, it->id) < 0) return -1;
    EMIT_STR (sb, "name",                     c->name);
    EMIT_STR (sb, "android_version",          c->android_version);
    EMIT_INT (sb, "cpu_cores",                c->cpu_cores);
    EMIT_INT (sb, "ram_mb",                   c->ram_mb);
    EMIT_INT (sb, "storage_gb",               c->storage_gb);
    EMIT_INT (sb, "width",                    c->width);
    EMIT_INT (sb, "height",                   c->height);
    EMIT_INT (sb, "dpi",                      c->dpi);
    EMIT_INT (sb, "profile",                  (int)c->profile);
    EMIT_INT (sb, "backend",                  c->backend);
    EMIT_BOOL(sb, "headless",                 c->headless);
    EMIT_BOOL(sb, "enable_adb",               c->enable_adb);
    EMIT_BOOL(sb, "treo_mode",                c->treo_mode);
    EMIT_BOOL(sb, "auto_restart",             c->auto_restart);
    EMIT_BOOL(sb, "keep_alive",               c->keep_alive);
    EMIT_BOOL(sb, "low_priority",             c->low_priority);
    EMIT_INT (sb, "keep_alive_interval_sec",  c->keep_alive_interval_sec);
    EMIT_INT (sb, "daily_restart_hour",       c->daily_restart_hour);
    EMIT_INT (sb, "max_restarts",             c->max_restarts);
    EMIT_STR (sb, "adb_ip",                   c->adb_ip);
    EMIT_INT (sb, "adb_port",                 it->adb_port);
    EMIT_INT (sb, "vnc_port",                 it->vnc_port);
    EMIT_INT (sb, "qmp_port",                 it->qmp_port);
    EMIT_INT (sb, "restart_count",            it->restart_count);
    EMIT_BOOL(sb, "install_pending",          it->install_pending);
    EMIT_STR (sb, "vm_guid",                  it->vm_guid);
    EMIT_STR (sb, "guest_ip",                 it->guest_ip);
    /* v3.1 turbo cache + switch */
    EMIT_STR (sb, "turbo_dev",                it->turbo_dev);
    EMIT_INT (sb, "turbo_max_x",              it->turbo_max_x);
    EMIT_INT (sb, "turbo_max_y",              it->turbo_max_y);
    EMIT_INT (sb, "screen_w",                 it->screen_w);
    EMIT_INT (sb, "screen_h",                 it->screen_h);
    EMIT_BOOL(sb, "input_turbo",              it->config.input_turbo);
    EMIT_BOOL(sb, "game_boost",                it->config.game_boost);
    return sb_puts(sb, "}");
}

/* Serialize the whole store. Returns a malloc'd NUL-terminated buffer and
 * sets *out_len (caller frees), or NULL on allocation/bounds failure. */
static char *store_emit(const NxStore *st, size_t *out_len)
{
    SB sb;
    sb.cap = (size_t)NEXUS_MAX_INSTANCES * 1400 + (size_t)NEXUS_MAX_PATH * 6 + 256;
    sb.buf = (char *)malloc(sb.cap);
    sb.len = 0;
    if (!sb.buf) return NULL;
    sb.buf[0] = '\0';

    if (sb_puts(&sb, "{\"next_id\":") < 0 ||
        sb_puti(&sb, st->next_id) < 0 ||
        sb_puts(&sb, ",\"default_backend\":") < 0 ||
        sb_puti(&sb, st->default_backend) < 0 ||
        sb_puts(&sb, ",\"default_iso\":\"") < 0 ||
        sb_putesc(&sb, st->default_iso) < 0 ||
        sb_puts(&sb, "\",\"instances\":[") < 0)
        goto fail;

    for (int i = 0; i < st->count; i++) {
        if (i > 0 && sb_puts(&sb, ",") < 0) goto fail;
        if (emit_instance(&sb, &st->items[i]) < 0) goto fail;
    }
    if (sb_puts(&sb, "]}") < 0) goto fail;

    *out_len = sb.len;
    return sb.buf;

fail:
    free(sb.buf);
    return NULL;
}

/* ================================================================== */
/* Public API: load / save / find                                      */
/* ================================================================== */

int nx_store_load(NxStore *st)
{
    if (!st) return -1;
    memset(st, 0, sizeof *st);
    st->next_id = 1;

    char path[NEXUS_MAX_PATH], bak[NEXUS_MAX_PATH];
    if (store_paths(path, sizeof path, bak, sizeof bak) != 0)
        return -1;                              /* data dir not initialized */

    char *buf = (char *)malloc(STORE_READ_MAX);
    if (!buf) return -1;

    /* 1) main file: missing -> falls through, empty/corrupt -> .bak */
    long n = nx_read_file(path, buf, STORE_READ_MAX);
    if (n > 0 && jp_document(buf, (size_t)n, st) == 0) {
        free(buf);
        if (store_repair(st))               /* hand-edited damage fixed */
            (void)nx_store_save(st);        /* persist; failure is non-fatal */
        return 0;
    }

    /* 2) backup (a good .bak also gets promoted by the next save) */
    n = nx_read_file(bak, buf, STORE_READ_MAX);
    if (n > 0 && jp_document(buf, (size_t)n, st) == 0) {
        free(buf);
        if (store_repair(st))
            (void)nx_store_save(st);
        return 0;
    }

    /* 3) nothing usable: start from an empty store (not an error) */
    free(buf);
    memset(st, 0, sizeof *st);
    st->next_id = 1;
    return 0;
}

/* Rotate the current main file into .bak.  Normal-sized files are copied
 * through memory and nx_write_file_atomic (tmp + rename) so a failure
 * mid-rotation (e.g. disk full) can never leave a TORN .bak behind - the
 * previous .bak survives untouched.  Files larger than the read budget
 * (never produced by us) fall back to a plain full copy. */
static void rotate_bak(const char *path, const char *bak)
{
    if (!nx_file_exists(path)) return;

    char *buf = (char *)malloc(STORE_READ_MAX);
    if (buf) {
        long n = nx_read_file(path, buf, STORE_READ_MAX);
        if (n > 0 && (size_t)n + 1 < STORE_READ_MAX) {
            /* normal size: rotate atomically.  On failure (disk full,
             * unwritable dir) keep the previous .bak rather than risk a
             * torn one - skipping rotation is always safe. */
            (void)nx_write_file_atomic(bak, buf, (size_t)n);
            free(buf);
            return;
        }
        free(buf);
        /* n == STORE_READ_MAX - 1 -> the file may be bigger than the
         * read budget (nx_read_file silently caps at buf_len - 1). */
    }
    (void)nx_copy_file(path, bak);          /* oversized: best-effort copy */
}

int nx_store_save(const NxStore *st)
{
    if (!st) return -1;

    char path[NEXUS_MAX_PATH], bak[NEXUS_MAX_PATH];
    if (store_paths(path, sizeof path, bak, sizeof bak) != 0)
        return -1;                              /* data dir not initialized */

    /* Rotate: current main file becomes the .bak (a COPY, never a move,
     * and done BEFORE the atomic write so a failed write leaves both the
     * old main and the old .bak intact). */
    rotate_bak(path, bak);

    size_t len = 0;
    char *json = store_emit(st, &len);
    if (!json) return -1;

    int rc = nx_write_file_atomic(path, json, len);
    free(json);
    return (rc == 0) ? 0 : -1;
}

NxStoredInstance *nx_store_find(NxStore *st, int id)
{
    if (!st) return NULL;
    for (int i = 0; i < st->count; i++)
        if (st->items[i].id == id)
            return &st->items[i];
    return NULL;
}

/* ================================================================== */
/* Port allocation                                                     */
/* ================================================================== */

static bool port_taken_by_store(const NxStore *st, int port)
{
    if (!st) return false;
    for (int i = 0; i < st->count; i++) {
        const NxStoredInstance *it = &st->items[i];
        if (port == it->adb_port || port == it->vnc_port || port == it->qmp_port)
            return true;
    }
    return false;
}

/* Probe: if we can bind 127.0.0.1:port right now, it is free.
 *
 * Deliberately NO SO_REUSEADDR on the probe socket: a port sitting in
 * TIME_WAIT must be reported BUSY, because QEMU later has to bind the
 * port without knowing how we probed it - a false "busy" only makes
 * the allocator skip a candidate, while a false "free" would hand out
 * a port whose bind can fail at start time.  IPv4 loopback is
 * intentional: every Nexus service (VNC/QMP/ADB hostfwd) is
 * 127.0.0.1-only by design. */
static bool port_bindable(int port)
{
    bool ok = false;
    struct sockaddr_in sa;

#ifdef _WIN32
    static bool wsa_ready = false;              /* WSAStartup once, static */
    if (!wsa_ready) {
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return false;
        wsa_ready = true;                       /* ref-counted, stays up */
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((u_short)port);
    if (inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr) == 1)
        ok = (bind(s, (struct sockaddr *)&sa, (int)sizeof sa) == 0);
    closesocket(s);
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return false;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr) == 1)
        ok = (bind(s, (struct sockaddr *)&sa, (socklen_t)sizeof sa) == 0);
    close(s);
#endif
    return ok;
}

int nx_store_alloc_port(const NxStore *st, int base, int max)
{
    if (!st || base < 1 || max < base) return -1;
    if (max > 65535) max = 65535;               /* ports are 16-bit */

    /* ADB convention: in the 5555..5759 window odd ports are console ports
     * of the even pairs (5554/5555, 5556/5557 ...), so only hand out even
     * candidates (step 2).  Snap an odd base up to the next even port so
     * the "even only" contract holds for every caller of this range.
     * Everywhere else scan every port. */
    int step = (base >= 5555 && base < 5760) ? 2 : 1;
    if (step == 2 && (base & 1) != 0)
        base++;

    for (int p = base; p <= max; p += step) {
        if (port_taken_by_store(st, p)) continue;
        if (port_bindable(p)) return p;         /* bind ok -> free */
    }
    return -1;
}

int nx_store_alloc_ports(const NxStore *st, int *adb, int *vnc, int *qmp)
{
    if (!st || !adb || !vnc || !qmp) return -1;

    int a = nx_store_alloc_port(st, NEXUS_ADB_PORT_BASE, NEXUS_ADB_PORT_MAX);
    if (a < 0) return -1;

    /* The three ranges are disjoint today, but stay correct even if they
     * ever overlap: re-allocate past any collision with an earlier pick. */
    int v = nx_store_alloc_port(st, NEXUS_VNC_PORT_BASE, NEXUS_VNC_PORT_MAX);
    while (v >= 0 && v == a)
        v = nx_store_alloc_port(st, v + 1, NEXUS_VNC_PORT_MAX);
    if (v < 0) return -1;

    int q = nx_store_alloc_port(st, NEXUS_QMP_PORT_BASE, NEXUS_QMP_PORT_MAX);
    while (q >= 0 && (q == a || q == v))
        q = nx_store_alloc_port(st, q + 1, NEXUS_QMP_PORT_MAX);
    if (q < 0) return -1;

    *adb = a;
    *vnc = v;
    *qmp = q;
    return 0;
}

/* ================================================================== */
/* Manager singleton lock (<data_dir>/nexus.lock)                      */
/* ================================================================== */

#ifdef _WIN32
static HANDLE s_lock_mutex = NULL;              /* named mutex is the lock */
#else
static int s_lock_fd = -1;                      /* flock'd lockfile fd     */
#endif

int nx_store_lock_acquire(void)
{
    const char *dir = nx_util_data_dir_raw();
    if (!dir || !dir[0]) return -2;

    char path[NEXUS_MAX_PATH];
    nx_path_join(path, sizeof path, dir, LOCK_FILE_NAME);

    char line[96], ts[40];

#ifdef _WIN32
    if (s_lock_mutex) return 0;                 /* idempotent re-acquire */

    /* Named session-local mutex: exists <=> a manager is running IN THIS
     * SESSION. v3.1 switched from the Global\\ namespace: Global\\ object
     * creation is denied for non-elevated processes in several hardened
     * configurations (AppContainer, some AV sandboxes, locked-down RDP),
     * which made nx_store_lock_acquire return -2 on machines that did
     * nothing wrong. Local\\ is per-session anyway, which is the correct
     * scope for a per-user emulator manager (two RDP users each get one
     * manager; the store file itself is already per-data-dir). If the
     * previous manager crashed the OS destroyed the mutex, so recovery is
     * automatic. */
    HANDLE m = CreateMutexW(NULL, TRUE, L"Local\\NexusAndroidManagerLock");
    if (!m) return -2;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(m);
        return -1;                              /* another manager running */
    }
    s_lock_mutex = m;

    /* Lock file content (pid + timestamp) is informational; the mutex is
     * the actual interlock, so a failed write keeps the lock. */
    nx_time_now_str(ts, (int)sizeof ts);
    nx_snfmt(line, sizeof line, "pid=%lu acquired=%s\n",
             (unsigned long)GetCurrentProcessId(), ts);
    (void)nx_write_file_atomic(path, line, strlen(line));
    return 0;
#else
    if (s_lock_fd >= 0) return 0;               /* idempotent re-acquire */

    int fd = open(path, O_CREAT | O_RDWR, 0644);
    if (fd < 0) return -2;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int e = errno;
        close(fd);
        return (e == EWOULDBLOCK || e == EAGAIN) ? -1 : -2;
    }
    s_lock_fd = fd;

    /* Write our pid + timestamp through the locked fd (best effort). */
    nx_time_now_str(ts, (int)sizeof ts);
    nx_snfmt(line, sizeof line, "pid=%ld acquired=%s\n", (long)getpid(), ts);
    int tr = ftruncate(fd, 0);
    ssize_t wr = write(fd, line, strlen(line));
    (void)tr;
    (void)wr;
    return 0;
#endif
}

void nx_store_lock_release(void)
{
    bool held = false;

#ifdef _WIN32
    if (s_lock_mutex) {
        (void)ReleaseMutex(s_lock_mutex);
        CloseHandle(s_lock_mutex);
        s_lock_mutex = NULL;
        held = true;
    }
#else
    if (s_lock_fd >= 0) {
        (void)flock(s_lock_fd, LOCK_UN);
        close(s_lock_fd);
        s_lock_fd = -1;
        held = true;
    }
#endif
    if (!held) return;                          /* safe no-op when not held */

#ifdef _WIN32
    /* Windows: the informational pid file can be removed - the named
     * mutex (not the file) is the interlock and only one manager can
     * hold it at a time, so there is no unlock/unlink race here. */
    const char *dir = nx_util_data_dir_raw();
    if (dir && dir[0]) {
        char path[NEXUS_MAX_PATH];
        nx_path_join(path, sizeof path, dir, LOCK_FILE_NAME);
        (void)nx_delete_file(path);
    }
#else
    /* POSIX: deliberately KEEP the lock file.  Unlinking after unlock
     * is the classic multi-manager race: manager B acquires the same
     * inode right after our LOCK_UN, we then unlink it, manager C
     * creates a brand-new file and acquires that -> two concurrent
     * managers both "holding the lock" while writing instances.json.
     * A leftover file is harmless because flock is taken on the open
     * file description, not on the file name: an unheld lock file
     * blocks nobody. */
#endif
}
