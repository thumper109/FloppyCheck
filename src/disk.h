/*
 * FloppyCheck - Asynchronous trackdisk.device dual-drive test engine.
 *
 * Released under GNU GPLv3.
 */

#ifndef FLOPPYCHECK_DISK_H
#define FLOPPYCHECK_DISK_H

#include <exec/types.h>

void  disk_init(void);
void  disk_cleanup(void);
void  disk_set_unit(LONG slot, LONG unit);
void  disk_toggle_job(LONG slot);
ULONG disk_get_sigmask(void);
void  disk_process_signals(ULONG recvd);

#endif /* FLOPPYCHECK_DISK_H */
