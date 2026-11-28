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
#include "adb_integration.h"
#include "game_boost.h"
#include "input_turbo.h"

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


/* ================================================================== */
/* v3.1 "Mượt": input turbo + raw screencap + fast-shell sanity        */
/* ================================================================== */

static void test_turbo_parsers(void)
{
    printf("* turbo: getevent + wm size parsers\n");

    /* Two devices: a small MT device and the real virtual touchscreen -
     * the parser must prefer the one named "touch" with the bigger max. */
    static const char gev[] =
        "add device 1: /dev/input/event2\n"
        "  name:     \"Virtual tablet\"\n"
        "  events:\n"
        "    ABS (0003): 002f  : value 0, min 0, max 9, fuzz 0, flat 0\n"
        "    ABS (0003): 0035  : value 0, min 0, max 1023, fuzz 0, flat 0\n"
        "    ABS (0003): 0036  : value 0, min 0, max 599, fuzz 0, flat 0\n"
        "add device 2: /dev/input/event5\n"
        "  name:     \"Virtual touchscreen\"\n"
        "  events:\n"
        "    KEY (0001): 014a\n"
        "    ABS (0003): 0035  : value 1231, min 0, max 32767, fuzz 0\n"
        "    ABS (0003): 0036  : value 765, min 0, max 32767, fuzz 0\n"
        "add device 3: /dev/input/event6\n"
        "  name:     \"AT Translated Set 2 keyboard\"\n"
        "  events:\n"
        "    KEY (0001): 0001 0002 0003\n";

    NxTurboInfo t;
    memset(&t, 0, sizeof(t));
    CHECK(nx_turbo_parse_getevent(gev, &t) == 0, "getevent: mt found");
    CHECK(strcmp(t.dev, "/dev/input/event5") == 0,
          "getevent: touchscreen preferred over tablet");
    CHECK(t.max_x == 32767 && t.max_y == 32767, "getevent: hex max parsed");
    CHECK(nx_turbo_ready(&t), "getevent: info ready");

    NxTurboInfo t2;
    memset(&t2, 0, sizeof(t2));
    CHECK(nx_turbo_parse_getevent("add device 1: /dev/input/event2\n"
                                  "  name: \"kbd\"\n"
                                  "  events:\n"
                                  "    KEY (0001): 0001\n", &t2) != 0,
          "getevent: no MT device -> not ready");
    CHECK(!nx_turbo_ready(&t2), "getevent: invalid info rejected");

    int w = 0, h = 0;
    CHECK(nx_turbo_parse_wm_size("Physical size: 1280x720\n", &w, &h) == 0
          && w == 1280 && h == 720, "wm size: physical parsed");
    CHECK(nx_turbo_parse_wm_size("Physical size: 1280x720\n"
                                 "Override size: 800x600\n", &w, &h) == 0
          && w == 800 && h == 600, "wm size: override wins");
    CHECK(nx_turbo_parse_wm_size("garbage", &w, &h) != 0,
          "wm size: garbage rejected");
}

static void test_turbo_builders(void)
{
    printf("* turbo: tap/swipe/key builders\n");

    NxTurboInfo t;
    memset(&t, 0, sizeof(t));
    nx_strlcpy(t.dev, "/dev/input/event5", NX_TURBO_DEV_MAX);
    t.max_x = 32767;
    t.max_y = 32767;
    t.screen_w = 1280;
    t.screen_h = 720;
    t.valid = true;

    char buf[NX_TURBO_CMD_MAX];
    CHECK(nx_turbo_build_tap(buf, sizeof(buf), &t, 640, 360, 0) == 0,
          "tap: built");
    CHECK(strstr(buf, "sendevent /dev/input/event5 3 53 ") != NULL,
          "tap: protocol-B X write");
    CHECK(strstr(buf, "sendevent /dev/input/event5 3 57 -1") != NULL,
          "tap: tracking id release");
    CHECK(strstr(buf, "sendevent /dev/input/event5 0 0 0") != NULL,
          "tap: SYN present");
    CHECK(strstr(buf, "sleep 0.030;") != NULL, "tap: default hold sleep");

    /* scaling: the rightmost pixel of a 1280-wide screen maps to the
     * full evdev range: 1279 * 32767 / (1280-1) == 32767. */
    CHECK(nx_turbo_build_tap(buf, sizeof(buf), &t, 1279, 0, 0) == 0 &&
          strstr(buf, " 3 53 32767;") != NULL,
          "tap: X scaled to evdev max");

    CHECK(nx_turbo_build_swipe(buf, sizeof(buf), &t,
                               100, 500, 1100, 500, 300) == 0,
          "swipe: built");
    CHECK(strstr(buf, "sleep 0.0") != NULL, "swipe: paced with sleeps");
    {
        int syns = 0;
        for (const char *q = buf; (q = strstr(q, " 0 0 0")) != NULL; q++)
            syns++;
        CHECK(syns >= 4, "swipe: multiple SYN groups");
    }

    char code[16];
    CHECK(nx_turbo_build_key(code, sizeof(code), 4) == 0 &&
          strcmp(code, "158") == 0, "key: BACK mapped to 158");
    CHECK(nx_turbo_build_key(code, sizeof(code), 3) == 0 &&
          strcmp(code, "102") == 0, "key: HOME mapped to 102");
    CHECK(nx_turbo_build_key(code, sizeof(code), 999) != 0,
          "key: unmapped rejected (falls back)");

    /* Not-ready info must refuse (engine falls back to plain input). */
    NxTurboInfo bad;
    memset(&bad, 0, sizeof(bad));
    CHECK(nx_turbo_build_tap(buf, sizeof(buf), &bad, 1, 1, 0) != 0,
          "tap: unprobed info refused");
}

static void test_raw_to_bmp(void)
{
    printf("* turbo: raw screencap -> BMP converter\n");

    /* 2x2 RGBA_8888 with a 12-byte header (no colorspace field). */
    unsigned char raw12[12 + 2 * 2 * 4];
    memset(raw12, 0, sizeof(raw12));
    raw12[0] = 2; raw12[4] = 2; raw12[8] = 1;      /* w=2 h=2 fmt=1 */
    /* top-left red, top-right green, bottom-left blue, bottom-right white */
    unsigned char *px = raw12 + 12;
    px[0] = 255; px[1] = 0;   px[2] = 0;   px[3] = 255;
    px[4] = 0;   px[5] = 255; px[6] = 0;   px[7] = 255;
    px[8] = 0;   px[9] = 0;   px[10] = 255; px[11] = 255;
    px[12] = 255; px[13] = 255; px[14] = 255; px[15] = 255;

    char path[NEXUS_MAX_PATH];
    nx_path_join(path, (int)sizeof(path), nx_util_data_dir_raw(),
                 "scap_test12.bmp");
    CHECK(nx_adb_raw_to_bmp(raw12, (long)sizeof(raw12), path) == 0,
          "bmp: RGBA 12-byte header written");

    FILE *f = fopen(path, "rb");
    CHECK(f != NULL, "bmp: file exists");
    if (f) {
        unsigned char b[128];
        size_t n = fread(b, 1, sizeof(b), f);
        fclose(f);
        remove(path);
        /* 2px rows of 24-bit BGR pad to 8 bytes each -> 54 + 2*8 */
        CHECK(n >= 14 + 40 + 16, "bmp: full size (54 + 2 padded rows)");
        CHECK(b[0] == 'B' && b[1] == 'M', "bmp: magic");
        unsigned fsz = b[2] | (b[3] << 8) | (b[4] << 16) | ((unsigned)b[5] << 24);
        CHECK(fsz == 54 + 16, "bmp: file size field");
        /* width/height in BIH */
        unsigned bw = b[18] | (b[19] << 8) | (b[20] << 16) | ((unsigned)b[21] << 24);
        unsigned bh = b[22] | (b[23] << 8) | (b[24] << 16) | ((unsigned)b[25] << 24);
        CHECK(bw == 2 && bh == 2, "bmp: 2x2 dims");
        /* bottom-up: first row = original bottom row (blue, white) */
        CHECK(b[54] == 255 && b[55] == 0 && b[56] == 0,
              "bmp: bottom-left pixel is BGR blue");
        CHECK(b[57] == 255 && b[58] == 255 && b[59] == 255,
              "bmp: bottom-right pixel white");
    }

    /* 16-byte header (with colorspace) must be derived from length. */
    unsigned char raw16[16 + 2 * 2 * 4];
    memcpy(raw16, raw12, 12);
    memset(raw16 + 12, 0, 4);
    memcpy(raw16 + 16, raw12 + 12, 16);
    char path16[NEXUS_MAX_PATH];
    nx_path_join(path16, (int)sizeof(path16), nx_util_data_dir_raw(),
                 "scap_test16.bmp");
    CHECK(nx_adb_raw_to_bmp(raw16, (long)sizeof(raw16), path16) == 0,
          "bmp: 16-byte header derived");
    remove(path16);

    /* RGB_565: 2x2, 2 bytes/px, 12-byte header. */
    unsigned char raw565[12 + 2 * 2 * 2];
    memset(raw565, 0, sizeof(raw565));
    raw565[0] = 2; raw565[4] = 2; raw565[8] = 3;      /* fmt=3 */
    /* full red pixel: r5=31 g6=0 b5=0 -> 0xF800 LE */
    raw565[12] = 0x00; raw565[13] = 0xF8;
    char path565[NEXUS_MAX_PATH];
    nx_path_join(path565, (int)sizeof(path565), nx_util_data_dir_raw(),
                 "scap_test565.bmp");
    CHECK(nx_adb_raw_to_bmp(raw565, (long)sizeof(raw565), path565) == 0,
          "bmp: RGB_565 written");
    f = fopen(path565, "rb");
    if (f) {
        unsigned char b[128];
        size_t n = fread(b, 1, sizeof(b), f);
        fclose(f);
        remove(path565);
        /* 565 full red at TOP-left: BMP is bottom-up, so the top row is
         * the LAST 8 bytes (offset 62); BGR(0,0,255) at b[62..64].
         * r5=31 -> r8 = (31<<3)|(31>>2) = 255. */
        CHECK(n >= 70 && b[62] == 0 && b[63] == 0 && b[64] == 255,
              "bmp: 565 red -> BGR(0,0,255)");
    } else {
        CHECK(false, "bmp: 565 file exists");
    }

    /* Garbage lengths must be rejected, never produce a broken file. */
    CHECK(nx_adb_raw_to_bmp(raw12, 20, path) != 0, "bmp: short buffer rejected");
    CHECK(nx_adb_raw_to_bmp(raw12, (long)sizeof(raw12), "") != 0,
          "bmp: empty path rejected");
}

static void test_fsh_sanity(void)
{
    printf("* turbo: fast-shell channel sanity (no adb)\n");

    /* Without a real adb the channel must fail FAST and predictably -
     * never hang, never crash. (nx_adb_init scans PATH + data dir; the
     * test environment has no adb, so g_adb_exe stays empty.) */
    CHECK(nx_fsh_open("127.0.0.1:5556") != 0,
          "fsh: open without adb fails");
    CHECK(!nx_fsh_alive("127.0.0.1:5556"), "fsh: not alive");
    CHECK(nx_fsh_send("127.0.0.1:5556", "echo hi", NULL, 0, 1000) == -110
          || nx_fsh_send("127.0.0.1:5556", "echo hi", NULL, 0, 1000) == -101,
          "fsh: send on dead channel -> -110/-101");
    CHECK(nx_fsh_send("127.0.0.1:5556", "line1\nline2", NULL, 0, 1000) == -101,
          "fsh: multiline command rejected");
    nx_fsh_close_all();                            /* must not crash */
    CHECK(1, "fsh: close_all on empty state ok");
}

static void test_store_turbo_fields(void)
{
    printf("* store v3.1 turbo fields roundtrip\n");

    NxStore st;
    memset(&st, 0, sizeof(st));
    st.next_id = 7;
    st.count = 1;
    memset(&st.items[0], 0, sizeof(st.items[0]));
    st.items[0].id = 6;
    nx_strlcpy(st.items[0].config.name, "TurboFarm",
               sizeof(st.items[0].config.name));
    st.items[0].config.input_turbo = true;
    nx_strlcpy(st.items[0].turbo_dev, "/dev/input/event5",
               sizeof(st.items[0].turbo_dev));
    st.items[0].turbo_max_x = 32767;
    st.items[0].turbo_max_y = 32767;
    st.items[0].screen_w = 1280;
    st.items[0].screen_h = 720;
    st.items[0].adb_port = 5556;
    st.items[0].vnc_port = 5901;
    st.items[0].qmp_port = 4444;

    CHECK(nx_store_save(&st) == 0, "turbo store: save ok");

    NxStore ld;
    memset(&ld, 0, sizeof(ld));
    CHECK(nx_store_load(&ld) == 0, "turbo store: load ok");
    CHECK(ld.count == 1 && ld.items[0].id == 6, "turbo store: instance back");
    CHECK(ld.items[0].config.input_turbo == true, "turbo store: switch back");
    CHECK(strcmp(ld.items[0].turbo_dev, "/dev/input/event5") == 0,
          "turbo store: device back");
    CHECK(ld.items[0].turbo_max_x == 32767 && ld.items[0].screen_w == 1280,
          "turbo store: extents back");
}


static void test_turbo_engine_api(void)
{
    printf("* turbo: engine API (regression: v3.1.0 deadlock)\n");

    CHECK(nexus_init() == 0, "turbo api: engine init");

    NexusInstanceConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    nx_strlcpy(cfg.name, "TurboApi", sizeof(cfg.name));
    cfg.cpu_cores = 1;
    cfg.ram_mb = 512;
    cfg.storage_gb = 4;
    cfg.width = 720;
    cfg.height = 1280;
    cfg.dpi = 160;
    cfg.enable_adb = true;
    int id = nexus_create_instance(&cfg);
    CHECK(id >= 1, "turbo api: instance created");

    /* v3.1.0 shipped a double-LOCK() in nexus_set_turbo that deadlocked
     * Linux on the first toggle; both toggles below MUST return. */
    CHECK(nexus_get_turbo(id) == 1, "turbo api: default ON for new instances");
    CHECK(nexus_set_turbo(id, 0) == 0, "turbo api: off returns (no deadlock)");
    CHECK(nexus_get_turbo(id) == 0, "turbo api: off persisted");
    CHECK(nexus_set_turbo(id, 1) == 0, "turbo api: on returns (no deadlock)");
    CHECK(nexus_get_turbo(id) == 1, "turbo api: on persisted");

    /* Probe cache cleared by 'off' (re-probe on next on/start). */
    {
        NexusInstanceInfo info;
        CHECK(nexus_get_instance_info(id, &info) == 0, "turbo api: info ok");
        CHECK(info.turbo_dev[0] == '\0', "turbo api: cache cleared by off");
    }

    /* Input on a stopped instance fails cleanly (no adb) - and must not
     * disturb the turbo state. */
    CHECK(nexus_input_tap(id, 100, 100) != 0, "turbo api: tap fails w/o adb");
    CHECK(nexus_get_turbo(id) == 1, "turbo api: state survives failed input");

    /* Unknown instance. */
    CHECK(nexus_get_turbo(9999) == -1, "turbo api: unknown id -> -1");
    CHECK(nexus_set_turbo(9999, 1) == -1, "turbo api: set unknown -> -1");

    CHECK(nexus_delete_instance(id) == 0, "turbo api: cleanup");
    nexus_shutdown();
}

/* ================================================================== */
/* v3.2 Game Boost / snapshots                                         */
/* ================================================================== */

static void test_boost_helpers(void)
{
    printf("* boost helpers (v3.2)\n");

    const char *on  = nx_boost_guest_script(1);
    const char *off = nx_boost_guest_script(0);

    CHECK(on && off && on != off, "boost: on/off scripts differ");
    CHECK(strstr(on, "window_animation_scale 0") != NULL,
          "boost on: window animations off");
    CHECK(strstr(on, "transition_animation_scale 0") != NULL,
          "boost on: transition animations off");
    CHECK(strstr(on, "animator_duration_scale 0") != NULL,
          "boost on: animator duration off");
    CHECK(strstr(on, "dumpsys deviceidle disable") != NULL,
          "boost on: doze disabled");
    CHECK(strstr(on, "stay_on_while_plugged_in 7") != NULL,
          "boost on: screen stays awake");
    CHECK(strstr(off, "window_animation_scale 1") != NULL,
          "boost off: animations restored");
    CHECK(strstr(off, "dumpsys deviceidle enable") != NULL,
          "boost off: doze restored");
    CHECK(strstr(on, "exit") == NULL && strstr(off, "exit") == NULL,
          "boost: scripts never exit the fast-shell channel");

    /* loadavg parser */
    double l1 = -1;
    CHECK(nx_boost_parse_loadavg("0.52 0.58 0.59 2/543 12345", &l1) == 0
          && l1 > 0.519 && l1 < 0.521, "loadavg: real line parsed");
    CHECK(nx_boost_parse_loadavg("  1.05 2.10 3.15 1/2 3", &l1) == 0
          && l1 > 1.049 && l1 < 1.051, "loadavg: leading spaces ok");
    CHECK(nx_boost_parse_loadavg("garbage", &l1) == -1,
          "loadavg: garbage rejected");
    CHECK(nx_boost_parse_loadavg("-1.0 0.0 0.0 1/1 1", &l1) == -1,
          "loadavg: negative rejected");
    CHECK(nx_boost_parse_loadavg(NULL, &l1) == -1,
          "loadavg: NULL safe");

    /* meminfo parser */
    uint64_t kb = 0;
    CHECK(nx_boost_parse_mem_kb("MemAvailable:  123456 kB", "MemAvailable",
                                &kb) == 0 && kb == 123456,
          "meminfo: MemAvailable kB");
    CHECK(nx_boost_parse_mem_kb("MemAvailable: 7", "MemAvailable", &kb) == 0
          && kb == 7, "meminfo: no suffix tolerated");
    CHECK(nx_boost_parse_mem_kb("MemFree:       1024 kB",
                                "MemAvailable", &kb) == -1,
          "meminfo: wrong key rejected");
    CHECK(nx_boost_parse_mem_kb("MemAvailable: not-a-number",
                                "MemAvailable", &kb) == -1,
          "meminfo: bad value rejected");
}

static void test_snap_helpers(void)
{
    printf("* snapshot helpers (v3.2)\n");

    /* tag validation */
    CHECK(nx_snap_name_valid("before-boss") == 0, "snap tag: normal ok");
    CHECK(nx_snap_name_valid("lv.1_start") == 0, "snap tag: dot ok");
    CHECK(nx_snap_name_valid("a") == 0, "snap tag: 1 char ok");
    CHECK(nx_snap_name_valid("") != 0, "snap tag: empty rejected");
    CHECK(nx_snap_name_valid("-flag") != 0, "snap tag: leading '-' rejected");
    CHECK(nx_snap_name_valid("has space") != 0, "snap tag: space rejected");
    CHECK(nx_snap_name_valid("quo'te") != 0, "snap tag: quote rejected");
    CHECK(nx_snap_name_valid("back\\slash") != 0,
          "snap tag: backslash rejected");
    CHECK(nx_snap_name_valid("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") != 0,
          "snap tag: 33 chars rejected");  /* 33 a's > 32 */

    /* JSON unescape */
    char u[64];
    int n = nx_snap_json_unescape("a\\nb\\tc\\rd", u, (int)sizeof(u));
    CHECK(n == 7 && strcmp(u, "a\nb\tc\rd") == 0,
          "unescape: \\\\n \\\\t \\\\r");
    n = nx_snap_json_unescape("q\\\"w\\\\e", u, (int)sizeof(u));
    CHECK(n == 5 && strcmp(u, "q\"w\\e") == 0,
          "unescape: quote and backslash");
    n = nx_snap_json_unescape("0123456789", u, 4);
    CHECK(n == 3 && u[3] == '\0', "unescape: truncation stays bounded");

    /* QMP return extraction */
    char val[128];
    CHECK(nx_snap_extract_return(
              "{\"return\": \"hello\\nworld\"}", val,
              (int)sizeof(val)) == 0 && strcmp(val, "hello\\nworld") == 0,
          "extract: escaped value preserved");
    CHECK(nx_snap_extract_return("{\"return\": \"\"}", val,
                                 (int)sizeof(val)) == 0 && val[0] == '\0',
          "extract: empty value ok");
    CHECK(nx_snap_extract_return(
              "{\"error\": {\"class\": \"GenericError\"}}", val,
              (int)sizeof(val)) == -1,
          "extract: error line rejected");
    CHECK(nx_snap_extract_return(NULL, val, (int)sizeof(val)) == -1,
          "extract: NULL safe");

    /* HMP "info snapshots" parsing (real QEMU table shape) */
    static const char *k_hmp =
        "List of snapshots present on all disks:\n"
        "    ID        TAG                 VM SIZE                DATE       VM CLOCK\n"
        "     1        before-boss             47M 2026-11-28 12:00:00   00:04:12.327\n"
        "     2        after.raid              0B 2026-11-28 12:30:00   00:07:55.101\n";
    char names[8][40];
    int cnt = nx_snap_parse_list(k_hmp, names, 8);
    CHECK(cnt == 2, "parse list: 2 snapshots found");
    CHECK(cnt >= 1 && strcmp(names[0], "before-boss") == 0,
          "parse list: row 1 tag");
    CHECK(cnt >= 2 && strcmp(names[1], "after.raid") == 0,
          "parse list: row 2 tag");

    cnt = nx_snap_parse_list("There is no snapshot available.", names, 8);
    CHECK(cnt == 0, "parse list: no snapshots -> 0");

    /* duplicate tags across devices collapse to one */
    cnt = nx_snap_parse_list(
        "     1        keep_me                47M 2026-01-01 00:00:00   00:00:01.000\n"
        "     1        keep_me                47M 2026-01-01 00:00:00   00:00:01.000\n",
        names, 8);
    CHECK(cnt == 1, "parse list: duplicates deduped");

    /* JSON-escaped variant (what QMP actually returns) */
    cnt = nx_snap_parse_list(
        "List of snapshots present on all disks:\\n"
        "    ID        TAG                 VM SIZE\\n"
        "     1        escaped-tag            47M\\n",
        names, 8);
    CHECK(cnt == 1 && strcmp(names[0], "escaped-tag") == 0,
          "parse list: escaped input unescaped internally");

    /* max_names cap */
    cnt = nx_snap_parse_list(
        "     1        s1        0B\\n"
        "     2        s2        0B\\n"
        "     3        s3        0B\\n",
        names, 2);
    CHECK(cnt == 2, "parse list: capped at max_names");

    /* QEMU 10 format: the ID column is "--" instead of a number */
    cnt = nx_snap_parse_list(
        "List of snapshots present on all disks:\n"
        "ID      TAG               VM_SIZE                DATE        VM_CLOCK     ICOUNT\n"
        "--      qemu10-tag        142 MiB 2026-11-28 09:40:04  0000:01:01.227         --\n",
        names, 8);
    CHECK(cnt == 1 && strcmp(names[0], "qemu10-tag") == 0,
          "parse list: QEMU 10 '--' id format");

    CHECK(nx_snap_parse_list(NULL, names, 8) == -1,
          "parse list: NULL safe");
}

static void test_boost_engine_api(void)
{
    printf("* boost/snapshot: engine API (v3.2)\n");

    CHECK(nexus_init() == 0, "boost api: engine init");

    NexusInstanceConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    nx_strlcpy(cfg.name, "BoostApi", sizeof(cfg.name));
    cfg.cpu_cores = 1;
    cfg.ram_mb = 512;
    cfg.storage_gb = 4;
    cfg.width = 720;
    cfg.height = 1280;
    cfg.dpi = 160;
    cfg.enable_adb = true;
    int id = nexus_create_instance(&cfg);
    CHECK(id >= 1, "boost api: instance created");

    /* boost flag lifecycle */
    CHECK(nexus_get_boost(id) == 0, "boost api: default OFF");
    CHECK(nexus_set_boost(id, 1) == 0, "boost api: on ok");
    CHECK(nexus_get_boost(id) == 1, "boost api: on persisted");
    CHECK(nexus_set_boost(id, 0) == 0, "boost api: off ok");
    CHECK(nexus_get_boost(id) == 0, "boost api: off persisted");
    CHECK(nexus_set_boost(id, 2) == -1, "boost api: bad value -> -1");
    CHECK(nexus_set_boost(9999, 1) == -1, "boost api: unknown id -> -1");
    CHECK(nexus_get_boost(9999) == -1, "boost api: get unknown -> -1");

    /* the flag must be in the persisted store file */
    {
        char path[NEXUS_MAX_PATH];
        char line[600];
        FILE *f;
        int found = 0;
        nx_path_join(path, (int)sizeof(path), nexus_get_data_dir(),
                     "instances.json");
        nexus_set_boost(id, 1);
        f = fopen(path, "r");
        if (f) {
            while (fgets(line, (int)sizeof(line), f)) {
                if (strstr(line, "\"game_boost\":true")) {
                    found = 1;
                    break;
                }
            }
            fclose(f);
        }
        CHECK(found == 1, "boost api: flag written to instances.json");
    }

    /* snapshots on a STOPPED instance: save must fail cleanly, list is
     * engine-side ok to attempt but returns 0/-1, invalid tags -1 */
    CHECK(nx_snap_name_valid("ok") == 0, "boost api: tag validator alive");
    CHECK(nexus_snapshot_save(id, "stopped-shot") == -1,
          "snapshot: save on stopped instance -> -1");
    CHECK(nexus_snapshot_save(id, "bad tag!") == -1,
          "snapshot: invalid tag -> -1 (save)");
    CHECK(nexus_snapshot_load(id, "no such") == -1,
          "snapshot: load on stopped instance -> -1");
    CHECK(nexus_snapshot_delete(id, "x") == -1,
          "snapshot: delete on stopped qemu -> -1");
    CHECK(nexus_snapshot_save(9999, "x") == -1,
          "snapshot: unknown id -> -1");

    /* perf report works even on a stopped instance (bounded output) */
    char rep[1024];
    CHECK(nexus_perf_report(id, rep, (int)sizeof(rep)) == 0,
          "perf: report generated");
    CHECK(strstr(rep, "game boost") != NULL, "perf: boost state in report");
    CHECK(nexus_perf_report(9999, rep, (int)sizeof(rep)) == -1,
          "perf: unknown id -> -1");
    CHECK(nexus_perf_report(id, NULL, 0) == -1, "perf: NULL out -> -1");

    CHECK(nexus_delete_instance(id) == 0, "boost api: cleanup");
    nexus_shutdown();
}

static void test_cmdline_parser(void);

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
    test_turbo_parsers();
    test_turbo_builders();
    test_raw_to_bmp();
    test_fsh_sanity();
    test_store_turbo_fields();
    test_turbo_engine_api();
    test_boost_helpers();
    test_snap_helpers();
    test_boost_engine_api();
    test_cmdline_parser();

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* v3.3: nx_cmdline_to_argv (the "GUI never opens" fix)               */
/* ------------------------------------------------------------------ */

static void check_argv(const char *line, int want_argc, const char **want,
                       const char *label)
{
    char *argv[16];
    char buf[512];
    int argc = nx_cmdline_to_argv(line, argv, 16, buf, sizeof(buf));
    int ok = (argc == want_argc);
    int i;

    for (i = 0; ok && i < want_argc; i++) {
        if (strcmp(argv[i], want[i]) != 0) ok = 0;
    }
    CHECK(ok, label);
}

static void test_cmdline_parser(void)
{
    printf("* cmdline parser (v3.3 GUI fix)\n");
    {
        const char *w1[] = { "prog" };
        const char *w2[] = { "prog", "list" };
        const char *w3[] = { "prog", "start", "3", "--json" };
        const char *w4[] = { "prog", "create", "My Farm 01" };
        const char *w5[] = { "prog", "a\"b" };
        const char *w6[] = { "prog", "" };
        const char *w7[] = { "C:\\path with space\\nexus.exe" };
        const char *w8[] = { "prog", "--gui" };

        check_argv("prog", 1, w1, "single token");
        check_argv("prog list", 2, w2, "one arg");
        check_argv("  prog   start 3   --json  ", 4, w3, "extra whitespace");
        check_argv("prog create \"My Farm 01\"", 3, w4, "quoted spaces");
        check_argv("\"C:\\path with space\\nexus.exe\"", 1, w7,
                   "quoted exe path (Launch-GUI style)");
        check_argv("prog a\\\"b", 2, w5, "escaped quote");
        check_argv("prog \"\"", 2, w6, "empty quoted arg");
        check_argv("prog --gui", 2, w8, "gui flag parsed");
    }
    {
        /* MSVCRT backslash rules around quotes */
        char *argv[16];
        char buf[512];
        int argc = nx_cmdline_to_argv("prog a\\\\\"b c\\\\\" d", argv, 16,
                                      buf, sizeof(buf));
        CHECK(argc == 3 && strcmp(argv[1], "a\\b c\\") == 0 &&
              strcmp(argv[2], "d") == 0,
              "2n+1 backslashes before quote");
    }
    {
        /* overflow safety */
        char *argv[2];
        char buf[8];
        CHECK(nx_cmdline_to_argv("a b c d", argv, 2, buf, sizeof(buf)) == -1,
              "argv overflow rejected");
        CHECK(nx_cmdline_to_argv(NULL, argv, 2, buf, sizeof(buf)) == 0,
              "NULL cmdline -> argc 0");
        CHECK(nx_cmdline_to_argv("prog", NULL, 2, buf, sizeof(buf)) == -1 &&
              nx_cmdline_to_argv("prog", argv, 2, NULL, 8) == -1,
              "NULL out params rejected");
    }
}
