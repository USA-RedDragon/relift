#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

TEST(runner_results_probe_pass)
{
}

TEST(runner_results_probe_skip)
{
    if (getenv("RELIFT_TEST_RESULT_PROBE"))
        t_skip("synthetic prerequisite");
}

TEST(runner_results_probe_fail)
{
    if (getenv("RELIFT_TEST_RESULT_PROBE")) {
        t_skip("synthetic prerequisite");
        CHECK(false);
    }
}

TEST(runner_results_abnormal_child)
{
    if (getenv("RELIFT_TEST_RESULT_PROBE"))
        _exit(99);
}
