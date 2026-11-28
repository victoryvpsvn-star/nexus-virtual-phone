/*
 * Nexus - Input Turbo (v3.1 "Mượt" update)
 *
 * WHY THIS FILE EXISTS
 * --------------------
 * "adb shell input tap ..." starts a Java runtime (app_process) inside the
 * guest for EVERY event: 250-500 ms of guest CPU per tap on typical
 * Android-x86 hardware, plus the adb.exe spawn on the host. Macro playback
 * of 50 events therefore takes 20+ seconds and feels like molasses.
 *
 * Turbo writes kernel evdev events directly with "sendevent" (a tiny C
 * toybox applet, ~5 ms per line). A whole tap is ONE adb shell round trip
 * of 8 sendevent lines; a swipe is ~15-40 paced position updates at up to
 * 60 Hz. Everything is batched into a single shell command line, so it
 * also works perfectly over the persistent fast-shell channel
 * (nx_fsh_send in adb_integration.h) - zero spawns per event.
 *
 * This module is PURE C: parsers, builders and a key map. It never talks
 * to adb itself - the engine passes transport. That makes every function
 * unit-testable without a device (see tests/test_engine.c "turbo" tests).
 *
 * Coordinate scaling: evdev ABS_MT_POSITION_X ranges [0..max_x] while the
 * guest screen is [0..screen_w-1]. If either side is unknown we assume
 * identity (true for Android-x86's virtual touch devices, where
 * max_x == screen_w-1). Otherwise we scale: x_ev = x * max_x / (screen_w-1).
 *
 * Protocol: Linux multi-touch protocol B (slot-based), which every
 * Android-x86 7/9/11 image uses for its virtual touchscreen. The device
 * is found by parsing "getevent -pl" output (probe once, cached in the
 * instance store across sessions and revalidated implicitly: sendevent on
 * a missing device exits non-zero, which the engine detects via the
 * shell marker's $? and uses as the fallback trigger).
 */

#ifndef NEXUS_INPUT_TURBO_H
#define NEXUS_INPUT_TURBO_H

#include <stddef.h>
#include <stdbool.h>

#define NX_TURBO_DEV_MAX    40   /* "/dev/input/event12" + slack      */
#define NX_TURBO_CMD_MAX    8192 /* one swipe line stays well under  */

/* Probed/cached state for one instance. Zeroed = not probed. */
typedef struct {
    char     dev[NX_TURBO_DEV_MAX];  /* "" = no device yet              */
    int      max_x, max_y;           /* evdev ABS_MT_POSITION max, 0=?  */
    int      screen_w, screen_h;     /* "wm size", 0 = unknown          */
    bool     valid;                  /* a usable mt device was found    */
} NxTurboInfo;

/* ---- parsers (pure) ------------------------------------------------ */

/* Parse "getevent -pl" (or "getevent -p") stdout and locate the virtual
 * touchscreen: the device exposing ABS_MT_POSITION_X (code 53) or
 * ABS_MT_POSITION_Y (54) with a name hinting "touch" when several exist.
 * Fills out->dev/max_x/max_y and sets out->valid. Returns 0 when a
 * multitouch device was found, -1 otherwise (out->valid stays false).
 *
 * Input shape (real Android-x86 9.0 sample, lines may appear in any
 * order; indentation is spaces; the "add device" lines are what bind a
 * path to the capability block that follows):
 *
 *   add device 1: /dev/input/event3
 *     name:     "Virtual touchscreen"
 *     events:
 *       KEY (0001): 00b9
 *       ABS (0003): 002f  : value 0, min 0, max 9, fuzz 0, flat 0, resolution 0
 *                   0035  : value 1231, min 0, max 32767, fuzz 0, flat 0, resolution 0
 *                   0036  : value 765, min 0, max 32767, ...
 *   add device 2: /dev/input/event5
 *     name:     "AT Translated Set 2 keyboard"
 *     ...
 *
 * 0035 hex == 53 decimal (ABS_MT_POSITION_X), 0036 == 54 (Y). The parser
 * must use the HEX codes on the ABS line, accept both "0035" and "35"
 * forms, and read max from "max <n>" AFTER the code on the same or the
 * following "value .., min .., max .." continuation text.
 */
int nx_turbo_parse_getevent(const char *text, NxTurboInfo *out);

/* Parse "wm size" stdout ("Physical size: 1280x720", optionally a second
 * "Override size: ..." line - the OVERRIDE wins when present). 0 ok. */
int nx_turbo_parse_wm_size(const char *text, int *w, int *h);

/* ---- key map (pure) ------------------------------------------------ */

/* Map an ANDROID keycode (as used by "input keyevent") to the evdev KEY
 * code for sendevent. Returns the evdev code or -1 when unmapped (the
 * engine then falls back to "input keyevent").
 * Covered (Android keycode -> evdev):
 *   3 HOME 102 | 4 BACK 158 | 19 DPAD_UP 103 | 20 DPAD_DOWN 108
 *   21 DPAD_LEFT 105 | 22 DPAD_RIGHT 106 | 24 VOLUME_UP 115
 *   25 VOLUME_DOWN 114 | 26 POWER 116 | 61 TAB 15 | 66 ENTER 28
 *   82 MENU 139
 */
int nx_turbo_map_key(int android_keycode);

/* ---- builders (pure; produce ONE shell line, no trailing newline) --- */

/* Tap: protocol-B down ... [sleep hold_ms] ... up, single command line.
 * hold_ms <= 0 uses a 0.030 s default press. 0 ok, -1 truncated/invalid. */
int nx_turbo_build_tap(char *buf, size_t len, const NxTurboInfo *t,
                       int x, int y, int hold_ms);

/* Swipe: linear interpolation with ~16 ms pacing via "sleep 0.016"
 * between SYN groups (60 Hz move events => smooth guest-side scrolling).
 * dur_ms <= 0 becomes 100 ms. Step count = clamp(dur_ms/16, 2, 40).
 * 0 ok, -1 truncated/invalid. */
int nx_turbo_build_swipe(char *buf, size_t len, const NxTurboInfo *t,
                         int x1, int y1, int x2, int y2, int dur_ms);

/* Key press helper: writes the mapped EVDEV code as a decimal string
 * ("158") into buf. The engine wraps it as
 *   "sendevent <dev> 1 <code> 1;sendevent <dev> 0 0 0;"
 *   "sendevent <dev> 1 <code> 0;sendevent <dev> 0 0 0"
 * (keeping the device path out of this module). Returns 0 ok, -1 when
 * the keycode is unmapped (caller falls back to "input keyevent") or
 * args are invalid. */
int nx_turbo_build_key(char *buf, size_t len, int android_keycode);

/* True when the info has a device path and can drive turbo input. */
bool nx_turbo_ready(const NxTurboInfo *t);

/* Probe command lines the engine runs over adb (exposed for tests). */
extern const char *const NX_TURBO_CMD_GETEVENT;  /* "getevent -pl"   */
extern const char *const NX_TURBO_CMD_WMSIZE;    /* "wm size"        */

#endif /* NEXUS_INPUT_TURBO_H */
