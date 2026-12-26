/**
 * @file draw_test.c
 * @brief The Vectrex line renderer on synthetic segments in a 300 by 400
 * frame (one pixel to the console tube's pixel): where lines land, what each
 * style adds, the afterglow, the dwell of a dot and the live setting.
 */
#include "draw.h"
#include "runner.h"

#include <relift/settings.h>

#include <stdlib.h>
#include <string.h>

#define FW 300u
#define FH 400u

static vectrex_draw g_d;
static uint8_t g_rgb[FW * FH * 3];

static vectrex_segment seg(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint8_t z, uint64_t start, uint64_t end)
{
    vectrex_segment s = {x0, y0, x1, y1, z, start, end};
    return s;
}

static uint8_t at(const uint8_t *rgb, uint32_t x, uint32_t y) { return rgb[((size_t)y * FW + x) * 3 + 1]; }

static uint8_t row_peak(const uint8_t *rgb, uint32_t y)
{
    uint8_t m = 0;
    for (uint32_t x = 0; x < FW; x++)
        if (at(rgb, x, y) > m)
            m = at(rgb, x, y);
    return m;
}

static uint8_t peak(const uint8_t *rgb)
{
    uint8_t m = 0;
    for (uint32_t y = 0; y < FH; y++)
        if (row_peak(rgb, y) > m)
            m = row_peak(rgb, y);
    return m;
}

static void begin(void)
{
    rl_settings_reset();
    vectrex_draw_declare_settings();
    CHECK_EQ(vectrex_draw_init(&g_d, FW, FH), 0);
}

static void end(void)
{
    vectrex_draw_free(&g_d);
    rl_settings_reset();
}

TEST(vectrex_draw_style_setting_is_declared_live_with_glow_the_default)
{
    begin();
    CHECK_EQ(vectrex_draw_style(), VECTREX_STYLE_GLOW);
    const rl_setting_def *d = NULL;
    for (size_t i = 0; i < rl_settings_count(); i++)
        if (!strcmp(rl_settings_def_at(i)->key, "video.vectrex_style"))
            d = rl_settings_def_at(i);
    CHECK(d != NULL);
    if (d) {
        CHECK(!strcmp(d->label, "Vector style"));
        CHECK(d->type == RL_SETTING_ENUM);
        CHECK(d->apply == RL_APPLY_LIVE);
        CHECK_EQ(d->nchoices, 3u);
        CHECK_EQ(d->def_int, 1);
        CHECK(!strcmp(d->choice_labels[0], "Sharp") && !strcmp(d->choice_labels[1], "Glow") &&
              !strcmp(d->choice_labels[2], "Phosphor"));
        CHECK(!strcmp(d->page, "Picture"));
    }
    CHECK_EQ(rl_setting_choice("video.vectrex_style", "sharp"), 0);
    CHECK_EQ(rl_setting_choice("video.vectrex_style", "phosphor"), 2);
    CHECK(rl_settings_set("video.vectrex_style", "neon") != RL_SETTING_OK);
    CHECK_EQ(vectrex_draw_style(), VECTREX_STYLE_GLOW);
    end();
}

TEST(vectrex_draw_lines_run_edge_to_edge_by_the_screen_constants)
{
    begin();
    vectrex_segment h = seg(-VECTREX_SCREEN_HALF_W, 0, VECTREX_SCREEN_HALF_W, 0, 127, 0, 100);
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &h, 1, 100, 100, g_rgb);
    CHECK(at(g_rgb, 0, 199) > 100 && at(g_rgb, 0, 200) > 100);
    CHECK(at(g_rgb, FW - 1, 199) > 100 && at(g_rgb, FW - 1, 200) > 100);
    CHECK(at(g_rgb, 150, 199) > 120);
    CHECK_EQ(row_peak(g_rgb, 190), 0);
    CHECK_EQ(row_peak(g_rgb, 210), 0);

    vectrex_segment v = seg(0, -VECTREX_SCREEN_HALF_H, 0, VECTREX_SCREEN_HALF_H, 127, 0, 100);
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &v, 1, 100, 100, g_rgb);
    CHECK(at(g_rgb, 149, 0) > 100 && at(g_rgb, 149, FH - 1) > 100);
    CHECK(at(g_rgb, 149, 200) > 120 && at(g_rgb, 150, 200) > 120);

    vectrex_segment up = seg(-VECTREX_SCREEN_HALF_W / 2, VECTREX_SCREEN_HALF_H / 2, 0, 0, 127, 0, 100);
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &up, 1, 100, 100, g_rgb);
    CHECK(at(g_rgb, 75, 100) > 100);
    CHECK(at(g_rgb, 112, 150) > 100);
    CHECK(at(g_rgb, 224, 300) == 0 && at(g_rgb, 75, 300) == 0);
    end();
}

static void pixel_of(int32_t x, int32_t y, double *px, double *py)
{
    *px = ((double)x / VECTREX_SCREEN_HALF_W + 1.0) * 0.5 * FW;
    *py = (1.0 - (double)y / VECTREX_SCREEN_HALF_H) * 0.5 * FH;
}

static int unlit_samples(const vectrex_segment *s, uint32_t radius)
{
    double ax, ay, bx, by;
    pixel_of(s->x0, s->y0, &ax, &ay);
    pixel_of(s->x1, s->y1, &bx, &by);
    int bad = 0;
    for (int i = 0; i <= 400; i++) {
        double t = i / 400.0;
        int px = (int)(ax + (bx - ax) * t), py = (int)(ay + (by - ay) * t);
        int lit = 0;
        for (int oy = -(int)radius; oy <= (int)radius; oy++)
            for (int ox = -(int)radius; ox <= (int)radius; ox++) {
                int qx = px + ox, qy = py + oy;
                if (qx >= 0 && qy >= 0 && qx < (int)FW && qy < (int)FH && at(g_rgb, (uint32_t)qx, (uint32_t)qy) > 60)
                    lit = 1;
            }
        if (!lit)
            bad++;
    }
    return bad;
}

TEST(vectrex_draw_segments_sharing_an_endpoint_leave_no_unlit_pixel_between)
{
    begin();
    vectrex_segment box[4] = {
        seg(-90000, -120000, 90000, -120000, 127, 0, 100),
        seg(90000, -120000, 90000, 120000, 127, 100, 200),
        seg(90000, 120000, -90000, 120000, 127, 200, 300),
        seg(-90000, 120000, -90000, -120000, 127, 300, 400),
    };
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, box, 4, 400, 400, g_rgb);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(unlit_samples(&box[i], 0), 0);
    for (int i = 0; i < 4; i++) {
        double cx, cy;
        pixel_of(box[i].x1, box[i].y1, &cx, &cy);
        CHECK(at(g_rgb, (uint32_t)cx, (uint32_t)cy) > 60);
    }

    vectrex_segment tri[3] = {
        seg(0, 60000, 60000, -90000, 127, 0, 100),
        seg(60000, -90000, -60000, -90000, 127, 100, 200),
        seg(-60000, -90000, 0, 60000, 127, 200, 300),
    };
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, tri, 3, 300, 300, g_rgb);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(unlit_samples(&tri[i], 0), 0);
    end();
}

TEST(vectrex_draw_brightness_is_the_beams_z_level)
{
    begin();
    vectrex_segment bright = seg(-100000, 0, 100000, 0, 127, 0, 100);
    vectrex_segment dim = seg(-100000, 0, 100000, 0, 40, 0, 100);
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &bright, 1, 100, 100, g_rgb);
    unsigned full = peak(g_rgb);
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &dim, 1, 100, 100, g_rgb);
    unsigned low = peak(g_rgb);
    CHECK(full >= 120);
    CHECK(low > full * 40 / 127 - 6 && low < full * 40 / 127 + 6);
    end();
}

TEST(vectrex_draw_sharp_has_no_halo_and_glow_has)
{
    begin();
    vectrex_segment line = seg(-100000, 0, 100000, 0, 127, 0, 100);
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &line, 1, 100, 100, g_rgb);
    for (uint32_t y = 0; y < FH; y++) {
        double dist = (double)y + 0.5 - 200.0;
        if (dist < 0)
            dist = -dist;
        if (dist >= 2.0)
            CHECK_EQ(row_peak(g_rgb, y), 0);
    }
    CHECK(row_peak(g_rgb, 199) > 0);

    vectrex_draw_render(&g_d, VECTREX_STYLE_GLOW, &line, 1, 100, 100, g_rgb);
    CHECK(row_peak(g_rgb, 194) > 0);
    CHECK(row_peak(g_rgb, 206) > 0);
    CHECK(row_peak(g_rgb, 199) > row_peak(g_rgb, 194));
    CHECK(row_peak(g_rgb, 194) > row_peak(g_rgb, 190));
    CHECK_EQ(row_peak(g_rgb, 120), 0);
    CHECK(at(g_rgb, 150, 194) > 0 && at(g_rgb, 150, 194) < at(g_rgb, 150, 199));
    end();
}

TEST(vectrex_draw_phosphor_old_lines_are_dimmer_and_the_glow_outlasts_the_beam)
{
    begin();
    vectrex_segment two[2] = {seg(-100000, 100000, 100000, 100000, 127, 0, 100),
                              seg(-100000, -100000, 100000, -100000, 127, 3900, 4000)};
    vectrex_draw_render(&g_d, VECTREX_STYLE_PHOSPHOR, two, 2, 4000, 4000, g_rgb);
    uint32_t old_row = 200 - (uint32_t)(100000.0 * 200.0 / VECTREX_SCREEN_HALF_H + 0.5);
    uint32_t new_row = 199 + (uint32_t)(100000.0 * 200.0 / VECTREX_SCREEN_HALF_H + 0.5);
    unsigned old_v = row_peak(g_rgb, old_row), new_v = row_peak(g_rgb, new_row);
    CHECK(old_v > 0);
    CHECK(new_v > old_v + 40);

    vectrex_draw_render(&g_d, VECTREX_STYLE_PHOSPHOR, two, 0, 8000, 4000, g_rgb);
    unsigned left = row_peak(g_rgb, new_row);
    CHECK(left > 0 && left < new_v / 2);

    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, two, 0, 8000, 4000, g_rgb);
    CHECK_EQ(peak(g_rgb), 0);
    vectrex_draw_render(&g_d, VECTREX_STYLE_PHOSPHOR, two, 0, 12000, 4000, g_rgb);
    CHECK_EQ(peak(g_rgb), 0);

    vectrex_segment lone = seg(-100000, 0, 100000, 0, 127, 10, 90);
    vectrex_draw_render(&g_d, VECTREX_STYLE_PHOSPHOR, &lone, 1, 0, 0, g_rgb);
    CHECK(row_peak(g_rgb, 199) > 150);
    end();
}

TEST(vectrex_draw_dots_shine_by_how_long_the_beam_dwelt)
{
    begin();
    unsigned seen[5];
    uint64_t dwell_clocks[5] = {4, 8, 20, 40, 80};
    for (int i = 0; i < 5; i++) {
        vectrex_segment dot = seg(0, 0, 0, 0, 40, 100, 100 + dwell_clocks[i] * VECTREX_TICKS_PER_CLOCK);
        vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &dot, 1, 1000, 1000, g_rgb);
        seen[i] = peak(g_rgb);
    }
    CHECK(seen[0] > 0);
    CHECK(seen[0] < seen[1] && seen[1] < seen[2] && seen[2] < seen[3]);
    CHECK_EQ(seen[3], seen[4]);
    CHECK(seen[3] > seen[1] * 2);
    end();
}

TEST(vectrex_draw_changing_the_setting_changes_the_next_frame)
{
    begin();
    vectrex_segment line = seg(-100000, -50000, 100000, 80000, 127, 0, 500);
    static uint8_t shot[3][FW * FH * 3];
    const char *names[3] = {"sharp", "glow", "phosphor"};
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(rl_settings_set("video.vectrex_style", names[i]), RL_SETTING_OK);
        CHECK_EQ(vectrex_draw_style(), (vectrex_style)i);
        vectrex_draw_reset(&g_d);
        vectrex_draw_frame(&g_d, &line, 1, 2000, 2000, shot[i]);
    }
    CHECK(memcmp(shot[0], shot[1], sizeof shot[0]) != 0);
    CHECK(memcmp(shot[1], shot[2], sizeof shot[0]) != 0);
    vectrex_draw_render(&g_d, VECTREX_STYLE_GLOW, &line, 1, 2000, 2000, g_rgb);
    CHECK(memcmp(g_rgb, shot[1], sizeof g_rgb) == 0);
    vectrex_draw_render(&g_d, VECTREX_STYLE_SHARP, &line, 1, 2000, 2000, g_rgb);
    CHECK(memcmp(g_rgb, shot[0], sizeof g_rgb) == 0);
    end();
}

TEST(vectrex_draw_init_refuses_a_frame_too_small)
{
    vectrex_draw d;
    CHECK_EQ(vectrex_draw_init(&d, 8, 400), -1);
    CHECK_EQ(vectrex_draw_init(&d, 300, 0), -1);
}
