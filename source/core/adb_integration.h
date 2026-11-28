/*
 * Nexus - ADB integration + input injection + macros
 * All ADB invocations use argv-array spawn with timeout (never popen).
 * Input goes through "adb shell input ..." so it works on stock Android-x86.
 * Location via "adb emu geo fix" fallback "appops/setprop" is NOT used;
 * we use "adb shell cmd location set-location" where available, else
 * report unsupported (honest behavior).
 */

#ifndef NEXUS_ADB_INTEGRATION_H
#define NEXUS_ADB_INTEGRATION_H

#include <stdint.h>
#include <stdbool.h>
#include "nexus_core.h"

/* Locate adb (nx_tool_find). 0 ok. */
int nx_adb_init(void);
/* Was adb found? Exe path in buf if non-NULL. */
bool nx_adb_available(char *exe_out, int len);

/* Start adb server once (fire and forget, 3s timeout). */
int nx_adb_start_server(void);

/* Connect to 127.0.0.1:port. serial_out = "127.0.0.1:port".
 * NOTE: adb connect returns exit 0 even on failure -> we verify with
 * "adb -s <serial> get-state" == "device". 0 ok. */
int nx_adb_connect(int port, char *serial_out, int serial_len);

/* Connect to an arbitrary host:port (Hyper-V backend: guest ADB endpoint
 * on the host-private NAT subnet, e.g. "172.29.16.10:5555").
 * serial_out = "<host>:<port>". Same get-state verification. 0 ok. */
int nx_adb_connect_host(const char *host, int port, char *serial_out,
                        int serial_len);

/* Run adb command: argv AFTER "adb -s <serial>". Output captured into out
 * (may be NULL). timeout_ms kills adb on hang. Returns process exit code,
 * -100 = timeout, -101 = spawn fail. */
int nx_adb_run(const char *serial, char *const adb_args[], char *out,
               int out_len, int timeout_ms);

/* Convenience wrappers (serial derived from port). */
int nx_adb_shell(int port, const char *shell_cmd, char *out, int out_len,
                 int timeout_ms);
int nx_adb_install(int port, const char *apk_path, int timeout_ms);
int nx_adb_uninstall(int port, const char *package);

/* Same set, but against an explicit serial ("host:port") so the Hyper-V
 * backend can target the guest directly. */
int nx_adb_shell_serial(const char *serial, const char *shell_cmd,
                        char *out, int out_len, int timeout_ms);
int nx_adb_install_serial(const char *serial, const char *apk_path,
                          int timeout_ms);
int nx_adb_uninstall_serial(const char *serial, const char *package);
int nx_adb_set_location_serial(const char *serial, double lat, double lon);

/* Input injection (all 0 ok). Port variants build "127.0.0.1:port";
 * serial variants target "host:port" directly. */
int nx_input_tap_port(int port, int x, int y);
int nx_input_swipe_port(int port, int x1, int y1, int x2, int y2, int dur_ms);
int nx_input_key_port(int port, int keycode);
int nx_input_text_port(int port, const char *text);
int nx_input_tap_serial(const char *serial, int x, int y);
int nx_input_swipe_serial(const char *serial, int x1, int y1, int x2, int y2,
                          int dur_ms);
int nx_input_key_serial(const char *serial, int keycode);
int nx_input_text_serial(const char *serial, const char *text);

/* Keep-alive: gentle 2px swipe near screen center (default) or keyevent.
 * action: 0=swipe, 1=keyevent. */
int nx_input_keep_alive(int port, int action);
int nx_input_keep_alive_serial(const char *serial, int action);

/* Screenshot via "adb exec-out screencap -p" straight into png_path
 * (binary-safe; used by the Hyper-V backend which has no QMP). Returns
 * adb exit code, -100 timeout, -101 spawn fail; the file is only written
 * on success. */
int nx_adb_screencap_serial(const char *serial, const char *png_path,
                            int timeout_ms);

/* ---- v3.1 FAST screenshot (raw RGBA -> host-side BMP) ---------------
 * "adb exec-out screencap" WITHOUT -p skips the guest-side PNG encode
 * (100-300 ms of guest CPU per frame). The raw stream is a 12/16-byte
 * header (w, h, format[, colorspace]) followed by RGBA/RGBX pixels; the
 * correct header size is derived from the total byte count. The host
 * writes a 24-bit BMP (BITMAPFILEHEADER + BITMAPINFOHEADER, bottom-up
 * rows, 4-byte padding). File only on success. Same rc contract as
 * nx_adb_screencap_serial. */
int nx_adb_screencap_raw_serial(const char *serial, const char *bmp_path,
                                int timeout_ms);

/* Convert a captured raw screencap buffer into a BMP file (pure helper,
 * unit-tested without adb). raw/raw_len = full exec-out output. Formats
 * accepted: 1 = RGBA_8888, 2 = RGBX_8888 (4 bytes/px), 3 = RGB_565
 * (2 bytes/px). 0 ok, -1 bad header/size, -2 write failed. */
int nx_adb_raw_to_bmp(const unsigned char *raw, long raw_len,
                      const char *bmp_path);

/* ---- v3.1 FAST shell channel (persistent interactive adb shell) ------
 * ONE "adb -s <serial> shell" spawn serves N commands: the engine (and
 * macro playback, keep-alive, turbo input) writes command lines to the
 * child's stdin and reads until a marker line, instead of paying a full
 * adb.exe spawn + connection setup per event. One channel lives at a
 * time; opening a serial closes the previous one automatically. All
 * calls are serialized by an internal mutex and are safe from engine,
 * watchdog and CLI threads. Transport failures NEVER fall back
 * internally - callers receive -110 and decide (nx_adb_shell_serial is
 * the documented fallback). */
int  nx_fsh_open(const char *serial);   /* 0 ok, -1 spawn/handshake fail */
/* Run cmd, capture output (until marker) into out (may be NULL). The
 * marker also carries the shell's $? for the command: rc 0 ok, -110
 * channel dead (caller: fall back + treat serial as disconnected),
 * -100 timeout (channel stays open), -101 bad args, -1 other. */
int  nx_fsh_send(const char *serial, const char *cmd, char *out,
                 int out_len, int timeout_ms);
void nx_fsh_close(const char *serial);  /* close if it matches          */
void nx_fsh_close_all(void);            /* engine shutdown             */
bool nx_fsh_alive(const char *serial);

/* ---- v3.1 turbo-aware input -----------------------------------------
 * Same contract as the *_serial variants, but when t is a probed,
 * ready turbo info the event rides the sendevent fast path over the
 * fast-shell channel (ONE round trip, no app_process). Automatic
 * fallback rules (documented, deterministic):
 *   - t == NULL or !nx_turbo_ready(t)      -> plain "input ..." path
 *   - fast channel dead (-110)             -> reopen once, retry, then
 *                                             plain path
 *   - guest-side sendevent failure (rc>0)  -> plain path
 *   - fast-path TIMEOUT (-100)             -> NO fallback (delivery is
 *     ambiguous; injecting the event twice is worse than dropping it)
 * fast_used (may be NULL) reports whether the sendevent path produced
 * the event. fast_rejected (may be NULL) is set ONLY when the guest
 * shell returned a non-zero exit for the sendevent line - i.e. the
 * turbo device itself is unusable (wrong path, permissions, gone).
 * Transport failures (channel dead -110, timeout -100) do NOT set it:
 * they say nothing about the device. The ENGINE counts consecutive
 * fast_rejected events to disable turbo for the session; transport
 * trouble is neutral so a busy guest or a flaky adb server can never
 * wipe the persisted probe cache. */
int nx_input_tap_t_serial(const char *serial, int x, int y,
                          const NxTurboInfo *t, bool *fast_used,
                          bool *fast_rejected);
int nx_input_swipe_t_serial(const char *serial, int x1, int y1,
                            int x2, int y2, int dur_ms,
                            const NxTurboInfo *t, bool *fast_used,
                            bool *fast_rejected);
int nx_input_key_t_serial(const char *serial, int keycode,
                          const NxTurboInfo *t, bool *fast_used,
                          bool *fast_rejected);

/* Macro playback over the turbo path (t may be NULL = plain). Events
 * degrade to the plain path mid-macro if the guest device dies. */
int nx_macro_play_t_serial(const char *serial, const char *macro_name,
                           int repeat_count, const NxTurboInfo *t);

/* Location: "adb emu geo fix" works on android emulator console only;
 * on Android-x86 we try "adb shell setprop nexus.gps <lat> <lng>" no-op
 * safe + report support level: returns 0 if a method succeeded. */
int nx_adb_set_location(int port, double lat, double lon);

/* ---- Macros ----
 * Format (text, one event per line):
 *   <ms_delta> tap <x> <y>
 *   <ms_delta> swipe <x1> <y1> <x2> <y2> <dur_ms>
 *   <ms_delta> key <keycode>
 *   <ms_delta> text <utf8...>
 * Stored at <data>/macros/<name>.nxs
 * Port variants target 127.0.0.1:<port>; serial variants target any
 * "host:port" (Hyper-V guests). */
int nx_macro_save_start(int port);                    /* begin recording  */
int nx_macro_save_event(int port, const char *line);  /* append event     */
int nx_macro_record_stop(const char *save_name);
int nx_macro_play(int port, const char *macro_name, int repeat_count);
int nx_macro_save_start_serial(const char *serial);
int nx_macro_save_event_serial(const char *serial, const char *line);
int nx_macro_play_serial(const char *serial, const char *macro_name,
                         int repeat_count);

#endif /* NEXUS_ADB_INTEGRATION_H */
