/**
 * @file test_nvn_draw_phases.c
 * @brief RELIFT_NVN_DRAW_PHASES reports at the end of a report window on its own, without RELIFT_NVN_KIND_STATS.
 */
#include "nvn/nvn_vk.h"
#include "t.h"
#include "tc.h"

#include <stdlib.h>

TEST(nvn_draw_phases_report_without_kind_stats)
{
    unsetenv("RELIFT_NVN_KIND_STATS");
    nvn_draw_phase_force(1);
    uint64_t before = nvn_draw_phase_reports();
    nvn_vk_frame_end_reports(60.0, 1.0);
    CHECK_EQ(nvn_draw_phase_reports(), before + 1);
    nvn_draw_phase_force(0);
    nvn_vk_frame_end_reports(60.0, 1.0);
    CHECK_EQ(nvn_draw_phase_reports(), before + 1);
    nvn_draw_phase_force(-1);
}
