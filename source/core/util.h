/*
 * Nexus - Platform utilities (paths, strings, files, time, json emit)
 * Pure C11, cross-platform Windows/MinGW + Linux.
 */

#ifndef NEXUS_UTIL_H
#define NEXUS_UTIL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include "nexus_core.h"

/* --- paths --- */

/* Data dir: Windows %LOCALAPPDATA%\NexusAndroidEmulator (or exe dir if
 * NEXUS_PORTABLE env is set), Linux ~/.nexus-android. Created recursively.
 * Returns 0 ok. Call after nexus_init (engine calls nx_util_init_data_dir). */
int  nx_util_init_data_dir(void);
/* Raw data dir (empty string before init). Do not modify the return value. */
const char *nx_util_data_dir_raw(void);
/* Join paths into dst (size len). Returns dst. Always NUL-terminated. */
char *nx_path_join(char *dst, size_t len, const char *a, const char *b);
/* Same for 3 segments. */
char *nx_path_join3(char *dst, size_t len, const char *a, const char *b, const char *c);
/* Ensure a directory exists (recursive mkdir). 0 ok / -1 fail. */
int  nx_mkdir_p(const char *path);
/* Windows: UTF-8 -> UTF-16 into fixed buffer. Returns len or -1. */
int  nx_utf8_to_utf16(const char *in, wchar_t *out, int out_max);

/* --- strings --- */

/* Safe copy, always NUL-terminated. Returns strlen(dst). */
size_t nx_strlcpy(char *dst, const char *src, size_t dstsz);
/* Append with bound. Returns total length (may exceed dstsz, never writes past). */
size_t nx_strlcat(char *dst, const char *src, size_t dstsz);
/* Validate instance name: [A-Za-z0-9][A-Za-z0-9 ._-]{0,62}[A-Za-z0-9._-]?
 * No quotes/semicolon/dollar/backtick/percent. 0 = valid. */
int  nx_name_valid(const char *name);
/* Escape a string for embedding inside a JSON string literal (quotes,
 * backslash, control chars -> \uXXXX). Returns bytes written or -1. */
int  nx_json_escape(const char *in, char *out, int out_max);
/* Trim leading/trailing whitespace in place. */
char *nx_trim(char *s);

/* --- files --- */

/* Atomic write: write to "<path>.tmp" then rename over path. 0 ok. */
int  nx_write_file_atomic(const char *path, const char *data, size_t len);
/* Read whole file into buf. Returns bytes read or -1. */
long nx_read_file(const char *path, char *buf, size_t buf_len);
/* Append one line to a log file (create if missing). 0 ok. */
int  nx_log_append(const char *path, const char *line);
/* File exists? */
bool nx_file_exists(const char *path);
/* Copy file (binary). 0 ok. */
int  nx_copy_file(const char *src, const char *dst);
/* Delete file (ignore missing). */
int  nx_delete_file(const char *path);

/* --- time --- */

/* Monotonic milliseconds (QPC on Windows, clock_gettime otherwise). */
uint64_t nx_time_ms(void);
/* Wall clock "YYYY-MM-DD HH:MM:SS" into buf. Returns buf. */
char *nx_time_now_str(char *buf, int len);
/* Current local hour 0..23 (for daily restart scheduling). */
int  nx_time_local_hour(void);

/* --- misc --- */

/* snprintf-style format into fixed buffer, always NUL-terminated.
 * Returns would-be length (like snprintf). */
int nx_snfmt(char *dst, int len, const char *fmt, ...);

/* --- command line (v3.3) --- */

/* Split a raw command line (GetCommandLineA() on Windows, argv-joinable
 * elsewhere) into argv[] using the exact MSVCRT rules:
 *   - 2n backslashes + '"'  -> n backslashes, quote toggles in-quote mode
 *   - 2n+1 backslashes + '"'-> n backslashes + one literal '"'
 *   - backslashes not before a quote are literal
 *   - whitespace outside quotes separates arguments
 * This exists because importing __argc/__argv from msvcrt.dll in a
 * GUI-subsystem MinGW binary reads UNINITIALIZED DLL data on some
 * Windows/Wine combinations (v3.2 "GUI never opens" bug): WinMain must
 * never trust those globals. Tokens are written into buf (in place);
 * argv[] points into buf. Returns argc, or -1 if argv/buf overflow. */
int nx_cmdline_to_argv(const char *cmdline, char *argv[], int max_args,
                       char *buf, size_t buf_sz);

#endif /* NEXUS_UTIL_H */
