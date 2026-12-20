/*
 * FloppyCheck - Dual-Drive Concurrent 880K DD Floppy Formatter & Verifier
 * Intended for release under GNU GPLv3.
 *
 * Compiles with m68k-amigaos-gcc:
 *   m68k-amigaos-gcc -O2 -noixemul -m68000 floppycheck.c -o FloppyCheck
 * Compiles with SAS/C 6.50 on AmigaOS 2.04 - 3.2:
 *   sc link floppycheck.c
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <exec/lists.h>
#include <devices/trackdisk.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <graphics/gfxbase.h>
#include <workbench/startup.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>
#include <proto/graphics.h>

#include <stdio.h>
#include <string.h>

#ifndef NUMCYLS
#define NUMCYLS 80
#endif
#ifndef NUMHEADS
#define NUMHEADS 2
#endif

#define TRACK_SIZE   (NUMSECS * TD_SECTOR)   /* 11 * 512 = 5632 bytes */
#define TOTAL_TRACKS (NUMCYLS * NUMHEADS)    /* 80 * 2   = 160 tracks */
#define NUM_SLOTS    2

/* Gadget IDs */
#define GID_DRIVE_A  1
#define GID_START_A  2
#define GID_STATUS_A 3
#define GID_DRIVE_B  4
#define GID_START_B  5
#define GID_STATUS_B 6
#define GID_COUNTS   7
#define GID_QUIT     8
#define GID_LOG      9

#define FMT_TMP_FILE "T:floppycheck_fmt.tmp"

static STRPTR drive_labels[] = { "DF0:", "DF1:", "DF2:", "DF3:", NULL };
static const UBYTE patterns[2] = { 0xAA, 0x55 };

struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase       = NULL;
struct Library       *GadToolsBase  = NULL;

static struct Window *win = NULL;
static struct Gadget *glist = NULL;
static struct Gadget *gad_counts = NULL;
static struct Gadget *gad_log = NULL;
static APTR vi = NULL;

static struct List log_list;
static LONG pass_count = 0;
static LONG fail_count = 0;
static char counts_buf[64];

typedef enum {
    STATE_IDLE = 0,
    STATE_FORMAT_TRACK,
    STATE_READ_TRACK
} JobState;

typedef struct {
    LONG            slot;
    LONG            unit;
    JobState        state;
    LONG            track;
    LONG            pat;
    BOOL            io_pending;
    struct MsgPort *port;
    struct IOExtTD *io;
    UBYTE          *write_buf;
    UBYTE          *read_buf;
    struct Gadget  *gad_drive;
    struct Gadget  *gad_btn;
    struct Gadget  *gad_status;
    char            status_buf[80];
} DriveJob;

static DriveJob jobs[NUM_SLOTS];

static void init_log_list(void)
{
    log_list.lh_Head     = (struct Node *)&log_list.lh_Tail;
    log_list.lh_Tail     = NULL;
    log_list.lh_TailPred = (struct Node *)&log_list.lh_Head;
}

static void clear_log(void)
{
    struct Node *node;
    if (gad_log && win) {
        GT_SetGadgetAttrs(gad_log, win, NULL, GTLV_Labels, (ULONG)~0, TAG_DONE);
    }
    while ((node = RemHead(&log_list)) != NULL) {
        if (node->ln_Name) FreeVec(node->ln_Name);
        FreeVec(node);
    }
    if (gad_log && win) {
        GT_SetGadgetAttrs(gad_log, win, NULL, GTLV_Labels, (ULONG)&log_list, TAG_DONE);
    }
}

static void append_log(const char *line)
{
    struct Node *node;
    char *copy;
    ULONG len;

    if (!line || line[0] == '\0') return;
    len = strlen(line);
    node = (struct Node *)AllocVec(sizeof(struct Node), MEMF_ANY | MEMF_CLEAR);
    copy = (char *)AllocVec(len + 1, MEMF_ANY);
    if (!node || !copy) {
        if (node) FreeVec(node);
        if (copy) FreeVec(copy);
        return;
    }

    strcpy(copy, line);
    node->ln_Name = copy;

    if (gad_log && win) {
        GT_SetGadgetAttrs(gad_log, win, NULL, GTLV_Labels, (ULONG)~0, TAG_DONE);
    }
    AddTail(&log_list, node);
    if (gad_log && win) {
        GT_SetGadgetAttrs(gad_log, win, NULL, GTLV_Labels, (ULONG)&log_list, TAG_DONE);
    }
}

static void set_job_status(DriveJob *j, const char *msg)
{
    strncpy(j->status_buf, msg, sizeof(j->status_buf) - 1);
    j->status_buf[sizeof(j->status_buf) - 1] = '\0';
    if (j->gad_status && win) {
        GT_SetGadgetAttrs(j->gad_status, win, NULL,
                          GTTX_Text, (ULONG)j->status_buf,
                          TAG_DONE);
    }
}

static void set_job_button_label(DriveJob *j, const char *label)
{
    /* GadTools BUTTON_KIND text is static; disable drive selector while active */
    if (j->gad_drive && win) {
        GT_SetGadgetAttrs(j->gad_drive, win, NULL,
                          GA_Disabled, (j->state != STATE_IDLE),
                          TAG_DONE);
    }
    (void)label;
}

static void update_counts(void)
{
    sprintf(counts_buf, "PASS: %ld   |   FAIL: %ld", pass_count, fail_count);
    if (gad_counts && win) {
        GT_SetGadgetAttrs(gad_counts, win, NULL,
                          GTTX_Text, (ULONG)counts_buf,
                          TAG_DONE);
    }
}

static void motor_off(struct IOExtTD *io)
{
    io->iotd_Req.io_Command = TD_MOTOR;
    io->iotd_Req.io_Length  = 0;
    DoIO((struct IORequest *)io);
}

static void close_job_resources(DriveJob *j)
{
    if (j->io) {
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
    set_job_button_label(j, "Test");
}

static BOOL run_format_captured(LONG unit)
{
    char fmt_cmd[96];
    char log_prefix[128];
    BPTR in_fh = 0;
    BPTR out_fh = 0;
    LONG rc;
    FILE *fp;
    char line[128];

    sprintf(fmt_cmd, "Format DRIVE DF%ld: NAME Empty NOICONS QUICK", unit);

    in_fh  = Open((STRPTR)"NIL:", MODE_OLDFILE);
    out_fh = Open((STRPTR)FMT_TMP_FILE, MODE_NEWFILE);
    if (!in_fh || !out_fh) {
        if (in_fh)  Close(in_fh);
        if (out_fh) Close(out_fh);
        sprintf(log_prefix, "[DF%ld:] ERROR: Could not open NIL: or temp file.", unit);
        append_log(log_prefix);
        return FALSE;
    }

    sprintf(log_prefix, "[DF%ld:] %s", unit, fmt_cmd);
    append_log(log_prefix);

    rc = SystemTags((STRPTR)fmt_cmd,
                    SYS_Input,  (ULONG)in_fh,
                    SYS_Output, (ULONG)out_fh,
                    TAG_DONE);

    Close(out_fh);
    Close(in_fh);

    fp = fopen(FMT_TMP_FILE, "r");
    if (fp) {
        while (fgets(line, sizeof(line), fp)) {
            int l = strlen(line);
            while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) {
                line[--l] = '\0';
            }
            if (l > 0) {
                sprintf(log_prefix, "[DF%ld:] %s", unit, line);
                append_log(log_prefix);
            }
        }
        fclose(fp);
    }
    DeleteFile((STRPTR)FMT_TMP_FILE);
    return (rc == 0);
}

static void send_format_track(DriveJob *j)
{
    char msg[80];
    sprintf(msg, "DF%ld: Testing track %ld / %ld...", j->unit, j->track + 1, (LONG)TOTAL_TRACKS);
    set_job_status(j, msg);

    memset(j->write_buf, patterns[j->pat], TRACK_SIZE);
    j->io->iotd_Req.io_Command = TD_FORMAT;
    j->io->iotd_Req.io_Data    = (APTR)j->write_buf;
    j->io->iotd_Req.io_Offset  = j->track * TRACK_SIZE;
    j->io->iotd_Req.io_Length  = TRACK_SIZE;
    j->state = STATE_FORMAT_TRACK;
    j->io_pending = TRUE;
    SendIO((struct IORequest *)j->io);
}

static void send_read_track(DriveJob *j)
{
    memset(j->read_buf, 0, TRACK_SIZE);
    j->io->iotd_Req.io_Command = CMD_READ;
    j->io->iotd_Req.io_Data    = (APTR)j->read_buf;
    j->io->iotd_Req.io_Offset  = j->track * TRACK_SIZE;
    j->io->iotd_Req.io_Length  = TRACK_SIZE;
    j->state = STATE_READ_TRACK;
    j->io_pending = TRUE;
    SendIO((struct IORequest *)j->io);
}

static void start_job(DriveJob *j)
{
    LONG other = (j->slot == 0) ? 1 : 0;
    char msg[80];

    /* If already running, treat click as Abort/Stop */
    if (j->state != STATE_IDLE) {
        close_job_resources(j);
        sprintf(msg, "DF%ld: Aborted by user.", j->unit);
        set_job_status(j, msg);
        sprintf(msg, "[DF%ld:] Aborted by user.", j->unit);
        append_log(msg);
        return;
    }

    /* Prevent both slots testing the exact same unit at once */
    if (jobs[other].state != STATE_IDLE && jobs[other].unit == j->unit) {
        sprintf(msg, "DF%ld: already in use by other slot!", j->unit);
        set_job_status(j, msg);
        return;
    }

    j->write_buf = (UBYTE *)AllocMem(TRACK_SIZE, MEMF_CHIP | MEMF_CLEAR);
    j->read_buf  = (UBYTE *)AllocMem(TRACK_SIZE, MEMF_CHIP | MEMF_CLEAR);
    if (!j->write_buf || !j->read_buf) {
        set_job_status(j, "ERROR: Out of Chip RAM");
        close_job_resources(j);
        return;
    }

    j->port = CreateMsgPort();
    if (!j->port) {
        set_job_status(j, "ERROR: No MsgPort");
        close_job_resources(j);
        return;
    }

    j->io = (struct IOExtTD *)CreateIORequest(j->port, sizeof(struct IOExtTD));
    if (!j->io) {
        set_job_status(j, "ERROR: No IORequest");
        close_job_resources(j);
        return;
    }

    if (OpenDevice(TD_NAME, j->unit, (struct IORequest *)j->io, 0) != 0) {
        sprintf(msg, "ERROR: DF%ld: not available", j->unit);
        set_job_status(j, msg);
        append_log(msg);
        DeleteIORequest((struct IORequest *)j->io);
        j->io = NULL;
        close_job_resources(j);
        return;
    }

    /* Check disk presence */
    j->io->iotd_Req.io_Command = TD_CHANGESTATE;
    DoIO((struct IORequest *)j->io);
    if (j->io->iotd_Req.io_Actual != 0) {
        sprintf(msg, "Insert disk in DF%ld: first!", j->unit);
        set_job_status(j, msg);
        close_job_resources(j);
        return;
    }

    /* Check write-protect tab */
    j->io->iotd_Req.io_Command = TD_PROTSTATUS;
    DoIO((struct IORequest *)j->io);
    if (j->io->iotd_Req.io_Actual != 0) {
        sprintf(msg, "FAIL: DF%ld: is write-protected", j->unit);
        set_job_status(j, msg);
        append_log(msg);
        close_job_resources(j);
        return;
    }

    j->track = 0;
    j->pat   = 0;
    sprintf(msg, "[DF%ld:] Started surface check...", j->unit);
    append_log(msg);
    set_job_button_label(j, "Stop");
    send_format_track(j);
}

static void handle_job_reply(DriveJob *j)
{
    struct Message *m;
    char msg[96];
    LONG i;

    while ((m = GetMsg(j->port)) != NULL) {
        j->io_pending = FALSE;

        if (j->io->iotd_Req.io_Error != 0) {
            sprintf(msg, "FAIL: DF%ld: I/O error track %ld", j->unit, j->track);
            set_job_status(j, msg);
            sprintf(msg, "[DF%ld:] I/O error on track %ld", j->unit, j->track);
            append_log(msg);
            fail_count++;
            update_counts();
            close_job_resources(j);
            DisplayBeep(NULL);
            return;
        }

        if (j->state == STATE_FORMAT_TRACK) {
            send_read_track(j);
        } else if (j->state == STATE_READ_TRACK) {
            for (i = 0; i < TRACK_SIZE; i++) {
                if (j->read_buf[i] != j->write_buf[i]) {
                    sprintf(msg, "FAIL: DF%ld: mismatch track %ld", j->unit, j->track);
                    set_job_status(j, msg);
                    sprintf(msg, "[DF%ld:] Verify mismatch on track %ld", j->unit, j->track);
                    append_log(msg);
                    fail_count++;
                    update_counts();
                    close_job_resources(j);
                    DisplayBeep(NULL);
                    return;
                }
            }

            /* Advance pattern / track */
            j->pat++;
            if (j->pat >= 2) {
                j->pat = 0;
                j->track++;
            }

            if (j->track >= TOTAL_TRACKS) {
                LONG done_unit = j->unit;
                close_job_resources(j);

                sprintf(msg, "DF%ld: Formatting AmigaDOS...", done_unit);
                set_job_status(j, msg);
                if (run_format_captured(done_unit)) {
                    sprintf(msg, "PASS! DF%ld: verified & formatted", done_unit);
                    set_job_status(j, msg);
                    pass_count++;
                } else {
                    sprintf(msg, "FAIL: DF%ld: Format failed", done_unit);
                    set_job_status(j, msg);
                    fail_count++;
                }
                update_counts();
                DisplayBeep(NULL);
                return;
            } else {
                send_format_track(j);
            }
        }
    }
}

static void cleanup_gui(void)
{
    close_job_resources(&jobs[0]);
    close_job_resources(&jobs[1]);
    clear_log();
    if (win)          CloseWindow(win);
    if (glist)        FreeGadgets(glist);
    if (vi)           FreeVisualInfo(vi);
    if (GadToolsBase) CloseLibrary(GadToolsBase);
    if (GfxBase)      CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
}

int main(int argc, char **argv)
{
    struct Screen *scr = NULL;
    struct Gadget *gad = NULL;
    struct NewGadget ng;
    BOOL running = TRUE;

    (void)argc;
    (void)argv;

    memset(jobs, 0, sizeof(jobs));
    jobs[0].slot = 0; jobs[0].unit = 0;
    jobs[1].slot = 1; jobs[1].unit = 1;

    init_log_list();

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37);
    GfxBase       = (struct GfxBase *)OpenLibrary("graphics.library", 37);
    GadToolsBase  = OpenLibrary("gadtools.library", 37);
    if (!IntuitionBase || !GfxBase || !GadToolsBase) {
        cleanup_gui();
        return 20;
    }

    scr = LockPubScreen(NULL);
    if (!scr) {
        cleanup_gui();
        return 20;
    }
    vi = GetVisualInfo(scr, TAG_DONE);
    gad = CreateContext(&glist);

    ng.ng_TextAttr   = scr->Font;
    ng.ng_VisualInfo = vi;

    /* --- Slot A --- */
    ng.ng_LeftEdge   = 66; ng.ng_TopEdge = 22; ng.ng_Width = 84; ng.ng_Height = 16;
    ng.ng_GadgetText = "Drive:"; ng.ng_GadgetID = GID_DRIVE_A; ng.ng_Flags = PLACETEXT_LEFT;
    gad = jobs[0].gad_drive = CreateGadget(CYCLE_KIND, gad, &ng,
                                           GTCY_Labels, (ULONG)drive_labels,
                                           GTCY_Active, 0, TAG_DONE);

    ng.ng_LeftEdge   = 156; ng.ng_TopEdge = 22; ng.ng_Width = 80; ng.ng_Height = 16;
    ng.ng_GadgetText = "Test/Stop"; ng.ng_GadgetID = GID_START_A; ng.ng_Flags = PLACETEXT_IN;
    gad = jobs[0].gad_btn = CreateGadget(BUTTON_KIND, gad, &ng, TAG_DONE);

    ng.ng_LeftEdge   = 242; ng.ng_TopEdge = 22; ng.ng_Width = 178; ng.ng_Height = 16;
    ng.ng_GadgetText = ""; ng.ng_GadgetID = GID_STATUS_A; ng.ng_Flags = PLACETEXT_LEFT;
    gad = jobs[0].gad_status = CreateGadget(TEXT_KIND, gad, &ng,
                                            GTTX_Border, TRUE,
                                            GTTX_Text, (ULONG)"DF0: Ready.", TAG_DONE);

    /* --- Slot B --- */
    ng.ng_LeftEdge   = 66; ng.ng_TopEdge = 44; ng.ng_Width = 84; ng.ng_Height = 16;
    ng.ng_GadgetText = "Drive:"; ng.ng_GadgetID = GID_DRIVE_B; ng.ng_Flags = PLACETEXT_LEFT;
    gad = jobs[1].gad_drive = CreateGadget(CYCLE_KIND, gad, &ng,
                                           GTCY_Labels, (ULONG)drive_labels,
                                           GTCY_Active, 1, TAG_DONE);

    ng.ng_LeftEdge   = 156; ng.ng_TopEdge = 44; ng.ng_Width = 80; ng.ng_Height = 16;
    ng.ng_GadgetText = "Test/Stop"; ng.ng_GadgetID = GID_START_B; ng.ng_Flags = PLACETEXT_IN;
    gad = jobs[1].gad_btn = CreateGadget(BUTTON_KIND, gad, &ng, TAG_DONE);

    ng.ng_LeftEdge   = 242; ng.ng_TopEdge = 44; ng.ng_Width = 178; ng.ng_Height = 16;
    ng.ng_GadgetText = ""; ng.ng_GadgetID = GID_STATUS_B; ng.ng_Flags = PLACETEXT_LEFT;
    gad = jobs[1].gad_status = CreateGadget(TEXT_KIND, gad, &ng,
                                            GTTX_Border, TRUE,
                                            GTTX_Text, (ULONG)"DF1: Ready.", TAG_DONE);

    /* --- Shared Counters & Quit --- */
    ng.ng_LeftEdge   = 20; ng.ng_TopEdge = 68; ng.ng_Width = 310; ng.ng_Height = 16;
    ng.ng_GadgetText = ""; ng.ng_GadgetID = GID_COUNTS;
    gad = gad_counts = CreateGadget(TEXT_KIND, gad, &ng,
                                    GTTX_Border, TRUE,
                                    GTTX_Text, (ULONG)"PASS: 0   |   FAIL: 0", TAG_DONE);

    ng.ng_LeftEdge   = 338; ng.ng_TopEdge = 68; ng.ng_Width = 82; ng.ng_Height = 16;
    ng.ng_GadgetText = "Quit"; ng.ng_GadgetID = GID_QUIT; ng.ng_Flags = PLACETEXT_IN;
    gad = CreateGadget(BUTTON_KIND, gad, &ng, TAG_DONE);

    /* --- Scrollable Log Pane --- */
    ng.ng_LeftEdge   = 20; ng.ng_TopEdge = 92; ng.ng_Width = 400; ng.ng_Height = 84;
    ng.ng_GadgetText = ""; ng.ng_GadgetID = GID_LOG; ng.ng_Flags = PLACETEXT_LEFT;
    gad = gad_log = CreateGadget(LISTVIEW_KIND, gad, &ng,
                                 GTLV_Labels, (ULONG)&log_list,
                                 GTLV_ReadOnly, TRUE, TAG_DONE);

    win = OpenWindowTags(NULL,
                         WA_Title,       (ULONG)"FloppyCheck Dual (GPLv3)",
                         WA_Width,       440,
                         WA_Height,      188,
                         WA_PubScreen,   (ULONG)scr,
                         WA_Gadgets,     (ULONG)glist,
                         WA_CloseGadget, TRUE,
                         WA_DragBar,     TRUE,
                         WA_DepthGadget, TRUE,
                         WA_Activate,    TRUE,
                         WA_IDCMP,       IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_REFRESHWINDOW,
                         TAG_DONE);

    UnlockPubScreen(NULL, scr);
    if (!win) {
        cleanup_gui();
        return 20;
    }

    GT_RefreshWindow(win, NULL);
    append_log("Dual-drive mode ready. Select drives and click Test/Stop.");

    while (running) {
        ULONG sigs = (1L << win->UserPort->mp_SigBit);
        if (jobs[0].port) sigs |= (1L << jobs[0].port->mp_SigBit);
        if (jobs[1].port) sigs |= (1L << jobs[1].port->mp_SigBit);

        ULONG recvd = Wait(sigs);

        if (recvd & (1L << win->UserPort->mp_SigBit)) {
            struct IntuiMessage *imsg;
            while ((imsg = GT_GetIMsg(win->UserPort)) != NULL) {
                ULONG cls = imsg->Class;
                UWORD code = imsg->Code;
                struct Gadget *g = (struct Gadget *)imsg->IAddress;
                GT_ReplyIMsg(imsg);

                switch (cls) {
                    case IDCMP_CLOSEWINDOW:
                        running = FALSE;
                        break;
                    case IDCMP_REFRESHWINDOW:
                        GT_BeginRefresh(win);
                        GT_EndRefresh(win, TRUE);
                        break;
                    case IDCMP_GADGETUP:
                        if (g->GadgetID == GID_DRIVE_A) {
                            jobs[0].unit = (LONG)code;
                        } else if (g->GadgetID == GID_DRIVE_B) {
                            jobs[1].unit = (LONG)code;
                        } else if (g->GadgetID == GID_START_A) {
                            start_job(&jobs[0]);
                        } else if (g->GadgetID == GID_START_B) {
                            start_job(&jobs[1]);
                        } else if (g->GadgetID == GID_QUIT) {
                            running = FALSE;
                        }
                        break;
                }
            }
        }

        if (jobs[0].port && (recvd & (1L << jobs[0].port->mp_SigBit))) {
            handle_job_reply(&jobs[0]);
        }
        if (jobs[1].port && (recvd & (1L << jobs[1].port->mp_SigBit))) {
            handle_job_reply(&jobs[1]);
        }
    }

    cleanup_gui();
    return 0;
}