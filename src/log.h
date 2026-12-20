/*
 * FloppyCheck - Scrollable log list management.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#ifndef FLOPPYCHECK_LOG_H
#define FLOPPYCHECK_LOG_H

#include <exec/lists.h>
#include <intuition/intuition.h>

/* Initialise the internal Exec List before any log operations or GUI creation. */
void         log_init(void);

/*
 * Attach or detach (pass NULL, NULL) the GadTools LISTVIEW_KIND gadget that
 * displays the log. Must be detached before closing the window or freeing gadgets.
 */
void         log_bind_gadget(struct Window *win, struct Gadget *gad);

/* Return a pointer to the backing Exec List for initial GTLV_Labels setup. */
struct List *log_get_list(void);

/* Free all log entries and update the bound ListView if attached. */
void         log_clear(void);

/* Copy and append a single non-empty line to the log, updating the ListView. */
void         log_append(const char *line);

/* Write all log lines chronologically to path; returns FALSE on any I/O error. */
BOOL         log_save(const char *path);

#endif /* FLOPPYCHECK_LOG_H */
