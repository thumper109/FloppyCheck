/*
 * FloppyCheck - GadTools GUI window, gadgets, and event handling.
 *
 * Released under GNU GPLv3.
 */

#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <graphics/gfxbase.h>

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>
#include <proto/graphics.h>

#include <stdio.h>
#include <string.h>

#include "config.h"
#include "disk.h"
#include "gui.h"
#include "log.h"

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

typedef struct {
    struct Gadget *gad_drive;
    struct Gadget *gad_btn;
    struct Gadget *gad_status;
    char           status_buf[80];
} GuiSlot;

struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase       = NULL;
struct Library       *GadToolsBase  = NULL;

static STRPTR         drive_labels[] = {
    (STRPTR)"DF0:", (STRPTR)"DF1:", (STRPTR)"DF2:", (STRPTR)"DF3:", NULL
};
static struct Window *win        = NULL;
static struct Gadget *glist      = NULL;
static struct Gadget *gad_counts = NULL;
static struct Gadget *gad_log    = NULL;
static APTR           vi         = NULL;
static GuiSlot        slots[NUM_SLOTS];
static char           counts_buf[64];

static struct Gadget *create_slot_gadgets(struct Gadget *gad, struct NewGadget *ng,
                                          LONG slot, WORD top_edge,
                                          UWORD id_drive, UWORD id_start, UWORD id_status,
                                          const char *initial_status)
{
    ng->ng_LeftEdge   = 66;
    ng->ng_TopEdge    = top_edge;
    ng->ng_Width      = 84;
    ng->ng_Height     = 16;
    ng->ng_GadgetText = (CONST_STRPTR)"Drive:";
    ng->ng_GadgetID   = id_drive;
    ng->ng_Flags      = PLACETEXT_LEFT;
    gad = slots[slot].gad_drive = CreateGadget(CYCLE_KIND, gad, ng,
                                               GTCY_Labels, (ULONG)drive_labels,
                                               GTCY_Active, (ULONG)slot,
                                               TAG_DONE);

    ng->ng_LeftEdge   = 156;
    ng->ng_TopEdge    = top_edge;
    ng->ng_Width      = 80;
    ng->ng_Height     = 16;
    ng->ng_GadgetText = (CONST_STRPTR)"Test/Stop";
    ng->ng_GadgetID   = id_start;
    ng->ng_Flags      = PLACETEXT_IN;
    gad = slots[slot].gad_btn = CreateGadget(BUTTON_KIND, gad, ng, TAG_DONE);

    ng->ng_LeftEdge   = 242;
    ng->ng_TopEdge    = top_edge;
    ng->ng_Width      = 178;
    ng->ng_Height     = 16;
    ng->ng_GadgetText = (CONST_STRPTR)"";
    ng->ng_GadgetID   = id_status;
    ng->ng_Flags      = PLACETEXT_LEFT;
    gad = slots[slot].gad_status = CreateGadget(TEXT_KIND, gad, ng,
                                                GTTX_Border, TRUE,
                                                GTTX_Text, (ULONG)initial_status,
                                                TAG_DONE);

    return gad;
}

BOOL gui_init(void)
{
    struct Screen    *scr = NULL;
    struct Gadget    *gad = NULL;
    struct NewGadget  ng;

    memset(slots, 0, sizeof(slots));
    memset(&ng, 0, sizeof(ng));

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37);
    GfxBase       = (struct GfxBase *)OpenLibrary("graphics.library", 37);
    GadToolsBase  = OpenLibrary("gadtools.library", 37);
    if (!IntuitionBase || !GfxBase || !GadToolsBase) {
        return FALSE;
    }

    scr = LockPubScreen(NULL);
    if (!scr) {
        return FALSE;
    }

    vi  = GetVisualInfo(scr, TAG_DONE);
    gad = CreateContext(&glist);

    ng.ng_TextAttr   = scr->Font;
    ng.ng_VisualInfo = vi;

    gad = create_slot_gadgets(gad, &ng, 0, 22,
                              GID_DRIVE_A, GID_START_A, GID_STATUS_A, "DF0: Ready.");
    gad = create_slot_gadgets(gad, &ng, 1, 44,
                              GID_DRIVE_B, GID_START_B, GID_STATUS_B, "DF1: Ready.");

    /* Shared counters & Quit */
    ng.ng_LeftEdge   = 20;
    ng.ng_TopEdge    = 68;
    ng.ng_Width      = 310;
    ng.ng_Height     = 16;
    ng.ng_GadgetText = (CONST_STRPTR)"";
    ng.ng_GadgetID   = GID_COUNTS;
    ng.ng_Flags      = PLACETEXT_LEFT;
    gad = gad_counts = CreateGadget(TEXT_KIND, gad, &ng,
                                    GTTX_Border, TRUE,
                                    GTTX_Text, (ULONG)"PASS: 0   |   FAIL: 0",
                                    TAG_DONE);

    ng.ng_LeftEdge   = 338;
    ng.ng_TopEdge    = 68;
    ng.ng_Width      = 82;
    ng.ng_Height     = 16;
    ng.ng_GadgetText = (CONST_STRPTR)"Quit";
    ng.ng_GadgetID   = GID_QUIT;
    ng.ng_Flags      = PLACETEXT_IN;
    gad = CreateGadget(BUTTON_KIND, gad, &ng, TAG_DONE);

    /* Scrollable log pane */
    ng.ng_LeftEdge   = 20;
    ng.ng_TopEdge    = 92;
    ng.ng_Width      = 400;
    ng.ng_Height     = 84;
    ng.ng_GadgetText = (CONST_STRPTR)"";
    ng.ng_GadgetID   = GID_LOG;
    ng.ng_Flags      = PLACETEXT_LEFT;
    gad = gad_log = CreateGadget(LISTVIEW_KIND, gad, &ng,
                                 GTLV_Labels, (ULONG)log_get_list(),
                                 GTLV_ReadOnly, TRUE,
                                 TAG_DONE);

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
        return FALSE;
    }

    log_bind_gadget(win, gad_log);
    GT_RefreshWindow(win, NULL);
    log_append("Dual-drive mode ready. Select drives and click Test/Stop.");

    return TRUE;
}

void gui_cleanup(void)
{
    log_bind_gadget(NULL, NULL);
    if (win) {
        CloseWindow(win);
        win = NULL;
    }
    if (glist) {
        FreeGadgets(glist);
        glist = NULL;
    }
    if (vi) {
        FreeVisualInfo(vi);
        vi = NULL;
    }
    gad_counts = NULL;
    gad_log    = NULL;

    if (GadToolsBase) {
        CloseLibrary(GadToolsBase);
        GadToolsBase = NULL;
    }
    if (GfxBase) {
        CloseLibrary((struct Library *)GfxBase);
        GfxBase = NULL;
    }
    if (IntuitionBase) {
        CloseLibrary((struct Library *)IntuitionBase);
        IntuitionBase = NULL;
    }
}

ULONG gui_get_sigmask(void)
{
    if (!win) {
        return 0;
    }
    return (1L << win->UserPort->mp_SigBit);
}

BOOL gui_handle_events(void)
{
    struct IntuiMessage *imsg;
    BOOL                 keep_running = TRUE;

    while ((imsg = GT_GetIMsg(win->UserPort)) != NULL) {
        ULONG          cls  = imsg->Class;
        UWORD          code = imsg->Code;
        struct Gadget *g    = (struct Gadget *)imsg->IAddress;

        GT_ReplyIMsg(imsg);

        switch (cls) {
            case IDCMP_CLOSEWINDOW:
                keep_running = FALSE;
                break;
            case IDCMP_REFRESHWINDOW:
                GT_BeginRefresh(win);
                GT_EndRefresh(win, TRUE);
                break;
            case IDCMP_GADGETUP:
                if (g->GadgetID == GID_DRIVE_A) {
                    disk_set_unit(0, (LONG)code);
                } else if (g->GadgetID == GID_DRIVE_B) {
                    disk_set_unit(1, (LONG)code);
                } else if (g->GadgetID == GID_START_A) {
                    disk_toggle_job(0);
                } else if (g->GadgetID == GID_START_B) {
                    disk_toggle_job(1);
                } else if (g->GadgetID == GID_QUIT) {
                    keep_running = FALSE;
                }
                break;
        }
    }

    return keep_running;
}

void gui_set_slot_status(LONG slot, const char *msg)
{
    if (slot < 0 || slot >= NUM_SLOTS) {
        return;
    }

    strncpy(slots[slot].status_buf, msg, sizeof(slots[slot].status_buf) - 1);
    slots[slot].status_buf[sizeof(slots[slot].status_buf) - 1] = '\0';

    if (slots[slot].gad_status && win) {
        GT_SetGadgetAttrs(slots[slot].gad_status, win, NULL,
                          GTTX_Text, (ULONG)slots[slot].status_buf,
                          TAG_DONE);
    }
}

void gui_set_slot_busy(LONG slot, BOOL busy)
{
    if (slot < 0 || slot >= NUM_SLOTS) {
        return;
    }

    /* GadTools BUTTON_KIND text is static; disable drive selector while active */
    if (slots[slot].gad_drive && win) {
        GT_SetGadgetAttrs(slots[slot].gad_drive, win, NULL,
                          GA_Disabled, (ULONG)busy,
                          TAG_DONE);
    }
}

void gui_update_counts(LONG pass_count, LONG fail_count)
{
    sprintf(counts_buf, "PASS: %ld   |   FAIL: %ld", pass_count, fail_count);
    if (gad_counts && win) {
        GT_SetGadgetAttrs(gad_counts, win, NULL,
                          GTTX_Text, (ULONG)counts_buf,
                          TAG_DONE);
    }
}

void gui_beep(void)
{
    DisplayBeep(NULL);
}
