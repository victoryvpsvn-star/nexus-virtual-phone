/*
 * Nexus - Input Turbo (implementation)
 * Copyright (c) 2026 Nexus Android Team - MIT License
 *
 * Pure parsers/builders for the v3.1 sendevent fast path. This file
 * NEVER talks to adb - the engine owns transport (fast-shell channel or
 * one-shot spawn) and fallback policy. See input_turbo.h for the design.
 */

#include "input_turbo.h"
#include "util.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>

const char *const NX_TURBO_CMD_GETEVENT = "getevent -pl";
const char *const NX_TURBO_CMD_WMSIZE   = "wm size";

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Append with truncation detection. *pos tracks the write cursor. On
 * would-truncate the buffer stays NUL-terminated (partial text is fine:
 * the caller discards the whole line on -1) and we return -1. */
static int app(char *buf, size_t len, size_t *pos, const char *fmt, ...)
{
    va_list ap;
    if (!buf || len == 0 || !pos || *pos >= len)
        return -1;

    va_start(ap, fmt);
    int need = vsnprintf(buf + *pos, len - *pos, fmt, ap);
    va_end(ap);

    if (need < 0)
        return -1;
    if ((size_t)need >= len - *pos) {   /* truncated */
        buf[len - 1] = '\0';
        return -1;
    }
    *pos += (size_t)need;
    return 0;
}

/* Case-insensitive substring (portable: no strcasestr on MinGW). */
static const char *str_casestr(const char *hay, const char *needle)
{
    if (!hay || !needle)
        return NULL;
    size_t nl = strlen(needle);
    if (nl == 0)
        return hay;
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nl && hay[i] &&
               tolower((unsigned char)hay[i]) ==
               tolower((unsigned char)needle[i]))
            i++;
        if (i == nl)
            return hay;
    }
    return NULL;
}

/* Read a decimal int at *pp (skips spaces). Returns false if none. */
static bool scan_int(const char **pp, int *out)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '-' || *p == '+')
        p++;
    if (!isdigit((unsigned char)*p)) {
        *pp = p;
        return false;
    }
    long v = strtol(*pp, (char **)&p, 10);
    if (v > 2147483647L)
        v = 2147483647L;
    if (v < -2147483647L)
        v = -2147483647L;
    *out = (int)v;
    *pp = p;
    return true;
}

/* ------------------------------------------------------------------ */
/* getevent -pl parser                                                 */
/* ------------------------------------------------------------------ */

int nx_turbo_parse_getevent(const char *text, NxTurboInfo *out)
{
    if (!text || !out)
        return -1;

    out->valid = false;

    /* Best candidate so far. name_is_touch drives the preference. */
    char best_dev[NX_TURBO_DEV_MAX] = {0};
    int  best_max_x = 0, best_max_y = 0;
    bool best_touch = false, have_best = false;

    /* Current device block. */
    char cur_dev[NX_TURBO_DEV_MAX] = {0};
    char cur_name[128] = {0};
    int  cur_max_x = 0, cur_max_y = 0;
    bool cur_has_x = false, cur_has_y = false;

    const char *p = text;
    while (*p) {
        /* Find the next line. */
        const char *eol = p;
        while (*eol && *eol != '\n')
            eol++;
        size_t ll = (size_t)(eol - p);
        char line[256];
        if (ll >= sizeof(line))
            ll = sizeof(line) - 1;
        memcpy(line, p, ll);
        line[ll] = '\0';

        /* Strip \r. */
        for (char *c = line; *c; c++)
            if (*c == '\r')
                *c = '\0';

        if (strncmp(line, "add device", 10) == 0) {
            /* Close out the previous block. */
            if (cur_dev[0] && (cur_has_x || cur_has_y)) {
                bool touch = str_casestr(cur_name, "touch") != NULL;
                bool better = !have_best ||
                              (touch && !best_touch) ||
                              (touch == best_touch && cur_has_x &&
                               cur_max_x > best_max_x);
                if (better) {
                    nx_strlcpy(best_dev, cur_dev, sizeof(best_dev));
                    best_max_x = cur_max_x;
                    best_max_y = cur_max_y;
                    best_touch = touch;
                    have_best = true;
                }
            }
            cur_dev[0] = '\0';
            cur_name[0] = '\0';
            cur_max_x = cur_max_y = 0;
            cur_has_x = cur_has_y = false;

            /* "add device 1: /dev/input/event3" -> take the token that
             * starts with "/dev/". */
            char *tok = strtok(line, " \t");
            while (tok) {
                if (strncmp(tok, "/dev/", 5) == 0) {
                    nx_strlcpy(cur_dev, tok, sizeof(cur_dev));
                    break;
                }
                tok = strtok(NULL, " \t");
            }
        } else if (strstr(line, "name:") == line ||
                   (line[0] == ' ' && strstr(line, "name:") != NULL)) {
            /* `  name:     "Virtual touchscreen"` */
            const char *q = strchr(line, '"');
            if (q) {
                q++;
                const char *qe = strchr(q, '"');
                size_t nl = qe ? (size_t)(qe - q) : strlen(q);
                if (nl >= sizeof(cur_name))
                    nl = sizeof(cur_name) - 1;
                memcpy(cur_name, q, nl);
                cur_name[nl] = '\0';
            }
        } else if (strstr(line, "ABS") != NULL &&
                   strstr(line, "(0003)") != NULL) {
            /* Capability line. Two shapes:
             *   "      ABS (0003): 002f  : value 0, min 0, max 9, ..."
             *   "      ABS (0003): 0035  : value ..., max 32767, ..."
             * Codes are HEX. Walk every <code> token on the line. */
            const char *q = strchr(line, ':');
            if (q) {
                q++;                             /* past "ABS (0003):" */
                while (*q) {
                    while (*q == ' ' || *q == '\t')
                        q++;
                    if (!isxdigit((unsigned char)*q))
                        break;                   /* hit "value ..." text */

                    /* Parse hex token. */
                    const char *tok = q;
                    while (isxdigit((unsigned char)*q))
                        q++;
                    if (*q != ' ' && *q != '\t' && *q != '\0')
                        break;                   /* not a token we know */

                    char hex[16];
                    size_t hl = (size_t)(q - tok);
                    if (hl == 0 || hl >= sizeof(hex))
                        hl = sizeof(hex) - 1;
                    memcpy(hex, tok, hl);
                    hex[hl] = '\0';
                    long code = strtol(hex, NULL, 16);

                    /* After the token: "<spaces>: value N, min N, max N"
                     * or the next code. Only grab max when a ':' follows
                     * (the per-code detail text). */
                    const char *after = q;
                    while (*after == ' ' || *after == '\t')
                        after++;

                    if (code == 0x35 /* ABS_MT_POSITION_X */ ||
                        code == 0x36 /* ABS_MT_POSITION_Y   */) {
                        int mx = 0;
                        if (*after == ':') {
                            /* Scan forward for "max <n>" before the next
                             * hex code or end of line. */
                            const char *scan = after;
                            while (*scan && *scan != '\n') {
                                if (scan[0] == 'm' && scan[1] == 'a' &&
                                    scan[2] == 'x') {
                                    const char *mp = scan + 3;
                                    int v;
                                    if (scan_int(&mp, &v)) {
                                        mx = v;
                                        break;
                                    }
                                }
                                scan++;
                            }
                        }
                        if (code == 0x35) {
                            cur_has_x = true;
                            cur_max_x = mx;
                        } else {
                            cur_has_y = true;
                            cur_max_y = mx;
                        }
                    }
                    q = after;
                }
            }
        }

        if (*eol == '\n')
            eol++;
        p = eol;
    }

    /* Final block. */
    if (cur_dev[0] && (cur_has_x || cur_has_y)) {
        bool touch = str_casestr(cur_name, "touch") != NULL;
        bool better = !have_best ||
                      (touch && !best_touch) ||
                      (touch == best_touch && cur_has_x &&
                       cur_max_x > best_max_x);
        if (better) {
            nx_strlcpy(best_dev, cur_dev, sizeof(best_dev));
            best_max_x = cur_max_x;
            best_max_y = cur_max_y;
            best_touch = touch;
            have_best = true;
        }
    }

    if (!have_best || !best_dev[0])
        return -1;

    nx_strlcpy(out->dev, best_dev, NX_TURBO_DEV_MAX);
    out->max_x = best_max_x > 0 ? best_max_x : 0;
    out->max_y = best_max_y > 0 ? best_max_y : 0;
    out->valid = true;
    return 0;
}

/* ------------------------------------------------------------------ */
/* wm size parser                                                      */
/* ------------------------------------------------------------------ */

int nx_turbo_parse_wm_size(const char *text, int *w, int *h)
{
    if (!text || !w || !h)
        return -1;

    /* The LAST match wins: "Override size:" (rooted displays) prints
     * after "Physical size:" and takes precedence. */
    const char *best = NULL;
    const char *p = text;
    while (p) {
        const char *a = strstr(p, "Physical size:");
        const char *b = strstr(p, "Override size:");
        const char *hit;
        if (a && (!b || a < b))
            hit = a;
        else if (b)
            hit = b;
        else
            break;
        best = hit;
        p = hit + 1;                 /* keep scanning for later matches */
    }
    if (!best)
        return -1;

    const char *colon = strchr(best, ':');
    if (!colon)
        return -1;
    const char *q = colon + 1;
    int tw, th;
    if (!scan_int(&q, &tw))
        return -1;
    while (*q == ' ' || *q == '\t' || *q == 'x' || *q == 'X' ||
           *q == '*')
        q++;
    if (!scan_int(&q, &th))
        return -1;

    if (tw < 64 || tw > 16384 || th < 64 || th > 16384)
        return -1;
    *w = tw;
    *h = th;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Key map                                                             */
/* ------------------------------------------------------------------ */

int nx_turbo_map_key(int android_keycode)
{
    /* Android keycode -> evdev KEY_* code (linux/input-event-codes.h).
     * Only the keys that matter for farm control; everything else
     * falls back to "input keyevent" (the engine checks for -1). */
    static const struct { int andr; int evdev; } k_map[] = {
        { 3,  102 },   /* HOME            -> KEY_HOME        */
        { 4,  158 },   /* BACK            -> KEY_BACK        */
        { 19, 103 },   /* DPAD_UP         -> KEY_UP          */
        { 20, 108 },   /* DPAD_DOWN       -> KEY_DOWN        */
        { 21, 105 },   /* DPAD_LEFT       -> KEY_LEFT        */
        { 22, 106 },   /* DPAD_RIGHT      -> KEY_RIGHT       */
        { 24, 115 },   /* VOLUME_UP       -> KEY_VOLUMEUP    */
        { 25, 114 },   /* VOLUME_DOWN     -> KEY_VOLUMEDOWN  */
        { 26, 116 },   /* POWER           -> KEY_POWER       */
        { 61, 15  },   /* TAB             -> KEY_TAB         */
        { 66, 28  },   /* ENTER           -> KEY_ENTER       */
        { 82, 139 },   /* MENU            -> KEY_MENU        */
    };
    for (size_t i = 0; i < sizeof(k_map) / sizeof(k_map[0]); i++)
        if (k_map[i].andr == android_keycode)
            return k_map[i].evdev;
    return -1;
}

int nx_turbo_build_key(char *buf, size_t len, int android_keycode)
{
    if (!buf || len < 8)
        return -1;
    int code = nx_turbo_map_key(android_keycode);
    if (code < 0)
        return -1;
    if (nx_snfmt(buf, (int)len, "%d", code) >= (int)len)
        return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Coordinate scaling                                                  */
/* ------------------------------------------------------------------ */

static int scale_axis(int v, int screen, int ev_max)
{
    if (screen > 1 && ev_max > 0) {
        int64_t scaled = (int64_t)v * ev_max / (screen - 1);
        if (scaled < 0)
            scaled = 0;
        if (scaled > ev_max)
            scaled = ev_max;
        return (int)scaled;
    }
    if (ev_max > 0) {
        if (v < 0)
            v = 0;
        if (v > ev_max)
            v = ev_max;
        return v;
    }
    return v < 0 ? 0 : v;
}

static int scale_x(const NxTurboInfo *t, int x)
{
    return scale_axis(x, t->screen_w, t->max_x);
}

static int scale_y(const NxTurboInfo *t, int y)
{
    return scale_axis(y, t->screen_h, t->max_y);
}

/* ------------------------------------------------------------------ */
/* Builders                                                            */
/* ------------------------------------------------------------------ */

bool nx_turbo_ready(const NxTurboInfo *t)
{
    return t && t->valid && t->dev[0] != '\0';
}

/* Emit one sendevent triplet. */
static int ev(char *buf, size_t len, size_t *pos, const char *dev,
              int type, int code, int value)
{
    return app(buf, len, pos, "sendevent %s %d %d %d;",
               dev, type, code, value);
}

int nx_turbo_build_tap(char *buf, size_t len, const NxTurboInfo *t,
                       int x, int y, int hold_ms)
{
    if (!buf || len == 0 || !t || !nx_turbo_ready(t))
        return -1;
    if (x < 0 || y < 0)
        return -1;
    if (hold_ms < 0)
        hold_ms = 0;
    if (hold_ms > 2000)
        hold_ms = 2000;

    buf[0] = '\0';
    size_t pos = 0;
    const char *d = t->dev;
    int ex = scale_x(t, x);
    int ey = scale_y(t, y);

    /* Press: slot 0, tracking id 0, position, BTN_TOUCH, SYN. */
    if (ev(buf, len, &pos, d, 3, 47, 0) != 0)        return -1;  /* SLOT */
    if (ev(buf, len, &pos, d, 3, 57, 0) != 0)        return -1;  /* TRKID */
    if (ev(buf, len, &pos, d, 3, 53, ex) != 0)       return -1;  /* POS_X */
    if (ev(buf, len, &pos, d, 3, 54, ey) != 0)       return -1;  /* POS_Y */
    if (ev(buf, len, &pos, d, 1, 330, 1) != 0)       return -1;  /* TOUCH */
    if (ev(buf, len, &pos, d, 0, 0, 0) != 0)         return -1;  /* SYN   */

    /* Hold. 0 ms still gets the default press so the guest registers
     * a real touch before release. */
    if (hold_ms == 0)
        hold_ms = 30;
    if (app(buf, len, &pos, "sleep %d.%03d;",
            hold_ms / 1000, hold_ms % 1000) != 0)
        return -1;

    /* Release: slot 0, tracking id -1, BTN_TOUCH up, SYN. */
    if (ev(buf, len, &pos, d, 3, 47, 0) != 0)        return -1;
    if (ev(buf, len, &pos, d, 3, 57, -1) != 0)       return -1;
    if (ev(buf, len, &pos, d, 1, 330, 0) != 0)       return -1;
    if (app(buf, len, &pos, "sendevent %s 0 0 0", d) != 0)
        return -1;

    return 0;
}

int nx_turbo_build_swipe(char *buf, size_t len, const NxTurboInfo *t,
                         int x1, int y1, int x2, int y2, int dur_ms)
{
    if (!buf || len == 0 || !t || !nx_turbo_ready(t))
        return -1;
    if (x1 < 0 || y1 < 0 || x2 < 0 || y2 < 0)
        return -1;
    if (dur_ms <= 0)
        dur_ms = 100;

    int steps = dur_ms / 16;
    if (steps < 2)
        steps = 2;
    if (steps > 40)
        steps = 40;

    buf[0] = '\0';
    size_t pos = 0;
    const char *d = t->dev;

    /* Press at (x1,y1). */
    if (ev(buf, len, &pos, d, 3, 47, 0) != 0)            return -1;
    if (ev(buf, len, &pos, d, 3, 57, 0) != 0)            return -1;
    if (ev(buf, len, &pos, d, 3, 53, scale_x(t, x1)) != 0) return -1;
    if (ev(buf, len, &pos, d, 3, 54, scale_y(t, y1)) != 0) return -1;
    if (ev(buf, len, &pos, d, 1, 330, 1) != 0)           return -1;
    if (ev(buf, len, &pos, d, 0, 0, 0) != 0)             return -1;

    /* Move steps. The sleep BETWEEN steps paces the guest at ~60 Hz;
     * the final step needs no sleep (release follows immediately). */
    int step_ms = dur_ms / steps;
    if (step_ms < 1)
        step_ms = 1;
    for (int i = 1; i <= steps; i++) {
        int64_t dx = (int64_t)(x2 - x1) * i / steps;
        int64_t dy = (int64_t)(y2 - y1) * i / steps;
        int cx = scale_x(t, (int)(x1 + dx));
        int cy = scale_y(t, (int)(y1 + dy));
        if (ev(buf, len, &pos, d, 3, 47, 0) != 0)        return -1;
        if (ev(buf, len, &pos, d, 3, 53, cx) != 0)       return -1;
        if (ev(buf, len, &pos, d, 3, 54, cy) != 0)       return -1;
        if (ev(buf, len, &pos, d, 0, 0, 0) != 0)         return -1;
        if (i < steps &&
            app(buf, len, &pos, "sleep %d.%03d;",
                step_ms / 1000, step_ms % 1000) != 0)
            return -1;
    }

    /* Release. */
    if (ev(buf, len, &pos, d, 3, 47, 0) != 0)            return -1;
    if (ev(buf, len, &pos, d, 3, 57, -1) != 0)           return -1;
    if (ev(buf, len, &pos, d, 1, 330, 0) != 0)           return -1;
    if (app(buf, len, &pos, "sendevent %s 0 0 0", d) != 0)
        return -1;

    return 0;
}
