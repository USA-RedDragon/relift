#include "core.h"
#include "runner.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif

TEST(runner_filter_probe)
{
}

TEST(runner_labels_filtered_summaries_and_rejects_empty_matches)
{
    char self[PATH_MAX];
    CHECK(rl_exe_path(self, sizeof self));
    CHECK_EQ(setenv("RELIFT_FILTER_TEST_SELF", self, 1), 0);
    static const struct {
        const char *command, *summary;
        int exit_code;
    } cases[] = {
        { "RELIFT_TEST_ONE=runner_filter_probe \"$RELIFT_FILTER_TEST_SELF\" 2>&1",
          "1 tests, 0 failed (RELIFT_TEST_ONE=runner_filter_probe)\n", 0 },
        { "RELIFT_TEST_ONE=__no_such_test__ \"$RELIFT_FILTER_TEST_SELF\" 2>&1",
          "0 tests, 0 failed (RELIFT_TEST_ONE=__no_such_test__)\n", 1 },
        { "RELIFT_TEST_ONE= \"$RELIFT_FILTER_TEST_SELF\" runner_filter_probe 2>&1",
          "1 tests, 0 failed (filters: runner_filter_probe)\n", 0 },
        { "RELIFT_TEST_ONE= \"$RELIFT_FILTER_TEST_SELF\" __no_such_test__ 2>&1",
          "0 tests, 0 failed (filters: __no_such_test__)\n", 1 },
    };
#if defined(_WIN32)
    static const char *const one[] = { "runner_filter_probe", "__no_such_test__", "", "" };
    static const char *const filter[] = { "", "", "runner_filter_probe", "__no_such_test__" };
#endif
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
#if defined(_WIN32)
        char command[PATH_MAX + 128];
        CHECK_EQ(setenv("RELIFT_TEST_ONE", one[i], 1), 0);
        snprintf(command, sizeof command, "\"\"%s\" %s 2>&1\"", self, filter[i]);
        FILE *child = _popen(command, "r");
#else
        FILE *child = popen(cases[i].command, "r");
#endif
        CHECK(child != NULL);
        char line[512];
        bool summary = false;
        while (fgets(line, sizeof line, child))
            summary |= !strcmp(line, cases[i].summary);
#if defined(_WIN32)
        int status = _pclose(child) << 8;
        unsetenv("RELIFT_TEST_ONE");
#else
        int status = pclose(child);
#endif
        CHECK(status >= 0 && WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), cases[i].exit_code);
        CHECK(summary);
    }
    unsetenv("RELIFT_FILTER_TEST_SELF");
}
