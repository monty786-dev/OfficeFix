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
    static char cur_file[260], cur_cmd[16384];
    int  started = 0, continuation = 0;
    cur_file[0] = cur_cmd[0] = '\0';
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
            if (!s->failed_msi[0]) {          /* statistics describe the package that fails */
                s->msi_actions_ok = s->msi_actions_skipped = s->msi_actions_failed = 0;
                s->install_finalize_seen = 0;
            }
        } else if (starts(line, "    File: ")) {
            put(cur_file, sizeof cur_file, line + LEN("    File: "));
        } else if (starts(line, "    Command Line: ")) {
            put(cur_cmd, sizeof cur_cmd, line + LEN("    Command Line: "));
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
                    put(s->failed_pkg_file, sizeof s->failed_pkg_file, cur_file);
                    put(s->failed_pkg_cmdline, sizeof s->failed_pkg_cmdline, cur_cmd);
                    s->packages_before_failure = started > 0 ? started - 1 : 0;
                }
            }
        } else if (starts(line, "Catalyst execution finished")) {
            const char *rc = strstr(line, "Return code: ");
            s->finished = 1;
            if (rc) s->return_code = strtol(rc + LEN("Return code: "), NULL, 10);
        } else if (!s->failed_msi[0] && strstr(line, "Action ended ")) {
            if (strstr(line, "Return value 1."))      s->msi_actions_ok++;
            else if (strstr(line, "Return value 0.")) s->msi_actions_skipped++;
            else if (strstr(line, "Return value 3.")) s->msi_actions_failed++;
            if (strstr(line, ": InstallFinalize.")) s->install_finalize_seen = 1;
            if (!s->failing_action[0]) parse_failing_action(line, s);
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

    /* 1b. licensing properties:  NAME="value"   or   NAME = value   (value runs to " or ' or space) */
    {
        static const char *names[] = { "SLD_DPID", "SLD_PID", "SLD_PKU", NULL };
        int ni;
        for (ni = 0; names[ni]; ni++) {
            size_t nl = strlen(names[ni]);
            for (i = 0; line[i]; i++) {
                if (strncmp(line + i, names[ni], nl) != 0) continue;
                j = i + nl;
                if (isalnum((unsigned char)line[j]) || line[j] == '_') continue;   /* longer name */
                while (line[j] == ' ') j++;
                if (line[j] != '=') continue;
                j++;
                while (line[j] == ' ') j++;
                if (line[j] == '"') {
                    j++;
                    for (k = j; line[k] && line[k] != '"'; k++) line[k] = 'X';
                } else {
                    for (k = j; line[k] && line[k] != '\'' && line[k] != ' ' && line[k] != '\r' && line[k] != '\n'; k++)
                        line[k] = 'X';
                }
                i = k;
            }
        }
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

    if (s->msi_actions_ok + s->msi_actions_skipped + s->msi_actions_failed > 0) {
        char a[24], b[24], c[24];
        snprintf(a, sizeof a, "%d", s->msi_actions_ok);
        snprintf(b, sizeof b, "%d", s->msi_actions_skipped);
        snprintf(c, sizeof c, "%d", s->msi_actions_failed);
        add(out, cap, &pos, "MSI actions logged: %s succeeded, ", a, NULL);
        add(out, cap, &pos, "%s skipped, ", b, NULL);
        add(out, cap, &pos, "%s failed", c, NULL);
        add(out, cap, &pos, "%s\n", s->install_finalize_seen ? "" : "; InstallFinalize never reached the log", NULL);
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

/* ===================== verbose MSI log (msiexec /l*vx) ===================== */

static int ci_contains(const char *hay, const char *lower_needle)
{
    size_t n = strlen(lower_needle);
    for (; *hay; hay++)
        if (ci_match(hay, lower_needle)) return (int)(n > 0);
    return 0;
}

static void append_line(char *dst, size_t cap, const char *line)
{
    size_t have = strlen(dst), n = strlen(line);
    if (have + n + 2 >= cap) return;
    memcpy(dst + have, line, n);
    dst[have + n] = '\n';
    dst[have + n + 1] = '\0';
}

int analyze_msi_log(const char *path, MsiLogSummary *m)
{
    enum { RING = 12, LW = 200 };
    static char ring[RING][LW];
    static char raw[LINEBUF];
    char *file;
    long size, i, n_in;
    int  ring_pos = 0, ring_n = 0, problem_seen = 0, k;
    FILE *f;
    char *line, *next;

    memset(m, 0, sizeof *m);
    m->final_status = -1;
    f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
    if (size < 0 || size > 64L * 1024 * 1024) { fclose(f); return 0; }
    file = (char *)malloc((size_t)size + 1);
    if (!file) { fclose(f); return 0; }
    n_in = (long)fread(file, 1, (size_t)size, f);
    fclose(f);
    /* tolerate UTF-16 logs: drop NUL bytes and the BOM (content is ASCII anyway) */
    for (i = 0, size = 0; i < n_in; i++)
        if (file[i] != '\0' && !((unsigned char)file[i] == 0xFF && i + 1 < n_in && (unsigned char)file[i + 1] == 0xFE))
            file[size++] = file[i];
    file[size] = '\0';
    m->opened = 1;

    for (line = file; line && *line; line = next) {
        char *eol = strchr(line, '\n');
        size_t n;
        next = eol ? eol + 1 : NULL;
        n = eol ? (size_t)(eol - line) : strlen(line);
        if (n >= sizeof raw) n = sizeof raw - 1;
        memcpy(raw, line, n); raw[n] = '\0';
        rtrim(raw);

        if (strstr(raw, "Action ended ")) {
            if (strstr(raw, "Return value 1.")) m->actions_ok++;
            if (strstr(raw, ": InstallFinalize.")) m->install_finalize_seen = 1;
        }
        {   const char *st = strstr(raw, "Installation success or error status: ");
            if (st) m->final_status = strtol(st + LEN("Installation success or error status: "), NULL, 10); }

        if (!m->failing_action[0] && strstr(raw, "Action ended ") && strstr(raw, "Return value 3")) {
            const char *p = strstr(raw, "Action ended ") + LEN("Action ended ");
            const char *name = p;
            const char *end;
            size_t len;
            while (*name && !(name[0] == ':' && name[1] == ' ')) name++;
            if (*name) {
                name += 2;
                end = strstr(name, ". Return value 3");
                len = end ? (size_t)(end - name) : strlen(name);
                if (len >= sizeof m->failing_action) len = sizeof m->failing_action - 1;
                memcpy(m->failing_action, name, len);
                m->failing_action[len] = '\0';
                m->actions_failed++;
                problem_seen = 1;
            }
        } else if (strstr(raw, "Return value 3")) {
            m->actions_failed++;
        }
        if (!m->custom_action_error[0] && ci_contains(raw, "actual error code")) {
            put(m->custom_action_error, sizeof m->custom_action_error, raw);
            problem_seen = 1;
        }
        if (!m->error_line[0]) {
            const char *e = strstr(raw, "Error ");
            if (e && isdigit((unsigned char)e[6]) && isdigit((unsigned char)e[7]) && isdigit((unsigned char)e[8])) {
                put(m->error_line, sizeof m->error_line, raw);
                problem_seen = 1;
            }
        }

        /* remember the most recent lines (ring buffer) */
        put(ring[ring_pos], LW, raw);
        ring_pos = (ring_pos + 1) % RING;
        if (ring_n < RING) ring_n++;
        if (problem_seen && !m->context[0]) {
            for (k = 0; k < ring_n; k++) {
                int idx = (ring_pos - ring_n + k + 2 * RING) % RING;
                if (k >= ring_n - 10) append_line(m->context, sizeof m->context, ring[idx]);
            }
        }
    }
    for (k = 0; k < ring_n; k++)
        append_line(m->tail, sizeof m->tail, ring[(ring_pos - ring_n + k + 2 * RING) % RING]);
    free(file);
    return 1;
}

void format_msi_summary(const MsiLogSummary *m, char *out, size_t cap)
{
    size_t pos = 0;
    char a[32], b[32];
    if (!cap) return;
    out[0] = '\0';
    if (!m->opened) { add(out, cap, &pos, "Verbose MSI log could not be read.\n", NULL, NULL); return; }

    snprintf(a, sizeof a, "%d", m->actions_ok);
    snprintf(b, sizeof b, "%d", m->actions_failed);
    add(out, cap, &pos, "Verbose MSI log: %s actions succeeded, ", a, NULL);
    add(out, cap, &pos, "%s failed\n", b, NULL);
    if (m->final_status >= 0) {
        snprintf(a, sizeof a, "%ld", m->final_status);
        add(out, cap, &pos, "Final status   : %s", a, NULL);
        add(out, cap, &pos, " (%s)\n", explain_msi_error(m->final_status), NULL);
    }
    if (m->failing_action[0])      add(out, cap, &pos, "FAILING ACTION  : %s\n", m->failing_action, NULL);
    if (m->custom_action_error[0]) add(out, cap, &pos, "CUSTOM ACTION   : %s\n", m->custom_action_error, NULL);
    if (m->error_line[0])          add(out, cap, &pos, "ERROR LINE      : %s\n", m->error_line, NULL);
    if (!m->failing_action[0] && !m->custom_action_error[0] && !m->error_line[0])
        add(out, cap, &pos, "No failing action pattern found - see the last lines below.\n", NULL, NULL);
    if (m->context[0]) add(out, cap, &pos, "--- lines leading up to the first problem ---\n%s", m->context, NULL);
    add(out, cap, &pos, "--- last lines of the log ---\n%s", m->tail, NULL);
}

/* ===================== captured command-line helpers ===================== */

/* position of " NAME=" (or start of string) as a whole word, or NULL */
static char *find_property(char *cmd, const char *name)
{
    char pat[96];
    char *p = cmd;
    size_t pl;
    snprintf(pat, sizeof pat, "%s=", name);
    pl = strlen(pat);
    while ((p = strstr(p, pat)) != NULL) {
        if (p == cmd || p[-1] == ' ') return p;
        p += pl;
    }
    return NULL;
}

void cmdline_strip_property(char *cmd, const char *name)
{
    char *p = find_property(cmd, name);
    char *q;
    if (!p) return;
    q = p + strlen(name) + 1;
    if (*q == '"') {
        q++;
        while (*q && *q != '"') q++;
        if (*q == '"') q++;
    } else {
        while (*q && *q != ' ') q++;
    }
    while (*q == ' ') q++;
    memmove(p, q, strlen(q) + 1);
}

int cmdline_get_quoted(const char *cmd, const char *name, char *out, size_t cap)
{
    char *p = find_property((char *)cmd, name);   /* read-only use */
    size_t n = 0;
    if (!p) return 0;
    p += strlen(name) + 1;
    if (*p != '"') return 0;
    p++;
    while (p[n] && p[n] != '"') n++;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    return 1;
}
