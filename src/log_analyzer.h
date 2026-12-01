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
    char failed_pkg_file[260];      /* "File:" of the package that failed       */
    char failed_pkg_cmdline[16384]; /* its "Command Line:" - CONTAINS LICENSING DATA, never print it */
    int  msi_actions_ok;            /* "Action ended ... Return value 1"        */
    int  msi_actions_skipped;       /* "... Return value 0" (condition false)   */
    int  msi_actions_failed;        /* "... Return value 3"                     */
    int  install_finalize_seen;     /* InstallFinalize appeared in the log      */
} SetupLogSummary;

/* Returns 1 if the file was opened and parsed, 0 otherwise. */
int analyze_setup_log(const char *path, SetupLogSummary *s);

/* ---- helpers for editing a captured msiexec command line ------------------ */
/* Removes  NAME="value"  or  NAME=value  (whole-word NAME only). */
void cmdline_strip_property(char *cmd, const char *name);
/* Copies the value of  NAME="value"  into out. Returns 1 if found. */
int  cmdline_get_quoted(const char *cmd, const char *name, char *out, size_t cap);

/* ---- verbose Windows Installer log (written by "msiexec /l*vx") ---------- */
typedef struct {
    int  opened;
    int  actions_ok, actions_failed;
    int  install_finalize_seen;
    long final_status;              /* "Installation success or error status: N", -1 if absent */
    char failing_action[160];       /* first action with "Return value 3"       */
    char custom_action_error[300];  /* first "CustomAction ... actual error code" line */
    char error_line[300];           /* first "Error NNNN" style line            */
    char context[2400];             /* up to 10 lines leading up to the first problem */
    char tail[2400];                /* last 12 lines of the log                 */
} MsiLogSummary;

int  analyze_msi_log(const char *path, MsiLogSummary *m);
void format_msi_summary(const MsiLogSummary *m, char *out, size_t cap);

/* Human-readable meaning of a Windows Installer / Office Setup exit code. */
const char *explain_msi_error(long code);

/* Blanks out licensing secrets, in place, in ONE text line:
 *   - the value after "PIDKEY"
 *   - any 5x5 dashed key (AAAAA-BBBBB-...)
 *   - the values of SLD_DPID / SLD_PID / SLD_PKU (Setup passes an encoded copy
 *     of the product key as SLD_DPID on every package command line)
 * Setup logs contain all of these; call this before logs are shared. */
void redact_product_keys(char *line);

/* Multi-line plain-text summary (always NUL-terminated, never overflows). */
void format_summary(const SetupLogSummary *s, char *out, size_t cap);

#endif
