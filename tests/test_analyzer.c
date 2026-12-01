/* Native unit test:  make test */
#include "log_analyzer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            failures++;                                                    \
        }                                                                  \
    } while (0)

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); exit(2); }
    fputs(text, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    SetupLogSummary s;
    char text[4096];
    const char *sample = argc > 1 ? argv[1] : "tests/sample_setup_failure.log";

    /* 1. real-world failure pattern: Office64WW fails with 1603, then rollback */
    CHECK(analyze_setup_log(sample, &s) == 1);
    CHECK(s.finished == 1);
    CHECK(s.return_code == 1603);
    CHECK(s.rollback == 1);
    CHECK(strcmp(s.failed_package, "Office64WW") == 0);
    CHECK(s.failed_error == 1603);
    CHECK(strstr(s.failed_msi, "Office64WW.msi") != NULL);
    CHECK(s.packages_before_failure == 19);
    CHECK(s.benign_notes >= 2);                     /* restore point + option dependency */
    CHECK(strstr(s.first_error, "Failed to install product") != NULL);
    CHECK(s.failing_action[0] == '\0');             /* this log has no MSI detail */
    format_summary(&s, text, sizeof text);
    CHECK(strstr(text, "NOT RECORDED") != NULL);
    CHECK(strstr(text, "Office64WW") != NULL);
    /* statistics + captured package command line (numbers taken from the real log) */
    CHECK(s.msi_actions_ok == 199 && s.msi_actions_skipped == 4 && s.msi_actions_failed == 0);
    CHECK(s.install_finalize_seen == 0);
    CHECK(strstr(s.failed_pkg_file, "Office64WW.msi") != NULL);
    CHECK(strncmp(s.failed_pkg_cmdline, "ADDLOCAL=WordXmlEditVerb64", 26) == 0);
    CHECK(strstr(s.failed_pkg_cmdline, " REMOVE=") != NULL);
    CHECK(strstr(s.failed_pkg_cmdline, "TRANSFORMS=") != NULL);
    CHECK(strstr(s.failed_pkg_cmdline, "SLD_DPID=\"XXXX") != NULL);   /* licensing blob was redacted in the sample */
    CHECK(strstr(text, "SLD_") == NULL && strstr(text, "ADDLOCAL") == NULL); /* summary never prints the command line */

    /* 2. a log that does carry the failing action (verbose MSI detail) */
    write_file("build/verbose.log",
        "Command line: \"D:\\x\\setup.exe\"\r\n"
        "Executing chained package: Foo\r\n"
        "MSI(INFO): 'Action ended 5:15:02: CA_Fake.ABC_123. Return value 1.'\r\n"
        "MSI(INFO): 'Action ended 5:15:03: RegisterTypeLibraries. Return value 3.'\r\n"
        "Error: Failed to install product: C:\\x\\Foo.msi ErrorCode: 1603(0x643).\r\n"
        "Catalyst execution finished: 11/29/2026 05:16:03.  Return code: 1603.\r\n");
    CHECK(analyze_setup_log("build/verbose.log", &s) == 1);
    CHECK(strcmp(s.failing_action, "RegisterTypeLibraries") == 0);
    CHECK(strcmp(s.failing_action_time, "5:15:03") == 0);

    /* 3. success */
    write_file("build/ok.log",
        "Executing chained package: Foo\r\n"
        "Catalyst execution finished: 11/29/2026 05:16:03.  Return code: 0.\r\n");
    CHECK(analyze_setup_log("build/ok.log", &s) == 1);
    CHECK(s.return_code == 0 && s.finished && !s.failed_package[0]);
    format_summary(&s, text, sizeof text);
    CHECK(strstr(text, "SUCCESS") != NULL);

    /* 4. truncated log (setup killed / still running) */
    write_file("build/partial.log", "Executing chained package: Foo\r\n");
    CHECK(analyze_setup_log("build/partial.log", &s) == 1);
    CHECK(s.finished == 0);
    format_summary(&s, text, sizeof text);
    CHECK(strstr(text, "INCOMPLETE") != NULL);

    /* 5. missing file, tiny output buffer */
    CHECK(analyze_setup_log("build/does-not-exist.log", &s) == 0);
    format_summary(&s, text, 8);                    /* must not overflow */
    CHECK(strlen(text) < 8);

    /* 5b. verbose msiexec log (SYNTHETIC lines in the standard Windows Installer format) */
    {
        MsiLogSummary m;
        write_file("build/msi_verbose.log",
            "=== Verbose logging started: 11/29/2026  5:15:01 ===\r\n"
            "Action start 5:15:01: INSTALL.\r\n"
            "Action ended 5:15:02: CostFinalize. Return value 1.\r\n"
            "Action start 5:15:03: InstallOSppMof.x64.\r\n"
            "CustomAction InstallOSppMof.x64 returned actual error code 1603 (note this may not be accurate)\r\n"
            "Action ended 5:15:03: InstallOSppMof.x64. Return value 3.\r\n"
            "Error 1721. There is a problem with this Windows Installer package.\r\n"
            "Action ended 5:15:03: INSTALL. Return value 3.\r\n"
            "Property(S): SLD_DPID = SECRETBLOB1234\r\n"
            "MSI (s): Windows Installer installed the product. Installation success or error status: 1603.\r\n");
        CHECK(analyze_msi_log("build/msi_verbose.log", &m) == 1);
        CHECK(strcmp(m.failing_action, "InstallOSppMof.x64") == 0);
        CHECK(strstr(m.custom_action_error, "actual error code 1603") != NULL);
        CHECK(strstr(m.error_line, "Error 1721") != NULL);
        CHECK(m.final_status == 1603 && m.actions_ok == 1 && m.install_finalize_seen == 0);
        CHECK(strstr(m.context, "InstallOSppMof.x64") != NULL);
        CHECK(strstr(m.tail, "status: 1603") != NULL);
        format_msi_summary(&m, text, sizeof text);
        CHECK(strstr(text, "FAILING ACTION  : InstallOSppMof.x64") != NULL);

        /* UTF-16LE log (BOM + NUL bytes) must still be readable */
        {
            const char *ascii = "Action ended 5:15:01: X. Return value 1.\n";
            FILE *f = fopen("build/msi_u16.log", "wb");
            size_t i;
            fputc(0xFF, f); fputc(0xFE, f);
            for (i = 0; ascii[i]; i++) { fputc(ascii[i], f); fputc(0, f); }
            fclose(f);
            CHECK(analyze_msi_log("build/msi_u16.log", &m) == 1 && m.actions_ok == 1);
        }
        CHECK(analyze_msi_log("build/missing.log", &m) == 0);
    }

    /* 5c. editing the captured command line for the replay (real Office64WW line from the sample) */
    {
        static char cmd[16384];
        char val[300];
        CHECK(analyze_setup_log(sample, &s) == 1);
        snprintf(cmd, sizeof cmd, "%s", s.failed_pkg_cmdline);
        CHECK(cmdline_get_quoted(cmd, "TRANSFORMS", val, sizeof val) == 1);
        CHECK(strstr(val, "ShellUI.MST") != NULL);
        CHECK(cmdline_get_quoted(cmd, "SETUPINTLDLLDIRECTORY", val, sizeof val) == 1);
        CHECK(strstr(val, "Setup00000688") != NULL);
        {   size_t before = strlen(cmd);
            cmdline_strip_property(cmd, "SETUPINTLDLLDIRECTORY");
            CHECK(strstr(cmd, "SETUPINTLDLLDIRECTORY") == NULL);
            CHECK(strlen(cmd) < before);
            CHECK(strstr(cmd, "SETUPEXEINSTALLUILANGUAGE=1033 ARPSYSTEMCOMPONENT=1") != NULL);  /* neighbours intact */
            cmdline_strip_property(cmd, "TRANSFORMS");
            CHECK(strstr(cmd, "TRANSFORMS") == NULL);
            CHECK(strlen(cmd) > 100 && strstr(cmd, "ALLUSERS=\"1\"") != NULL);
            CHECK(strncmp(cmd, "ADDLOCAL=WordXmlEditVerb64", 26) == 0);
        }
        { char t[] = "A=1 XTRANSFORMS=\"keep\" TRANSFORMS=\"drop me\" B=2";
          cmdline_strip_property(t, "TRANSFORMS");
          CHECK(strcmp(t, "A=1 XTRANSFORMS=\"keep\" B=2") == 0); }
        { char t[] = "A=1 REBOOT=ReallySuppress B=2";
          cmdline_strip_property(t, "REBOOT");
          CHECK(strcmp(t, "A=1 B=2") == 0); }
        CHECK(cmdline_get_quoted("A=1", "TRANSFORMS", val, sizeof val) == 0);
    }

    /* 6. error-code table */
    CHECK(strstr(explain_msi_error(1603), "ERROR_INSTALL_FAILURE") != NULL);
    CHECK(strstr(explain_msi_error(1618), "another installation") != NULL);

    /* 7. product-key redaction (fake keys only) */
    {
        char a[] = "MSI(INFO): 'Property(S): PIDKEY = ABCDE23456FGHIJ78901KLMNO'\r\n";
        char b[] = "key is AAAAA-BBBBB-CCCCC-22222-EEEEE ok\n";
        char c[] = "Pidkey specified in config.xml or setup.xml file. Skipping PidKey view.\n";
        char d[] = "Property(S): ProductCode = {90140000-0115-0409-0000-0000000FF1CE}\n";
        char e[] = "x ABCDE-ABCDE-ABCDE-ABCDE-ABCDEF y\n";      /* 6 chars in last group: not a key */
        redact_product_keys(a); redact_product_keys(b); redact_product_keys(c);
        redact_product_keys(d); redact_product_keys(e);
        {
            char q[] = "ARPENTRY=1 SLD_PID=\"11111-222-3333333-44444\" SLD_DPID=\"SECRETBLOB+/=abc\" SLD_PKU=\"1\" SLD_LICENSETYPE=\"2\" X=1";
            char r[] = "MSI(INFO): 'Property(S): SLD_DPID = SECRETBLOB+/=abc'";
            char t[] = "SLD_PIDEXTRA=\"keepme\" SLD_OEMPIDKEY=\"0\"";
            redact_product_keys(q); redact_product_keys(r); redact_product_keys(t);
            CHECK(strstr(q, "SECRETBLOB") == NULL && strstr(q, "11111-222") == NULL);
            CHECK(strstr(q, "SLD_LICENSETYPE=\"2\"") != NULL && strstr(q, " X=1") != NULL);  /* neighbours untouched */
            CHECK(strstr(r, "SECRETBLOB") == NULL && r[strlen(r) - 1] == '\'');                /* closing quote kept */
            CHECK(strstr(t, "keepme") != NULL && strstr(t, "SLD_OEMPIDKEY=\"0\"") != NULL);   /* other names untouched */
        }
        CHECK(strstr(a, "ABCDE") == NULL && strstr(a, "XXXXXXXXXXXXXXXXXXXXXXXXX") != NULL);
        CHECK(strstr(b, "AAAAA") == NULL && strstr(b, "XXXXX-XXXXX-XXXXX-XXXXX-XXXXX") != NULL);
        CHECK(strstr(c, "Skipping PidKey view.") != NULL && strstr(c, "XXXX") == NULL);
        CHECK(strstr(d, "{90140000-0115-0409-0000-0000000FF1CE}") != NULL);
        CHECK(strstr(e, "ABCDE-ABCDE-ABCDE-ABCDE-ABCDEF") != NULL);
    }

    printf(failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", failures);
    return failures ? 1 : 0;
}
