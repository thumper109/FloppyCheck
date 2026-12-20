/*
 * FloppyCheck - GadTools GUI window, gadgets, menus, and event handling.
 *
 * Targets AmigaOS 2.04 (v37) through 3.2 using gadtools.library, intuition,
 * graphics, and asl.library. Features requiring v39+ (AmigaOS 3.0+), such as
 * ObtainBestPen() for the coloured status indicators and NewLook menus, are
 * guarded by runtime version checks or ignored safely by older OS releases.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <libraries/asl.h>
#include <dos/datetime.h>
#include <graphics/gfxbase.h>
#include <graphics/view.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>
#include <proto/asl.h>
#include <proto/graphics.h>

#include <stdio.h>
#include <string.h>

#include "config.h"
#include "disk.h"
#include "gui.h"
#include "log.h"

/* Gadget IDs referenced during IDCMP_GADGETUP dispatch. */
#define GID_DRIVE_A     1
#define GID_START_A     2
#define GID_STATUS_A    3
#define GID_DRIVE_B     4
#define GID_START_B     5
#define GID_STATUS_B    6
#define GID_COUNTS      7
#define GID_SKIP_FORMAT 8
#define GID_SAVE_LOG    9
#define GID_QUIT        10
#define GID_LOG         11

/* UserData values attached to GadTools NewMenu items for IDCMP_MENUPICK. */
#define MID_ABOUT       1
#define MID_QUIT        2

/* Shared geometry for the recessed status LED drawn next to each drive picker. */
#define LED_LEFT   146
#define LED_WIDTH  16
#define LED_HEIGHT 16

/* Per-slot UI widgets and cached display state (decoupled from disk.c DriveJob). */
typedef struct {
    struct Gadget *gad_drive;
    struct Gadget *gad_btn;
    struct Gadget *gad_status;
    WORD           led_top;
    LedState       led_state;
    char           status_buf[80]; /* Persistent backing buffer for GTTX_Text. */
} GuiSlot;

/* Shared library bases opened by gui_init() and used by AmigaOS proto/ headers. */
struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase       = NULL;
struct Library       *GadToolsBase  = NULL;
struct Library       *AslBase       = NULL;

/* Cycle gadget labels; NULL-terminated as required by GTCY_Labels. */
static STRPTR         drive_labels[] = {
    (STRPTR)"DF0:", (STRPTR)"DF1:", (STRPTR)"DF2:", (STRPTR)"DF3:", NULL
};
/* GadTools menu specification for the Project menu strip. */
static struct NewMenu app_menus[] = {
    { NM_TITLE, (STRPTR)"Project",  NULL,        0, 0, NULL },
    { NM_ITEM,  (STRPTR)"About...", (STRPTR)"?", 0, 0, (APTR)MID_ABOUT },
    { NM_ITEM,  NM_BARLABEL,        NULL,        0, 0, NULL },
    { NM_ITEM,  (STRPTR)"Quit",     (STRPTR)"Q", 0, 0, (APTR)MID_QUIT },
    { NM_END,   NULL,               NULL,        0, 0, NULL }
};
static struct Window *win        = NULL;
static struct Menu   *menu_strip = NULL;
static struct Gadget *glist      = NULL;
static struct Gadget *gad_counts = NULL;
static struct Gadget *gad_log    = NULL;
static APTR           vi         = NULL;
static GuiSlot        slots[NUM_SLOTS];
static LONG           led_pens[3] = { -1, -1, -1 };
static BOOL           led_pens_owned[3] = { FALSE, FALSE, FALSE };
static char           counts_buf[64];          /* Persistent backing buffer for counts. */
static char           last_drawer[256] = "RAM:"; /* Remembered ASL drawer between saves. */

/*
 * Allocate display pens for the three LED indicator states.
 *
 * On AmigaOS 3.0+ (graphics.library v39+), ObtainBestPen() matches the target
 * 32-bit left-justified RGB triples against the public screen palette (and
 * allocates free pens if available). On 4-color screens, Workbench will map
 * to the closest existing palette entries. On AmigaOS 2.04/2.1 (< v39), we
 * fall back to standard DrawInfo pens because ObtainBestPen() does not exist.
 */
static void obtain_led_pens(void)
{
    struct ColorMap *cm;
    struct DrawInfo *dri;
    static const ULONG rgb[3][3] = {
        { 0xFFFFFFFFUL, 0xAAAAAAAAUL, 0x00000000UL }, /* LED_UNTESTED: amber */
        { 0xEEEEEEEEUL, 0x11111111UL, 0x11111111UL }, /* LED_FAIL:     red   */
        { 0x11111111UL, 0xCCCCCCCCUL, 0x22222222UL }  /* LED_PASS:     green */
    };
    LONG i;

    if (!win || !win->WScreen) {
        return;
    }

    if (GfxBase->LibNode.lib_Version >= 39) {
        cm = win->WScreen->ViewPort.ColorMap;
        for (i = 0; i < 3; i++) {
            led_pens[i] = ObtainBestPen(cm, rgb[i][0], rgb[i][1], rgb[i][2],
                                        OBP_Precision, PRECISION_GUI,
                                        OBP_FailIfBad, FALSE,
                                        TAG_DONE);
            if (led_pens[i] >= 0) {
                led_pens_owned[i] = TRUE;
            }
        }
    } else {
        /* Fallback for AmigaOS 2.04/2.1 (no ObtainBestPen) */
        dri = GetScreenDrawInfo(win->WScreen);
        if (dri) {
            led_pens[LED_UNTESTED] = dri->dri_Pens[BACKGROUNDPEN];
            led_pens[LED_FAIL]     = dri->dri_Pens[TEXTPEN];
            led_pens[LED_PASS]     = dri->dri_Pens[FILLPEN];
            FreeScreenDrawInfo(win->WScreen, dri);
        } else {
            led_pens[LED_UNTESTED] = 0;
            led_pens[LED_FAIL]     = 1;
            led_pens[LED_PASS]     = 3;
        }
    }
}

/*
 * Release pens previously acquired with ObtainBestPen().
 * Must be called before CloseWindow(win) so win->WScreen->ViewPort.ColorMap
 * is guaranteed to still be valid.
 */
static void release_led_pens(void)
{
    struct ColorMap *cm;
    LONG             i;

    if (!win || !win->WScreen) {
        return;
    }

    cm = win->WScreen->ViewPort.ColorMap;
    for (i = 0; i < 3; i++) {
        if (led_pens_owned[i] && led_pens[i] >= 0 && GfxBase->LibNode.lib_Version >= 39) {
            ReleasePen(cm, led_pens[i]);
        }
        led_pens[i]       = -1;
        led_pens_owned[i] = FALSE;
    }
}

/* Draw one slot's recessed bevel box and fill its interior with the active pen. */
static void draw_slot_led(LONG slot)
{
    LONG pen;
    WORD x;
    WORD y;

    if (slot < 0 || slot >= NUM_SLOTS || !win || !vi) {
        return;
    }

    x   = LED_LEFT;
    y   = slots[slot].led_top;
    pen = led_pens[slots[slot].led_state];
    if (pen < 0) {
        pen = 0;
    }

    DrawBevelBox(win->RPort, x, y, LED_WIDTH, LED_HEIGHT,
                 GT_VisualInfo, (ULONG)vi,
                 GTBB_Recessed, TRUE,
                 TAG_DONE);
    /* GadTools bevel borders are 2 px wide left/right and 1 px tall top/bottom. */
    SetAPen(win->RPort, (ULONG)pen);
    RectFill(win->RPort, x + 2, y + 1, x + LED_WIDTH - 3, y + LED_HEIGHT - 2);
}

/* Display program metadata and build date via a standard Intuition requester. */
static void show_about_dialog(void)
{
    struct EasyStruct es;

    es.es_StructSize   = sizeof(struct EasyStruct);
    es.es_Flags        = 0;
    es.es_Title        = (STRPTR)"About FloppyCheck";
    es.es_TextFormat   = (STRPTR)
        "FloppyCheck Dual (GPLv3)\n"
        "Build Date: " __DATE__ "\n\n"
        "Authored By: Google Gemini\n"
        "High Level Design By: Randall Crook\n\n"
        "https://github.com/thumper109/FloppyCheck";
    es.es_GadgetFormat = (STRPTR)"OK";

    EasyRequestArgs(win, &es, NULL, NULL);
}

/*
 * Build a timestamped default filename ("YYMMDD_HHMMSS_floppycheck.log").
 *
 * Uses dos.library DateStamp() and DateToStr() (FORMAT_CDN = dd-mm-yy) so no
 * C-library timezone quirks or forbidden AmigaDOS characters (':' / '/') appear.
 * Kept to 29 characters to fit within the classic 30-char OFS/FFS limit.
 */
static void build_default_log_name(char *buf, ULONG buf_size)
{
    struct DateTime dt;
    char            date_buf[LEN_DATSTRING];
    LONG            hour;
    LONG            min;
    LONG            sec;

    memset(&dt, 0, sizeof(dt));
    memset(date_buf, 0, sizeof(date_buf));

    DateStamp(&dt.dat_Stamp);
    dt.dat_Format  = FORMAT_CDN;
    dt.dat_Flags   = 0;
    dt.dat_StrDay  = NULL;
    dt.dat_StrDate = (STRPTR)date_buf;
    dt.dat_StrTime = NULL;

    hour = dt.dat_Stamp.ds_Minute / 60;
    min  = dt.dat_Stamp.ds_Minute % 60;
    sec  = dt.dat_Stamp.ds_Tick / TICKS_PER_SECOND;

    if (DateToStr(&dt) && strlen(date_buf) == 8) {
        /* FORMAT_CDN is dd-mm-yy; keep <= 30 chars for AmigaOS OFS/FFS */
        sprintf(buf, "%.2s%.2s%.2s_%02ld%02ld%02ld_floppycheck.log",
                date_buf + 6, date_buf + 3, date_buf, hour, min, sec);
    } else {
        strncpy(buf, "floppycheck.log", buf_size - 1);
        buf[buf_size - 1] = '\0';
    }
}

/*
 * Open an ASL save-file requester and persist the current log contents.
 * Path and message buffers are static to keep stack usage minimal under the
 * default 4 KB AmigaOS process stack.
 */
static void save_log_dialog(void)
{
    struct FileRequester *fr;
    static char           default_file[64];
    static char           path[512];
    static char           msg[600];

    if (!AslBase) {
        log_append("ERROR: asl.library v37 not available.");
        return;
    }

    build_default_log_name(default_file, sizeof(default_file));

    fr = (struct FileRequester *)AllocAslRequestTags(
        ASL_FileRequest,
        ASLFR_Window,        (ULONG)win,
        ASLFR_TitleText,     (ULONG)"Save Log As",
        ASLFR_PositiveText,  (ULONG)"Save",
        ASLFR_InitialDrawer, (ULONG)last_drawer,
        ASLFR_InitialFile,   (ULONG)default_file,
        ASLFR_DoSaveMode,    TRUE,
        TAG_DONE);
    if (!fr) {
        log_append("ERROR: Could not allocate file requester.");
        return;
    }

    if (AslRequest(fr, NULL)) {
        if (fr->fr_File && fr->fr_File[0] != '\0') {
            strncpy(path, fr->fr_Drawer ? (const char *)fr->fr_Drawer : "", sizeof(path) - 1);
            path[sizeof(path) - 1] = '\0';

            if (!AddPart((STRPTR)path, fr->fr_File, sizeof(path))) {
                log_append("ERROR: Log file path is too long.");
            } else {
                strncpy(last_drawer, fr->fr_Drawer ? (const char *)fr->fr_Drawer : "", sizeof(last_drawer) - 1);
                last_drawer[sizeof(last_drawer) - 1] = '\0';

                if (log_save(path)) {
                    sprintf(msg, "Log saved to %s", path);
                } else {
                    sprintf(msg, "ERROR: Could not save log to %s", path);
                }
                log_append(msg);
            }
        }
    }

    FreeAslRequest(fr);
}

/*
 * Build the Drive cycle gadget, Test/Stop button, and status text box for one
 * slot row (leaving a 16x16 gap at LED_LEFT for draw_slot_led()).
 */
static struct Gadget *create_slot_gadgets(struct Gadget *gad, struct NewGadget *ng,
                                          LONG slot, WORD top_edge,
                                          UWORD id_drive, UWORD id_start, UWORD id_status,
                                          const char *initial_status)
{
    slots[slot].led_top   = top_edge;
    slots[slot].led_state = LED_UNTESTED;

    ng->ng_LeftEdge   = 66;
    ng->ng_TopEdge    = top_edge;
    ng->ng_Width      = 76;
    ng->ng_Height     = 16;
    ng->ng_GadgetText = (CONST_STRPTR)"Drive:";
    ng->ng_GadgetID   = id_drive;
    ng->ng_Flags      = PLACETEXT_LEFT;
    gad = slots[slot].gad_drive = CreateGadget(CYCLE_KIND, gad, ng,
                                               GTCY_Labels, (ULONG)drive_labels,
                                               GTCY_Active, (ULONG)slot,
                                               TAG_DONE);

    ng->ng_LeftEdge   = 166;
    ng->ng_TopEdge    = top_edge;
    ng->ng_Width      = 80;
    ng->ng_Height     = 16;
    ng->ng_GadgetText = (CONST_STRPTR)"Test/Stop";
    ng->ng_GadgetID   = id_start;
    ng->ng_Flags      = PLACETEXT_IN;
    gad = slots[slot].gad_btn = CreateGadget(BUTTON_KIND, gad, ng, TAG_DONE);

    ng->ng_LeftEdge   = 252;
    ng->ng_TopEdge    = top_edge;
    ng->ng_Width      = 256;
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

    /* Open core OS 2.04+ libraries; asl.library is optional (Save Log only). */
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 37);
    GfxBase       = (struct GfxBase *)OpenLibrary("graphics.library", 37);
    GadToolsBase  = OpenLibrary("gadtools.library", 37);
    AslBase       = OpenLibrary("asl.library", 37);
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

    /* Shared counters, No format toggle, Save Log & Quit */
    ng.ng_LeftEdge   = 20;
    ng.ng_TopEdge    = 68;
    ng.ng_Width      = 182;
    ng.ng_Height     = 16;
    ng.ng_GadgetText = (CONST_STRPTR)"";
    ng.ng_GadgetID   = GID_COUNTS;
    ng.ng_Flags      = PLACETEXT_LEFT;
    gad = gad_counts = CreateGadget(TEXT_KIND, gad, &ng,
                                    GTTX_Border, TRUE,
                                    GTTX_Text, (ULONG)"PASS: 0  |  FAIL: 0",
                                    TAG_DONE);

    ng.ng_LeftEdge   = 214;
    ng.ng_TopEdge    = 70;
    ng.ng_Width      = 26;
    ng.ng_Height     = 11;
    ng.ng_GadgetText = (CONST_STRPTR)"No format";
    ng.ng_GadgetID   = GID_SKIP_FORMAT;
    ng.ng_Flags      = PLACETEXT_RIGHT;
    gad = CreateGadget(CHECKBOX_KIND, gad, &ng,
                       GTCB_Checked, FALSE,
                       TAG_DONE);

    ng.ng_LeftEdge   = 332;
    ng.ng_TopEdge    = 68;
    ng.ng_Width      = 86;
    ng.ng_Height     = 16;
    ng.ng_GadgetText = (CONST_STRPTR)"Save Log";
    ng.ng_GadgetID   = GID_SAVE_LOG;
    ng.ng_Flags      = PLACETEXT_IN;
    gad = CreateGadget(BUTTON_KIND, gad, &ng, TAG_DONE);

    ng.ng_LeftEdge   = 426;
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
    ng.ng_Width      = 488;
    ng.ng_Height     = 122;
    ng.ng_GadgetText = (CONST_STRPTR)"";
    ng.ng_GadgetID   = GID_LOG;
    ng.ng_Flags      = PLACETEXT_LEFT;
    gad = gad_log = CreateGadget(LISTVIEW_KIND, gad, &ng,
                                 GTLV_Labels, (ULONG)log_get_list(),
                                 GTLV_ReadOnly, TRUE,
                                 TAG_DONE);

    win = OpenWindowTags(NULL,
                         WA_Title,       (ULONG)"FloppyCheck Dual (GPLv3)",
                         WA_Width,       528,
                         WA_Height,      226,
                         WA_PubScreen,   (ULONG)scr,
                         WA_Gadgets,     (ULONG)glist,
                         WA_CloseGadget, TRUE,
                         WA_DragBar,     TRUE,
                         WA_DepthGadget, TRUE,
                         WA_Activate,     TRUE,
                         WA_NewLookMenus, TRUE,
                         WA_IDCMP,        IDCMP_CLOSEWINDOW | IDCMP_GADGETUP |
                                          IDCMP_REFRESHWINDOW | IDCMP_MENUPICK,
                         TAG_DONE);

    UnlockPubScreen(NULL, scr);
    if (!win) {
        return FALSE;
    }

    /* Build and attach the Project menu strip; ClearMenuStrip() runs on cleanup. */
    menu_strip = CreateMenus(app_menus, GTMN_FrontPen, 0, TAG_DONE);
    if (menu_strip) {
        if (LayoutMenus(menu_strip, vi,
                        GTMN_NewLookMenus, TRUE,
                        TAG_DONE)) {
            SetMenuStrip(win, menu_strip);
        } else {
            FreeMenus(menu_strip);
            menu_strip = NULL;
        }
    }

    obtain_led_pens();
    log_bind_gadget(win, gad_log);
    GT_RefreshWindow(win, NULL);
    draw_slot_led(0);
    draw_slot_led(1);
    log_append("Dual-drive mode ready. Select drives and click Test/Stop.");

    return TRUE;
}

void gui_cleanup(void)
{
    /* Detach log gadget, release screen pens, and remove menus before CloseWindow(). */
    log_bind_gadget(NULL, NULL);
    release_led_pens();
    if (win && menu_strip) {
        ClearMenuStrip(win);
    }
    if (menu_strip) {
        FreeMenus(menu_strip);
        menu_strip = NULL;
    }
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

    if (AslBase) {
        CloseLibrary(AslBase);
        AslBase = NULL;
    }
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
                /* Redraw custom bevel/fill LEDs alongside GadTools gadget refresh. */
                GT_BeginRefresh(win);
                draw_slot_led(0);
                draw_slot_led(1);
                GT_EndRefresh(win, TRUE);
                break;
            case IDCMP_MENUPICK:
                /* Follow NextSelect chain to handle drag-selected multiple items. */
                if (menu_strip) {
                    while (code != MENUNULL) {
                        struct MenuItem *item = ItemAddress(menu_strip, code);
                        if (!item) {
                            break;
                        }
                        switch ((ULONG)GTMENUITEM_USERDATA(item)) {
                            case MID_ABOUT:
                                show_about_dialog();
                                break;
                            case MID_QUIT:
                                keep_running = FALSE;
                                break;
                        }
                        code = item->NextSelect;
                    }
                }
                break;
            case IDCMP_GADGETUP:
                if (g->GadgetID == GID_DRIVE_A) {
                    disk_set_unit(0, (LONG)code);
                    gui_set_slot_led(0, LED_UNTESTED);
                } else if (g->GadgetID == GID_DRIVE_B) {
                    disk_set_unit(1, (LONG)code);
                    gui_set_slot_led(1, LED_UNTESTED);
                } else if (g->GadgetID == GID_START_A) {
                    disk_toggle_job(0);
                } else if (g->GadgetID == GID_START_B) {
                    disk_toggle_job(1);
                } else if (g->GadgetID == GID_SKIP_FORMAT) {
                    /* On AmigaOS v37+, imsg->Code gives the checkbox's new 0/1 state. */
                    disk_set_skip_format((BOOL)(code != 0));
                } else if (g->GadgetID == GID_SAVE_LOG) {
                    save_log_dialog();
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

void gui_set_slot_led(LONG slot, LedState state)
{
    if (slot < 0 || slot >= NUM_SLOTS) {
        return;
    }

    slots[slot].led_state = state;
    draw_slot_led(slot);
}

void gui_update_counts(LONG pass_count, LONG fail_count)
{
    sprintf(counts_buf, "PASS: %ld  |  FAIL: %ld", pass_count, fail_count);
    if (gad_counts && win) {
        GT_SetGadgetAttrs(gad_counts, win, NULL,
                          GTTX_Text, (ULONG)counts_buf,
                          TAG_DONE);
    }
}

/*
 * Prompt before starting a destructive surface check.
 * EasyRequestArgs() returns 1 for the leftmost button ("Start") and 0 for the
 * rightmost button ("Cancel"). Uses a static buffer to save stack space.
 */
BOOL gui_confirm_start(LONG unit)
{
    struct EasyStruct es;
    static char       text[128];

    sprintf(text,
            "All data on the disk in DF%ld: will be\n"
            "overwritten.\n\n"
            "Are you sure?",
            unit);

    es.es_StructSize   = sizeof(struct EasyStruct);
    es.es_Flags        = 0;
    es.es_Title        = (STRPTR)"Confirm Test";
    es.es_TextFormat   = (STRPTR)text;
    es.es_GadgetFormat = (STRPTR)"Start|Cancel";

    return (EasyRequestArgs(win, &es, NULL, NULL) == 1);
}

void gui_beep(void)
{
    DisplayBeep(NULL);
}
