#include "display.h"
#include "runner.h"

#include <relift/menu.h>
#include <relift/settings.h>

#include <string.h>

TEST(ctr_stereo_bottom_pen_reaches_the_same_pixel_in_both_eyes)
{
    for (uint32_t half = 0; half < 2; half++) {
        ctr_stereo_layout layout;
        ctr_stereo_plan(&layout, half != 0, CTR_BOTTOM_BELOW);
        for (uint32_t eye = 0; eye < 2; eye++) {
            uint32_t x = 736u / (half + 1u) + eye * (layout.width / 2u);
            rl_screens_pen pen = ctr_stereo_point(&layout, x, 675);
            CHECK(pen.active && pen.down);
            CHECK_EQ(pen.x, 60);
            CHECK_EQ(pen.y, 60);
            CHECK(!ctr_stereo_point(&layout, x, 200).down);
        }
        ctr_stereo_plan(&layout, half != 0, CTR_BOTTOM_BESIDE);
        for (uint32_t eye = 0; eye < 2; eye++) {
            uint32_t x = 1210u / (half + 1u) + eye * (layout.width / 2u);
            rl_screens_pen pen = ctr_stereo_point(&layout, x, 390);
            CHECK(pen.active && pen.down);
            CHECK_EQ(pen.x, 60);
            CHECK_EQ(pen.y, 60);
            CHECK(!ctr_stereo_point(&layout, x, 100).down);
        }
        ctr_stereo_plan(&layout, half != 0, CTR_BOTTOM_HIDDEN);
        for (uint32_t eye = 0; eye < 2; eye++) {
            uint32_t x = layout.width / 4u + eye * (layout.width / 2u);
            CHECK(!ctr_stereo_point(&layout, x, 800).down);
        }
    }
}

static int row_index(const char *wanted)
{
    char title[128], rows[128][128];
    uint32_t n = rl_menu_test_rows(title, sizeof title, rows, sizeof rows / sizeof rows[0]);
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(rows[i], wanted))
            return (int)i;
    return -1;
}

static void paint_menu(void)
{
    uint32_t w, h;
    int32_t dirty[4];
    CHECK(rl_menu_pixels(&w, &h, dirty) != NULL);
}

TEST(ctr_stereo_graphics_rows_lock_and_reopen_in_the_3ds_menu)
{
    rl_settings_declare_runtime();
    CHECK_EQ(ctr_declare_stereo_settings(), 3);
    rl_report_info("guest", "gba");
    rl_menu_view(1280, 800, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    CHECK_EQ(row_index("3D picture"), -1);
    rl_menu_reset();
    rl_report_info("guest", "3ds");
    rl_menu_view(1280, 800, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Graphics"));
    paint_menu();
    int group = row_index("3D"), mode = row_index("3D picture"), depth = row_index("3D depth");
    int bottom = row_index("Bottom screen in 3D");
    CHECK(group >= 0);
    CHECK_EQ(mode, group + 1);
    CHECK_EQ(depth, mode + 1);
    CHECK_EQ(bottom, depth + 1);
    CHECK_EQ(rl_menu_test_focus(), mode);
    rl_menu_nav(RL_MENU_DOWN);
    CHECK(rl_menu_test_focus() > bottom);
    CHECK_EQ(rl_settings_set("video.ctr_stereo", "full"), RL_SETTING_OK);
    paint_menu();
    for (int i = 0; i < 8 && rl_menu_test_focus() != depth; i++)
        rl_menu_nav(rl_menu_test_focus() < depth ? RL_MENU_DOWN : RL_MENU_UP);
    CHECK_EQ(rl_menu_test_focus(), depth);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_LEFT);
    CHECK(rl_setting_int("video.ctr_depth") < 100);
    rl_menu_nav(RL_MENU_ACCEPT);
    rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), bottom);
    rl_menu_nav(RL_MENU_ACCEPT);
    paint_menu();
    CHECK(row_index("Below the top screen") >= 0);
    CHECK(row_index("Beside the top screen") >= 0);
    CHECK(row_index("Hidden") >= 0);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_DOWN);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK_EQ(rl_setting_enum("video.ctr_bottom"), CTR_BOTTOM_HIDDEN);
    CHECK_EQ(rl_settings_set("video.ctr_bottom", "below"), RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("video.ctr_bottom"), CTR_BOTTOM_BELOW);
}
