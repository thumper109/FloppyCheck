/*
 * FloppyCheck - Scrollable log list management.
 *
 * Maintains an Exec doubly-linked List of dynamically allocated struct Node
 * entries whose ln_Name fields point to copied C strings. Whenever the list
 * is modified while bound to a GadTools LISTVIEW_KIND gadget, the list is
 * detached via GTLV_Labels = ~0 first and re-attached afterwards as required
 * by gadtools.library.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/lists.h>
#include <libraries/gadtools.h>

#include <proto/exec.h>
#include <proto/gadtools.h>

#include <stdio.h>
#include <string.h>

#include "log.h"

/* Backing Exec List and optional bound GadTools ListView gadget. */
static struct List    log_list;
static struct Window *log_win = NULL;
static struct Gadget *log_gad = NULL;

void log_init(void)
{
    /* Equivalent to Exec NewList(&log_list) without pulling in amiga.lib. */
    log_list.lh_Head     = (struct Node *)&log_list.lh_Tail;
    log_list.lh_Tail     = NULL;
    log_list.lh_TailPred = (struct Node *)&log_list.lh_Head;
}

void log_bind_gadget(struct Window *win, struct Gadget *gad)
{
    log_win = win;
    log_gad = gad;
}

struct List *log_get_list(void)
{
    return &log_list;
}

void log_clear(void)
{
    struct Node *node;

    /* Detach list from ListView before freeing nodes (GadTools requirement). */
    if (log_gad && log_win) {
        GT_SetGadgetAttrs(log_gad, log_win, NULL, GTLV_Labels, (ULONG)~0, TAG_DONE);
    }

    while ((node = RemHead(&log_list)) != NULL) {
        if (node->ln_Name) {
            FreeVec(node->ln_Name);
        }
        FreeVec(node);
    }

    /* Re-attach empty list so the gadget repaints cleanly. */
    if (log_gad && log_win) {
        GT_SetGadgetAttrs(log_gad, log_win, NULL, GTLV_Labels, (ULONG)&log_list, TAG_DONE);
    }
}

void log_append(const char *line)
{
    struct Node *node;
    char        *copy;
    ULONG        len;

    if (!line || line[0] == '\0') {
        return;
    }

    /* Allocate node and string copy separately using Exec AllocVec (tracks size). */
    len  = strlen(line);
    node = (struct Node *)AllocVec(sizeof(struct Node), MEMF_ANY | MEMF_CLEAR);
    copy = (char *)AllocVec(len + 1, MEMF_ANY);
    if (!node || !copy) {
        if (node) FreeVec(node);
        if (copy) FreeVec(copy);
        return;
    }

    strcpy(copy, line);
    node->ln_Name = copy;

    /* Detach, append at tail (chronological order), then re-attach to refresh. */
    if (log_gad && log_win) {
        GT_SetGadgetAttrs(log_gad, log_win, NULL, GTLV_Labels, (ULONG)~0, TAG_DONE);
    }
    AddTail(&log_list, node);
    if (log_gad && log_win) {
        GT_SetGadgetAttrs(log_gad, log_win, NULL, GTLV_Labels, (ULONG)&log_list, TAG_DONE);
    }
}

BOOL log_save(const char *path)
{
    FILE        *fp;
    struct Node *node;
    BOOL         ok = TRUE;

    if (!path || path[0] == '\0') {
        return FALSE;
    }

    fp = fopen(path, "w");
    if (!fp) {
        return FALSE;
    }

    /* Standard Exec List walk: stop at the sentinel lh_Tail node (ln_Succ == NULL). */
    for (node = log_list.lh_Head; node->ln_Succ != NULL; node = node->ln_Succ) {
        if (node->ln_Name) {
            if (fprintf(fp, "%s\n", node->ln_Name) < 0) {
                ok = FALSE;
                break;
            }
        }
    }

    if (ferror(fp)) {
        ok = FALSE;
    }
    if (fclose(fp) != 0) {
        ok = FALSE;
    }

    return ok;
}
