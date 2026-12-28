#include "runner.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(runner_outcome_fixture)
{
    const char *mode = getenv("RELIFT_TEST_OUTCOME_FIXTURE");
    if (!mode) {
        CHECK(!t_stopped());
    } else if (!strcmp(mode, "setup")) {
        (void)T_CHECK_SETUP(false);
    } else if (!strcmp(mode, "unprobed")) {
        CHECK(!T_NEED_FEATURE("fixture capability", false));
    } else if (!strcmp(mode, "ci-missing") || !strcmp(mode, "local-missing")) {
        (void)T_CI_PREREQUISITE("authored-missing-test-tool", false);
    } else if (!strcmp(mode, "ci-optional")) {
        (void)T_PREREQUISITE("authored-missing-test-tool", false);
    } else if (T_NEED_VK(!strcmp(mode, "device-error") ? -1 : 1)) {
        if (!strcmp(mode, "available")) {
            CHECK(T_NEED_FEATURE("fixture capability", true));
            t_note("fixture body reached\n");
        } else {
            CHECK(!T_NEED_FEATURE("fixture capability", false));
            if (!strcmp(mode, "fail-after-skip"))
                CHECK(false);
        }
    }
}

static void check_outcome(const char *mode, bool nofork, int code, const char *verdict, const char *diagnostic)
{
    char self[4096], output[8192];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (!T_CHECK_SETUP(n > 0 && (size_t)n < sizeof self - 1))
        return;
    self[n] = 0;
    int fds[2];
    if (!T_CHECK_SETUP(pipe(fds) == 0))
        return;
    pid_t child = fork();
    if (child == 0) {
        close(fds[0]);
        if (dup2(fds[1], STDERR_FILENO) < 0)
            _exit(125);
        close(fds[1]);
        if (setenv("RELIFT_TEST_OUTCOME_FIXTURE", mode, 1) ||
            (!strcmp(mode, "required") ? setenv("RELIFT_VK_REQUIRE", "1", 1) : unsetenv("RELIFT_VK_REQUIRE")) ||
            (!strncmp(mode, "ci-", 3) ? setenv("RELIFT_CI", "1", 1) : unsetenv("RELIFT_CI")) ||
            (nofork ? setenv("RELIFT_TEST_NOFORK", "1", 1) : unsetenv("RELIFT_TEST_NOFORK")))
            _exit(125);
        execl(self, self, "runner_outcome_fixture", (char *)NULL);
        _exit(125);
    }
    close(fds[1]);
    if (!T_CHECK_SETUP(child > 0)) {
        close(fds[0]);
        return;
    }
    size_t used = 0;
    char block[512];
    while ((n = read(fds[0], block, sizeof block)) > 0) {
        size_t take = (size_t)n;
        if (take >= sizeof output - used)
            take = sizeof output - used - 1;
        memcpy(output + used, block, take);
        used += take;
    }
    close(fds[0]);
    output[used] = 0;
    int status = 0;
    if (!T_CHECK_SETUP(waitpid(child, &status, 0) == child && WIFEXITED(status)))
        return;
    CHECK_EQ(WEXITSTATUS(status), code);
    CHECK(strstr(output, verdict));
    CHECK(strstr(output, diagnostic));
    bool skipped = !strcmp(mode, "skip") || !strcmp(mode, "required") || !strcmp(mode, "local-missing") ||
                   !strcmp(mode, "ci-optional");
    CHECK(strstr(output, skipped ? "1 tests, 0 failed, 1 skipped" : code ? "1 tests, 1 failed (" : "1 tests, 0 failed ("));
    CHECK_EQ(strstr(output, "ALL TESTS SKIPPED") != NULL, skipped);
    CHECK_EQ(strstr(output, "fixture body reached") != NULL, !strcmp(mode, "available"));
}

TEST(runner_named_feature_reports_pass_or_skip_after_probe)
{
    for (int nofork = 0; nofork < 2; nofork++) {
        check_outcome("available", nofork, 0, "ok   runner_outcome_fixture (", "fixture body reached");
        check_outcome("skip", nofork, 0, "SKIP runner_outcome_fixture (", "prerequisite unavailable: fixture capability");
        check_outcome("required", nofork, 1, "SKIP runner_outcome_fixture (", "prerequisite unavailable: fixture capability");
    }
}

TEST(runner_setup_errors_and_failure_after_skip_remain_failures)
{
    for (int nofork = 0; nofork < 2; nofork++) {
        const char *fail = "FAIL runner_outcome_fixture (";
        check_outcome("setup", nofork, 1, fail, "CHECK(false) failed");
        check_outcome("unprobed", nofork, 1, fail, "named feature requires a successful device probe");
        check_outcome("device-error", nofork, 1, fail, "host Vulkan device probe/setup failed");
        check_outcome("fail-after-skip", nofork, 1, fail, "prerequisite unavailable: fixture capability");
    }
}

TEST(runner_ci_required_tool_fails_without_hiding_optional_skips)
{
    for (int nofork = 0; nofork < 2; nofork++) {
        const char *tool = "authored-missing-test-tool";
        check_outcome("ci-missing", nofork, 1, "FAIL runner_outcome_fixture (", tool);
        check_outcome("local-missing", nofork, 0, "SKIP runner_outcome_fixture (", tool);
        check_outcome("ci-optional", nofork, 0, "SKIP runner_outcome_fixture (", tool);
    }
}
#endif
