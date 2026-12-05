/**
 * @file test_gpu_hold.c
 * @brief The GPU clock hold's rules: what each setting asks on each kind of GPU and power level.
 */
#include "gpu_hold.h"
#include "runner.h"

static bool g_why_empty;

static rl_gpu_hold_state choose(bool amd, bool handheld, const char *level, const char *setting)
{
    rl_gpu_hold_facts f = { .amd = amd, .handheld = handheld, .level = level, .setting = setting };
    const char *why = "";
    rl_gpu_hold_state s = rl_gpu_hold_choose(&f, &why);
    g_why_empty |= why[0] == 0;
    return s;
}

TEST(gpu_hold_off_and_other_vendors_hold_nothing)
{
    CHECK_EQ(choose(true, true, "auto", "off"), RL_GPU_HOLD_NONE);
    CHECK(!g_why_empty);
    CHECK_EQ(choose(false, true, "auto", "auto"), RL_GPU_HOLD_NONE);
    CHECK_EQ(choose(false, false, "auto", "peak"), RL_GPU_HOLD_NONE);
}

TEST(gpu_hold_auto_holds_the_peak_on_a_handheld_with_an_automatic_level)
{
    CHECK_EQ(choose(true, true, "auto", "auto"), RL_GPU_HOLD_PEAK);
    CHECK_EQ(choose(true, true, "auto", NULL), RL_GPU_HOLD_PEAK);
    CHECK_EQ(choose(true, true, "manual", "auto"), RL_GPU_HOLD_NONE);
    CHECK_EQ(choose(true, true, NULL, "auto"), RL_GPU_HOLD_NONE);
    CHECK_EQ(choose(true, false, "auto", "auto"), RL_GPU_HOLD_NONE);
}

TEST(gpu_hold_a_named_state_holds_on_any_amd_gpu_whatever_its_level)
{
    CHECK_EQ(choose(true, false, "manual", "peak"), RL_GPU_HOLD_PEAK);
    CHECK_EQ(choose(true, false, NULL, "standard"), RL_GPU_HOLD_STANDARD);
    CHECK_EQ((int)RL_GPU_HOLD_PEAK, 4);
    CHECK_EQ((int)RL_GPU_HOLD_STANDARD, 1);
}

TEST(gpu_hold_knows_a_handheld_apu_by_its_name)
{
    CHECK(rl_gpu_hold_handheld_apu("AMD Custom GPU 0405 (RADV VANGOGH)"));
    CHECK(rl_gpu_hold_handheld_apu("AMD Custom GPU 0932 (RADV VANGOGH)"));
    CHECK(!rl_gpu_hold_handheld_apu("AMD Radeon RX 7900 XTX"));
    CHECK(!rl_gpu_hold_handheld_apu(NULL));
    CHECK(!rl_gpu_hold_active());
}
