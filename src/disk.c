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
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>

#include <proto/exec.h>
#include <proto/dos.h>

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

/* Max active DOS handlers inhibited simultaneously for one physical drive. */
#define MAX_INHIBITED_DEVS 8
#define DEV_NAME_LEN       36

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
    char            inhibited_devs[MAX_INHIBITED_DEVS][DEV_NAME_LEN];
    LONG            inhibited_count;
} DriveJob;

/* Alternating bit patterns (10101010 and 01010101) to catch stuck/weak bits. */
static const UBYTE patterns[2] = { 0xAA, 0x55 };

static DriveJob jobs[NUM_SLOTS];
static LONG     pass_count  = 0;
static LONG     fail_count  = 0;
static BOOL     skip_format = FALSE;

/* Portable ASCII case-insensitive equality for NUL-terminated strings. */
static BOOL str_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca += ('a' - 'A');
        if (cb >= 'A' && cb <= 'Z') cb += ('a' - 'A');
        if (ca != cb) {
            return FALSE;
        }
    }
    return (*a == '\0' && *b == '\0');
}

/* Portable ASCII case-insensitive equality between sized buffer and C string. */
static BOOL str_ieq_n(const char *a, ULONG len, const char *b)
{
    ULONG i;

    for (i = 0; i < len; i++) {
        char ca = a[i];
        char cb = b[i];
        if (cb == '\0') {
            return FALSE;
        }
        if (ca >= 'A' && ca <= 'Z') ca += ('a' - 'A');
        if (cb >= 'A' && cb <= 'Z') cb += ('a' - 'A');
        if (ca != cb) {
            return FALSE;
        }
    }
    return (b[len] == '\0');
}

/*
 * Return TRUE if the Exec device name in a FileSysStartupMsg belongs to a
 * floppy driver sharing physical drive units with trackdisk.device (e.g.
 * trackdisk.device for DF0:, mfm.device for CrossDOS PC0:).
 */
static BOOL is_floppy_exec_device(const char *dev, ULONG len)
{
    ULONG start = 0;
    ULONG i;

    for (i = 0; i < len; i++) {
        if (dev[i] == ':' || dev[i] == '/') {
            start = i + 1;
        }
    }

    dev += start;
    len -= start;

    return str_ieq_n(dev, len, "trackdisk.device") ||
           str_ieq_n(dev, len, "mfm.device")       ||
           str_ieq_n(dev, len, "diskspare.device") ||
           str_ieq_n(dev, len, "messydisk.device");
}

/*
 * Scan the AmigaDOS device list for all active filesystem handlers bound to
 * the given physical floppy unit (0..3). Only entries with dol_Task != NULL
 * are collected so unmounted or lazy-mounted handlers are never activated.
 *
 * IMPORTANT: Never call Inhibit() while holding LockDosList() — doing so can
 * deadlock because handlers lock the DOS list when processing ACTION_INHIBIT.
 */
static LONG collect_unit_dos_devices(LONG unit, char names[][DEV_NAME_LEN], LONG max_names)
{
    struct DosList *dl;
    char            df_name[16];
    char            entry_name[DEV_NAME_LEN];
    char            colon_name[DEV_NAME_LEN];
    LONG            count = 0;
    LONG            i;

    sprintf(df_name, "DF%ld", unit);

    dl = LockDosList(LDF_DEVICES | LDF_READ);
    while ((dl = NextDosEntry(dl, LDF_DEVICES)) != NULL) {
        const UBYTE *name_bstr;
        UBYTE        nlen;
        BOOL         matched = FALSE;

        /* Skip inactive/unstarted handlers; they cannot be accessing the drive. */
        if (!dl->dol_Task || dl->dol_Name == 0) {
            continue;
        }

        name_bstr = (const UBYTE *)BADDR(dl->dol_Name);
        if (!TypeOfMem((APTR)name_bstr)) {
            continue;
        }

        nlen = name_bstr[0];
        while (nlen > 0 && name_bstr[nlen] == '\0') {
            nlen--;
        }
        if (nlen == 0 || nlen >= DEV_NAME_LEN - 2) {
            continue;
        }

        memcpy(entry_name, name_bstr + 1, nlen);
        entry_name[nlen] = '\0';

        /* Always match the canonical DF<unit>: handler if running. */
        if (str_ieq(entry_name, df_name)) {
            matched = TRUE;
        } else {
            BPTR startup = dl->dol_misc.dol_handler.dol_Startup;
            if ((ULONG)startup > 0x40UL) {
                struct FileSysStartupMsg *fssm = (struct FileSysStartupMsg *)BADDR(startup);
                if (TypeOfMem(fssm) &&
                    fssm->fssm_Unit == (ULONG)unit &&
                    fssm->fssm_Device != 0 &&
                    fssm->fssm_Environ != 0) {
                    const UBYTE           *dev_bstr = (const UBYTE *)BADDR(fssm->fssm_Device);
                    const struct DosEnvec *de       = (const struct DosEnvec *)BADDR(fssm->fssm_Environ);
                    if (TypeOfMem((APTR)dev_bstr) && TypeOfMem((APTR)de) &&
                        de->de_TableSize >= 11 && de->de_TableSize <= 64) {
                        UBYTE dlen = dev_bstr[0];
                        while (dlen > 0 && dev_bstr[dlen] == '\0') {
                            dlen--;
                        }
                        if (is_floppy_exec_device((const char *)(dev_bstr + 1), dlen)) {
                            matched = TRUE;
                        }
                    }
                }
            }
        }

        if (matched && count < max_names) {
            BOOL dup = FALSE;
            memcpy(colon_name, entry_name, nlen);
            colon_name[nlen]     = ':';
            colon_name[nlen + 1] = '\0';
            for (i = 0; i < count; i++) {
                if (str_ieq(names[i], colon_name)) {
                    dup = TRUE;
                    break;
                }
            }
            if (!dup) {
                strcpy(names[count], colon_name);
                count++;
            }
        }
    }
    UnLockDosList(LDF_DEVICES | LDF_READ);

    return count;
}

/*
 * Inhibit AmigaDOS filesystem handlers for j->unit so the OS stops validating
 * or seeking the drive while FloppyCheck performs raw trackdisk.device I/O.
 * Returns FALSE if the primary DF<unit>: handler refuses ACTION_INHIBIT.
 */
static BOOL inhibit_unit(DriveJob *j)
{
    static char candidates[MAX_INHIBITED_DEVS][DEV_NAME_LEN];
    char        df_colon[16];
    char        msg[128];
    LONG        count;
    LONG        i;

    j->inhibited_count = 0;
    sprintf(df_colon, "DF%ld:", j->unit);

    count = collect_unit_dos_devices(j->unit, candidates, MAX_INHIBITED_DEVS);
    for (i = 0; i < count; i++) {
        if (Inhibit((STRPTR)candidates[i], DOSTRUE)) {
            strcpy(j->inhibited_devs[j->inhibited_count], candidates[i]);
            j->inhibited_count++;
        } else {
            LONG err = IoErr();
            snprintf(msg, sizeof(msg),
                     "[DF%ld:] Warning: Could not inhibit %.35s (err %ld)",
                     j->unit, candidates[i], err);
            log_append(msg);
            if (str_ieq(candidates[i], df_colon)) {
                return FALSE;
            }
        }
    }

    return TRUE;
}

/* Release all DOS handlers previously inhibited for this job. */
static void uninhibit_all(DriveJob *j)
{
    LONG i;

    for (i = j->inhibited_count - 1; i >= 0; i--) {
        Inhibit((STRPTR)j->inhibited_devs[i], DOSFALSE);
        j->inhibited_devs[i][0] = '\0';
    }
    j->inhibited_count = 0;
}

/*
 * Uninhibit only the primary DF<unit>: handler so AmigaDOS Format can cleanly
 * inhibit/format/remount it, while keeping any secondary handlers (e.g. PC0:)
 * inhibited until Format finishes.
 */
static void uninhibit_primary_df(DriveJob *j)
{
    char df_colon[16];
    LONG i;
    LONG k;

    sprintf(df_colon, "DF%ld:", j->unit);

    for (i = 0; i < j->inhibited_count; i++) {
        if (str_ieq(j->inhibited_devs[i], df_colon)) {
            Inhibit((STRPTR)j->inhibited_devs[i], DOSFALSE);
            for (k = i; k < j->inhibited_count - 1; k++) {
                strcpy(j->inhibited_devs[k], j->inhibited_devs[k + 1]);
            }
            j->inhibited_count--;
            j->inhibited_devs[j->inhibited_count][0] = '\0';
            break;
        }
    }
}

/* Synchronously spin down the drive motor (TD_MOTOR length 0 = off). */
static void motor_off(struct IOExtTD *io)
{
    io->iotd_Req.io_Command = TD_MOTOR;
    io->iotd_Req.io_Length  = 0;
    DoIO((struct IORequest *)io);
}

/*
 * Release trackdisk.device, MsgPort, and Chip RAM buffers and return the slot
 * to STATE_IDLE, without changing DOS inhibition or UI busy state.
 * Note: callers must NOT leave j->io non-NULL if OpenDevice() failed, because
 * CloseDevice()/motor_off() must only run on a successfully opened unit.
 */
static void close_trackdisk_resources(DriveJob *j)
{
    if (j->io) {
        /* Always drain an outstanding SendIO() before closing the device. */
        if (j->io_pending) {
            AbortIO((struct IORequest *)j->io);
            WaitIO((struct IORequest *)j->io);
            j->io_pending = FALSE;
        }
        /* Invalidate trackdisk's internal track cache before handing back to OS. */
        j->io->iotd_Req.io_Command = CMD_CLEAR;
        DoIO((struct IORequest *)j->io);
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
}

/*
 * Release all resources owned by a drive job, uninhibit all DOS handlers for
 * the drive, and return the slot to STATE_IDLE.
 * Safe to call after partial allocation failures or when already idle.
 */
static void close_job_resources(DriveJob *j)
{
    close_trackdisk_resources(j);
    uninhibit_all(j);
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

                if (skip_format) {
                    close_job_resources(j);
                    sprintf(msg, "PASS! DF%ld: verified (no format)", done_unit);
                    gui_set_slot_status(j->slot, msg);
                    sprintf(msg, "[DF%ld:] Verified OK (AmigaDOS format skipped).", done_unit);
                    log_append(msg);
                    gui_set_slot_led(j->slot, LED_PASS);
                    pass_count++;
                } else {
                    /*
                     * Close trackdisk.device and uninhibit DF<unit>: so AmigaDOS
                     * Format has clean access, while keeping secondary handlers
                     * (e.g. CrossDOS PC<unit>:) inhibited until Format finishes.
                     */
                    close_trackdisk_resources(j);
                    uninhibit_primary_df(j);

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
                    uninhibit_all(j);
                    gui_set_slot_busy(j->slot, FALSE);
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
    char      msg[128];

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

    /*
     * Inhibit active OS filesystem handlers for this drive (DF<unit>: and any
     * co-mounted handlers like CrossDOS PC<unit>:) so AmigaDOS does not try to
     * validate or seek the drive while raw trackdisk.device tests are running.
     */
    sprintf(msg, "DF%ld: Inhibiting OS access...", j->unit);
    gui_set_slot_status(slot, msg);
    if (!inhibit_unit(j)) {
        sprintf(msg, "ERROR: Could not inhibit DF%ld:", j->unit);
        gui_set_slot_status(slot, msg);
        log_append(msg);
        close_job_resources(j);
        return;
    }

    /* Discard any stale cached track left behind by the OS filesystem handler. */
    j->io->iotd_Req.io_Command = CMD_CLEAR;
    DoIO((struct IORequest *)j->io);

    j->track = 0;
    j->pat   = 0;
    gui_set_slot_led(slot, LED_UNTESTED);
    if (j->inhibited_count > 0) {
        char devs_str[72];
        LONG i;

        devs_str[0] = '\0';
        for (i = 0; i < j->inhibited_count; i++) {
            if (i > 0 && strlen(devs_str) + 2 < sizeof(devs_str)) {
                strcat(devs_str, ", ");
            }
            if (strlen(devs_str) + strlen(j->inhibited_devs[i]) < sizeof(devs_str)) {
                strcat(devs_str, j->inhibited_devs[i]);
            }
        }
        snprintf(msg, sizeof(msg),
                 "[DF%ld:] Started surface check (inhibited %s)...",
                 j->unit, devs_str);
    } else {
        sprintf(msg, "[DF%ld:] Started surface check...", j->unit);
    }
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
