/*
 * =====================================================================
 * Nexus Android Emulator v3.0.0 - application entry point (main.c)
 * =====================================================================
 *
 * One translation unit, two faces:
 *
 *   Windows ("NexusAndroid.exe", built with -mwindows):
 *     - launched with command line arguments -> console mode: attach to
 *       the parent console (cmd.exe / PowerShell) or allocate a fresh
 *       one, redirect stdout/stderr/stdin to it, then hand off to
 *       cli_main() from cli.c so the GUI binary doubles as a full CLI.
 *     - launched bare -> run the Win32 GUI (gui_win.c). v3.1: the window
 *       is created and shown FIRST and nexus_init() runs on a background
 *       thread (init can block for tens of seconds in PowerShell probes
 *       when Hyper-V instances exist - v3.0 blocked the window on it,
 *       which users saw as "opened but nothing appeared"). gui_win.c
 *       posts the result back to the window and owns nexus_shutdown().
 *
 *   Linux ("nexus-gui", console subsystem):
 *     gui_win.c compiles to an empty translation unit (it is one big
 *     #ifdef _WIN32), so main() prints a hint that the GUI requires
 *     Windows and delegates to cli_main() - the CLI is the Linux
 *     interface (see CMakeLists.txt, NEXUS_CONSOLE_GUI build).
 *
 * Build-system note: the Windows GUI executable must also link cli.c,
 * otherwise the cli_main() reference below is unresolved.
 * =====================================================================
 */

#include "nexus_core.h"

#include <stdio.h>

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

/* MinGW CRT command line globals. They are not reliably visible with
 * -std=c11 (__STRICT_ANSI__ hides the stdlib.h declarations), so they
 * are redeclared here - identical types merge cleanly with any
 * declaration the headers do provide, and the symbols ship in the CRT. */
extern int __argc;
extern char **__argv;

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,
                   LPSTR lpCmdLine, int nCmdShow)
{
    int rc;
    BOOL fresh_console = FALSE;

    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    /* ---- command line mode: behave like the `nexus` console binary ---- */
    if (__argc > 1) {
        char line[64];

        /* Reuse the launching console when there is one (running from
         * cmd.exe / PowerShell); otherwise pop up a fresh console. */
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
            fresh_console = AllocConsole();
        }
        if (!freopen("CONOUT$", "w", stdout)) { /* keep streams valid */ }
        if (!freopen("CONOUT$", "w", stderr)) { /* best effort */ }
        if (!freopen("CONIN$", "r", stdin))    { /* best effort */ }

        rc = cli_main(__argc, __argv);

        /* A freshly allocated console would vanish with the process;
         * give the user a chance to read the output. */
        if (fresh_console) {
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
