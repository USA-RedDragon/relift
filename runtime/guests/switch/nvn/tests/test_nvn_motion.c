/**
 * @file test_nvn_motion.c
 * @brief The camera search's log setting (nvn_motion.c): unset or 0 logs nothing.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

TEST(nvn_motion_log_unset_or_zero_logs_nothing)
{
    CHECK_EQ(nvn_motion_log_level(NULL), 0);
    CHECK_EQ(nvn_motion_log_level(""), 0);
    CHECK_EQ(nvn_motion_log_level("0"), 0);
    CHECK_EQ(nvn_motion_log_level("1"), 1);
    CHECK_EQ(nvn_motion_log_level("objects"), 2);
}
