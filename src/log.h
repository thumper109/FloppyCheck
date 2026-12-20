/*
 * FloppyCheck - Scrollable log list management.
 *
 * Released under GNU GPLv3.
 */

#ifndef FLOPPYCHECK_LOG_H
#define FLOPPYCHECK_LOG_H

#include <exec/lists.h>
#include <intuition/intuition.h>

void         log_init(void);
void         log_bind_gadget(struct Window *win, struct Gadget *gad);
struct List *log_get_list(void);
void         log_clear(void);
void         log_append(const char *line);

#endif /* FLOPPYCHECK_LOG_H */
