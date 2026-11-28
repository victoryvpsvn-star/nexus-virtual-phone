/*
 * Nexus - Game Boost helpers (v3.2)
 *
 * Pure, side-effect-free helpers for the Game Boost feature and the
 * snapshot / perf reporting built alongside it. Everything here compiles
 * and is unit tested on BOTH Linux and Windows; the runtime glue (host
 * priority via process_manager, guest tweaks via the adb fast-shell
 * channel, QMP human-monitor-commands) lives in emulation_engine.c and
 * hyperv_backend.c which own the engine lock.
 *
 * Game Boost contract (documented for users):
 *   HOST side  - the VM process is raised to HIGH priority (Windows) /
 *                nice -5 (Linux, best effort). Never REALTIME: that
 *                starves the OS audio/GPU stack and makes games stutter.
 *   GUEST side - one adb shell line that turns off every Android
 *                animation scale, disables Doze, enables sustained
 *                performance mode (Android 11+, tolerated elsewhere) and
 *                keeps the screen awake. All commands are stock Android
 *                shell built-ins; a non-Android guest (Alpine in CI)
 *                simply fails the line and the engine logs a warning -
 *                boost stays ON for the host part.
 *
 * Copyright (c) 2026 Nexus Android Team - MIT License
 */

#ifndef NEXUS_GAME_BOOST_H
#define NEXUS_GAME_BOOST_H

#include <stdint.h>
#include <stdbool.h>

/* The guest-side tweak script as ONE shell line (safe for the fast-shell
 * channel: no interactive command, no 'exit', no quoting surprises).
 * on=1 boosts, on=0 restores stock balance (scales back to 1, Doze back
 * on, fixed-perf off, screen-sleep back on). */
const char *nx_boost_guest_script(int on);

/* Parse a Linux /proc/loadavg line ("0.52 0.58 0.59 2/543 12345") into
 * the 1-minute load. 0 ok, -1 bad input. Never crashes on garbage. */
int nx_boost_parse_loadavg(const char *line, double *load1);

/* Parse one /proc/meminfo line ("<key>:<spaces><number>[ kB]") where key
 * is e.g. "MemAvailable" or "MemFree". 0 ok, -1 no match/bad input. */
int nx_boost_parse_mem_kb(const char *line, const char *key,
                          uint64_t *kb_out);

/* ---- Snapshots (QEMU HMP "info snapshots" / Hyper-V) ---------------- */

/* Snapshot tag policy: [A-Za-z0-9._]{1,32} or '-' after the first char,
 * first char must not be '-'. This keeps the tag safe for BOTH the HMP
 * command line (no shell metachars, no leading flag) and the JSON
 * string we build for human-monitor-command (no quotes/backslashes). */
int nx_snap_name_valid(const char *name);

/* Unescape a QMP JSON string value ("return" of human-monitor-command):
 * handles \\n \\t \\r \\" \\\\ and \\uXXXX is copied through untouched
 * (HMP output for snapshots is plain ASCII). out is always
 * NUL-terminated. Returns bytes written, -1 on NULL args. */
int nx_snap_json_unescape(const char *in, char *out, int out_len);

/* Extract the "return" string value from a raw QMP response line
 * ('{"return": "text..."}'). The ESCAPED value (JSON escapes intact) is
 * written to out; feed it to nx_snap_parse_list which unescapes.
 * 0 ok (out may be empty), -1 when no "return" string is present. */
int nx_snap_extract_return(const char *qmp_line, char *out, int out_len);

/* Parse raw HMP "info snapshots" text (AFTER unescaping) into up to
 * max_names tags. Recognizes the QEMU table format:
 *     "    ID        TAG                 VM SIZE ..."
 *     "     1        before-boss         47M ..."
 * Rows whose first token is not all-digits (headers, banners like
 * "List of snapshots present on all disks:", "There is no snapshot
 * available.") are skipped. Duplicates (multi-device listings) are
 * dropped. Returns count filled (0 = none), -1 on NULL args. */
int nx_snap_parse_list(const char *hmp_text, char names[][40],
                       int max_names);

#endif /* NEXUS_GAME_BOOST_H */
