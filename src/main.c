/*
 * FloppyCheck - Dual-Drive Concurrent 880K DD Floppy Formatter & Verifier
 * Application entry point and Exec Wait() event loop.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Intended for release under GNU GPLv3.
 *
 * Architecture overview:
 *   - main.c   : Startup, combined Exec signal Wait() loop, ordered shutdown.
 *   - gui.c    : GadTools window/menus, ASL save requester, LED indicators.
 *   - disk.c   : Asynchronous trackdisk.device state machine (one per slot).
 *   - format.c : External AmigaDOS Format runner with stdout capture.
 *   - log.c    : Exec List backing store for the read-only ListView log pane.
 *
 * Build with m68k-amigaos-gcc via Makefile:
 *   make
 */

#include <exec/types.h>
#include <proto/exec.h>

#include "disk.h"
#include "gui.h"
#include "log.h"

int main(int argc, char **argv)
{
    BOOL  running = TRUE;
    ULONG win_sig;
    ULONG sigs;
    ULONG recvd;

    /* Workbench/CLI arguments are currently unused. */
    (void)argc;
    (void)argv;

    /* Initialise engine state and empty log list before opening the window. */
    disk_init();
    log_init();

    if (!gui_init()) {
        log_clear();
        gui_cleanup();
        return 20; /* AmigaDOS RETURN_FAIL */
    }

    /*
     * Single-threaded, zero-polling event loop:
     * sleep in Exec Wait() until either the window's IDCMP port or any active
     * trackdisk.device MsgPort signals completion.
     */
    while (running) {
        win_sig = gui_get_sigmask();
        sigs    = win_sig | disk_get_sigmask();
        recvd   = Wait(sigs);

        if (recvd & win_sig) {
            if (!gui_handle_events()) {
                running = FALSE;
            }
        }
        disk_process_signals(recvd);
    }

    /*
     * Shutdown order matters:
     *   1. Abort/close any active trackdisk.device I/O and turn motors off.
     *   2. Free log nodes (while the gadget binding is safely detached or valid).
     *   3. Release pens/menus, close window, free gadgets, close libraries.
     */
    disk_cleanup();
    log_clear();
    gui_cleanup();
    return 0;
}
