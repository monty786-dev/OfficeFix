/*
 * log_analyzer.h - reads an Office 2010 "SetupExe(*.log)" and summarises it.
 *
 * Pure standard C (stdio/string only) so it can be unit-tested on Linux and
 * reused unchanged inside the Windows helper.
 */
#ifndef LOG_ANALYZER_H
#define LOG_ANALYZER_H

#include <stddef.h>

typedef struct {
    int  opened;                    /* 1 if the file could be read              */
    char command_line[512];         /* "Command line:" of setup.exe             */
    char os_version[64];            /* "Operating System version:"              */
    long return_code;               /* final "Return code: N", -1 if absent     */
    int  finished;                  /* saw "Catalyst execution finished"        */
    int  rollback;                  /* saw "Rolling back chain"                 */
    int  packages_before_failure;   /* chained packages started before failure  */
    char failed_package[128];       /* chained package being installed at error */
    char failed_msi[260];           /* path printed by "Failed to install ..."  */
    long failed_error;              /* ErrorCode of that line (0 if none)       */
    char first_error[512];          /* first non-harmless "Error:" line         */
    char failing_action[160];       /* first MSI action with "Return value 3"   */
    char failing_action_time[16];   /* time stamp of that action                */
    int  benign_notes;              /* known-harmless messages that were seen   */
} SetupLogSummary;

/* Returns 1 if the file was opened and parsed, 0 otherwise. */
int analyze_setup_log(const char *path, SetupLogSummary *s);

/* Human-readable meaning of a Windows Installer / Office Setup exit code. */
const char *explain_msi_error(long code);

/* Blanks out anything that looks like a product key, in place, in ONE text
 * line: the value after "PIDKEY", and any 5x5 dashed key (AAAAA-BBBBB-...).
 * Setup logs contain the key; call this before logs are shared. */
void redact_product_keys(char *line);

/* Multi-line plain-text summary (always NUL-terminated, never overflows). */
void format_summary(const SetupLogSummary *s, char *out, size_t cap);

#endif
