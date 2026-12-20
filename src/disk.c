/*
 * FloppyCheck - Asynchronous trackdisk.device dual-drive test engine.
 *
 * Each UI slot owns an independent state machine with its own MsgPort,
 * IOExtTD request, and Chip RAM track buffers (write + read). Because all
 * track formatting and reading uses SendIO() instead of DoIO(), two drives
 * can run concurrently while the GUI remains responsive in a single Wait()
 * loop.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <devices/trackdisk.h>

#include <proto/exec.h>

#include <stdio.h>
#include <string.h>

#include "config.h"
#include "disk.h"
#include "format.h"
#include "gui.h"
#include "log.h"

/* Per-slot state machine stages for asynchronous surface verification. */
typedef enum {
    STATE_IDLE = 0,
    STATE_FORMAT_TRACK,
    STATE_READ_TRACK
} JobState;

/*
 * Runtime state and Exec resources for one drive slot.
 * Kept strictly free of Intuition/GadTools pointers; all UI updates go
 * through the gui_* and log_* helper functions.
 */
typedef struct {
    LONG            slot;       /* Slot index in jobs[] (0..NUM_SLOTS-1). */
    LONG            unit;       /* Selected trackdisk unit (0=DF0:..3=DF3:). */
    JobState        state;      /* Current state-machine step. */
    LONG            track;      /* Current logical track (0..TOTAL_TRACKS-1). */
    LONG            pat;        /* Index into patterns[] (0 or 1). */
    BOOL            io_pending; /* TRUE between SendIO() and reply/WaitIO(). */
    struct MsgPort *port;       /* Reply port waited on by main event loop. */
    struct IOExtTD *io;         /* trackdisk.device extended I/O request. */
    UBYTE          *write_buf;  /* Chip RAM buffer filled with test pattern. */
    UBYTE          *read_buf;   /* Chip RAM buffer receiving read-back track. */
} DriveJob;

/* Alternating bit patterns (10101010 and 01010101) to catch stuck/weak bits. */
static const UBYTE patterns[2] = { 0xAA, 0x55 };

static DriveJob jobs[NUM_SLOTS];
static LONG     pass_count  = 0;
static LONG     fail_count  = 0;
static BOOL     skip_format = FALSE;

/* Synchronously spin down the drive motor (TD_MOTOR length 0 = off). */
static void motor_off(struct IOExtTD *io)
{
    io->iotd_Req.io_Command = TD_MOTOR;
    io->iotd_Req.io_Length  = 0;
    DoIO((struct IORequest *)io);
}

/*
 * Release all resources owned by a drive job and return the slot to STATE_IDLE.
 * Safe to call after partial allocation failures or when already idle.
 * Note: callers must NOT leave j->io non-NULL if OpenDevice() failed, because
 * CloseDevice()/motor_off() must only run on a successfully opened unit.
 */
static void close_job_resources(DriveJob *j)
{
    if (j->io) {
        /* Always drain an outstanding SendIO() before closing the device. */
        if (j->io_pending) {
            AbortIO((struct IORequest *)j->io);
            WaitIO((struct IORequest *)j->io);
            j->io_pending = FALSE;
        }
        motor_off(j->io);
        CloseDevice((struct IORequest *)j->io);
        DeleteIORequest((struct IORequest *)j->io);
        j->io = NULL;
    }
    if (j->port) {
        DeleteMsgPort(j->port);
        j->port = NULL;
    }
    if (j->write_buf) {
        FreeMem(j->write_buf, TRACK_SIZE);
        j->write_buf = NULL;
    }
    if (j->read_buf) {
        FreeMem(j->read_buf, TRACK_SIZE);
        j->read_buf = NULL;
    }
    j->state = STATE_IDLE;
    gui_set_slot_busy(j->slot, FALSE);
}

/* Queue an asynchronous TD_FORMAT for the job's current track and pattern. */
static void send_format_track(DriveJob *j)
{
    char msg[80];

    sprintf(msg, "DF%ld: Testing track %ld / %ld...", j->unit, j->track + 1, (LONG)TOTAL_TRACKS);
    gui_set_slot_status(j->slot, msg);

    memset(j->write_buf, patterns[j->pat], TRACK_SIZE);
    j->io->iotd_Req.io_Command = TD_FORMAT;
    j->io->iotd_Req.io_Data    = (APTR)j->write_buf;
    j->io->iotd_Req.io_Offset  = j->track * TRACK_SIZE;
    j->io->iotd_Req.io_Length  = TRACK_SIZE;
    j->state      = STATE_FORMAT_TRACK;
    j->io_pending = TRUE;
    SendIO((struct IORequest *)j->io);
}

/* Queue an asynchronous CMD_READ to verify the track just written by TD_FORMAT. */
static void send_read_track(DriveJob *j)
{
    memset(j->read_buf, 0, TRACK_SIZE);
    j->io->iotd_Req.io_Command = CMD_READ;
    j->io->iotd_Req.io_Data    = (APTR)j->read_buf;
    j->io->iotd_Req.io_Offset  = j->track * TRACK_SIZE;
    j->io->iotd_Req.io_Length  = TRACK_SIZE;
    j->state      = STATE_READ_TRACK;
    j->io_pending = TRUE;
    SendIO((struct IORequest *)j->io);
}

/*
 * Drain completed replies from a job's MsgPort and advance its state machine:
 *   TD_FORMAT reply -> send CMD_READ for the same track
 *   CMD_READ  reply -> compare byte-for-byte against write_buf, then advance
 *                      to next pattern/track (or finish and optionally format).
 *
 * Returns immediately whenever close_job_resources() is called, because doing
 * so deletes j->port.
 */
static void handle_job_reply(DriveJob *j)
{
    struct Message *m;
    char            msg[96];
    LONG            i;

    while ((m = GetMsg(j->port)) != NULL) {
        j->io_pending = FALSE;

        if (j->io->iotd_Req.io_Error != 0) {
            sprintf(msg, "FAIL: DF%ld: I/O error track %ld", j->unit, j->track);
            gui_set_slot_status(j->slot, msg);
            sprintf(msg, "[DF%ld:] I/O error on track %ld", j->unit, j->track);
            log_append(msg);
            fail_count++;
            gui_set_slot_led(j->slot, LED_FAIL);
            gui_update_counts(pass_count, fail_count);
            close_job_resources(j);
            gui_beep();
            return;
        }

        if (j->state == STATE_FORMAT_TRACK) {
            send_read_track(j);
        } else if (j->state == STATE_READ_TRACK) {
            /* Byte-for-byte compare of the track read back from the disk surface. */
            for (i = 0; i < TRACK_SIZE; i++) {
                if (j->read_buf[i] != j->write_buf[i]) {
                    sprintf(msg, "FAIL: DF%ld: mismatch track %ld", j->unit, j->track);
                    gui_set_slot_status(j->slot, msg);
                    sprintf(msg, "[DF%ld:] Verify mismatch on track %ld", j->unit, j->track);
                    log_append(msg);
                    fail_count++;
                    gui_set_slot_led(j->slot, LED_FAIL);
                    gui_update_counts(pass_count, fail_count);
                    close_job_resources(j);
                    gui_beep();
                    return;
                }
            }

            /* Run both patterns on each track before moving to the next track. */
            j->pat++;
            if (j->pat >= 2) {
                j->pat = 0;
                j->track++;
            }

            if (j->track >= TOTAL_TRACKS) {
                LONG done_unit = j->unit;

                /*
                 * Close trackdisk.device and spin down before calling AmigaDOS
                 * Format, which needs exclusive access to the drive.
                 */
                close_job_resources(j);

                if (skip_format) {
                    sprintf(msg, "PASS! DF%ld: verified (no format)", done_unit);
                    gui_set_slot_status(j->slot, msg);
                    sprintf(msg, "[DF%ld:] Verified OK (AmigaDOS format skipped).", done_unit);
                    log_append(msg);
                    gui_set_slot_led(j->slot, LED_PASS);
                    pass_count++;
                } else {
                    sprintf(msg, "DF%ld: Formatting AmigaDOS...", done_unit);
                    gui_set_slot_status(j->slot, msg);
                    if (format_disk_amigados(done_unit)) {
                        sprintf(msg, "PASS! DF%ld: verified & formatted", done_unit);
                        gui_set_slot_status(j->slot, msg);
                        gui_set_slot_led(j->slot, LED_PASS);
                        pass_count++;
                    } else {
                        sprintf(msg, "FAIL: DF%ld: Format failed", done_unit);
                        gui_set_slot_status(j->slot, msg);
                        gui_set_slot_led(j->slot, LED_FAIL);
                        fail_count++;
                    }
                }
                gui_update_counts(pass_count, fail_count);
                gui_beep();
                return;
            } else {
                send_format_track(j);
            }
        }
    }
}

void disk_init(void)
{
    LONG i;

    memset(jobs, 0, sizeof(jobs));
    for (i = 0; i < NUM_SLOTS; i++) {
        jobs[i].slot = i;
        jobs[i].unit = i;
    }
    pass_count  = 0;
    fail_count  = 0;
    skip_format = FALSE;
}

void disk_cleanup(void)
{
    LONG i;

    for (i = 0; i < NUM_SLOTS; i++) {
        close_job_resources(&jobs[i]);
    }
}

void disk_set_unit(LONG slot, LONG unit)
{
    if (slot < 0 || slot >= NUM_SLOTS) {
        return;
    }
    jobs[slot].unit = unit;
}

void disk_set_skip_format(BOOL skip)
{
    skip_format = skip;
}

void disk_toggle_job(LONG slot)
{
    DriveJob *j;
    LONG      other;
    char      msg[80];

    if (slot < 0 || slot >= NUM_SLOTS) {
        return;
    }

    j     = &jobs[slot];
    other = (slot == 0) ? 1 : 0;

    /* If already running, treat click as Abort/Stop */
    if (j->state != STATE_IDLE) {
        close_job_resources(j);
        gui_set_slot_led(slot, LED_UNTESTED);
        sprintf(msg, "DF%ld: Aborted by user.", j->unit);
        gui_set_slot_status(slot, msg);
        sprintf(msg, "[DF%ld:] Aborted by user.", j->unit);
        log_append(msg);
        return;
    }

    /* Prevent both slots testing the exact same unit at once */
    if (jobs[other].state != STATE_IDLE && jobs[other].unit == j->unit) {
        sprintf(msg, "DF%ld: already in use by other slot!", j->unit);
        gui_set_slot_status(slot, msg);
        return;
    }

    /* Confirm destructive overwrite only when starting, never when aborting. */
    if (!gui_confirm_start(j->unit)) {
        return;
    }

    /*
     * trackdisk.device DMA requires buffers located in Chip RAM (MEMF_CHIP).
     * Each active slot uses 2 * TRACK_SIZE (~11 KB), or ~22 KB for both drives.
     */
    j->write_buf = (UBYTE *)AllocMem(TRACK_SIZE, MEMF_CHIP | MEMF_CLEAR);
    j->read_buf  = (UBYTE *)AllocMem(TRACK_SIZE, MEMF_CHIP | MEMF_CLEAR);
    if (!j->write_buf || !j->read_buf) {
        gui_set_slot_status(slot, "ERROR: Out of Chip RAM");
        close_job_resources(j);
        return;
    }

    j->port = CreateMsgPort();
    if (!j->port) {
        gui_set_slot_status(slot, "ERROR: No MsgPort");
        close_job_resources(j);
        return;
    }

    j->io = (struct IOExtTD *)CreateIORequest(j->port, sizeof(struct IOExtTD));
    if (!j->io) {
        gui_set_slot_status(slot, "ERROR: No IORequest");
        close_job_resources(j);
        return;
    }

    if (OpenDevice(TD_NAME, j->unit, (struct IORequest *)j->io, 0) != 0) {
        sprintf(msg, "ERROR: DF%ld: not available", j->unit);
        gui_set_slot_status(slot, msg);
        log_append(msg);
        /* Free IORequest directly so close_job_resources() skips CloseDevice(). */
        DeleteIORequest((struct IORequest *)j->io);
        j->io = NULL;
        close_job_resources(j);
        return;
    }

    /* TD_CHANGESTATE returns io_Actual == 0 when a disk is inserted. */
    j->io->iotd_Req.io_Command = TD_CHANGESTATE;
    DoIO((struct IORequest *)j->io);
    if (j->io->iotd_Req.io_Actual != 0) {
        sprintf(msg, "Insert disk in DF%ld: first!", j->unit);
        gui_set_slot_status(slot, msg);
        close_job_resources(j);
        return;
    }

    /* TD_PROTSTATUS returns io_Actual == 0 when the disk is writable. */
    j->io->iotd_Req.io_Command = TD_PROTSTATUS;
    DoIO((struct IORequest *)j->io);
    if (j->io->iotd_Req.io_Actual != 0) {
        sprintf(msg, "FAIL: DF%ld: is write-protected", j->unit);
        gui_set_slot_status(slot, msg);
        gui_set_slot_led(slot, LED_FAIL);
        log_append(msg);
        close_job_resources(j);
        return;
    }

    j->track = 0;
    j->pat   = 0;
    gui_set_slot_led(slot, LED_UNTESTED);
    sprintf(msg, "[DF%ld:] Started surface check...", j->unit);
    log_append(msg);
    gui_set_slot_busy(slot, TRUE);
    send_format_track(j);
}

ULONG disk_get_sigmask(void)
{
    ULONG sigs = 0;
    LONG  i;

    for (i = 0; i < NUM_SLOTS; i++) {
        if (jobs[i].port) {
            sigs |= (1L << jobs[i].port->mp_SigBit);
        }
    }
    return sigs;
}

void disk_process_signals(ULONG recvd)
{
    LONG i;

    for (i = 0; i < NUM_SLOTS; i++) {
        if (jobs[i].port && (recvd & (1L << jobs[i].port->mp_SigBit))) {
            handle_job_reply(&jobs[i]);
        }
    }
}
