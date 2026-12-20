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

typedef enum {
    LED_UNTESTED = 0,
    LED_FAIL,
    LED_PASS
} LedState;

BOOL  gui_init(void);
void  gui_cleanup(void);
ULONG gui_get_sigmask(void);
BOOL  gui_handle_events(void);

void  gui_set_slot_status(LONG slot, const char *msg);
void  gui_set_slot_busy(LONG slot, BOOL busy);
void  gui_set_slot_led(LONG slot, LedState state);
void  gui_update_counts(LONG pass_count, LONG fail_count);
void  gui_beep(void);

#endif /* FLOPPYCHECK_GUI_H */
