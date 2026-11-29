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
        CHECK(strstr(a, "ABCDE") == NULL && strstr(a, "XXXXXXXXXXXXXXXXXXXXXXXXX") != NULL);
        CHECK(strstr(b, "AAAAA") == NULL && strstr(b, "XXXXX-XXXXX-XXXXX-XXXXX-XXXXX") != NULL);
        CHECK(strstr(c, "Skipping PidKey view.") != NULL && strstr(c, "XXXX") == NULL);
        CHECK(strstr(d, "{90140000-0115-0409-0000-0000000FF1CE}") != NULL);
        CHECK(strstr(e, "ABCDE-ABCDE-ABCDE-ABCDE-ABCDEF") != NULL);
    }

    printf(failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", failures);
    return failures ? 1 : 0;
}
