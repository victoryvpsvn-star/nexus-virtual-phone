/*
 * Nexus - Game Boost helpers (v3.2) - implementation.
 * See game_boost.h for the contract. Pure functions only: no engine
 * lock, no process spawn, no I/O - everything is unit testable.
 *
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

#include "game_boost.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* ------------------------------------------------------------------ */
/* Guest-side boost script                                             */
/* ------------------------------------------------------------------ */

const char *nx_boost_guest_script(int on)
{
    /* Stock-Android shell only. Each tweak is individually harmless if
     * the command is missing (rc 127 on non-Android guests); the engine
     * treats the whole line as best effort and logs the result.
     *
     *  window/transition/animator scale 0 -> the single biggest perceived
     *      smoothness win: zero ms burned on transitions.
     *  dumpsys deviceidle disable          -> no Doze stalls mid-game.
     *  cmd power set-fixed-performance-mode-enabled -> sustained perf
     *      mode (Android 11+; errors harmlessly elsewhere).
     *  stay_on_while_plugged_in 7          -> AC|USB|wireless: screen
     *      never sleeps during a session (treo friendly). */
    static const char *k_on =
        "settings put global window_animation_scale 0; "
        "settings put global transition_animation_scale 0; "
        "settings put global animator_duration_scale 0; "
        "dumpsys deviceidle disable; "
        "cmd power set-fixed-performance-mode-enabled true 2>/dev/null; "
        "settings put global stay_on_while_plugged_in 7";
    static const char *k_off =
        "settings put global window_animation_scale 1; "
        "settings put global transition_animation_scale 1; "
        "settings put global animator_duration_scale 1; "
        "dumpsys deviceidle enable; "
        "cmd power set-fixed-performance-mode-enabled false 2>/dev/null; "
        "settings put global stay_on_while_plugged_in 0";
    return on ? k_on : k_off;
}

/* ------------------------------------------------------------------ */
/* Guest perf parsers                                                  */
/* ------------------------------------------------------------------ */

int nx_boost_parse_loadavg(const char *line, double *load1)
{
    if (!line || !load1) return -1;
    /* Reject obviously wrong input early: /proc/loadavg starts with a
     * digit. Tolerate leading spaces (adb shell may echo them). */
    while (*line == ' ' || *line == '\t') line++;
    if (!isdigit((unsigned char)*line)) return -1;

    double a = 0.0, b = 0.0, c = 0.0;
    int n = sscanf(line, "%lf %lf %lf", &a, &b, &c);
    if (n < 1 || a < 0.0) return -1;
    *load1 = a;
    return 0;
}

int nx_boost_parse_mem_kb(const char *line, const char *key,
                          uint64_t *kb_out)
{
    if (!line || !key || !key[0] || !kb_out) return -1;
    size_t klen = strlen(key);

    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, key, klen) != 0) return -1;
    line += klen;
    if (*line != ':') return -1;
    line++;
    while (*line == ' ' || *line == '\t') line++;
    if (!isdigit((unsigned char)*line)) return -1;

    char *end = NULL;
    unsigned long long v = strtoull(line, &end, 10);
    if (end == line) return -1;             /* unreachable, keep anyway */
    while (*end == ' ' || *end == '\t') end++;
    if (*end == 'k' || *end == 'K') end++;  /* optional "kB" suffix      */
    if (*end == 'B' || *end == 'b') end++;
    /* Trailing junk after the value (or kB) is tolerated: callers pass
     * whole meminfo lines. */
    *kb_out = (uint64_t)v;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Snapshot helpers                                                    */
/* ------------------------------------------------------------------ */

int nx_snap_name_valid(const char *name)
{
    if (!name) return -1;
    size_t n = strlen(name);
    if (n < 1 || n > 32) return -1;
    if (name[0] == '-') return -1;          /* never a flag              */
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') continue;
        if (c >= 'A' && c <= 'Z') continue;
        if (c >= '0' && c <= '9') continue;
        if (c == '.' || c == '_' || c == '-') continue;
        return -1;
    }
    return 0;
}

int nx_snap_json_unescape(const char *in, char *out, int out_len)
{
    if (!in || !out || out_len < 1) return -1;
    int o = 0;
    for (const char *p = in; *p; p++) {
        if (*p != '\\') {
            if (o + 1 >= out_len) break;
            out[o++] = *p;
            continue;
        }
        p++;                                /* skip the backslash       */
        if (!*p) break;                     /* dangling backslash        */
        char c;
        switch (*p) {
        case 'n':  c = '\n'; break;
        case 't':  c = '\t'; break;
        case 'r':  c = '\r'; break;
        case '"':  c = '"';  break;
        case '\\': c = '\\'; break;
        case '/':  c = '/';  break;
        default:   c = *p;   break;         /* unknown: keep literally  */
        }
        if (o + 1 >= out_len) break;
        out[o++] = c;
    }
    out[o] = '\0';
    return o;
}

int nx_snap_parse_list(const char *hmp_text, char names[][40], int max_names)
{
    if (!hmp_text || !names || max_names < 1) return -1;
    int count = 0;

    /* Work on a mutable copy: we tokenize with strtok-style scanning. */
    char buf[4096];
    nx_snap_json_unescape(hmp_text, buf, (int)sizeof(buf));

    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        /* First token: the ID column. QEMU <= 9 prints a decimal id,
         * QEMU 10+ prints "--" - both are row markers; the header line
         * ("ID") and banners are words and get skipped either way. */
        char *sp = line;
        while (*sp == ' ' || *sp == '\t') sp++;
        char *tok1 = sp;
        while (*sp && *sp != ' ' && *sp != '\t') sp++;
        if (sp == tok1) continue;                     /* empty line      */
        bool row_marker = true;
        if (sp - tok1 == 2 && tok1[0] == '-' && tok1[1] == '-') {
            row_marker = true;                        /* QEMU 10 "--"    */
        } else {
            for (char *q = tok1; q < sp; q++)
                if (!isdigit((unsigned char)*q)) { row_marker = false; break; }
        }
        if (!row_marker) continue;                    /* header/banner   */

        /* Second token = the tag. */
        char *tok2 = sp;
        while (*tok2 == ' ' || *tok2 == '\t') tok2++;
        char *sp2 = tok2;
        while (*sp2 && *sp2 != ' ' && *sp2 != '\t') sp2++;
        if (sp2 == tok2) continue;

        char tag[48];
        size_t tlen = (size_t)(sp2 - tok2);
        if (tlen >= sizeof(tag)) continue;
        memcpy(tag, tok2, tlen);
        tag[tlen] = '\0';
        if (nx_snap_name_valid(tag) != 0) continue;   /* e.g. "VM" size? */

        /* De-duplicate (QEMU lists per-device; the same tag appears
         * once per disk it exists on). */
        bool dup = false;
        for (int i = 0; i < count; i++) {
            if (strcmp(names[i], tag) == 0) { dup = true; break; }
        }
        if (dup) continue;

        if (count >= max_names) break;
        /* bounded copy: tag is <= 32 chars (validated), rows hold 40 */
        for (int i = 0; i < 40; i++) {
            names[count][i] = tag[i];
            if (tag[i] == '\0') break;
        }
        names[count][39] = '\0';
        count++;
    }
    return count;
}

int nx_snap_extract_return(const char *qmp_line, char *out, int out_len)
{
    if (!qmp_line || !out || out_len < 1) return -1;
    out[0] = '\0';

    const char *rp = strstr(qmp_line, "\"return\"");
    if (!rp) return -1;
    const char *p = strchr(rp + 8, ':');    /* 8 = strlen("\"return\"") */
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return -1;              /* null / object / number    */
    p++;                                    /* inside the string value   */

    int o = 0;
    while (*p) {
        if (*p == '\\' && p[1]) {          /* keep escapes intact       */
            if (o + 2 >= out_len) break;
            out[o++] = *p++;
            out[o++] = *p++;
            continue;
        }
        if (*p == '"') break;              /* closing quote             */
        if (o + 1 >= out_len) break;
        out[o++] = *p++;
    }
    out[o] = '\0';
    return 0;
}
