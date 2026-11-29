/*
 * log_analyzer.c - see log_analyzer.h
 *
 * What it looks for (all taken from real Office 2010 Setup logs):
 *   Command line: ...                          -> how setup.exe was started
 *   Executing chained package: X               -> which package is running
 *   Error: Failed to install product: P ErrorCode: N(0x..)
 *                                              -> the package that failed
 *   Rolling back chain                         -> everything was undone
 *   Catalyst execution finished: ... Return code: N.
 *   MSI(INFO): 'Action ended T: Name. Return value 3.'
 *                                              -> failing MSI action, but ONLY
 *                                                 present when the log has
 *                                                 server-side MSI detail.
 */
#include "log_analyzer.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINEBUF 16384
#define LEN(lit) (sizeof(lit) - 1)

static int starts(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* bounded copy; silently truncates */
static void put(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void rtrim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' '))
        s[--n] = '\0';
}

/* Messages that appear in healthy logs too and must not be reported as the cause. */
static int is_harmless_error(const char *line)
{
    return strstr(line, "Indirect dependencies are not supported") != NULL;
}

static void parse_failed_install(const char *line, SetupLogSummary *s)
{
    const char *p = strstr(line, "Failed to install product: ");
    const char *ec;
    if (!p) return;
    p += LEN("Failed to install product: ");
    ec = strstr(p, " ErrorCode: ");
    if (ec) {
        size_t n = (size_t)(ec - p);
        if (n >= sizeof s->failed_msi) n = sizeof s->failed_msi - 1;
        memcpy(s->failed_msi, p, n);
        s->failed_msi[n] = '\0';
        s->failed_error = strtol(ec + LEN(" ErrorCode: "), NULL, 10);
    } else {
        put(s->failed_msi, sizeof s->failed_msi, p);
    }
}

static void parse_failing_action(const char *line, SetupLogSummary *s)
{
    const char *p = strstr(line, "Action ended ");
    const char *name, *end;
    size_t n;
    if (!p || !strstr(p, "Return value 3")) return;
    p += LEN("Action ended ");
    /* time is H:MM:SS followed by ": " then the action name */
    name = p;
    while (*name && !(name[0] == ':' && name[1] == ' ')) name++;
    if (!*name) return;
    n = (size_t)(name - p);
    if (n >= sizeof s->failing_action_time) n = sizeof s->failing_action_time - 1;
    memcpy(s->failing_action_time, p, n);
    s->failing_action_time[n] = '\0';
    name += 2;
    end = strstr(name, ". Return value 3");
    n = end ? (size_t)(end - name) : strlen(name);
    if (n >= sizeof s->failing_action) n = sizeof s->failing_action - 1;
    memcpy(s->failing_action, name, n);
    s->failing_action[n] = '\0';
}

int analyze_setup_log(const char *path, SetupLogSummary *s)
{
    static char line[LINEBUF];
    char cur[128] = "";
    int  started = 0, continuation = 0;
    FILE *f;

    memset(s, 0, sizeof *s);
    s->return_code = -1;

    f = fopen(path, "rb");
    if (!f) return 0;
    s->opened = 1;

    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        int was_continuation = continuation;
        continuation = !(n > 0 && line[n - 1] == '\n');
        if (was_continuation) continue;   /* tail of an over-long line */
        rtrim(line);

        if (starts(line, "Command line: ")) {
            put(s->command_line, sizeof s->command_line, line + LEN("Command line: "));
        } else if (starts(line, "Operating System version: ")) {
            put(s->os_version, sizeof s->os_version, line + LEN("Operating System version: "));
        } else if (starts(line, "Executing chained package: ")) {
            put(cur, sizeof cur, line + LEN("Executing chained package: "));
            started++;
        } else if (starts(line, "Rolling back chain")) {
            s->rollback = 1;
        } else if (starts(line, "Unable to set a system restore point")) {
            s->benign_notes++;
        } else if (starts(line, "Error: ")) {
            if (is_harmless_error(line)) {
                s->benign_notes++;
            } else {
                if (!s->first_error[0])
                    put(s->first_error, sizeof s->first_error, line);
                if (!s->failed_msi[0] && strstr(line, "Failed to install product: ")) {
                    parse_failed_install(line, s);
                    put(s->failed_package, sizeof s->failed_package, cur);
                    s->packages_before_failure = started > 0 ? started - 1 : 0;
                }
            }
        } else if (starts(line, "Catalyst execution finished")) {
            const char *rc = strstr(line, "Return code: ");
            s->finished = 1;
            if (rc) s->return_code = strtol(rc + LEN("Return code: "), NULL, 10);
        } else if (!s->failing_action[0] && strstr(line, "Action ended ")) {
            parse_failing_action(line, s);
        }
    }
    fclose(f);
    return 1;
}

const char *explain_msi_error(long code)
{
    switch (code) {
    case 0:    return "success";
    case 1601: return "Windows Installer service could not be accessed";
    case 1602: return "installation was cancelled";
    case 1603: return "ERROR_INSTALL_FAILURE - generic fatal error; the real cause is only in the detailed MSI log";
    case 1605: return "product is not installed";
    case 1618: return "another installation is already in progress";
    case 1619: return "the .msi package could not be opened";
    case 1620: return "the .msi package is invalid";
    case 1624: return "error applying transforms (check the customization file)";
    case 1625: return "installation blocked by system policy";
    case 1638: return "another version of this product is already installed";
    case 1639: return "invalid command-line argument";
    case 1641: return "restart was initiated";
    case 3010: return "restart required (install itself succeeded)";
    default:   return "see the Windows Installer error code list";
    }
}

static int ci_match(const char *s, const char *lower_lit)
{
    for (; *lower_lit; s++, lower_lit++)
        if (tolower((unsigned char)*s) != *lower_lit) return 0;
    return 1;
}

static int is_key_char(char c) { return isupper((unsigned char)c) || isdigit((unsigned char)c); }

void redact_product_keys(char *line)
{
    size_t i, j, k;
    int g;

    /* 1. value following the word PIDKEY (any case) */
    for (i = 0; line[i]; i++) {
        if (!ci_match(line + i, "pidkey")) continue;
        j = i + 6;
        while (line[j] && !isalnum((unsigned char)line[j])) j++;
        k = j;
        while (isalnum((unsigned char)line[k]) || line[k] == '-') k++;
        if (k - j >= 20)
            for (; j < k; j++)
                if (isalnum((unsigned char)line[j])) line[j] = 'X';
    }

    /* 2. any standalone 5x5 dashed key anywhere in the line */
    for (i = 0; line[i]; i++) {
        if (i > 0 && isalnum((unsigned char)line[i - 1])) continue;
        for (g = 0, k = i; g < 5; g++) {
            size_t c;
            for (c = 0; c < 5; c++, k++)
                if (!is_key_char(line[k])) goto next;
            if (g < 4) { if (line[k] != '-') goto next; k++; }
        }
        if (isalnum((unsigned char)line[k])) continue;   /* longer run: not a key */
        for (j = i; j < k; j++)
            if (line[j] != '-') line[j] = 'X';
    next:;
    }
}

/* tiny bounded appender */
static void add(char *out, size_t cap, size_t *pos, const char *fmt, const char *a, const char *b)
{
    int w;
    if (*pos >= cap) return;
    w = snprintf(out + *pos, cap - *pos, fmt, a ? a : "", b ? b : "");
    if (w > 0) *pos += (size_t)w;
    if (*pos >= cap) *pos = cap - 1;
}

void format_summary(const SetupLogSummary *s, char *out, size_t cap)
{
    size_t pos = 0;
    char num[64], num2[64];

    if (!cap) return;
    out[0] = '\0';

    if (!s->opened) {
        add(out, cap, &pos, "Could not open the Office Setup log.\n", NULL, NULL);
        return;
    }

    if (s->command_line[0]) add(out, cap, &pos, "Command line : %s\n", s->command_line, NULL);
    if (s->os_version[0])   add(out, cap, &pos, "OS reported   : %s\n", s->os_version, NULL);

    if (!s->finished) {
        add(out, cap, &pos, "Result        : INCOMPLETE - the log ends before Setup finished (crash, hang or still running)\n", NULL, NULL);
    } else if (s->return_code == 0 || s->return_code == 3010) {
        snprintf(num, sizeof num, "%ld", s->return_code);
        add(out, cap, &pos, "Result        : SUCCESS (return code %s)\n", num, NULL);
    } else {
        snprintf(num, sizeof num, "%ld", s->return_code);
        add(out, cap, &pos, "Result        : FAILED, return code %s", num, NULL);
        add(out, cap, &pos, " - %s\n", explain_msi_error(s->return_code), NULL);
    }

    if (s->failed_package[0]) {
        snprintf(num, sizeof num, "%d", s->packages_before_failure);
        snprintf(num2, sizeof num2, "%ld", s->failed_error);
        add(out, cap, &pos, "Failed package : %s", s->failed_package, NULL);
        add(out, cap, &pos, "  (error %s)\n", num2, NULL);
        add(out, cap, &pos, "Installed OK first: %s other package(s)\n", num, NULL);
        if (s->failed_msi[0]) add(out, cap, &pos, "Package file   : %s\n", s->failed_msi, NULL);
    } else if (s->first_error[0]) {
        add(out, cap, &pos, "First error    : %s\n", s->first_error, NULL);
    }

    if (s->failing_action[0]) {
        add(out, cap, &pos, "Failing MSI action (candidate): %s", s->failing_action, NULL);
        add(out, cap, &pos, " at %s\n", s->failing_action_time, NULL);
    } else if (s->failed_package[0]) {
        add(out, cap, &pos,
            "Failing MSI action: NOT RECORDED - this log has no server-side MSI detail,\n"
            "                    so it cannot say WHY the package failed.\n", NULL, NULL);
    }

    if (s->rollback)
        add(out, cap, &pos, "Rollback      : yes - everything installed during this run was removed again\n", NULL, NULL);
    if (s->benign_notes) {
        snprintf(num, sizeof num, "%d", s->benign_notes);
        add(out, cap, &pos, "Ignored       : %s known-harmless message(s) (restore point, option-dependency)\n", num, NULL);
    }

    if (s->finished && (s->return_code == 0 || s->return_code == 3010)) {
        add(out, cap, &pos, "\nNext: run the helper again with --post-install, then start Office from Program Files (x86)\\Microsoft Office\\Office14.\n", NULL, NULL);
    } else if (s->failed_package[0] && !s->failing_action[0]) {
        add(out, cap, &pos, "\nNext: capture a verbose MSI / Wine debug log (README, 'Getting the real error') and re-run.\n", NULL, NULL);
    } else if (s->failing_action[0]) {
        add(out, cap, &pos, "\nNext: send report.txt - the failing action above narrows the cause.\n", NULL, NULL);
    }
}
