/*
 * FloppyCheck - GadTools GUI window, gadgets, and event handling.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#ifndef FLOPPYCHECK_GUI_H
#define FLOPPYCHECK_GUI_H

#include <exec/types.h>

/* Per-slot status indicator states rendered next to the drive cycle gadget. */
typedef enum {
    LED_UNTESTED = 0, /* Amber: idle, newly selected, aborted, or in progress */
    LED_FAIL,         /* Red:   I/O error, verify mismatch, write-protect, or format error */
    LED_PASS          /* Green: all tracks verified OK (format succeeded or skipped) */
} LedState;

/* Open shared libraries, build GadTools gadgets/menus, and open the window. */
BOOL  gui_init(void);

/* Detach log/menus, release pens, close window, free gadgets, close libraries. */
void  gui_cleanup(void);

/* Return the Exec signal bitmask for the window's IDCMP UserPort (0 if closed). */
ULONG gui_get_sigmask(void);

/* Drain pending IDCMP messages; returns FALSE when the user chooses to quit. */
BOOL  gui_handle_events(void);

/* Update the bordered status text box for the given slot (0..NUM_SLOTS-1). */
void  gui_set_slot_status(LONG slot, const char *msg);

/* Enable or disable the slot's drive selector while a test is running. */
void  gui_set_slot_busy(LONG slot, BOOL busy);

/* Update and repaint the coloured status indicator for the given slot. */
void  gui_set_slot_led(LONG slot, LedState state);

/* Refresh the shared PASS / FAIL counter gadget text. */
void  gui_update_counts(LONG pass_count, LONG fail_count);

/* Show a modal confirmation requester before overwriting DF<unit>:; TRUE = Start. */
BOOL  gui_confirm_start(LONG unit);

/* Trigger a standard Intuition screen flash/beep on test completion or error. */
void  gui_beep(void);

#endif /* FLOPPYCHECK_GUI_H */
