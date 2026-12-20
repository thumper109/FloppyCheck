/*
 * FloppyCheck - AmigaDOS quick format helper with stdout capture.
 *
 * Invokes the system Format command synchronously via dos.library SystemTags()
 * with stdin redirected from NIL: and stdout captured into a temp file in T:.
 * Each line of output is then copied into the internal log pane so no popup
 * console window is opened on Workbench.
 *
 * Authored By: Google Gemini
 * High Level Design By: Randall Crook
 * Released under GNU GPLv3.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dostags.h>

#include <proto/dos.h>

#include <stdio.h>
#include <string.h>

#include "format.h"
#include "log.h"

/* Temporary file in RAM-backed T: assign used to capture Format stdout. */
#define FMT_TMP_FILE "T:floppycheck_fmt.tmp"

/*
 * Locate the AmigaDOS Format executable explicitly.
 *
 * On AmigaOS 2.04-3.2, Format resides in SYS:System/Format rather than C:.
 * Processes launched from Workbench may not have SYS:System in their command
 * search path, causing bare "Format" calls via SystemTags() to fail with RC 10
 * ("Unknown command"). Check known paths first, then fall back to PATH lookup.
 */
static const char *resolve_format_cmd(void)
{
    static const char *candidates[] = {
        "SYS:System/Format",
        "C:Format",
        NULL
    };
    LONG i;
    BPTR lock;

    for (i = 0; candidates[i] != NULL; i++) {
        lock = Lock((CONST_STRPTR)candidates[i], ACCESS_READ);
        if (lock) {
            UnLock(lock);
            return candidates[i];
        }
    }

    return "Format";
}

BOOL format_disk_amigados(LONG unit)
{
    const char *format_bin;
    char        fmt_cmd[128];
    char        log_line[192];
    char        line[128];
    BPTR        in_fh  = 0;
    BPTR        out_fh = 0;
    LONG        rc;
    FILE       *fp;

    format_bin = resolve_format_cmd();
    sprintf(fmt_cmd, "%s DRIVE DF%ld: NAME Empty NOICONS QUICK", format_bin, unit);

    /* Redirect input from NIL: so Format cannot block waiting for a prompt. */
    in_fh  = Open((STRPTR)"NIL:", MODE_OLDFILE);
    out_fh = Open((STRPTR)FMT_TMP_FILE, MODE_NEWFILE);
    if (!in_fh || !out_fh) {
        if (in_fh)  Close(in_fh);
        if (out_fh) Close(out_fh);
        sprintf(log_line, "[DF%ld:] ERROR: Could not open NIL: or temp file.", unit);
        log_append(log_line);
        return FALSE;
    }

    sprintf(log_line, "[DF%ld:] %s", unit, fmt_cmd);
    log_append(log_line);

    /* Synchronous execution (SYS_Asynch defaults to FALSE); caller owns FHs. */
    rc = SystemTags((STRPTR)fmt_cmd,
                    SYS_Input,  (ULONG)in_fh,
                    SYS_Output, (ULONG)out_fh,
                    TAG_DONE);

    Close(out_fh);
    Close(in_fh);

    /* SystemTags() returns -1 if the shell/command could not be started at all. */
    if (rc < 0) {
        sprintf(log_line, "[DF%ld:] ERROR: Failed to launch %s (rc=%ld).", unit, format_bin, rc);
        log_append(log_line);
    }

    /* Replay captured command output line-by-line into the GUI log pane. */
    fp = fopen(FMT_TMP_FILE, "r");
    if (fp) {
        while (fgets(line, sizeof(line), fp)) {
            int l = strlen(line);
            while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) {
                line[--l] = '\0';
            }
            if (l > 0) {
                sprintf(log_line, "[DF%ld:] %s", unit, line);
                log_append(log_line);
            }
        }
        fclose(fp);
    }

    DeleteFile((STRPTR)FMT_TMP_FILE);
    return (rc == 0);
}
