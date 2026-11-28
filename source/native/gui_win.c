#ifdef _WIN32
/*
 * =====================================================================
 * Nexus Android Emulator v3.0.0 - Win32 GUI (gui_win.c)
 * =====================================================================
 *
 * Dark-themed native front end for the Nexus engine. The whole file is
 * one big `#ifdef _WIN32`, so the Linux build of the combined
 * `nexus-gui` target compiles it to an empty translation unit.
 *
 * v1 bugs that are deliberately fixed here (see soul-src v1 main.c):
 *   - v1 "create dialog" was an empty in-memory DLGTEMPLATE that never
 *     contained any controls -> dead UI. v2 builds a real popup window
 *     with live EDIT/COMBO/CHECKBOX controls, validates the name with
 *     nx_name_valid() and calls nexus_create_instance().
 *   - v1 WM_TIMER rebuilt the whole ListView every 2 s (flicker + lost
 *     selection). v2 keeps a shadow copy of the last rendered rows and
 *     only rewrites cells whose text actually changed; a full rebuild
 *     happens only when the instance count changes, and the selection
 *     is restored by instance id afterwards.
 *   - v1 start button froze the UI (engine used system()). v2 relies on
 *     the v2 engine spawning QEMU via argv arrays, so actions return
 *     immediately; WM_TIMER keeps the metrics fresh.
 *   - v1 state table had 6 entries for a 7-state enum (out-of-bounds
 *     read for RESTARTING). v2 bounds-checks the index.
 *
 * v3 (dual backend) additions in this file:
 *   - Instance list: compact "Backend" column (nexus_backend_name()).
 *   - Second toolbar row: Console / ADB Rescan / Eject ISO / Hyper-V
 *     Status / Enable Hyper-V - direct engine v3 API calls; the engine
 *     does any process spawning (vmconnect, powershell, adb), never us.
 *   - Create dialog: backend COMBO (Auto / QEMU / Hyper-V; AUTO is legal
 *     at creation, the engine resolves and persists the concrete one)
 *     plus an optional manual "ADB IP (Hyper-V)" endpoint with IPv4
 *     shape validation.
 *   - Status bar: "guest ip: <ip>" while a Hyper-V instance with a
 *     discovered guest IP is selected.
 *
 * v3.1 (smoothness): adaptive refresh timer - 1.2 s ticks while any VM
 *   is RUNNING, 4 s when idle (initial arm 1.5 s); the row diff logic
 *   itself is unchanged.
 *
 * Rules honored:
 *   - C11 + plain Win32, ANSI (A-suffix) APIs everywhere.
 *   - Only the public nexus_* API + util.h helpers; no engine internals.
 *   - No printf, no system(), no popen(); all formatting via nx_snfmt().
 *   - Every function is static except gui_run().
 *   - All GDI objects are created in gui_run() and deleted in gui_run()
 *     after the message loop (never while the window may still paint).
 * =====================================================================
 */

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601        /* Windows 7+; must precede windows.h */
#endif
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <commctrl.h>              /* ListView, InitCommonControlsEx      */
#include <shellapi.h>              /* ShellExecuteA                       */

#include <string.h>                /* memset / memcpy / strcmp            */
#include <stdlib.h>                /* atoi                                */
#include <stdio.h>                 /* fopen (bootstrap trace log)         */

#include "nexus_core.h"
#include "util.h"

/* ARRAYSIZE ships in mingw-w64's winnt.h; the guarded fallback keeps
 * older MinGW flavors (mingw.org w32api) compiling this file first try. */
#ifndef ARRAYSIZE
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

/* ------------------------------------------------------------------ */
/* Identifiers                                                         */
/* ------------------------------------------------------------------ */

#define NEXUS_WND_CLASS   "NexusAndroidWnd"   /* main frame               */
#define NEXUS_DLG_CLASS   "NexusDlgWnd"       /* create/clone popup       */

/* toolbar buttons (spec: 1001..1011, in this order) */
#define IDB_NEW        1001
#define IDB_START      1002
#define IDB_STOP       1003
#define IDB_RESTART    1004
#define IDB_DELETE     1005
#define IDB_CLONE      1006
#define IDB_SCREENSHOT 1007
#define IDB_TREO       1008
#define IDB_START_ALL  1009
#define IDB_STOP_ALL   1010
#define IDB_DOCTOR     1011

/* v3 backend action buttons: second toolbar row, 1012..1018 */
#define IDB_CONSOLE       1012    /* console: vmconnect / VNC info       */
#define IDB_ADB_RESCAN    1013    /* Hyper-V guest ADB re-discovery      */
#define IDB_EJECT_ISO     1014    /* eject the Hyper-V install ISO       */
#define IDB_HYPERV_STATUS 1015    /* read-only environment report        */
#define IDB_HYPERV_ENABLE 1016    /* elevated feature enablement (UAC)   */
#define IDB_BOOST         1017    /* v3.2 Game Boost toggle              */
#define IDB_PERF          1018    /* v3.2 live perf snapshot             */

#define IDC_LIST       1100        /* instance ListView                   */
#define IDT_REFRESH    2001        /* adaptive refresh timer (v3.1)       */

/* main window metrics */
#define NEXUS_MAIN_W   980
#define NEXUS_MAIN_H   640
#define LIST_TOP       132         /* y of the ListView (below toolbar 2) */
#define NEXUS_NCOLS    11          /* ID..Treo + Backend (v3)             */

/* ------------------------------------------------------------------ */
/* Dark theme                                                          */
/* ------------------------------------------------------------------ */

#define COL_BG        RGB(16, 16, 24)      /* window background          */
#define COL_CARD      RGB(26, 26, 38)      /* cards / list / edit fields */
#define COL_ACCENT    RGB(99, 102, 241)    /* brand accent               */
#define COL_TEXT      RGB(236, 238, 245)   /* primary text               */
#define COL_DIM       RGB(150, 152, 170)   /* secondary text             */
#define COL_LIST_TEXT RGB(228, 230, 240)   /* ListView text              */

/* ------------------------------------------------------------------ */
/* Global GUI state (single-threaded: everything runs on the GUI thread) */
/* ------------------------------------------------------------------ */

static HINSTANCE g_hInst;                  /* WinMain instance            */
static HWND  g_hwnd_main;                  /* main frame                  */
static HWND  g_hwnd_list;                  /* instance ListView           */
static HWND  g_hwnd_status;                /* bottom status text          */
static HWND  g_hwnd_title;                 /* header label (accent color) */
static HWND  g_hwnd_subtitle;              /* header label (dim color)    */

static HBRUSH g_brush_bg;                  /* COL_BG solid brush          */
static HBRUSH g_brush_card;                /* COL_CARD solid brush        */
static HFONT  g_font_ui;                   /* Segoe UI 16 px              */
static HFONT  g_font_title;                /* Segoe UI 24 px bold         */

/* ---- shadow copy of the last rendered ListView rows (flicker fix) -- */

typedef struct {
    int  id;                              /* stable engine id            */
    char idtxt[16];                       /* "%d" of id (column 0)       */
    char name[NEXUS_MAX_NAME];            /* column 1                    */
    char state[16];                       /* column 2                    */
    char cpu[16];                         /* column 3  live %            */
    char ram[24];                         /* column 4  live MB           */
    char uptime[24];                      /* column 5  "1h 23m"          */
    char restarts[12];                    /* column 6                    */
    char adb[12];                         /* column 7  port or "-"       */
    char vnc[12];                         /* column 8  port or "-"       */
    char treo[8];                         /* column 9  "On"/"Off"        */
    char backend[16];                     /* column 10 "qemu"/"hyperv"   */
} RowShadow;

static RowShadow g_shadow[NEXUS_MAX_INSTANCES];
static int       g_shadow_count;           /* rows currently displayed    */

/* ---- create/clone dialog state ------------------------------------- */

#define DLG_MODE_CREATE 1                  /* full instance form          */
#define DLG_MODE_CLONE  2                  /* name-only prompt            */

enum {
    CTL_NAME = 0,                          /* instance name EDIT          */
    CTL_CPU, CTL_RAM, CTL_DISK, CTL_RES, CTL_PROFILE,   /* COMBOs        */
    CTL_CHK_HEADLESS, CTL_CHK_ADB, CTL_CHK_TREO, CTL_CHK_LOWP, /* CHECKBOX*/
    CTL_KEEPALIVE,                         /* seconds EDIT (numeric)      */
    CTL_HOUR,                              /* daily restart COMBO         */
    CTL_BACKEND,                           /* v3 backend COMBO            */
    CTL_ADBIP,                             /* v3 ADB IP EDIT (Hyper-V)    */
    CTL_COUNT
};

static int   g_dlg_mode;
static HWND  g_dlg_hwnd;                   /* popup window                 */
static int   g_dlg_active;                 /* nested message loop flag     */
static int   g_dlg_ok;                     /* user pressed Create/Clone    */
static char  g_dlg_name[NEXUS_MAX_NAME];   /* validated result name        */
static char  g_dlg_default_name[NEXUS_MAX_NAME];
static HWND  g_ctl[CTL_COUNT];             /* control table (spec req.)    */

/* ---- v3.1 background engine init (fixes "open shows nothing") ------- */
#define NEXUS_WM_INITDONE  (WM_APP + 1)    /* wParam: 1 ok / 0 failed      */
#define NEXUS_WM_ASYNCDONE (WM_APP + 2)    /* doctor / hyperv report ready */

static volatile LONG g_engine_ready = 0;   /* set when nexus_init() ok     */
static volatile LONG g_init_result = 0;    /* 0 running / 1 ok / 2 failed
                                            * (set by the thread itself so
                                            * WM_DESTROY works even when the
                                            * posted message was lost)      */
static HANDLE  g_init_thread = NULL;       /* background init thread       */
static HANDLE  g_async_thread = NULL;      /* v3.1.1: report worker (joined
                                            * at exit so nexus_shutdown()
                                            * never races a PowerShell call)*/

/* ---- v3.1 async report worker (Doctor / Hyper-V status) ------------- */
/* Both run multiple PowerShell probes (seconds each). Running them on the
 * GUI thread froze the whole window for 5-15 s - now a worker fills this
 * struct and posts NEXUS_WM_ASYNCDONE; the GUI thread shows the box. */
enum { GUI_ASYNC_DOCTOR = 0, GUI_ASYNC_HVSTATUS = 1, GUI_ASYNC_PERF = 2 };
typedef struct {
    int  kind;
    int  id;                              /* instance id (PERF)        */
    int  rc;
    char buf[8192];
} GuiAsync;
static GuiAsync          g_async;
static volatile LONG     g_async_busy = 0;

/* ---- v3.1 bootstrap trace ------------------------------------------ */
/* Millisecond-stamped steps into <data>/logs/gui-boot.log. If a user ever
 * reports "it does not open" again, this file says exactly where it
 * stopped (window creation, engine init, first refresh). */
static uint64_t g_boot_ms = 0;
static void gui_boot_log(const char *step)
{
    char dir[NEXUS_MAX_PATH];
    const char *dd = nx_util_data_dir_raw();
    if (!dd || !dd[0]) {
        /* v3.1 runs BEFORE nexus_init(), so the data dir may not exist
         * yet - create it (idempotent) or the early boot steps this log
         * exists for would be silently dropped. */
        if (nx_util_init_data_dir() != 0)
            return;
        dd = nx_util_data_dir_raw();
        if (!dd || !dd[0])
            return;
    }
    nx_path_join(dir, (int)sizeof(dir), dd, "logs");
    nx_mkdir_p(dir);
    char path[NEXUS_MAX_PATH];
    nx_path_join(path, (int)sizeof(path), dir, "gui-boot.log");
    FILE *f = fopen(path, "a");
    if (!f)
        return;
    uint64_t now = nx_time_ms();
    if (g_boot_ms == 0)
        g_boot_ms = now;
    fprintf(f, "[%6llu.%03llu s] %s\n",
            (unsigned long long)((now - g_boot_ms) / 1000),
            (unsigned long long)((now - g_boot_ms) % 1000), step);
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* Static tables                                                       */
/* ------------------------------------------------------------------ */

/* All seven v2 states, index == enum value (fixes v1's OOB bug). */
static const char k_state_names[7][12] = {
    "Stopped", "Starting", "Running", "Paused", "Stopping", "Error", "Restarting"
};

/* ListView columns: ID, Name, Status, CPU, RAM, Uptime, Restarts, ADB,
 * VNC, Treo + Backend (v3: compact "qemu"/"hyperv" tag). */
static const int   k_col_widths[NEXUS_NCOLS] = { 45, 180, 90, 70, 80, 110, 70, 70, 70, 50, 60 };
static const char *k_col_names[NEXUS_NCOLS]  = {
    "ID", "Name", "Status", "CPU", "RAM", "Uptime", "Restarts", "ADB", "VNC", "Treo", "Backend"
};

/* Toolbar: label, control id, width in px (placed left to right, 6 px gap). */
typedef struct { const char *label; int id; int w; } ToolbarItem;

static const ToolbarItem k_toolbar[] = {
    { "New",         IDB_NEW,        72 },
    { "Start",       IDB_START,      62 },
    { "Stop",        IDB_STOP,       58 },
    { "Restart",     IDB_RESTART,    76 },
    { "Delete",      IDB_DELETE,     66 },
    { "Clone",       IDB_CLONE,      64 },
    { "Screenshot",  IDB_SCREENSHOT, 98 },
    { "Treo On/Off", IDB_TREO,      104 },
    { "Start All",   IDB_START_ALL,  84 },
    { "Stop All",    IDB_STOP_ALL,   82 },
    { "Doctor",      IDB_DOCTOR,     70 },
};

/* v3 backend actions: second toolbar row, same factory and spacing. */
static const ToolbarItem k_toolbar2[] = {
    { "Boost",          IDB_BOOST,         72 },
    { "Perf",           IDB_PERF,          64 },
    { "Console",        IDB_CONSOLE,       80 },
    { "ADB Rescan",     IDB_ADB_RESCAN,   102 },
    { "Eject ISO",      IDB_EJECT_ISO,     92 },
    { "Hyper-V Status", IDB_HYPERV_STATUS,134 },
    { "Enable Hyper-V", IDB_HYPERV_ENABLE,134 },
};

/* Combo box backing values (index into these == CB_GETCURSEL result). */
static const int k_cpu_values[]  = { 1, 2, 3, 4, 6, 8 };
static const int k_ram_values[]  = { 1024, 2048, 3072, 4096, 6144, 8192 };
static const int k_disk_values[] = { 8, 16, 32, 64 };
static const int k_res_w[]       = { 1280, 1600, 1920, 800 };
static const int k_res_h[]       = { 720, 900, 1080, 1280 };
static const int k_prof_values[] = {
    NEXUS_PROFILE_ECO, NEXUS_PROFILE_BALANCED,
    NEXUS_PROFILE_PERFORMANCE, NEXUS_PROFILE_TREO
};

/* Create-dialog backend COMBO backing values (index == CB_GETCURSEL).
 * AUTO is legal at creation time only; the engine resolves it for this
 * OS and persists the concrete backend (v2 disks stay on QEMU). */
static const int k_backend_values[] = {
    NEXUS_BACKEND_AUTO, NEXUS_BACKEND_QEMU, NEXUS_BACKEND_HYPERV
};

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Human name for an engine state; never indexes out of bounds. */
static const char *state_string(int s)
{
    if (s < 0 || s > 6) {
        return "?";
    }
    return k_state_names[s];
}

/* "452s" / "12m 07s" / "3h 05m" for uptime columns. */
static void fmt_uptime(char *dst, int len, uint64_t sec)
{
    if (sec >= 3600) {
        nx_snfmt(dst, len, "%uh %02um",
                 (unsigned)(sec / 3600), (unsigned)((sec % 3600) / 60));
    } else if (sec >= 60) {
        nx_snfmt(dst, len, "%um %02us",
                 (unsigned)(sec / 60), (unsigned)(sec % 60));
    } else {
        nx_snfmt(dst, len, "%us", (unsigned)sec);
    }
}

/* Basic IPv4 shape check for the create dialog's manual "ADB IP" field:
 * exactly four dot-separated decimal octets, digits only, 0..255 each.
 * An empty/NULL string is valid (it means "auto-discover the guest"). */
static int valid_ipv4(const char *s)
{
    int octets = 0;

    if (s == NULL || s[0] == '\0') {
        return 1;
    }
    while (*s != '\0') {
        int val = 0, digits = 0;

        while (*s >= '0' && *s <= '9') {
            val = val * 10 + (*s - '0');
            digits++;
            s++;
            if (digits > 3) {
                return 0;                     /* >999 or huge octet       */
            }
        }
        if (digits == 0 || val > 255) {
            return 0;                         /* empty / out of range     */
        }
        octets++;
        if (*s == '.') {
            s++;
            if (*s == '\0') {
                return 0;                     /* trailing dot             */
            }
        } else if (*s != '\0') {
            return 0;                         /* junk character           */
        }
    }
    return (octets == 4);
}

/* Delete the GDI objects owned by this module. Only ever called from
 * gui_run() after the message loop ended, i.e. when no window that uses
 * the class background brush or the fonts can paint anymore. */
static void gui_cleanup_gdi(void)
{
    if (g_font_ui)    { DeleteObject(g_font_ui);    g_font_ui    = NULL; }
    if (g_font_title) { DeleteObject(g_font_title); g_font_title = NULL; }
    if (g_brush_bg)   { DeleteObject(g_brush_bg);   g_brush_bg   = NULL; }
    if (g_brush_card) { DeleteObject(g_brush_card); g_brush_card = NULL; }
}

/* Column text of a shadow row (col 0..9). Used by both the insert and
 * the changed-cell diff path of refresh_list(). */
static const char *row_field(const RowShadow *row, int col)
{
    switch (col) {
    case 0:  return row->idtxt;
    case 1:  return row->name;
    case 2:  return row->state;
    case 3:  return row->cpu;
    case 4:  return row->ram;
    case 5:  return row->uptime;
    case 6:  return row->restarts;
    case 7:  return row->adb;
    case 8:  return row->vnc;
    case 9:  return row->treo;
    case 10: return row->backend;
    default: return "";
    }
}

/* ------------------------------------------------------------------ */
/* Control factories (children of hwnd; dark theme fonts applied)      */
/* ------------------------------------------------------------------ */

static HWND make_button(HWND parent, const char *text, int id,
                        int x, int y, int w, int h, BOOL is_default)
{
    DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_FLAT;
    HWND b;

    if (is_default) {
        style |= BS_DEFPUSHBUTTON;      /* Enter key in the dialog       */
    }
    b = CreateWindowExA(0, "BUTTON", text, style,
                        x, y, w, h, parent, (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (b) {
        SendMessageA(b, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    }
    return b;
}

static HWND dlg_label(HWND parent, const char *text, int x, int y, int w)
{
    HWND l = CreateWindowExA(0, "STATIC", text,
                             WS_CHILD | WS_VISIBLE | SS_LEFT,
                             x, y, w, 18, parent, NULL, g_hInst, NULL);
    if (l) {
        SendMessageA(l, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    }
    return l;
}

static HWND make_edit(HWND parent, const char *text,
                      int x, int y, int w, int h, BOOL numeric)
{
    DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL;
    HWND e;

    if (numeric) {
        style |= ES_NUMBER;             /* digits only (keep-alive secs)  */
    }
    e = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", text, style,
                        x, y, w, h, parent, NULL, g_hInst, NULL);
    if (e) {
        SendMessageA(e, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    }
    return e;
}

/* NOTE: for combo boxes the height passed to CreateWindow is the height
 * of the *dropped list*, not the closed control (the closed height is
 * derived from the font by the control itself). */
static HWND make_combo(HWND parent, int x, int y, int w, int list_h)
{
    HWND c = CreateWindowExA(0, "COMBOBOX", "",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                             CBS_DROPDOWNLIST | WS_VSCROLL,
                             x, y, w, list_h, parent, NULL, g_hInst, NULL);
    if (c) {
        SendMessageA(c, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    }
    return c;
}

static void combo_add(HWND combo, const char *text)
{
    if (combo) {
        SendMessageA(combo, CB_ADDSTRING, 0, (LPARAM)text);
    }
}

/* ------------------------------------------------------------------ */
/* Status bar                                                          */
/* ------------------------------------------------------------------ */

/* guest_ip: non-empty while the selected instance is a Hyper-V guest
 * with a discovered guest IP (refresh_list() looks it up in the array it
 * already fetched); the value is appended to the status line. */
static void update_status_bar(int engine_count, const char *guest_ip)
{
    char text[NEXUS_MAX_PATH + 192];

    if (g_hwnd_status == NULL) {
        return;
    }
    nx_snfmt(text, (int)sizeof(text), "%d instance%s | engine v%s | %s",
             engine_count, (engine_count == 1) ? "" : "s",
             nexus_get_version(), nexus_get_data_dir());
    if (guest_ip != NULL && guest_ip[0] != '\0') {
        nx_strlcat(text, "  |  guest ip: ", (size_t)sizeof(text));
        nx_strlcat(text, guest_ip, (size_t)sizeof(text));
    }
    SetWindowTextA(g_hwnd_status, text);
}

/* ------------------------------------------------------------------ */
/* ListView refresh (flicker-free diff against the shadow copy)        */
/* ------------------------------------------------------------------ */

/* Engine id of the currently selected row, or -1. The id is read from
 * the shadow array (not by parsing column text like v1 did). */
static int selected_id(void)
{
    int idx;

    if (g_hwnd_list == NULL) {
        return -1;
    }
    idx = (int)ListView_GetNextItem(g_hwnd_list, -1, LVNI_SELECTED);
    if (idx < 0 || idx >= g_shadow_count) {
        return -1;
    }
    return g_shadow[idx].id;
}

/*
 * Pull the instance list from the engine (in-memory, cheap) and update
 * the ListView:
 *   - same row count  -> rewrite only the cells whose text changed;
 *   - count changed   -> full rebuild, then restore the selection by id.
 * The engine call is safe on the WM_TIMER path: nexus_list_instances()
 * only walks an in-memory array; it never blocks on I/O.
 */
/* ------------------------------------------------------------------ */
/* v3.1 background engine init + async report workers                  */
/* ------------------------------------------------------------------ */

static DWORD WINAPI gui_init_thread(LPVOID param)
{
    (void)param;
    gui_boot_log("engine init: nexus_init() start");
    int rc = nexus_init();
    gui_boot_log(rc == 0 ? "engine init: ok"
                         : "engine init: FAILED");
    /* Record the verdict DIRECTLY (not via the window message): if the
     * user already closed the window the posted message is lost, but
     * WM_DESTROY still needs to know whether nexus_shutdown() must run. */
    InterlockedExchange(&g_init_result, rc == 0 ? 1 : 2);
    if (g_hwnd_main)
        PostMessageA(g_hwnd_main, NEXUS_WM_INITDONE,
                     (WPARAM)(rc == 0 ? 1 : 0), 0);
    return 0;
}

static DWORD WINAPI gui_async_thread(LPVOID param)
{
    (void)param;
    if (g_async.kind == GUI_ASYNC_DOCTOR) {
        g_async.rc = nexus_doctor(g_async.buf, (int)sizeof(g_async.buf));
    } else if (g_async.kind == GUI_ASYNC_PERF) {
        g_async.rc = nexus_perf_report(g_async.id, g_async.buf,
                                       (int)sizeof(g_async.buf));
    } else {
        g_async.rc = nexus_hyperv_status(g_async.buf,
                                         (int)sizeof(g_async.buf));
    }
    if (g_hwnd_main)
        PostMessageA(g_hwnd_main, NEXUS_WM_ASYNCDONE, 0, 0);
    else
        InterlockedExchange(&g_async_busy, 0);
    return 0;
}

/* Fire-and-forget a report worker. Returns false when one is already
 * running (buttons show a status hint instead of stacking work). */
static bool gui_async_start(int kind)
{
    if (InterlockedExchange(&g_async_busy, 1) != 0)
        return false;
    g_async.kind = kind;
    g_async.buf[0] = '\0';
    g_async.rc = 0;
    /* Keep the handle: WM_DESTROY joins it so nexus_shutdown() can never
     * race an in-flight doctor/PowerShell probe. A previous worker that
     * already finished is simply reaped here. */
    if (g_async_thread) {
        WaitForSingleObject(g_async_thread, 0);   /* reap if done */
        CloseHandle(g_async_thread);
        g_async_thread = NULL;
    }
    g_async_thread = CreateThread(NULL, 0, gui_async_thread, NULL, 0, NULL);
    if (!g_async_thread) {
        InterlockedExchange(&g_async_busy, 0);
        return false;
    }
    return true;
}

static void refresh_list(void)
{
    NexusInstanceInfo infos[NEXUS_MAX_INSTANCES];
    RowShadow next[NEXUS_MAX_INSTANCES];
    int n, i, col, same_ids;

    if (g_hwnd_list == NULL) {
        return;
    }

    n = nexus_list_instances(infos, NEXUS_MAX_INSTANCES);
    if (n < 0) {
        n = 0;
    }
    if (n > NEXUS_MAX_INSTANCES) {
        n = NEXUS_MAX_INSTANCES;
    }

    /* 1. Format the new rows into the scratch array. */
    for (i = 0; i < n; i++) {
        NexusInstanceInfo *in = &infos[i];
        RowShadow *row = &next[i];

        memset(row, 0, sizeof(*row));
        row->id = in->id;
        nx_snfmt(row->idtxt, (int)sizeof(row->idtxt), "%d", in->id);
        nx_strlcpy(row->name, in->config.name, sizeof(row->name));
        nx_strlcpy(row->state, state_string((int)in->state), sizeof(row->state));
        nx_snfmt(row->cpu, (int)sizeof(row->cpu), "%.1f%%", in->cpu_usage);
        nx_snfmt(row->ram, (int)sizeof(row->ram), "%lu MB",
                 (unsigned long)in->ram_usage_mb);
        fmt_uptime(row->uptime, (int)sizeof(row->uptime), in->uptime_seconds);
        nx_snfmt(row->restarts, (int)sizeof(row->restarts), "%d", in->restart_count);
        if (in->adb_port > 0) {
            nx_snfmt(row->adb, (int)sizeof(row->adb), "%d", in->adb_port);
        } else {
            nx_strlcpy(row->adb, "-", sizeof(row->adb));
        }
        if (in->vnc_port > 0) {
            nx_snfmt(row->vnc, (int)sizeof(row->vnc), "%d", in->vnc_port);
        } else {
            nx_strlcpy(row->vnc, "-", sizeof(row->vnc));
        }
        nx_strlcpy(row->treo, in->config.treo_mode ? "On" : "Off", sizeof(row->treo));
        nx_strlcpy(row->backend, nexus_backend_name(in->config.backend),
                   sizeof(row->backend));
    }

    /* 2. Membership changed -> rebuild the whole list (v1 did this every
     *    tick; here it only happens when instances are added/removed).
     *    A delete + create within one tick keeps the row COUNT equal, so
     *    the id column is compared as well: the diff path may only run
     *    when every row still shows the same instance, otherwise the row
     *    selection would silently follow a different instance id. */
    same_ids = (n == g_shadow_count);
    for (i = 0; same_ids && i < n; i++) {
        if (next[i].id != g_shadow[i].id) {
            same_ids = 0;
        }
    }
    if (!same_ids) {
        int sel_id = selected_id();
        int shown = 0;

        (void)ListView_DeleteAllItems(g_hwnd_list);   /* (void): the macro
            expands to a cast expression; without (void) GCC -Wall would
            emit -Wunused-value for statement use */
        for (i = 0; i < n; i++) {
            LVITEM lvi;

            memset(&lvi, 0, sizeof(lvi));
            lvi.mask = LVIF_TEXT;
            lvi.iItem = i;
            lvi.pszText = next[i].idtxt;               /* column 0       */
            if (ListView_InsertItem(g_hwnd_list, &lvi) < 0) {
                break;                                 /* out of memory  */
            }
            for (col = 1; col < NEXUS_NCOLS; col++) {
                ListView_SetItemText(g_hwnd_list, i, col,
                                     (char *)row_field(&next[i], col));
            }
            shown++;
        }

        /* Restore the selection (by id) after the rebuild. */
        if (sel_id > 0) {
            for (i = 0; i < shown; i++) {
                if (next[i].id == sel_id) {
                    ListView_SetItemState(g_hwnd_list, i,
                                          LVIS_SELECTED | LVIS_FOCUSED,
                                          LVIS_SELECTED | LVIS_FOCUSED);
                    break;
                }
            }
        }
        memcpy(g_shadow, next, sizeof(RowShadow) * (size_t)shown);
        g_shadow_count = shown;
    } else {
        /* 3. Same membership -> touch only the cells that changed. */
        for (i = 0; i < n; i++) {
            for (col = 0; col < NEXUS_NCOLS; col++) {
                if (strcmp(row_field(&next[i], col),
                           row_field(&g_shadow[i], col)) != 0) {
                    ListView_SetItemText(g_hwnd_list, i, col,
                                         (char *)row_field(&next[i], col));
                }
            }
        }
        memcpy(g_shadow, next, sizeof(RowShadow) * (size_t)n);
    }

    /* v3: surface the selected Hyper-V guest's IP in the status bar.
     * Looked up in the array we already hold (no extra engine call);
     * stays "" for QEMU rows and undiscovered guests. */
    {
        const char *guest_ip = "";
        int sel = selected_id();

        for (i = 0; sel > 0 && i < n; i++) {
            if (infos[i].id == sel &&
                infos[i].config.backend == NEXUS_BACKEND_HYPERV &&
                infos[i].guest_ip[0] != '\0') {
                guest_ip = infos[i].guest_ip;
                break;
            }
        }
        update_status_bar(n, guest_ip);
    }
}

/* ------------------------------------------------------------------ */
/* Main window construction                                            */
/* ------------------------------------------------------------------ */

/* Returns 0 on success, -1 if a critical control (the ListView) failed. */
static int build_main_controls(HWND hwnd)
{
    int i, ncols;

    /* header */
    g_hwnd_title = CreateWindowExA(0, "STATIC", NEXUS_APP_NAME,
                                   WS_CHILD | WS_VISIBLE | SS_LEFT,
                                   12, 8, 420, 30, hwnd, NULL, g_hInst, NULL);
    if (g_hwnd_title) {
        SendMessageA(g_hwnd_title, WM_SETFONT, (WPARAM)g_font_title, TRUE);
    }
    g_hwnd_subtitle = CreateWindowExA(0, "STATIC",
                                      "v" NEXUS_VERSION_STRING
                                      "  |  ultra-lightweight Android on Hyper-V / QEMU",
                                      WS_CHILD | WS_VISIBLE | SS_LEFT,
                                      13, 38, 520, 18, hwnd, NULL, g_hInst, NULL);
    if (g_hwnd_subtitle) {
        SendMessageA(g_hwnd_subtitle, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    }

    /* toolbar: laid out left to right with a fixed 6 px gap */
    {
        int bx = 12;
        for (i = 0; i < (int)ARRAYSIZE(k_toolbar); i++) {
            make_button(hwnd, k_toolbar[i].label, k_toolbar[i].id,
                        bx, 58, k_toolbar[i].w, 30, FALSE);
            bx += k_toolbar[i].w + 6;
        }
    }

    /* v3 backend actions: second toolbar row (the ListView moved down to
     * LIST_TOP to make room); same factory, same 6 px gap. */
    {
        int bx = 12;
        for (i = 0; i < (int)ARRAYSIZE(k_toolbar2); i++) {
            make_button(hwnd, k_toolbar2[i].label, k_toolbar2[i].id,
                        bx, 92, k_toolbar2[i].w, 30, FALSE);
            bx += k_toolbar2[i].w + 6;
        }
    }

    /* instance list ("SysListView32" == WC_LISTVIEWA, spelled out here
     * so the ANSI class name is explicit and cannot depend on UNICODE) */
    g_hwnd_list = CreateWindowExA(WS_EX_CLIENTEDGE, "SysListView32", "",
                                  WS_CHILD | WS_VISIBLE |
                                  LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                  12, LIST_TOP, 940, 380,
                                  hwnd, (HMENU)(INT_PTR)IDC_LIST, g_hInst, NULL);
    if (g_hwnd_list == NULL) {
        return -1;
    }
    SendMessageA(g_hwnd_list, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    (void)ListView_SetExtendedListViewStyle(g_hwnd_list,
                                            LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    (void)ListView_SetTextColor(g_hwnd_list, COL_LIST_TEXT);
    (void)ListView_SetBkColor(g_hwnd_list, COL_CARD);
    (void)ListView_SetTextBkColor(g_hwnd_list, COL_CARD);

    ncols = (int)ARRAYSIZE(k_col_widths);
    for (i = 0; i < ncols; i++) {
        LVCOLUMN col;

        memset(&col, 0, sizeof(col));
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.cx = k_col_widths[i];
        col.pszText = (LPSTR)k_col_names[i];
        (void)ListView_InsertColumn(g_hwnd_list, i, &col);
    }

    /* status bar (simple STATIC; dark-themed via WM_CTLCOLORSTATIC) */
    g_hwnd_status = CreateWindowExA(0, "STATIC", "Initializing...",
                                    WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                    12, 40, 940, 24, hwnd, NULL, g_hInst, NULL);
    if (g_hwnd_status) {
        SendMessageA(g_hwnd_status, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Create / Clone popup dialog                                         */
/* ------------------------------------------------------------------ */

/* Read helpers for the control table (all NULL-safe). */

static int combo_index(int ctl)
{
    if (g_ctl[ctl] == NULL) {
        return -1;
    }
    return (int)SendMessageA(g_ctl[ctl], CB_GETCURSEL, 0, 0);
}

static int pick_int(const int *values, int count, int idx, int fallback)
{
    if (values == NULL || idx < 0 || idx >= count) {
        return fallback;
    }
    return values[idx];
}

static BOOL dlg_checked(int ctl)
{
    if (g_ctl[ctl] == NULL) {
        return FALSE;
    }
    return (SendMessageA(g_ctl[ctl], BM_GETCHECK, 0, 0) == BST_CHECKED)
           ? TRUE : FALSE;
}

/*
 * Build the dialog controls. Runs inside WM_CREATE, i.e. during
 * CreateWindowExA() in show_dialog(), so the control table is complete
 * by the time show_dialog() touches it.
 */
static void build_dlg_controls(HWND dlg)
{
    static const char *k_cpu_items[]  = { "1", "2", "3", "4", "6", "8" };
    static const char *k_ram_items[]  = { "1024 MB", "2048 MB", "3072 MB",
                                          "4096 MB", "6144 MB", "8192 MB" };
    static const char *k_disk_items[] = { "8 GB", "16 GB", "32 GB", "64 GB" };
    static const char *k_res_items[]  = { "1280x720", "1600x900",
                                          "1920x1080", "800x1280" };
    static const char *k_prof_items[] = { "Eco", "Balanced", "Performance", "Treo" };
    static const char *k_backend_items[] = {
        "Auto (Hyper-V on Windows)", "QEMU", "Hyper-V"
    };
    int i, hour;

    /* ---- name row (shared by both modes) ---- */
    dlg_label(dlg, "Name:", 16, 14, 100);
    g_ctl[CTL_NAME] = make_edit(dlg, g_dlg_default_name, 120, 10, 264, 22, FALSE);

    if (g_dlg_mode == DLG_MODE_CLONE) {
        /* name-only mode: enough room for one hint + the buttons */
        dlg_label(dlg, "The clone is created stopped, with a copy of the source disk.",
                  16, 44, 380);
        make_button(dlg, "Clone", IDOK, 188, 70, 100, 28, TRUE);
        make_button(dlg, "Cancel", IDCANCEL, 298, 70, 100, 28, FALSE);
        return;
    }

    /* ---- hardware combos (defaults follow the CLI: 2 CPU / 2 GB / 16 GB) ---- */
    dlg_label(dlg, "CPU cores:", 16, 44, 100);
    g_ctl[CTL_CPU] = make_combo(dlg, 120, 40, 140, 160);
    for (i = 0; i < (int)ARRAYSIZE(k_cpu_items); i++) {
        combo_add(g_ctl[CTL_CPU], k_cpu_items[i]);
    }
    SendMessageA(g_ctl[CTL_CPU], CB_SETCURSEL, (WPARAM)1, 0);      /* "2" */

    dlg_label(dlg, "Memory:", 16, 74, 100);
    g_ctl[CTL_RAM] = make_combo(dlg, 120, 70, 140, 200);
    for (i = 0; i < (int)ARRAYSIZE(k_ram_items); i++) {
        combo_add(g_ctl[CTL_RAM], k_ram_items[i]);
    }
    SendMessageA(g_ctl[CTL_RAM], CB_SETCURSEL, (WPARAM)1, 0);      /* 2048 */

    dlg_label(dlg, "Disk (GB):", 16, 104, 100);
    g_ctl[CTL_DISK] = make_combo(dlg, 120, 100, 140, 160);
    for (i = 0; i < (int)ARRAYSIZE(k_disk_items); i++) {
        combo_add(g_ctl[CTL_DISK], k_disk_items[i]);
    }
    SendMessageA(g_ctl[CTL_DISK], CB_SETCURSEL, (WPARAM)1, 0);     /* 16 */

    dlg_label(dlg, "Resolution:", 16, 134, 100);
    g_ctl[CTL_RES] = make_combo(dlg, 120, 130, 140, 160);
    for (i = 0; i < (int)ARRAYSIZE(k_res_items); i++) {
        combo_add(g_ctl[CTL_RES], k_res_items[i]);
    }
    SendMessageA(g_ctl[CTL_RES], CB_SETCURSEL, (WPARAM)0, 0);      /* 1280x720 */

    dlg_label(dlg, "Profile:", 16, 164, 100);
    g_ctl[CTL_PROFILE] = make_combo(dlg, 120, 160, 160, 160);
    for (i = 0; i < (int)ARRAYSIZE(k_prof_items); i++) {
        combo_add(g_ctl[CTL_PROFILE], k_prof_items[i]);
    }
    SendMessageA(g_ctl[CTL_PROFILE], CB_SETCURSEL, (WPARAM)1, 0);  /* Balanced */

    /* ---- option check boxes ---- */
    g_ctl[CTL_CHK_HEADLESS] = CreateWindowExA(0, "BUTTON", "Headless",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                              BS_AUTOCHECKBOX,
                                              16, 192, 110, 20,
                                              dlg, NULL, g_hInst, NULL);
    g_ctl[CTL_CHK_ADB] = CreateWindowExA(0, "BUTTON", "ADB",
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                         BS_AUTOCHECKBOX,
                                         140, 192, 100, 20,
                                         dlg, NULL, g_hInst, NULL);
    g_ctl[CTL_CHK_TREO] = CreateWindowExA(0, "BUTTON", "Treo mode",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                          BS_AUTOCHECKBOX,
                                          264, 192, 120, 20,
                                          dlg, NULL, g_hInst, NULL);
    g_ctl[CTL_CHK_LOWP] = CreateWindowExA(0, "BUTTON", "Low priority",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                          BS_AUTOCHECKBOX,
                                          16, 214, 140, 20,
                                          dlg, NULL, g_hInst, NULL);
    for (i = (int)CTL_CHK_HEADLESS; i <= (int)CTL_CHK_LOWP; i++) {
        if (g_ctl[i]) {
            SendMessageA(g_ctl[i], WM_SETFONT, (WPARAM)g_font_ui, TRUE);
        }
    }
    SendMessageA(g_ctl[CTL_CHK_ADB], BM_SETCHECK, (WPARAM)BST_CHECKED, 0); /* on by default */

    /* ---- keep-alive seconds ---- */
    dlg_label(dlg, "Keep-alive (s):", 16, 244, 100);
    g_ctl[CTL_KEEPALIVE] = make_edit(dlg, "60", 120, 240, 80, 22, TRUE);

    /* ---- daily restart hour: index 0 = off, 1..24 -> hour 0..23 ---- */
    dlg_label(dlg, "Daily restart:", 16, 274, 100);
    g_ctl[CTL_HOUR] = make_combo(dlg, 120, 270, 140, 300);
    combo_add(g_ctl[CTL_HOUR], "off");
    for (hour = 0; hour <= 23; hour++) {
        char b[12];
        nx_snfmt(b, (int)sizeof(b), "%02d:00", hour);
        combo_add(g_ctl[CTL_HOUR], b);
    }
    SendMessageA(g_ctl[CTL_HOUR], CB_SETCURSEL, (WPARAM)0, 0);     /* off */

    /* ---- v3 backend (engine resolves AUTO and persists the winner) ---- */
    dlg_label(dlg, "Backend:", 16, 304, 100);
    g_ctl[CTL_BACKEND] = make_combo(dlg, 120, 300, 230, 160);
    for (i = 0; i < (int)ARRAYSIZE(k_backend_items); i++) {
        combo_add(g_ctl[CTL_BACKEND], k_backend_items[i]);
    }
    SendMessageA(g_ctl[CTL_BACKEND], CB_SETCURSEL, (WPARAM)0, 0);  /* Auto */

    /* ---- v3 manual ADB endpoint (optional, Hyper-V only) ---- */
    dlg_label(dlg, "ADB IP:", 16, 334, 100);
    g_ctl[CTL_ADBIP] = make_edit(dlg, "", 120, 330, 160, 22, FALSE);
    dlg_label(dlg, "(Hyper-V)", 286, 334, 110);

    /* ---- action buttons ---- */
    make_button(dlg, "Create", IDOK, 188, 376, 100, 28, TRUE);
    make_button(dlg, "Cancel", IDCANCEL, 298, 376, 100, 28, FALSE);
}

/*
 * "Create"/"Clone" pressed: validate the name, then either clone the
 * source instance (caller acts after the dialog closed) or build a full
 * NexusInstanceConfig and call nexus_create_instance() right here. The
 * dialog stays open when creation fails so the user can retry.
 */
static void on_dlg_ok(HWND hwnd)
{
    char name[NEXUS_MAX_NAME];
    char txt[32];
    char msg[NEXUS_MAX_NAME + 96];
    NexusInstanceConfig cfg;
    int new_id, ka, hour;

    if (g_ctl[CTL_NAME] == NULL) {
        return;
    }
    GetWindowTextA(g_ctl[CTL_NAME], name, (int)sizeof(name));
    nx_trim(name);
    if (name[0] == '\0') {
        MessageBoxA(hwnd, "Please enter an instance name.",
                    NEXUS_APP_NAME, MB_ICONERROR);
        return;
    }
    if (nx_name_valid(name) != 0) {
        MessageBoxA(hwnd,
                    "Invalid name.\n\n"
                    "Use 1-63 characters: letters, digits, spaces, dots,\n"
                    "hyphens and underscores; start with a letter or digit.",
                    NEXUS_APP_NAME, MB_ICONERROR);
        return;
    }

    if (g_dlg_mode == DLG_MODE_CLONE) {
        nx_strlcpy(g_dlg_name, name, sizeof(g_dlg_name));
        g_dlg_ok = 1;
        DestroyWindow(hwnd);
        return;
    }

    /* ---- build the config from the controls (CLI-equivalent defaults) ---- */
    memset(&cfg, 0, sizeof(cfg));
    nx_strlcpy(cfg.name, name, sizeof(cfg.name));
    nx_strlcpy(cfg.android_version, "11.0", sizeof(cfg.android_version));
    cfg.cpu_cores  = pick_int(k_cpu_values,  (int)ARRAYSIZE(k_cpu_values),
                              combo_index(CTL_CPU),  NEXUS_DEFAULT_CPUS);
    cfg.ram_mb     = pick_int(k_ram_values,  (int)ARRAYSIZE(k_ram_values),
                              combo_index(CTL_RAM),  NEXUS_DEFAULT_RAM_MB);
    cfg.storage_gb = pick_int(k_disk_values, (int)ARRAYSIZE(k_disk_values),
                              combo_index(CTL_DISK), NEXUS_DEFAULT_STORAGE_GB);
    cfg.width      = pick_int(k_res_w, (int)ARRAYSIZE(k_res_w),
                              combo_index(CTL_RES), 1280);
    cfg.height     = pick_int(k_res_h, (int)ARRAYSIZE(k_res_h),
                              combo_index(CTL_RES), 720);
    cfg.dpi        = 240;
    cfg.profile    = (NexusPerfProfile)pick_int(k_prof_values,
                              (int)ARRAYSIZE(k_prof_values),
                              combo_index(CTL_PROFILE), NEXUS_PROFILE_BALANCED);

    /* v3 backend: AUTO is legal here; the engine resolves it for this OS
     * and persists the concrete value (old QEMU disks stay on QEMU). */
    cfg.backend = pick_int(k_backend_values, (int)ARRAYSIZE(k_backend_values),
                           combo_index(CTL_BACKEND), NEXUS_BACKEND_AUTO);

    /* v3 manual ADB endpoint: empty = auto-discover the Hyper-V guest IP
     * by MAC. Validate the shape so a typo cannot silently break ADB. */
    if (g_ctl[CTL_ADBIP] != NULL) {
        char ip[64];

        GetWindowTextA(g_ctl[CTL_ADBIP], ip, (int)sizeof(ip));
        nx_trim(ip);
        if (valid_ipv4(ip) == 0) {
            MessageBoxA(hwnd,
                        "Invalid ADB IP.\n\n"
                        "Enter a plain IPv4 address such as 192.168.77.50\n"
                        "(four octets 0-255), or leave the field empty to\n"
                        "auto-discover the Hyper-V guest address.",
                        NEXUS_APP_NAME, MB_ICONERROR);
            return;                              /* keep the dialog open  */
        }
        if (ip[0] != '\0') {
            nx_strlcpy(cfg.adb_ip, ip, sizeof(cfg.adb_ip));
        }
    }

    cfg.headless     = (dlg_checked(CTL_CHK_HEADLESS) != 0);
    cfg.enable_adb   = (dlg_checked(CTL_CHK_ADB) != 0);
    cfg.treo_mode    = (dlg_checked(CTL_CHK_TREO) != 0);
    cfg.low_priority = (dlg_checked(CTL_CHK_LOWP) != 0);

    ka = 60;                                     /* keep-alive seconds   */
    if (g_ctl[CTL_KEEPALIVE] != NULL) {
        GetWindowTextA(g_ctl[CTL_KEEPALIVE], txt, (int)sizeof(txt));
        ka = atoi(txt);
    }
    if (ka < 10 || ka > 3600) {
        ka = 60;
    }
    cfg.keep_alive_interval_sec = ka;

    hour = combo_index(CTL_HOUR) - 1;            /* 0 = off -> -1        */
    if (hour < -1 || hour > 23) {
        hour = -1;
    }
    cfg.daily_restart_hour = hour;

    /* Treo companions: flipping treo mode drives auto-restart + keep-alive. */
    cfg.auto_restart = cfg.treo_mode;
    cfg.keep_alive   = cfg.treo_mode;
    if (cfg.profile == NEXUS_PROFILE_TREO) {
        cfg.auto_restart = true;
        cfg.keep_alive   = true;
    }
    cfg.max_restarts = 0;                        /* 0 = unlimited        */

    new_id = nexus_create_instance(&cfg);
    if (new_id <= 0) {
        MessageBoxA(hwnd,
                    "Failed to create the instance.\n\n"
                    "Check that the name is unique and that fewer than\n"
                    "64 instances exist (NEXUS_MAX_INSTANCES).",
                    NEXUS_APP_NAME, MB_ICONERROR);
        return;                                  /* keep dialog open     */
    }
    nx_snfmt(msg, (int)sizeof(msg),
             "Instance '%s' created (ID %d).", name, new_id);
    MessageBoxA(hwnd, msg, NEXUS_APP_NAME, MB_ICONINFORMATION);
    g_dlg_ok = 1;
    DestroyWindow(hwnd);
}

static LRESULT CALLBACK dlg_wnd_proc(HWND hwnd, UINT msg,
                                     WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE:
        build_dlg_controls(hwnd);
        return 0;

    case WM_COMMAND: {
        int id = (int)LOWORD(wParam);

        /* IDOK/IDCANCEL come from the buttons and from IsDialogMessage
         * (Enter / Esc), so match on the id only, not the notify code. */
        if (id == IDOK) {
            on_dlg_ok(hwnd);
            return 0;
        }
        if (id == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        return 0;
    }

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)wParam, COL_BG);
        SetTextColor((HDC)wParam, COL_TEXT);
        return (LRESULT)(INT_PTR)g_brush_bg;

    case WM_CTLCOLORBTN:
        /* mostly ignored by native buttons, but kept for theme safety */
        SetBkColor((HDC)wParam, COL_BG);
        return (LRESULT)(INT_PTR)g_brush_bg;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:                    /* combo drop-down lists  */
        SetBkColor((HDC)wParam, COL_CARD);
        SetTextColor((HDC)wParam, COL_LIST_TEXT);
        return (LRESULT)(INT_PTR)g_brush_card;

    case WM_DESTROY:
        /* Re-enable the owner and hand activation back to it. */
        EnableWindow(g_hwnd_main, TRUE);
        SetActiveWindow(g_hwnd_main);
        g_dlg_hwnd = NULL;
        g_dlg_active = 0;
        memset(g_ctl, 0, sizeof(g_ctl));
        return 0;

    default:
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }
}

/*
 * Open the (pseudo-modal) create/clone dialog. The parent window is
 * disabled while the popup is open; a nested message loop with
 * IsDialogMessageA() provides Tab/Enter/Esc handling. Returns 1 when
 * the user confirmed with a valid name (g_dlg_name holds it), else 0.
 */
static int show_dialog(int mode, const char *default_name)
{
    MSG msg;
    BOOL gm = TRUE;    /* only a real GetMessage() result can make it 0 */
    RECT rw;
    int w = 420;
    int h = (mode == DLG_MODE_CREATE) ? 490 : 190;   /* v3: +backend rows */
    int x, y;

    if (g_hwnd_main == NULL) {
        return 0;
    }

    g_dlg_mode = mode;
    g_dlg_ok = 0;
    g_dlg_active = 1;
    g_dlg_name[0] = '\0';
    nx_strlcpy(g_dlg_default_name,
               (default_name != NULL) ? default_name : "",
               sizeof(g_dlg_default_name));

    /* center the popup over the main window */
    GetWindowRect(g_hwnd_main, &rw);
    x = rw.left + ((rw.right - rw.left) - w) / 2;
    y = rw.top + ((rw.bottom - rw.top) - h) / 2;

    EnableWindow(g_hwnd_main, FALSE);
    g_dlg_hwnd = CreateWindowExA(WS_EX_DLGMODALFRAME, NEXUS_DLG_CLASS,
                                 (mode == DLG_MODE_CREATE)
                                     ? "Create Instance" : "Clone Instance",
                                 WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                 x, y, w, h,
                                 g_hwnd_main, NULL, g_hInst, NULL);
    if (g_dlg_hwnd == NULL) {
        EnableWindow(g_hwnd_main, TRUE);
        g_dlg_active = 0;
        return 0;
    }

    ShowWindow(g_dlg_hwnd, SW_SHOW);
    UpdateWindow(g_dlg_hwnd);
    if (g_ctl[CTL_NAME] != NULL) {
        SetFocus(g_ctl[CTL_NAME]);
        SendMessageA(g_ctl[CTL_NAME], EM_SETSEL, 0, (LPARAM)-1);
    }

    while (g_dlg_active && (gm = GetMessageA(&msg, NULL, 0, 0)) > 0) {
        if (g_dlg_hwnd == NULL || !IsDialogMessageA(g_dlg_hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
    /* WM_QUIT arrived while the dialog was open: close it cleanly so the
     * owner gets re-enabled, then let the outer loop see the WM_QUIT. */
    if (g_dlg_hwnd != NULL) {
        DestroyWindow(g_dlg_hwnd);
    }
    if (gm == 0) {
        /* The nested loop consumed the WM_QUIT: re-post it, or the outer
         * GetMessage loop in gui_run() would block forever on an empty
         * queue (classic nested-message-loop WM_QUIT rule). */
        PostQuitMessage((int)msg.wParam);
    }
    return g_dlg_ok;
}

/* ------------------------------------------------------------------ */
/* Toolbar actions                                                     */
/* ------------------------------------------------------------------ */

/* Error box that prefers the engine's last_error for the instance. */
static void show_engine_error(HWND hwnd, const char *action, int id)
{
    NexusInstanceInfo info;
    char msg[NEXUS_MAX_ERR + 128];
    const char *why = "unknown error";

    if (nexus_get_instance_info(id, &info) == 0 && info.last_error[0] != '\0') {
        why = info.last_error;
    }
    nx_snfmt(msg, (int)sizeof(msg),
             "Failed to %s instance %d:\n%s", action, id, why);
    MessageBoxA(hwnd, msg, NEXUS_APP_NAME, MB_ICONERROR);
}

/* "No selection" hint shared by every row action. */
static int need_selection(HWND hwnd)
{
    int id = selected_id();

    if (id <= 0) {
        MessageBoxA(hwnd, "Select an instance first.",
                    NEXUS_APP_NAME, MB_ICONINFORMATION);
        return -1;
    }
    return id;
}

static void on_btn_new(HWND hwnd)
{
    (void)hwnd;
    /* creation + validation happen inside the dialog (on_dlg_ok);
     * refresh afterwards either way - it diffs, so a cancelled dialog
     * costs nothing and a created one shows up immediately. */
    show_dialog(DLG_MODE_CREATE, "New Instance");
    refresh_list();
}

static void on_btn_start(HWND hwnd)
{
    int id = need_selection(hwnd);

    if (id <= 0) {
        return;
    }
    if (nexus_start_instance(id) != 0) {
        show_engine_error(hwnd, "start", id);
    }
    refresh_list();
}

static void on_btn_stop(HWND hwnd)
{
    int id = need_selection(hwnd);

    if (id <= 0) {
        return;
    }
    if (nexus_stop_instance(id) != 0) {
        show_engine_error(hwnd, "stop", id);
    }
    refresh_list();
}

static void on_btn_restart(HWND hwnd)
{
    int id = need_selection(hwnd);

    if (id <= 0) {
        return;
    }
    if (nexus_restart_instance(id) != 0) {
        show_engine_error(hwnd, "restart", id);
    }
    refresh_list();
}

static void on_btn_delete(HWND hwnd)
{
    int id = need_selection(hwnd);
    char msg[160];

    if (id <= 0) {
        return;
    }
    nx_snfmt(msg, (int)sizeof(msg),
             "Delete instance %d?\n\n"
             "This permanently removes its configuration and disk images.",
             id);
    if (MessageBoxA(hwnd, msg, NEXUS_APP_NAME,
                    MB_YESNO | MB_ICONQUESTION) != IDYES) {
        return;
    }
    if (nexus_delete_instance(id) != 0) {
        show_engine_error(hwnd, "delete", id);
    }
    refresh_list();
}

static void on_btn_clone(HWND hwnd)
{
    int id = need_selection(hwnd);
    NexusInstanceInfo info;
    char dflt[NEXUS_MAX_NAME + 8];
    int nid;

    if (id <= 0) {
        return;
    }
    if (nexus_get_instance_info(id, &info) != 0) {
        show_engine_error(hwnd, "query", id);
        return;
    }
    nx_snfmt(dflt, (int)sizeof(dflt), "%s-clone", info.config.name);
    if (show_dialog(DLG_MODE_CLONE, dflt) == 0) {
        return;                                   /* cancelled            */
    }
    nid = nexus_clone_instance(id, g_dlg_name);
    if (nid > 0) {
        char msg[NEXUS_MAX_NAME + 96];
        nx_snfmt(msg, (int)sizeof(msg),
                 "Cloned to '%s' (new ID %d).", g_dlg_name, nid);
        MessageBoxA(hwnd, msg, NEXUS_APP_NAME, MB_ICONINFORMATION);
    } else {
        show_engine_error(hwnd, "clone", id);
    }
    refresh_list();
}

static void on_btn_screenshot(HWND hwnd)
{
    int id = need_selection(hwnd);
    char tmp[NEXUS_MAX_PATH];
    char path[NEXUS_MAX_PATH + 64];
    DWORD n;

    if (id <= 0) {
        return;
    }
    n = GetTempPathA((DWORD)sizeof(tmp), tmp);
    if (n == 0 || n >= (DWORD)sizeof(tmp)) {
        MessageBoxA(hwnd, "Cannot resolve the temp directory.",
                    NEXUS_APP_NAME, MB_ICONERROR);
        return;
    }
    nx_snfmt(path, (int)sizeof(path), "%snexus_shot_%d.png", tmp, id);
    if (nexus_screenshot(id, path) != 0) {
        show_engine_error(hwnd, "take a screenshot of", id);
        return;
    }
    if ((INT_PTR)ShellExecuteA(hwnd, "open", path, NULL, NULL,
                               SW_SHOWNORMAL) <= 32) {
        char msg[NEXUS_MAX_PATH + 96];
        nx_snfmt(msg, (int)sizeof(msg),
                 "Screenshot saved to:\n%s\n\n(no viewer could be launched)", path);
        MessageBoxA(hwnd, msg, NEXUS_APP_NAME, MB_ICONINFORMATION);
    }
}

static void on_btn_treo(HWND hwnd)
{
    int id = need_selection(hwnd);
    NexusInstanceInfo info;
    NexusInstanceConfig cfg;

    if (id <= 0) {
        return;
    }
    if (nexus_get_instance_info(id, &info) != 0) {
        show_engine_error(hwnd, "query", id);
        return;
    }
    cfg = info.config;                           /* struct copy           */
    cfg.treo_mode = !cfg.treo_mode;              /* flip master switch    */
    cfg.auto_restart = cfg.treo_mode;            /* companions follow     */
    cfg.keep_alive = cfg.treo_mode;
    if (nexus_set_config(id, &cfg) != 0) {
        show_engine_error(hwnd, "update", id);
    }
    refresh_list();
}

/* v3.2 Game Boost toggle for the selected instance. Synchronous on
 * purpose: worst case (running instance, ADB up, slow guest) is one
 * 15 s fast-shell timeout; the status bar shows the busy hint. */
static void on_btn_boost(HWND hwnd)
{
    int id = need_selection(hwnd);
    NexusInstanceInfo info;
    int cur, rc;

    if (id <= 0) {
        return;
    }
    if (nexus_get_instance_info(id, &info) != 0) {
        show_engine_error(hwnd, "query", id);
        return;
    }
    if (g_hwnd_status) {
        SetWindowTextA(g_hwnd_status, "Applying Game Boost...");
        UpdateWindow(g_hwnd_status);
    }
    cur = nexus_get_boost(id);
    if (cur != 0 && cur != 1)
        cur = info.config.game_boost ? 1 : 0;
    rc = nexus_set_boost(id, cur ? 0 : 1);
    refresh_list();
    if (rc != 0) {
        show_engine_error(hwnd, "boost", id);
        return;
    }
    if (cur) {
        MessageBoxA(hwnd,
                    "Game Boost OFF.\n\n"
                    "VM process priority restored and guest settings\n"
                    "(animations, Doze, screen sleep) back to stock.",
                    "Nexus Game Boost", MB_ICONINFORMATION);
    } else {
        MessageBoxA(hwnd,
                    "Game Boost ON.\n\n"
                    "host : VM process priority raised (HIGH on Windows,\n"
                    "       nice -5 on Linux, best effort).\n"
                    "guest: animations off, Doze off, sustained perf mode,\n"
                    "       screen stays awake (needs Android + ADB).\n\n"
                    "Re-applied automatically on every start.",
                    "Nexus Game Boost", MB_ICONINFORMATION);
    }
}

/* v3.2 live perf snapshot - async like Doctor (ADB probe can block). */
static void on_btn_perf(HWND hwnd)
{
    int id = need_selection(hwnd);

    if (id <= 0) {
        return;
    }
    g_async.id = id;          /* MUST be set before the worker starts  */
    if (!gui_async_start(GUI_ASYNC_PERF)) {
        if (g_hwnd_status)
            SetWindowTextA(g_hwnd_status,
                           "Another report is still running...");
        return;
    }
    if (g_hwnd_status)
        SetWindowTextA(g_hwnd_status, "Sampling perf (about a second)...");
}

static void on_btn_start_all(HWND hwnd)
{
    (void)hwnd;
    if (g_hwnd_status) {
        SetWindowTextA(g_hwnd_status, "Starting all instances (staggered)...");
        UpdateWindow(g_hwnd_status);  /* repaint before the thread blocks */
    }
    /* The engine staggers launches with Sleep(3 s), so the GUI thread
     * blocks for (stopped - 1) * 3 s here; the status text above is the
     * busy indicator (documented, accepted freeze; 3000 ms = CLI default
     * parity, see "nexus batch start --delay"). */
    nexus_batch_start(3000);                     /* 3 s between launches  */
    refresh_list();
}

static void on_btn_stop_all(HWND hwnd)
{
    (void)hwnd;
    if (g_hwnd_status) {
        SetWindowTextA(g_hwnd_status, "Stopping all instances...");
        UpdateWindow(g_hwnd_status);  /* repaint before the thread blocks */
    }
    /* Graceful stop blocks the GUI thread (QMP quit + grace period per
     * instance); the status text above is the busy indicator. */
    nexus_batch_stop(false);                     /* graceful stop         */
    refresh_list();
}

static void on_btn_doctor(HWND hwnd)
{
    /* v3.1: the doctor runs several probes (tool scan, PowerShell on
     * Windows) - off the GUI thread so the window stays responsive. */
    (void)hwnd;
    if (!gui_async_start(GUI_ASYNC_DOCTOR)) {
        if (g_hwnd_status)
            SetWindowTextA(g_hwnd_status,
                           "Doctor is already running...");
    } else if (g_hwnd_status) {
        SetWindowTextA(g_hwnd_status, "Running doctor...");
    }
}

/* v3: open the instance console. Hyper-V -> the engine spawns vmconnect;
 * QEMU -> no window exists (the engine prints the VNC endpoint to its
 * stdout, which a -mwindows GUI does not have), so the GUI surfaces the
 * endpoint from the instance info instead. */
static void on_btn_console(HWND hwnd)
{
    int id = need_selection(hwnd);
    NexusInstanceInfo info;
    char msg[NEXUS_MAX_ERR + 160];

    if (id <= 0) {
        return;
    }
    if (nexus_console_open(id) != 0) {
        show_engine_error(hwnd, "open the console of", id);
        return;
    }
    if (nexus_get_instance_info(id, &info) == 0 &&
        info.config.backend == NEXUS_BACKEND_QEMU) {
        if (info.vnc_port > 0) {
            nx_snfmt(msg, (int)sizeof(msg),
                     "Instance %d runs on QEMU (no console window).\n\n"
                     "Connect a VNC viewer to 127.0.0.1:%d to see the screen.",
                     id, info.vnc_port);
        } else {
            nx_snfmt(msg, (int)sizeof(msg),
                     "Instance %d runs on QEMU (no console window).\n\n"
                     "Start it first; the VNC endpoint then appears in\n"
                     "the VNC column of the list.",
                     id);
        }
    } else {
        nx_snfmt(msg, (int)sizeof(msg),
                 "Console request for instance %d sent.\n\n"
                 "The Hyper-V connection window (vmconnect) is opening.",
                 id);
    }
    MessageBoxA(hwnd, msg, NEXUS_APP_NAME, MB_ICONINFORMATION);
    refresh_list();
}

/* v3: re-discover the Hyper-V guest ADB endpoint (MAC -> IP, subnet
 * scan) and let the engine reconnect adb. QEMU: engine no-op. */
static void on_btn_adb_rescan(HWND hwnd)
{
    int id = need_selection(hwnd);
    char msg[NEXUS_MAX_ERR + 96];

    if (id <= 0) {
        return;
    }
    if (nexus_adb_rescan(id) != 0) {
        show_engine_error(hwnd, "rescan ADB for", id);
        return;
    }
    nx_snfmt(msg, (int)sizeof(msg),
             "ADB rescan finished for instance %d.", id);
    MessageBoxA(hwnd, msg, NEXUS_APP_NAME, MB_ICONINFORMATION);
    refresh_list();               /* ADB port / guest ip may have changed */
}

/* v3: eject the install ISO from a Hyper-V VM (the engine also does
 * this automatically on every non-install start). QEMU: no-op. */
static void on_btn_eject_iso(HWND hwnd)
{
    int id = need_selection(hwnd);
    char msg[NEXUS_MAX_ERR + 96];

    if (id <= 0) {
        return;
    }
    if (nexus_iso_eject(id) != 0) {
        show_engine_error(hwnd, "eject the ISO of", id);
        return;
    }
    nx_snfmt(msg, (int)sizeof(msg),
             "Install ISO ejected from instance %d.", id);
    MessageBoxA(hwnd, msg, NEXUS_APP_NAME, MB_ICONINFORMATION);
    refresh_list();
}

/* v3: read-only Hyper-V environment report (module, hypervisor, admin,
 * vmconnect, switch, edition). Same pattern as the Doctor action. */
static void on_btn_hyperv_status(HWND hwnd)
{
    /* v3.1: several PowerShell probes - run off the GUI thread. */
    (void)hwnd;
    if (!gui_async_start(GUI_ASYNC_HVSTATUS)) {
        if (g_hwnd_status)
            SetWindowTextA(g_hwnd_status,
                           "Hyper-V check is already running...");
    } else if (g_hwnd_status) {
        SetWindowTextA(g_hwnd_status, "Checking Hyper-V environment...");
    }
}

/* v3: launch the elevated Hyper-V enablement (UAC prompt; a reboot is
 * required to finish). Confirmed first because it changes machine state. */
static void on_btn_hyperv_enable(HWND hwnd)
{
    static char out[2048];                    /* static: big buffer      */
    int rc;

    if (MessageBoxA(hwnd,
                    "Enable Hyper-V on this machine?\n\n"
                    "The tool relaunches itself elevated (UAC prompt) to\n"
                    "turn on the Hyper-V Windows features. A reboot is\n"
                    "required to finish. Existing QEMU instances keep\n"
                    "working either way.",
                    "Enable Hyper-V",
                    MB_YESNO | MB_ICONQUESTION) != IDYES) {
        return;
    }
    out[0] = '\0';
    rc = nexus_hyperv_enable(out, (int)sizeof(out));
    if (out[0] == '\0') {
        nx_snfmt(out, (int)sizeof(out),
                 "Hyper-V enablement %s (rc=%d).",
                 (rc == 0) ? "launched" : "failed", rc);
    }
    MessageBoxA(hwnd, out, "Enable Hyper-V",
                (rc == 0) ? MB_ICONINFORMATION : MB_ICONERROR);
}

/* ------------------------------------------------------------------ */
/* Main window procedure                                               */
/* ------------------------------------------------------------------ */

static LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg,
                                      WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE:
        if (build_main_controls(hwnd) != 0) {
            return -1;                 /* abort creation: no list, no GUI */
        }
        /* v3.1: the engine may still be initializing in the background
         * (window shows instantly); NEXUS_WM_INITDONE does the first
         * fill. A pre-ready refresh would just render an empty list. */
        if (g_engine_ready)
            refresh_list();
        return 0;

    case WM_SIZE: {
        int cw = (int)LOWORD(lParam);
        int ch = (int)HIWORD(lParam);

        if (wParam == (WPARAM)SIZE_MINIMIZED) {
            return 0;
        }
        if (g_hwnd_list != NULL && cw > 160 && ch > (LIST_TOP + 100)) {
            MoveWindow(g_hwnd_list, 12, LIST_TOP,
                       cw - 24, ch - LIST_TOP - 38, TRUE);
        }
        if (g_hwnd_status != NULL && cw > 160) {
            MoveWindow(g_hwnd_status, 12, ch - 30, cw - 24, 24, TRUE);
        }
        return 0;
    }

    case WM_TIMER:
        if ((UINT_PTR)wParam == (UINT_PTR)IDT_REFRESH) {
            int i, running = 0;

            refresh_list();            /* in-memory engine call: cheap    */

            /* v3.1: adaptive refresh — snappier while VMs run, idle-friendly
             * otherwise. The shadow rows carry the state text filled from
             * k_state_names[], so comparing a row against the RUNNING entry
             * is the NEXUS_STATE_RUNNING test. SetTimer on an id that is
             * already armed merely re-arms it, so re-arming every tick
             * leaks nothing. */
            for (i = 0; i < g_shadow_count; i++) {
                if (strcmp(g_shadow[i].state,
                           k_state_names[NEXUS_STATE_RUNNING]) == 0) {
                    running = 1;
                    break;
                }
            }
            SetTimer(hwnd, IDT_REFRESH, running ? 1200 : 4000, NULL);
        }
        return 0;

    case WM_COMMAND: {
        int id = (int)LOWORD(wParam);

        /* v3.1: every engine action waits for the background init. The
         * Hyper-V environment buttons stay available - they are pure
         * PowerShell probes that do not touch engine state. */
        if (!g_engine_ready &&
            id != IDB_HYPERV_STATUS && id != IDB_HYPERV_ENABLE) {
            if (g_hwnd_status)
                SetWindowTextA(g_hwnd_status,
                               "Engine is still starting - one moment...");
            return 0;
        }

        switch (id) {
        case IDB_NEW:           on_btn_new(hwnd);           break;
        case IDB_START:         on_btn_start(hwnd);         break;
        case IDB_STOP:          on_btn_stop(hwnd);          break;
        case IDB_RESTART:       on_btn_restart(hwnd);       break;
        case IDB_DELETE:        on_btn_delete(hwnd);        break;
        case IDB_CLONE:         on_btn_clone(hwnd);         break;
        case IDB_SCREENSHOT:    on_btn_screenshot(hwnd);    break;
        case IDB_TREO:          on_btn_treo(hwnd);          break;
        case IDB_START_ALL:     on_btn_start_all(hwnd);     break;
        case IDB_STOP_ALL:      on_btn_stop_all(hwnd);      break;
        case IDB_DOCTOR:        on_btn_doctor(hwnd);        break;
        case IDB_CONSOLE:       on_btn_console(hwnd);       break;
        case IDB_ADB_RESCAN:    on_btn_adb_rescan(hwnd);    break;
        case IDB_EJECT_ISO:     on_btn_eject_iso(hwnd);     break;
        case IDB_HYPERV_STATUS: on_btn_hyperv_status(hwnd); break;
        case IDB_HYPERV_ENABLE: on_btn_hyperv_enable(hwnd); break;
        case IDB_BOOST:         on_btn_boost(hwnd);         break;
        case IDB_PERF:          on_btn_perf(hwnd);          break;
        default: break;
        }
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC  hdc = (HDC)wParam;
        HWND ctl = (HWND)lParam;

        SetBkColor(hdc, COL_BG);
        if (ctl == g_hwnd_title) {
            SetTextColor(hdc, COL_ACCENT);
        } else if (ctl == g_hwnd_subtitle) {
            SetTextColor(hdc, COL_DIM);
        } else {
            SetTextColor(hdc, COL_TEXT);
        }
        return (LRESULT)(INT_PTR)g_brush_bg;
    }

    case WM_CTLCOLORBTN:
        /* native buttons mostly ignore this; kept for theme safety */
        SetBkColor((HDC)wParam, COL_BG);
        return (LRESULT)(INT_PTR)g_brush_bg;

    case WM_CLOSE: {
        NexusInstanceInfo arr[NEXUS_MAX_INSTANCES];
        int n, i, running = 0, rc;

        /* Do not close while the create/clone popup owns the UI. */
        if (g_dlg_hwnd != NULL) {
            return 0;
        }

        n = nexus_list_instances(arr, NEXUS_MAX_INSTANCES);
        if (n > 0) {
            for (i = 0; i < n; i++) {
                switch (arr[i].state) {
                case NEXUS_STATE_RUNNING:
                case NEXUS_STATE_STARTING:
                case NEXUS_STATE_STOPPING:
                case NEXUS_STATE_PAUSED:
                case NEXUS_STATE_RESTARTING:
                    running++;
                    break;
                default:
                    break;
                }
            }
        }
        if (running > 0) {
            rc = MessageBoxA(hwnd,
                             "Instances are still running.\n\n"
                             "Yes    = stop all now\n"
                             "No     = keep them running in background\n"
                             "Cancel = abort exit",
                             NEXUS_APP_NAME,
                             MB_YESNOCANCEL | MB_ICONQUESTION);
            if (rc == IDCANCEL) {
                return 0;
            }
            if (rc == IDYES) {
                if (g_hwnd_status) {
                    SetWindowTextA(g_hwnd_status, "Stopping all instances...");
                    UpdateWindow(g_hwnd_status); /* repaint before blocking */
                }
                nexus_batch_stop(false);         /* graceful: may block long */
            }
            /* IDNO: proceed. nexus_shutdown() after gui_run() detaches
             * the QEMU children instead of killing them, so they keep
             * running in the background. */
        }
        DestroyWindow(hwnd);
        return 0;
    }

    case NEXUS_WM_INITDONE: {
        if (wParam == 1) {
            InterlockedExchange(&g_engine_ready, 1);
            gui_boot_log("engine ready: UI actions enabled");
            if (g_hwnd_status) {
                char txt[96];
                int n = nexus_instance_count();
                nx_snfmt(txt, (int)sizeof(txt),
                         "Engine ready - %d instance%s loaded.",
                         n, (n == 1) ? "" : "s");
                SetWindowTextA(g_hwnd_status, txt);
            }
            refresh_list();
        } else {
            gui_boot_log("engine ready: FAILED - actions stay disabled");
            MessageBoxA(hwnd,
                        "Failed to initialize the Nexus engine.\n"
                        "Check the data directory permissions, then open\n"
                        "this window again. Details: <data>\\logs\\engine.log",
                        NEXUS_APP_NAME, MB_ICONERROR);
            if (g_hwnd_status)
                SetWindowTextA(g_hwnd_status,
                               "Engine failed to start - see logs.");
        }
        return 0;
    }

    case NEXUS_WM_ASYNCDONE: {
        /* Doctor / Hyper-V status finished off-thread: show it now. */
        char *rep = g_async.buf;
        if (rep[0] == '\0')
            nx_snfmt(rep, (int)sizeof(g_async.buf),
                     "No report produced (rc=%d).", g_async.rc);
        if (g_async.kind == GUI_ASYNC_DOCTOR) {
            bool qemu_missing = (g_async.rc & 0x3) != 0x3;
            bool fatal = qemu_missing &&
                         nexus_get_default_backend() != NEXUS_BACKEND_HYPERV;
            MessageBoxA(hwnd, rep, "Nexus Doctor",
                        fatal ? MB_ICONWARNING : MB_ICONINFORMATION);
        } else if (g_async.kind == GUI_ASYNC_PERF) {
            MessageBoxA(hwnd, rep, "Nexus Perf",
                        g_async.rc == 0 ? MB_ICONINFORMATION : MB_ICONWARNING);
        } else {
            MessageBoxA(hwnd, rep, "Hyper-V Status",
                        MB_OK | MB_ICONINFORMATION);
        }
        InterlockedExchange(&g_async_busy, 0);
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, IDT_REFRESH);

        /* v3.1: the engine init may still be running (user closed during
         * the first seconds). Join it first - nexus_shutdown() must never
         * race nexus_init(). All engine-internal probes are time-bounded
         * (PowerShell 20 s worst case), so 30 s covers even a pathological
         * machine; after the join the thread has ALWAYS set g_init_result.
         * Detached QEMU children survive (engine design). */
        if (g_init_thread) {
            WaitForSingleObject(g_init_thread, 30000);
            CloseHandle(g_init_thread);
            g_init_thread = NULL;
        }
        /* The async report worker too: nexus_shutdown() below must not
         * race its in-flight PowerShell probe. */
        if (g_async_thread) {
            WaitForSingleObject(g_async_thread, 25000);
            CloseHandle(g_async_thread);
            g_async_thread = NULL;
        }
        if (g_engine_ready || g_init_result == 1) {
            gui_boot_log("shutting engine down");
            nexus_shutdown();
        }
        gui_boot_log("window destroyed");
        g_hwnd_main = NULL;
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }
}

/* ------------------------------------------------------------------ */
/* gui_run - public entry called from WinMain (main.c)                 */
/* ------------------------------------------------------------------ */

int gui_run(HINSTANCE hInstance)
{
    WNDCLASSEXA wc;
    INITCOMMONCONTROLSEX icc;
    MSG msg;
    BOOL gm;
    int rc, sw, sh, x, y;
    char title[96];

    g_hInst = hInstance;
    g_boot_ms = 0;
    gui_boot_log("gui_run: start (window-first boot, v3.1)");
    g_hwnd_main = NULL;
    g_hwnd_list = NULL;
    g_hwnd_status = NULL;
    g_hwnd_title = NULL;
    g_hwnd_subtitle = NULL;
    g_shadow_count = 0;
    memset(g_ctl, 0, sizeof(g_ctl));

    /* --- GDI objects (all deleted in gui_cleanup_gdi after the loop) --- */
    g_brush_bg   = CreateSolidBrush(COL_BG);
    g_brush_card = CreateSolidBrush(COL_CARD);
    g_font_ui    = CreateFontA(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    g_font_title = CreateFontA(-24, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    if (g_brush_bg == NULL || g_brush_card == NULL) {
        MessageBoxA(NULL, "Failed to create GUI resources.",
                    NEXUS_APP_NAME, MB_ICONERROR);
        gui_cleanup_gdi();
        return 1;
    }

    /* --- common controls (ListView v5+ works even without a manifest) --- */
    memset(&icc, 0, sizeof(icc));
    icc.dwSize = (DWORD)sizeof(icc);
    icc.dwICC  = ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icc);

    /* --- main window class --- */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = (UINT)sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = main_wnd_proc;
    wc.hInstance     = hInstance;
    wc.hIcon         = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
    wc.hIconSm       = wc.hIcon;
    wc.hCursor       = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = g_brush_bg;
    wc.lpszClassName = NEXUS_WND_CLASS;
    if (RegisterClassExA(&wc) == 0) {
        MessageBoxA(NULL, "Window class registration failed.",
                    NEXUS_APP_NAME, MB_ICONERROR);
        gui_cleanup_gdi();
        return 1;
    }

    /* --- create/clone dialog class --- */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = (UINT)sizeof(wc);
    wc.lpfnWndProc   = dlg_wnd_proc;
    wc.hInstance     = hInstance;
    wc.hIcon         = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
    wc.hIconSm       = wc.hIcon;
    wc.hCursor       = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = g_brush_bg;
    wc.lpszClassName = NEXUS_DLG_CLASS;
    if (RegisterClassExA(&wc) == 0) {
        MessageBoxA(NULL, "Dialog class registration failed.",
                    NEXUS_APP_NAME, MB_ICONERROR);
        gui_cleanup_gdi();
        return 1;
    }

    /* --- main window: 980x640, centered on the primary screen --- */
    nx_snfmt(title, (int)sizeof(title), "%s v%s",
             NEXUS_APP_NAME, nexus_get_version());
    sw = GetSystemMetrics(SM_CXSCREEN);
    sh = GetSystemMetrics(SM_CYSCREEN);
    x = (sw - NEXUS_MAIN_W) / 2;
    y = (sh - NEXUS_MAIN_H) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    g_hwnd_main = CreateWindowExA(0, NEXUS_WND_CLASS, title,
                                  WS_OVERLAPPEDWINDOW,
                                  x, y, NEXUS_MAIN_W, NEXUS_MAIN_H,
                                  NULL, NULL, hInstance, NULL);
    if (g_hwnd_main == NULL) {
        MessageBoxA(NULL, "Window creation failed.",
                    NEXUS_APP_NAME, MB_ICONERROR);
        gui_cleanup_gdi();
        return 1;
    }

    ShowWindow(g_hwnd_main, SW_SHOW);
    UpdateWindow(g_hwnd_main);
    gui_boot_log("main window shown");

    /* v3.1: engine init OFF the UI path. The window is up; actions stay
     * guarded (WM_COMMAND) until NEXUS_WM_INITDONE arrives. If the
     * thread cannot even be created, fail LOUDLY instead of silently
     * showing a dead UI - that is the v3.0 bug this rewrites. */
    if (!g_engine_ready && g_init_thread == NULL) {
        if (g_hwnd_status)
            SetWindowTextA(g_hwnd_status, "Initializing engine...");
        g_init_thread = CreateThread(NULL, 0, gui_init_thread, NULL, 0, NULL);
        if (!g_init_thread) {
            MessageBoxA(g_hwnd_main,
                        "Failed to start the engine worker thread.",
                        NEXUS_APP_NAME, MB_ICONERROR);
        }
    }

    /* v3.1: initial 1.5 s arm; WM_TIMER re-arms itself adaptively (1.2 s
     * while any VM is RUNNING, 4 s when idle) and only diffs the changed
     * cells. */
    SetTimer(g_hwnd_main, IDT_REFRESH, 1500, NULL);

    /* --- message loop --- */
    while ((gm = GetMessageA(&msg, NULL, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    rc = (gm == -1) ? 1 : (int)msg.wParam;
    gui_boot_log("message loop ended");

    gui_cleanup_gdi();
    return rc;
}

#endif /* _WIN32 */
