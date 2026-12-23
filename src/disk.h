/*
 * FloppyCheck - Asynchronous trackdisk.device dual-drive test engine.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#ifndef FLOPPYCHECK_DISK_H
#define FLOPPYCHECK_DISK_H

#include <exec/types.h>

/* Initialise all drive job slots and reset PASS/FAIL counters and options. */
void  disk_init(void);

/* Abort any in-flight I/O, stop motors, uninhibit drives, and free resources. */
void  disk_cleanup(void);

/* Assign a floppy unit number (0..3 for DF0:..DF3:) to a UI slot (0..NUM_SLOTS-1). */
void  disk_set_unit(LONG slot, LONG unit);

/* When TRUE, passing disks skip the post-test AmigaDOS Format step. */
void  disk_set_skip_format(BOOL skip);

/* Start a new test if the slot is idle (after confirmation), or abort if active. */
void  disk_toggle_job(LONG slot);

/* Return the OR'd Exec signal mask for all currently open job MsgPorts. */
ULONG disk_get_sigmask(void);

/* Handle completed trackdisk.device replies matching the received Exec signals. */
void  disk_process_signals(ULONG recvd);

#endif /* FLOPPYCHECK_DISK_H */
