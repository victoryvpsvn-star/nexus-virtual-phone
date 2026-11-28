/*
 * Nexus - Instance Store (persistence + port allocation + manager lock)
 *
 * Single source of truth: <data_dir>/instances.json
 *   { "next_id": 3,
 *     "default_backend": 2,
 *     "default_iso": "android-x86_64-9.0-r2.iso",
 *     "instances": [ {id, config{..., backend, adb_ip}, adb_port, vnc_port,
 *                     qmp_port, vm_guid, restart_count, install_pending} ... ] }
 *
 * v2 -> v3 migration: instances without a "backend" field default to
 * QEMU (their qcow2 disks are incompatible with Hyper-V); a missing
 * "default_backend" becomes AUTO (resolved at create time).
 *
 * Writes are atomic (tmp + rename) and include a rotating .bak.
 */

#ifndef NEXUS_INSTANCE_STORE_H
#define NEXUS_INSTANCE_STORE_H

#include <stdint.h>
#include <stdbool.h>
#include "nexus_core.h"

typedef struct {
    int                  id;
    NexusInstanceConfig  config;
    int                  adb_port;
    int                  vnc_port;
    int                  qmp_port;
    int                  restart_count;
    bool                 install_pending;   /* boot ISO once to install  */
    char                 vm_guid[48];       /* Hyper-V VMId, "" if none  */
    char                 guest_ip[64];      /* last known guest IP (HV)  */
    /* v3.1 turbo probe cache ("" = not probed; refreshed after start)   */
    char                 turbo_dev[NX_TURBO_DEV_MAX];
    int                  turbo_max_x, turbo_max_y;
    int                  screen_w, screen_h;
} NxStoredInstance;

typedef struct {
    int              next_id;
    int              default_backend;    /* NexusBackend; AUTO for v2 files */
    char             default_iso[NEXUS_MAX_PATH];
    NxStoredInstance items[NEXUS_MAX_INSTANCES];
    int              count;
} NxStore;

/* Load from disk (empty store if none). 0 ok. */
int  nx_store_load(NxStore *st);
/* Persist atomically. 0 ok. */
int  nx_store_save(const NxStore *st);
/* Find by id. NULL if missing. */
NxStoredInstance *nx_store_find(NxStore *st, int id);

/* Allocate a free port in [base,max] excluding ports used by store items.
 * Probes with a temporary bind() on 127.0.0.1 before returning.
 * Returns port or -1. */
int  nx_store_alloc_port(const NxStore *st, int base, int max);

/* Allocate the triple (adb even, vnc, qmp) for a new instance, avoiding
 * collisions with existing items. 0 ok. */
int  nx_store_alloc_ports(const NxStore *st, int *adb, int *vnc, int *qmp);

/* Manager singleton lock: <data_dir>/nexus.lock. 0 = acquired,
 * -1 = another manager running (also writes its pid), -2 = io error. */
int  nx_store_lock_acquire(void);
void nx_store_lock_release(void);

#endif /* NEXUS_INSTANCE_STORE_H */
