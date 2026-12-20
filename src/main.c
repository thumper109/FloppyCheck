/*
 * FloppyCheck - Dual-Drive Concurrent 880K DD Floppy Formatter & Verifier
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Intended for release under GNU GPLv3.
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

    (void)argc;
    (void)argv;

    disk_init();
    log_init();

    if (!gui_init()) {
        log_clear();
        gui_cleanup();
        return 20;
    }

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

    disk_cleanup();
    log_clear();
    gui_cleanup();
    return 0;
}
