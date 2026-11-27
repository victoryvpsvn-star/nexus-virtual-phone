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

/* Input injection (all 0 ok). */
int nx_input_tap_port(int port, int x, int y);
int nx_input_swipe_port(int port, int x1, int y1, int x2, int y2, int dur_ms);
int nx_input_key_port(int port, int keycode);
int nx_input_text_port(int port, const char *text);

/* Keep-alive: gentle 2px swipe near screen center (default) or keyevent.
 * action: 0=swipe, 1=keyevent. */
int nx_input_keep_alive(int port, int action);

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
 * Stored at <data>/macros/<name>.nxs */
int nx_macro_save_start(int port);                    /* begin recording  */
int nx_macro_save_event(int port, const char *line);  /* append event     */
int nx_macro_record_stop(const char *save_name);
int nx_macro_play(int port, const char *macro_name, int repeat_count);

#endif /* NEXUS_ADB_INTEGRATION_H */
