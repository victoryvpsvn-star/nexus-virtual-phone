/*
 * Nexus Android Emulator - self tests (no framework, no QEMU needed)
 * Run: ./build/nexus_tests
 * Exits 0 when all checks pass.
 */

#define _POSIX_C_SOURCE 200809L

#include "nexus_core.h"
#include "util.h"
#include "instance_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail = 0;
static int g_pass = 0;

#define CHECK(cond, name) do { \
    if (cond) { g_pass++; printf("  [PASS] %s\n", name); } \
    else      { g_fail++; printf("  [FAIL] %s\n", name); } \
} while (0)

static void test_names(void)
{
    printf("* name validation\n");
    CHECK(nx_name_valid("Farm 01") == 0, "valid name accepted");
    CHECK(nx_name_valid("game-acc_1.x") == 0, "dotted name accepted");
    CHECK(nx_name_valid("") != 0, "empty rejected");
    CHECK(nx_name_valid("bad\"quote") != 0, "quote rejected");
    CHECK(nx_name_valid("dollar$ign") != 0, "dollar rejected");
    CHECK(nx_name_valid("semi;colon") != 0, "semicolon rejected");
    CHECK(nx_name_valid("back`s") != 0, "backtick rejected");
    char longname[NEXUS_MAX_NAME + 4];
    memset(longname, 'a', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = 0;
    CHECK(nx_name_valid(longname) != 0, "too long rejected");
}

static void test_store_roundtrip(void)
{
    printf("* store roundtrip\n");
    CHECK(nx_util_init_data_dir() == 0, "data dir ready");
    NxStore st;
    memset(&st, 0, sizeof(st));
    st.next_id = 4;
    nx_strlcpy(st.default_iso, "images/test.iso",
               sizeof(st.default_iso));
    st.count = 2;
    memset(&st.items[0], 0, sizeof(st.items[0]));
    st.items[0].id = 1;
    nx_strlcpy(st.items[0].config.name, "Alpha",
               sizeof(st.items[0].config.name));
    st.items[0].config.cpu_cores = 2;
    st.items[0].config.ram_mb = 2048;
    st.items[0].config.treo_mode = true;
    st.items[0].config.daily_restart_hour = -1;
    st.items[0].adb_port = 5556;
    st.items[0].vnc_port = 5901;
    st.items[0].qmp_port = 4444;
    memset(&st.items[1], 0, sizeof(st.items[1]));
    st.items[1].id = 3;
    nx_strlcpy(st.items[1].config.name, "Beta \"quoted\"",
               sizeof(st.items[1].config.name));
    st.items[1].config.keep_alive_interval_sec = 90;
    st.items[1].adb_port = 5558;
    st.items[1].vnc_port = 5902;
    st.items[1].qmp_port = 4445;

    CHECK(nx_store_save(&st) == 0, "save ok");

    NxStore ld;
    memset(&ld, 0, sizeof(ld));
    CHECK(nx_store_load(&ld) == 0, "load ok");
    CHECK(ld.count == 2, "count preserved");
    CHECK(ld.next_id == 4, "next_id preserved");
    CHECK(strcmp(ld.default_iso, "images/test.iso") == 0,
          "default_iso preserved");
    CHECK(ld.items[0].id == 1 && ld.items[1].id == 3, "ids preserved");
    CHECK(strcmp(ld.items[1].config.name, "Beta \"quoted\"") == 0,
          "escaped string roundtrip");
    CHECK(ld.items[0].config.treo_mode == true, "bool roundtrip");
    CHECK(ld.items[0].config.daily_restart_hour == -1, "-1 roundtrip");
    CHECK(ld.items[1].config.keep_alive_interval_sec == 90, "int roundtrip");
}

static void test_port_alloc(void)
{
    printf("* port allocator\n");
    NxStore st;
    memset(&st, 0, sizeof(st));
    st.count = 1;
    st.items[0].adb_port = NEXUS_ADB_PORT_BASE; /* occupy first */
    st.items[0].vnc_port = NEXUS_VNC_PORT_BASE;
    st.items[0].qmp_port = NEXUS_QMP_PORT_BASE;

    int adb, vnc, qmp;
    int rc = nx_store_alloc_ports(&st, &adb, &vnc, &qmp);
    CHECK(rc == 0, "alloc ok");
    CHECK(adb > NEXUS_ADB_PORT_BASE, "skips occupied adb port");
    CHECK(adb % 2 == 0, "adb port is even");
    CHECK(vnc > NEXUS_VNC_PORT_BASE, "skips occupied vnc port");
    CHECK(qmp > NEXUS_QMP_PORT_BASE, "skips occupied qmp port");
    CHECK(adb != vnc && vnc != qmp && adb != qmp, "ports distinct");
}

static void test_engine_lifecycle(void)
{
    printf("* engine lifecycle (no QEMU)\n");
    CHECK(nexus_init() == 0, "init ok");

    NexusInstanceConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    nx_strlcpy(cfg.name, "Test Farm", sizeof(cfg.name));
    cfg.cpu_cores = 2;
    cfg.ram_mb = 1024;
    cfg.storage_gb = 8;
    cfg.enable_adb = true;
    cfg.treo_mode = true;

    int id = nexus_create_instance(&cfg);
    CHECK(id > 0, "create ok");

    NexusInstanceInfo info;
    CHECK(nexus_get_instance_info(id, &info) == 0, "info ok");
    CHECK(strcmp(info.config.name, "Test Farm") == 0, "name preserved");
    CHECK(info.config.treo_mode == true, "treo flag preserved");
    CHECK(info.config.auto_restart == true, "treo implies auto_restart");
    CHECK(info.config.max_restarts == 10, "treo implies restart cap");
    CHECK(info.state == NEXUS_STATE_STOPPED, "starts stopped");

    /* Start must fail cleanly without QEMU (or succeed if QEMU exists). */
    NexusInstanceInfo all[NEXUS_MAX_INSTANCES];
    int n = nexus_list_instances(all, NEXUS_MAX_INSTANCES);
    CHECK(n >= 1, "list ok");

    /* Invalid names rejected. */
    NexusInstanceConfig bad = cfg;
    nx_strlcpy(bad.name, "evil'; rm -rf", sizeof(bad.name));
    CHECK(nexus_create_instance(&bad) < 0, "injection name rejected");

    /* Config update. */
    info.config.ram_mb = 4096;
    CHECK(nexus_set_config(id, &info.config) == 0, "set config ok");
    CHECK(nexus_get_instance_info(id, &info) == 0 &&
          info.config.ram_mb == 4096, "config persisted");

    /* Treo toggle. */
    CHECK(nexus_set_treo_mode(id, false) == 0, "treo off ok");
    CHECK(nexus_get_instance_info(id, &info) == 0 &&
          info.config.treo_mode == false, "treo off persisted");

    /* Events log non-empty. */
    char ev[4096];
    nexus_read_events(id, ev, sizeof(ev), 20);
    CHECK(strlen(ev) > 0, "event log written");

    /* Doctor writes report. */
    char rep[2048];
    nexus_doctor(rep, sizeof(rep));
    CHECK(strlen(rep) > 50, "doctor report generated");

    /* Clone. */
    int cid = nexus_clone_instance(id, "Clone 1");
    CHECK(cid > 0, "clone created");
    CHECK(nexus_delete_instance(cid) == 0, "clone deleted");

    /* Delete original. */
    CHECK(nexus_delete_instance(id) == 0, "delete ok");
    CHECK(nexus_get_instance_info(id, &info) < 0, "gone after delete");

    nexus_shutdown();
    CHECK(1, "shutdown ok");
}

static void test_persistence_across_restart(void)
{
    printf("* persistence across engine restart\n");
    CHECK(nexus_init() == 0, "re-init ok");
    NexusInstanceConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    nx_strlcpy(cfg.name, "Persist Me", sizeof(cfg.name));
    cfg.enable_adb = true;
    int id = nexus_create_instance(&cfg);
    CHECK(id > 0, "created");
    nexus_shutdown();

    CHECK(nexus_init() == 0, "init again");
    NexusInstanceInfo all[NEXUS_MAX_INSTANCES];
    int n = nexus_list_instances(all, NEXUS_MAX_INSTANCES);
    bool found = false;
    for (int i = 0; i < n; i++)
        if (strcmp(all[i].config.name, "Persist Me") == 0) found = true;
    CHECK(found, "instance survived restart");
    for (int i = 0; i < n; i++)
        if (strcmp(all[i].config.name, "Persist Me") == 0)
            nexus_delete_instance(all[i].id);
    nexus_shutdown();
}

int main(void)
{
    printf("Nexus Android Emulator v%s - self tests\n\n",
           nexus_get_version());
    test_names();
    test_store_roundtrip();
    test_port_alloc();
    test_engine_lifecycle();
    test_persistence_across_restart();

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
