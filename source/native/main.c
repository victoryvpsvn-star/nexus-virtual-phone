/*
 * =====================================================================
 * Nexus Android Emulator v3.3.0 - application entry point (main.c)
 * =====================================================================
 *
 * One translation unit, two faces:
 *
 *   Windows ("NexusAndroid.exe", built with -mwindows):
 *     - v3.3 CRITICAL FIX ("GUI never opens"): WinMain no longer reads
 *       __argc/__argv. Those are DATA IMPORTS from msvcrt.dll; in a
 *       GUI-subsystem MinGW binary the DLL's copies can be uninitialized
 *       garbage on real Windows and under Wine (reproduced: v3.2 read
 *       __argc>=2 with an empty argv[1], fell into the CLI branch,
 *       printed usage and exited - the user never saw a window). The
 *       command line is now parsed locally from GetCommandLineA() via
 *       nx_cmdline_to_argv() with the exact MSVCRT rules.
 *     - "--gui" or "/gui" anywhere on the command line forces GUI mode
 *       (Launch-GUI.bat passes it explicitly - belt and braces).
 *     - launched with other arguments -> console mode: attach to the
 *       parent console (cmd.exe / PowerShell) or allocate a fresh one,
 *       redirect stdout/stderr/stdin, then hand off to cli_main().
 *     - launched bare -> run the Win32 GUI (gui_win.c). The window is
 *       created and shown FIRST and nexus_init() runs on a background
 *       thread (v3.1+; init can block for tens of seconds in PowerShell
 *       probes when Hyper-V instances exist).
 *
 *   Linux ("nexus-gui", console subsystem):
 *     gui_win.c compiles to an empty translation unit (it is one big
 *     #ifdef _WIN32), so main() prints a hint that the GUI requires
 *     Windows and delegates to cli_main() - the CLI is the Linux
 *     interface (see CMakeLists.txt, NEXUS_CONSOLE_GUI build).
 *
 * Build-system note: the Windows GUI executable must also link cli.c,
 * otherwise the cli_main() reference below is unresolved. Since v3.3
 * the GUI target defines NEXUS_CONSOLE_GUI so cli.c's own main() is
 * compiled out (v3.2 shipped both main() and WinMain() in one image).
 * =====================================================================
 */

#include "nexus_core.h"
#include "util.h"

#include <string.h>

/* The full CLI lives in cli.c (target `nexus`, and linked into the
 * combined GUI builds). cli_main() owns its engine lifecycle. */
extern int cli_main(int argc, char **argv);

#ifdef _WIN32

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601        /* Windows 7+; must precede windows.h */
#endif
#include <windows.h>

/* Win32 GUI entry point, defined in gui_win.c (empty on non-Windows). */
extern int gui_run(HINSTANCE hInstance);

/* Local argv for one process lifetime. 64 args x 8 KB is far beyond
 * anything the CLI accepts; the buffers are static so they never die
 * while cli_main() might still hold pointers into them. */
#define NX_ARG_MAX  64
#define NX_ARG_BUF  8192
static char *s_argv[NX_ARG_MAX];
static char  s_argbuf[NX_ARG_BUF];

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,
                   LPSTR lpCmdLine, int nCmdShow)
{
    int rc, argc, i, force_gui = 0, cli_argc = 0;
    char *cli_argv[NX_ARG_MAX];
    BOOL fresh_console = FALSE;

    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    /* ---- v3.3: parse the command line OURSELVES. Never trust the
     * msvcrt.dll __argc/__argv data imports (see file header). ---- */
    argc = nx_cmdline_to_argv(GetCommandLineA(), s_argv, NX_ARG_MAX,
                              s_argbuf, sizeof(s_argbuf));
    if (argc < 0) {
        /* Pathological command line (too long / too many args): the
         * safest interpretation is "user double-clicked something
         * weird" - open the GUI, which cannot be hurt by args. */
        argc = 0;
    }

    /* Split out a possible --gui / /gui force flag. */
    for (i = 1; i < argc; i++) {
        if (strcmp(s_argv[i], "--gui") == 0 ||
            strcmp(s_argv[i], "/gui") == 0 ||
            strcmp(s_argv[i], "-gui") == 0) {
            force_gui = 1;
        }
    }

    if (!force_gui && argc > 1) {
        /* ---- command line mode: behave like the `nexus` console
         * binary. Rebuild argv without the program name. ---- */
        for (i = 1; i < argc && i < NX_ARG_MAX; i++) {
            cli_argv[cli_argc++] = s_argv[i];
        }
        /* cli_main(argc, argv) expects argv[0] = program name. Use a
         * harmless constant: the CLI never prints argv[0]. */
        {
            static char prog0[] = "nexus";
            char *full[NX_ARG_MAX];
            int n = 0;
            full[n++] = prog0;
            for (i = 0; i < cli_argc && n < NX_ARG_MAX; i++) {
                full[n++] = cli_argv[i];
            }

            /* Reuse the launching console when there is one (running
             * from cmd.exe / PowerShell); otherwise pop up a fresh
             * console. */
            if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
                fresh_console = AllocConsole();
            }
            if (!freopen("CONOUT$", "w", stdout)) { /* keep streams valid */ }
            if (!freopen("CONOUT$", "w", stderr)) { /* best effort */ }
            if (!freopen("CONIN$", "r", stdin))    { /* best effort */ }

            rc = cli_main(n, full);
        }

        /* A freshly allocated console would vanish with the process;
         * give the user a chance to read the output. */
        if (fresh_console) {
            char line[64];
            fputs("\nPress Enter to close this window... ", stdout);
            fflush(stdout);
            if (fgets(line, (int)sizeof(line), stdin) == NULL) {
                /* EOF: nothing sensible to do, just exit */
            }
        }
        return rc;
    }

    /* ---- GUI mode (v3.1: window FIRST, engine init in background) ----
     * nexus_init() can block for tens of seconds (PowerShell adoption
     * probes per Hyper-V instance, ADB endpoint discovery). Showing the
     * window before it starts guarantees the user ALWAYS sees the UI
     * within milliseconds; gui_win.c greys the actions out until the
     * engine is up and calls nexus_shutdown() on exit. */
    rc = gui_run(hInstance);

    return rc;
}

#else /* !_WIN32 */

/*
 * Linux / other: no GUI layer. With arguments, run the CLI directly;
 * launched bare (the user obviously wanted the GUI), print a hint and
 * still fall through to the CLI - it is the supported interface here.
 */
int main(int argc, char **argv)
{
    if (argc <= 1) {
        fputs("GUI requires Windows. Use the 'nexus' CLI.\n", stdout);
    }
    return cli_main(argc, argv);
}

#endif /* _WIN32 */
