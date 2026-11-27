/*
 * Nexus - Watchdog ("treo" engine)
 * One background thread supervising every RUNNING instance:
 *   - liveness check every tick (2s)
 *   - crash -> auto-restart with exponential backoff (30s..2h) and cap
 *   - anti-idle keep-alive injection (adb input swipe, configurable)
 *   - daily scheduled restart (low-traffic hour)
 *   - metrics refresh (cpu/ram/uptime) every 5th tick
 *   - graceful shutdown assist on nexus_shutdown()
 *
 * The thread calls back into the engine via function pointers so the
 * watchdog module never links the engine directly (no circular deps):
 */

#ifndef NEXUS_WATCHDOG_H
#define NEXUS_WATCHDOG_H

#include <stdint.h>
#include <stdbool.h>
#include "nexus_core.h"

/* Interface the engine must provide to the watchdog. */
typedef struct {
    /* Snapshot instance by id. Return 0 and fill info, -1 = unknown. */
    int  (*get_info)(int id, NexusInstanceInfo *out);
    /* Restart a crashed instance (engine does full start sequence).
     * Return 0 ok. */
    int  (*restart)(int id);
    /* Inject one keep-alive input (adb). Return 0 ok. */
    int  (*keep_alive)(int id);
    /* Append event line to instance log. */
    void (*log_event)(int id, NexusLogLevel lvl, const char *msg);
} NxWatchdogOps;

/* Start watchdog thread with ops. 0 ok. Idempotent. */
int  nx_watchdog_start(const NxWatchdogOps *ops);
/* Stop thread (joins, up to 3s). Safe if not started. */
void nx_watchdog_stop(void);
/* Tell watchdog an instance is now RUNNING (resets backoff baseline).
 * Engine calls this after successful start. */
void nx_watchdog_notify_started(int id, uint64_t pid);
/* Tell watchdog an instance was stopped manually (suppress auto-restart). */
void nx_watchdog_notify_stopped(int id);
/* Test-only: set tick interval ms (min 100). */
void nx_watchdog_set_tick_ms(int ms);
/* Access thread-safe snapshot of last error per instance (debug). */
const char *nx_watchdog_last_error(int id);

#endif /* NEXUS_WATCHDOG_H */
