/*
 * Nexus - Minimal QMP (QEMU Machine Protocol) client
 * TCP-only (works identically on Windows and Linux), line-oriented,
 * no JSON library: we emit fixed-shape commands and parse with anchored
 * substring matching on our unique request ids (see F4 analysis).
 *
 * Protocol: server sends greeting {"QMP":{...}}, we send
 * {"execute":"qmp_capabilities"}, then {"execute":"<cmd>","arguments":{..},
 * "id":"nxs-<seq>"} and read lines until matching id or error.
 * Asynchronous "event" lines are skipped.
 */

#ifndef NEXUS_QMP_CLIENT_H
#define NEXUS_QMP_CLIENT_H

#include <stdint.h>
#include <stdbool.h>
#include "nexus_core.h"

typedef struct {
    int      sock;               /* socket fd / SOCKET, -1 = closed      */
    bool     handshaked;
    uint32_t seq;                /* request id counter                   */
} NxQmp;

/* Connect to 127.0.0.1:port, read greeting, perform qmp_capabilities.
 * timeout_ms applies to connect + each read. 0 ok. */
int nx_qmp_connect(int port, int timeout_ms, NxQmp *q);

/* Send arbitrary execute command (cmd_json must be the full "arguments"
 * object content WITHOUT braces, or empty string for none).
 * Example: nx_qmp_exec(q, "stop", "", resp, sizeof resp, 3000);
 * Response copied into resp (may be NULL). 0 ok, -1 transport, -2 QMP error. */
int nx_qmp_exec(NxQmp *q, const char *execute, const char *args_json,
                char *resp, int resp_len, int timeout_ms);

/* --- typed helpers (built on nx_qmp_exec) --- */

/* Query runstate into buf ("running","paused","shutdown",...). 0 ok. */
int nx_qmp_query_status(NxQmp *q, char *status, int len);
/* stop/cont: freeze / unfreeze VM (used for pause/resume). */
int nx_qmp_stop(NxQmp *q);
int nx_qmp_cont(NxQmp *q);
/* ACPI powerdown: graceful guest shutdown. Guest may ignore it. */
int nx_qmp_powerdown(NxQmp *q);
/* Quit: QEMU exits immediately (save nothing). Last resort. */
int nx_qmp_quit(NxQmp *q);
/* Screendump to file. png=1 uses format png (QEMU>=7.1), else ppm.
 * Returns 0 ok; file appears asynchronously (caller should poll for it). */
int nx_qmp_screendump(NxQmp *q, const char *file_path, bool png);
/* Input: send-key for a single keycode (used as fallback keep-alive). */
int nx_qmp_send_key(NxQmp *q, int qemu_keycode);

void nx_qmp_close(NxQmp *q);

#endif /* NEXUS_QMP_CLIENT_H */
