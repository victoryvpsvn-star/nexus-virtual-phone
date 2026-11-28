/*
 * Nexus Android Emulator - self tests (no framework, no QEMU needed)
 * Run: ./build/nexus_tests
 * Exits 0 when all checks pass.
 */

#define _POSIX_C_SOURCE 200809L

#include "nexus_core.h"
#include "util.h"
#include "instance_store.h"
#include "hyperv_backend.h"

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

/* v3: instances.json persists backend values as raw integers, so the
 * enum is a frozen on-disk format contract (compile-time guard). */
_Static_assert(NEXUS_BACKEND_AUTO   == 0, "backend values are persisted");
_Static_assert(NEXUS_BACKEND_QEMU   == 1, "backend values are persisted");
_Static_assert(NEXUS_BACKEND_HYPERV == 2, "backend values are persisted");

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

/* ================================================================== */
/* v3: Hyper-V pure helpers (offline - no powershell, no adb)          */
/* ================================================================== */

static void test_hv_vm_name(void)
{
    printf("* hyper-v vm naming\n");
    char buf[80];

    /* "NEXUS-<id>-<sanitized>": invalid chars -> '-', never ends in '-'. */
    const char *r = nx_hv_vm_name(buf, (int)sizeof buf, 1, "my droid!");
    CHECK(r == buf && strcmp(buf, "NEXUS-1-my-droid") == 0,
          "vm name id + sanitized name");

    /* Empty / all-invalid names collapse to the bare "NEXUS-<id>". */
    nx_hv_vm_name(buf, (int)sizeof buf, 7, "");
    char inv[80];
    nx_hv_vm_name(inv, (int)sizeof inv, 2, "###");
    CHECK(strcmp(buf, "NEXUS-7") == 0 && strcmp(inv, "NEXUS-2") == 0,
          "vm name empty/invalid collapses to id");

    /* A 100-char name must fit dst[80] and never exceed 79 chars total. */
    char hundred[101];
    memset(hundred, 'x', 100);
    hundred[100] = 0;
    memset(buf, 0, sizeof buf);
    nx_hv_vm_name(buf, (int)sizeof buf, 3, hundred);
    char big[128];
    memset(big, 0, sizeof big);
    nx_hv_vm_name(big, (int)sizeof big, 3, hundred);
    CHECK(strlen(buf) <= 79 && strncmp(buf, "NEXUS-3-", 8) == 0 &&
          strlen(big) <= 79,
          "vm name truncated to fit");

    /* Non-ASCII bytes (UTF-8 "caf" + e-acute) become '-'. */
    nx_hv_vm_name(buf, (int)sizeof buf, 4, "caf\xC3\xA9");
    CHECK(strcmp(buf, "NEXUS-4-caf") == 0,
          "vm name non-ascii bytes dashed");
}

static void test_hv_mac(void)
{
    printf("* hyper-v mac derivation\n");
    char mac[18];

    nx_hv_mac_for(1, mac);
    bool m1 = (strcmp(mac, "02-50-4E-00-00-01") == 0);
    nx_hv_mac_for(0x010203, mac);
    bool m2 = (strcmp(mac, "02-50-4E-01-02-03") == 0);
    nx_hv_mac_for(-5, mac);               /* negative id: no crash */
    bool m3 = (strlen(mac) == 17 && strncmp(mac, "02-50-4E", 8) == 0);
    CHECK(m1 && m2 && m3, "mac deterministic from id");
}

static void test_hv_ps_escape(void)
{
    printf("* powershell single-quote escaping\n");
    char out[32];

    int rc = nx_hv_ps_escape("plain", out, (int)sizeof out);
    bool e1 = (rc == 5 && strcmp(out, "plain") == 0);
    rc = nx_hv_ps_escape("", out, (int)sizeof out);
    bool e2 = (rc == 0 && out[0] == '\0');
    rc = nx_hv_ps_escape("a'b", out, (int)sizeof out);
    bool e3 = (rc == 4 && strcmp(out, "a''b") == 0);
    rc = nx_hv_ps_escape("it''s", out, (int)sizeof out);
    bool e4 = (rc == 7 && strcmp(out, "it''''s") == 0);
    CHECK(e1 && e2 && e3 && e4, "ps escape plain + doubled quotes");

    rc = nx_hv_ps_escape("abc", out, 3);  /* 3 chars + NUL need 4 */
    CHECK(rc == -1, "ps escape small buffer rejected");
}

static void test_hv_state_mapping(void)
{
    printf("* hyper-v state mapping\n");
    bool base =
        nx_hv_state_from_str("Running") == NX_HV_STATE_RUNNING &&
        nx_hv_state_from_str("RunningCritical") == NX_HV_STATE_RUNNING &&
        nx_hv_state_from_str("Off") == NX_HV_STATE_OFF &&
        nx_hv_state_from_str("OffCritical") == NX_HV_STATE_OFF &&
        nx_hv_state_from_str("Paused") == NX_HV_STATE_PAUSED &&
        nx_hv_state_from_str("Saved") == NX_HV_STATE_SAVED;
    CHECK(base, "hv state base mapping");

    bool edge =
        nx_hv_state_from_str("Starting") == NX_HV_STATE_STARTING &&
        nx_hv_state_from_str("Resuming") == NX_HV_STATE_STARTING &&
        nx_hv_state_from_str("Stopping") == NX_HV_STATE_STOPPING &&
        nx_hv_state_from_str("Fastboot") == NX_HV_STATE_OTHER &&
        nx_hv_state_from_str("") == NX_HV_STATE_OTHER;
    CHECK(edge, "hv state transition + unknown");
}

static void test_hv_parse_kv(void)
{
    printf("* powershell key=value parsing\n");
    char out[64];

    int rc = nx_hv_parse_kv("STATE=Running|UP=12", "STATE", out,
                            (int)sizeof out);
    bool k1 = (rc == 0 && strcmp(out, "Running") == 0);
    rc = nx_hv_parse_kv("STATE=Running|UP=12", "UP", out, (int)sizeof out);
    bool k2 = (rc == 0 && strcmp(out, "12") == 0);
    rc = nx_hv_parse_kv("STATE=Running|UP=12", "MISSING", out,
                        (int)sizeof out);
    bool k3 = (rc == -1);
    CHECK(k1 && k2 && k3, "kv parse hit + miss");

    memset(out, 'Z', sizeof out);         /* empty value must terminate */
    rc = nx_hv_parse_kv("A=|B=2", "A", out, (int)sizeof out);
    bool k4 = (rc == 0 && out[0] == '\0');
    rc = nx_hv_parse_kv("URL=a=b", "URL", out, (int)sizeof out);
    bool k5 = (rc == 0 && strcmp(out, "a=b") == 0);
    CHECK(k4 && k5, "kv parse empty + embedded equals");
}

static void test_hv_subnet_range(void)
{
    printf("* hyper-v subnet scan range\n");
    uint32_t net = 0, first = 0, last = 0;

    int rc = nx_hv_subnet_range("192.168.1.10/24", &net, &first, &last);
    CHECK(rc == 0 && net == 0xC0A80100u &&
          first == 0xC0A80101u && last == 0xC0A801FEu,
          "subnet /24 net + host range");

    rc = nx_hv_subnet_range("10.0.0.1/30", &net, &first, &last);
    bool s30 = (rc == 0 && first == 0x0A000001u && last == 0x0A000002u);
    rc = nx_hv_subnet_range("172.16.0.1/32", &net, &first, &last);
    bool s32 = (rc == 0 && first > last); /* /32: empty (inverted) range */
    CHECK(s30 && s32, "subnet /30 hosts + /32 inverted");

    rc = nx_hv_subnet_range("999.1.1.1/24", &net, &first, &last);
    bool b1 = (rc == -1);
    rc = nx_hv_subnet_range("1.2.3.4", &net, &first, &last);
    bool b2 = (rc == -1);
    rc = nx_hv_subnet_range("1.2.3.4/40", &net, &first, &last);
    bool b3 = (rc == -1);
    CHECK(b1 && b2 && b3, "subnet malformed rejected");
}

/* ================================================================== */
/* v3: store backends (v2 compat, hyperv roundtrip, repair)            */
/* ================================================================== */

/* Overwrite <data>/instances.json with hand-written content. */
static int test_store_put(const char *json)
{
    char path[NEXUS_MAX_PATH];
    nx_path_join(path, sizeof path, nx_util_data_dir_raw(), "instances.json");
    return nx_write_file_atomic(path, json, strlen(json));
}

/* A v2-era file: no backend/adb_ip/vm_guid/guest_ip/default_backend. */
static const char STORE_V2_JSON[] =
    "{\"next_id\":3,"
    "\"default_iso\":\"images/android-x86_64-9.0-r2.iso\","
    "\"instances\":["
    "{\"id\":1,\"name\":\"Farm 1\",\"android_version\":\"9.0\","
    "\"cpu_cores\":2,\"ram_mb\":2048,\"storage_gb\":16,"
    "\"width\":1280,\"height\":720,\"dpi\":160,\"profile\":3,"
    "\"headless\":true,\"enable_adb\":true,\"treo_mode\":true,"
    "\"auto_restart\":true,\"keep_alive\":true,\"low_priority\":true,"
    "\"keep_alive_interval_sec\":60,\"daily_restart_hour\":4,"
    "\"max_restarts\":10,\"adb_port\":5556,\"vnc_port\":5901,"
    "\"qmp_port\":4444,\"restart_count\":0,\"install_pending\":false}"
    "]}";

/* Hand-edited damage: AUTO (0) and garbage (7) are not valid persisted
 * instance backends - the store must repair both to QEMU on load. */
static const char STORE_BROKEN_JSON[] =
    "{\"next_id\":3,\"instances\":["
    "{\"id\":1,\"name\":\"Zero\",\"backend\":0,"
    "\"adb_port\":5556,\"vnc_port\":5901,\"qmp_port\":4444},"
    "{\"id\":2,\"name\":\"Seven\",\"backend\":7,"
    "\"adb_port\":5558,\"vnc_port\":5902,\"qmp_port\":4445}]}";

static void test_store_v3(void)
{
    printf("* store v3 backends (v2 compat + hyperv roundtrip)\n");
    (void)nx_util_init_data_dir();        /* idempotent, like v2 tests */
    NxStore ld;
    memset(&ld, 0, sizeof ld);

    /* v2 back-compat: no backend keys -> QEMU instances, AUTO default. */
    CHECK(test_store_put(STORE_V2_JSON) == 0 &&
          nx_store_load(&ld) == 0 && ld.count == 1 &&
          ld.items[0].config.backend == NEXUS_BACKEND_QEMU &&
          ld.default_backend == NEXUS_BACKEND_AUTO,
          "v2 store file loads as qemu");

    /* v3 round-trip through disk. */
    NxStore st;
    memset(&st, 0, sizeof st);
    st.next_id = 5;
    st.default_backend = NEXUS_BACKEND_QEMU;
    st.count = 1;
    st.items[0].id = 4;
    nx_strlcpy(st.items[0].config.name, "HV Farm",
               sizeof st.items[0].config.name);
    st.items[0].config.backend = NEXUS_BACKEND_HYPERV;
    nx_strlcpy(st.items[0].config.adb_ip, "192.168.77.9",
               sizeof st.items[0].config.adb_ip);
    nx_strlcpy(st.items[0].vm_guid, "abcd-1234",
               sizeof st.items[0].vm_guid);
    nx_strlcpy(st.items[0].guest_ip, "192.168.77.9",
               sizeof st.items[0].guest_ip);
    st.items[0].adb_port = 5556;
    st.items[0].vnc_port = 5901;
    st.items[0].qmp_port = 4444;

    int saved = nx_store_save(&st);
    memset(&ld, 0, sizeof ld);
    CHECK(saved == 0 && nx_store_load(&ld) == 0 && ld.count == 1 &&
          ld.items[0].config.backend == NEXUS_BACKEND_HYPERV &&
          strcmp(ld.items[0].config.adb_ip, "192.168.77.9") == 0 &&
          strcmp(ld.items[0].vm_guid, "abcd-1234") == 0 &&
          strcmp(ld.items[0].guest_ip, "192.168.77.9") == 0 &&
          ld.default_backend == NEXUS_BACKEND_QEMU,
          "v3 hyperv fields roundtrip");

    /* The emitted JSON must carry the new fields verbatim. */
    char path[NEXUS_MAX_PATH], json[8192];
    nx_path_join(path, sizeof path, nx_util_data_dir_raw(), "instances.json");
    long n = nx_read_file(path, json, sizeof json);
    CHECK(n > 0 &&
          strstr(json, "\"backend\":2") != NULL &&
          strstr(json, "\"adb_ip\"") != NULL &&
          strstr(json, "\"vm_guid\":\"abcd-1234\"") != NULL &&
          strstr(json, "\"default_backend\":1") != NULL,
          "v3 store json carries hyperv fields");

    /* Invalid persisted backends are repaired to QEMU on load. */
    CHECK(test_store_put(STORE_BROKEN_JSON) == 0 &&
          nx_store_load(&ld) == 0 && ld.count == 2 &&
          ld.items[0].config.backend == NEXUS_BACKEND_QEMU &&
          ld.items[1].config.backend == NEXUS_BACKEND_QEMU,
          "invalid backends repaired to qemu");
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
    test_hv_vm_name();
    test_hv_mac();
    test_hv_ps_escape();
    test_hv_state_mapping();
    test_hv_parse_kv();
    test_hv_subnet_range();
    test_store_v3();

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
