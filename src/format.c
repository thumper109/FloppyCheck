/*
 * FloppyCheck - AmigaDOS quick format helper with stdout capture.
 *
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

#define FMT_TMP_FILE "T:floppycheck_fmt.tmp"

BOOL format_disk_amigados(LONG unit)
{
    char  fmt_cmd[96];
    char  log_line[160];
    char  line[128];
    BPTR  in_fh  = 0;
    BPTR  out_fh = 0;
    LONG  rc;
    FILE *fp;

    sprintf(fmt_cmd, "Format DRIVE DF%ld: NAME Empty NOICONS QUICK", unit);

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
                sprintf(log_line, "[DF%ld:] %s", unit, line);
                log_append(log_line);
            }
        }
        fclose(fp);
    }

    DeleteFile((STRPTR)FMT_TMP_FILE);
    return (rc == 0);
}
