/*
 * FloppyCheck - AmigaDOS quick format helper.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#ifndef FLOPPYCHECK_FORMAT_H
#define FLOPPYCHECK_FORMAT_H

#include <exec/types.h>

/*
 * Quick-format DF<unit>: as an AmigaDOS volume named "Empty" (no icons).
 * Stdout from the Format command is captured and appended to the app log.
 * Call only after trackdisk.device has been closed for that unit.
 * Returns TRUE if Format exited with return code 0.
 */
BOOL format_disk_amigados(LONG unit);

#endif /* FLOPPYCHECK_FORMAT_H */
