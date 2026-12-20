/*
 * FloppyCheck - Dual-Drive Concurrent 880K DD Floppy Formatter & Verifier
 * Shared constants and configuration.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#ifndef FLOPPYCHECK_CONFIG_H
#define FLOPPYCHECK_CONFIG_H

#include <exec/types.h>
#include <devices/trackdisk.h>

#ifndef NUMCYLS
#define NUMCYLS 80
#endif

#ifndef NUMHEADS
#define NUMHEADS 2
#endif

#define TRACK_SIZE   (NUMSECS * TD_SECTOR)   /* 11 * 512 = 5632 bytes */
#define TOTAL_TRACKS (NUMCYLS * NUMHEADS)    /* 80 * 2   = 160 tracks */
#define NUM_SLOTS    2

#endif /* FLOPPYCHECK_CONFIG_H */
