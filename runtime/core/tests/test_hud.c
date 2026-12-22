/**
 * @file test_hud.c
 * @brief The HUD planner (relift/hud.h) on a made-up HUD: corners move to the screen's edges, spanning panes widen,
 * the middle stays, menus are left alone and fit a narrower screen.
 */
#include "runner.h"

#include <relift/frame.h>
#include <relift/hud.h>

#include <math.h>
#include <pthread.h>
#include <time.h>

enum {
    HUD_ROOT = 0x1000,
    HEARTS = 0x1100,
    HEART_ICON = 0x1110,
    MAP = 0x1200,
    TEXT = 0x1300,
    BAR = 0x1400,
    PINNED = 0x1500,
    MENU_ROOT = 0x2000,
    MENU_ITEM = 0x2100,
    MENU_SPAN = 0x2200,
    MENU_GROW = 0x2300,
    STRIP = 0x2400,
    PAGE0 = 0x2410,
    SPLIT_BG = 0x2420,
    LIST = 0x2500,
    HUD_LAYOUT = 0x9000,
    MENU_LAYOUT = 0x9100,
};

static int g_alive = 1;

static rl_hud_class classify(uint64_t pane, uint64_t group)
{
    rl_hud_class c = { RL_HUD_PLAIN, RL_HUD_AUTO, 0, 0 };
    if (group == HUD_LAYOUT)
        c.flags = RL_HUD_IS_HUD;
    if (pane == PINNED)
        c.rule = RL_HUD_LEFT;
    if (pane == HEARTS)
        c.place = 1;
    if (pane == MAP)
        c.place = 2;
    if (pane == MENU_GROW)
        c.rule = RL_HUD_GROW;
    if (pane == STRIP)
        c.rule = RL_HUD_STRIP;
    if (pane == SPLIT_BG)
        c.rule = RL_HUD_SPLIT;
    if (pane == LIST)
        c.rule = RL_HUD_KEEP_WIDE;
    return c;
}

static int alive(uint64_t pane, uint64_t group)
{
    (void)pane;
    (void)group;
    return g_alive;
}

static const rl_hud_game g_game = { classify, alive, NULL };

static rl_hud_shape shape(float ratio)
{
    rl_hud_shape s = { ratio, 16.0f / 9.0f, 1920.0f, 1080.0f, 1, 12.0f / 5.0f, 48.0f / 9.0f, 1.5f, 0, 0, 0.0f };
    return s;
}

/** @brief Places a pane under parent (0: a root) and returns what the planner said. */
static rl_hud_move place(uint64_t key, uint64_t parent, uint64_t group, float x, float y, float w, float h, int drawn)
{
    rl_hud_pane p = { key, group, x, y, w, h, 1, 1, (uint8_t)drawn, 0, 0, 0, 0.0f };
    rl_hud_move m;
    rl_hud_parent(parent);
    rl_hud_placed(&p, &m);
    return m;
}

/** @brief One frame of the made-up HUD and menu, each child stored with its parent's move, as the game makes it. */
static void frame(rl_hud_move out[16])
{
    out[0] = place(HUD_ROOT, 0, HUD_LAYOUT, 0, 0, 3840, 2160, 0);
    out[1] = place(HEARTS, HUD_ROOT, HUD_LAYOUT, -1600, 900, 0, 0, 0);
    out[2] = place(HEART_ICON, HEARTS, HUD_LAYOUT, (-1600 + out[1].dx) * out[1].place_scale + out[1].place_x,
                   900 * out[1].place_scale + out[1].place_y, 400 * out[1].place_scale, 120 * out[1].place_scale, 1);
    out[3] = place(MAP, HUD_ROOT, HUD_LAYOUT, 1650, -800, 400, 400, 1);
    out[4] = place(TEXT, HUD_ROOT, HUD_LAYOUT, 0, -900, 600, 100, 1);
    out[5] = place(BAR, HUD_ROOT, HUD_LAYOUT, 0, 1000, 3840, 40, 1);
    out[6] = place(PINNED, HUD_ROOT, HUD_LAYOUT, -200, 0, 100, 100, 1);
    out[7] = place(MENU_ROOT, 0, MENU_LAYOUT, 0, 0, 3840, 2160, 0);
    out[8] = place(MENU_ITEM, MENU_ROOT, MENU_LAYOUT, -1700, 0, 200, 200, 1);
}

static void start(void)
{
    rl_hud_reset();
    rl_frame_reset();
    g_alive = 1;
    rl_hud_setup(&g_game);
}

/** @brief Notes every pane, plans on a new frame, and places them again with the plan. */
static void planned(float ratio, rl_hud_move out[16])
{
    rl_hud_shape s = shape(ratio);
    rl_hud_set_shape(&s);
    frame(out);
    rl_frame_presented();
    rl_hud_tick();
    frame(out);
}

static int near(float a, float b) { return fabsf(a - b) < 0.5f; }

static pthread_mutex_t pane_gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pane_changed = PTHREAD_COND_INITIALIZER;
static bool in_callback, contender_ready, contender_done, contender_overlapped;

static void hold_callback(void)
{
    pthread_mutex_lock(&pane_gate);
    in_callback = true;
    pthread_cond_broadcast(&pane_changed);
    while (!contender_ready)
        pthread_cond_wait(&pane_changed, &pane_gate);
    struct timespec deadline;
    timespec_get(&deadline, TIME_UTC);
    deadline.tv_nsec += 200000000;
    if (deadline.tv_nsec >= 1000000000) {
        deadline.tv_nsec -= 1000000000;
        ++deadline.tv_sec;
    }
    while (!contender_done && pthread_cond_timedwait(&pane_changed, &pane_gate, &deadline) == 0)
        ;
    contender_overlapped = contender_done;
    pthread_mutex_unlock(&pane_gate);
}

static rl_hud_class held_classify(uint64_t key, uint64_t group)
{
    hold_callback();
    return classify(key, group);
}

static int held_alive(uint64_t key, uint64_t group)
{
    hold_callback();
    return alive(key, group);
}

static void *contend(void *tick)
{
    pthread_mutex_lock(&pane_gate);
    while (!in_callback)
        pthread_cond_wait(&pane_changed, &pane_gate);
    contender_ready = true;
    pthread_cond_broadcast(&pane_changed);
    pthread_mutex_unlock(&pane_gate);
    if (tick) {
        rl_hud_tick();
    } else {
        rl_hud_shape s = shape(4.0f / 3.0f);
        rl_hud_set_shape(&s);
    }
    pthread_mutex_lock(&pane_gate);
    contender_done = true;
    pthread_cond_broadcast(&pane_changed);
    pthread_mutex_unlock(&pane_gate);
    return NULL;
}

static void reset_contention(void)
{
    in_callback = contender_ready = contender_done = contender_overlapped = false;
    start();
}

TEST(hud_shape_change_waits_for_pane_placement)
{
    reset_contention();
    const rl_hud_game game = { held_classify, alive, NULL };
    rl_hud_setup(&game);
    rl_hud_shape s = shape(2.4f);
    CHECK(rl_hud_set_shape(&s));
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, contend, NULL), 0);
    place(HUD_ROOT, 0, HUD_LAYOUT, 0, 0, 3840, 2160, 0);
    CHECK_EQ(pthread_join(worker, NULL), 0);
    CHECK(contender_done && !contender_overlapped);
    rl_hud_reset();
}

TEST(hud_second_tick_waits_for_the_frame_plan)
{
    reset_contention();
    const rl_hud_game game = { classify, held_alive, NULL };
    rl_hud_setup(&game);
    rl_hud_shape s = shape(2.4f);
    CHECK(rl_hud_set_shape(&s));
    place(HUD_ROOT, 0, HUD_LAYOUT, 0, 0, 3840, 2160, 0);
    rl_frame_presented();
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, contend, &s), 0);
    rl_hud_tick();
    CHECK_EQ(pthread_join(worker, NULL), 0);
    CHECK(contender_done && !contender_overlapped);
    rl_hud_reset();
}

TEST(hud_at_the_design_shape_moves_nothing)
{
    start();
    rl_hud_shape s = shape(16.0f / 9.0f);
    CHECK_EQ(rl_hud_set_shape(&s), 0);
    float qx, qy;
    rl_hud_scale(&qx, &qy);
    CHECK(qx == 1.0f && qy == 1.0f);
    rl_hud_move m[16];
    planned(16.0f / 9.0f, m);
    for (int i = 0; i < 9; i++)
        CHECK(m[i].dx == 0.0f && m[i].dy == 0.0f && m[i].fit == 1.0f && m[i].wide == 1.0f);
}

TEST(hud_at_21_9_moves_corners_to_the_edges_and_widens_spans)
{
    start();
    const float r = 43.0f / 18.0f, ex = 1920.0f * (r / (16.0f / 9.0f) - 1.0f);
    rl_hud_move m[16];
    planned(r, m);
    float qx, qy;
    rl_hud_scale(&qx, &qy);
    CHECK(fabsf(qx - (16.0f / 9.0f) / r) < 1e-5f && qy == 1.0f);
    CHECK(near(m[1].dx, -ex));
    CHECK(m[2].dx == 0.0f);
    CHECK(near(m[3].dx, ex));
    CHECK(m[4].dx == 0.0f);
    CHECK(m[5].dx == 0.0f);
    float w = 3840.0f, h = 40.0f;
    rl_hud_size(BAR, &w, &h);
    CHECK(near(w, 3840.0f + 2.0f * ex) && h == 40.0f);
    CHECK(near(m[6].dx, -ex));
    for (int i = 7; i < 9; i++)
        CHECK(m[i].dx == 0.0f && m[i].fit == 1.0f);
    CHECK(rl_hud_force() > 0);
}

TEST(hud_at_32_9_stops_at_the_reach_unless_told_the_edges)
{
    start();
    const float r = 32.0f / 9.0f;
    rl_hud_move m[16];
    planned(r, m);
    CHECK(near(m[1].dx, -1920.0f * ((12.0f / 5.0f) / (16.0f / 9.0f) - 1.0f)));
    rl_hud_shape s = shape(r);
    s.reach = 0.0f;
    rl_hud_set_shape(&s);
    frame(m);
    rl_frame_presented();
    rl_hud_tick();
    frame(m);
    CHECK(near(m[1].dx, -1920.0f));
    CHECK(near(m[3].dx, 1920.0f));
}

TEST(hud_in_the_middle_scales_only)
{
    start();
    rl_hud_shape s = shape(32.0f / 9.0f);
    s.edges = 0;
    CHECK_EQ(rl_hud_set_shape(&s), 0);
    float qx, qy;
    rl_hud_scale(&qx, &qy);
    CHECK(near(qx * 1000.0f, 500.0f));
    rl_hud_move m[16];
    frame(m);
    CHECK(m[1].dx == 0.0f && m[3].dx == 0.0f);
}

TEST(hud_at_4_3_draws_smaller_and_fits_menus)
{
    start();
    const float r = 4.0f / 3.0f, g = 16.0f / 9.0f, k = r / 1.5f;
    rl_hud_move m[16];
    planned(r, m);
    float qx, qy;
    rl_hud_scale(&qx, &qy);
    CHECK(fabsf(qy - k) < 1e-5f && fabsf(qx - k * g / r) < 1e-5f);
    CHECK(near(m[1].dx, 1920.0f * (1.0f - r / (k * g))));
    CHECK(near(m[1].dy, 1080.0f * (1.0f / k - 1.0f)));
    CHECK(near(m[3].dy, -1080.0f * (1.0f / k - 1.0f)));
    CHECK(fabsf(m[7].fit - r / (g * k)) < 1e-5f);
    CHECK(m[0].fit == 1.0f);
}

TEST(hud_panes_let_go_go_back_to_the_game)
{
    start();
    rl_hud_move m[16];
    planned(43.0f / 18.0f, m);
    CHECK(m[3].dx != 0.0f);
    g_alive = 0;
    rl_frame_presented();
    rl_hud_tick();
    float w = 3840.0f, h = 40.0f;
    rl_hud_size(BAR, &w, &h);
    CHECK(w == 3840.0f);
}

/** @brief Where x lands once the game applies the group move m to its head. */
static float placed_at(float x, float scale, float add) { return x * scale + add; }

TEST(hud_a_placed_group_moves_by_a_share_of_the_picture_at_the_design_shape)
{
    start();
    rl_hud_set_place(1, 0.1f, 0.0f, 1.0f);
    rl_hud_move m[16];
    planned(16.0f / 9.0f, m);
    CHECK(near(m[1].place_x, 0.1f * 2.0f * 1920.0f) && m[1].place_y == 0.0f && m[1].place_scale == 1.0f);
    CHECK(m[2].place_x == 0.0f && m[2].dx == 0.0f);
    CHECK(m[3].place_x == 0.0f && m[3].place_scale == 1.0f);
    rl_frame_presented();
    rl_hud_tick();
    frame(m);
    CHECK(near(m[1].place_x, 384.0f));
    rl_hud_set_place(1, 0.0f, 0.0f, 1.0f);
    rl_frame_presented();
    rl_hud_tick();
    frame(m);
    CHECK(m[1].place_x == 0.0f && m[1].place_scale == 1.0f);
}

TEST(hud_a_placed_group_is_sized_about_its_middle_and_kept_on_the_picture)
{
    start();
    const float r = 43.0f / 18.0f, ex = 1920.0f * (r / (16.0f / 9.0f) - 1.0f), half = 1920.0f * r / (16.0f / 9.0f);
    rl_hud_set_place(2, 0.15f, 0.0f, 1.25f);
    rl_hud_move m[16];
    planned(r, m);
    CHECK(near(m[3].dx, ex));
    CHECK(m[3].place_scale == 1.25f);
    CHECK(near(placed_at(1650.0f + ex, m[3].place_scale, m[3].place_x), half * 0.99f - 200.0f * 1.25f));
    CHECK(near(placed_at(-800.0f, m[3].place_scale, m[3].place_y), -800.0f));
    CHECK(m[1].place_scale == 1.0f && m[1].place_x == 0.0f);
}

TEST(hud_a_placed_group_can_span_a_given_rectangle)
{
    start();
    const float r = 43.0f / 18.0f, ex = 1920.0f * (r / (16.0f / 9.0f) - 1.0f), half = 1920.0f * r / (16.0f / 9.0f);
    rl_hud_set_place(2, -0.15f, 0.0f, 1.0f);
    rl_hud_set_place_box(2, 1200.0f, 1860.0f, -1040.0f, -360.0f);
    rl_hud_move m[16];
    planned(r, m);
    const float mid = 1530.0f + ex;
    CHECK(near(placed_at(mid, m[3].place_scale, m[3].place_x), mid - 0.3f * half));
    CHECK(near(placed_at(-700.0f, m[3].place_scale, m[3].place_y), -700.0f));
}

/** @brief One frame of a made-up menu: a side pane, a spanning bar, a panel, a strip of two pages, a list. */
static void menu_frame(rl_hud_move m[8], float list_w)
{
    m[0] = place(MENU_ROOT, 0, MENU_LAYOUT, 0, 0, 3840, 2160, 0);
    m[1] = place(MENU_ITEM, MENU_ROOT, MENU_LAYOUT, -1700, 0, 200, 200, 1);
    m[2] = place(MENU_SPAN, MENU_ROOT, MENU_LAYOUT, 0, 500, 3840, 100, 1);
    m[3] = place(MENU_GROW, MENU_ROOT, MENU_LAYOUT, 900, 0, 1000, 1000, 1);
    m[4] = place(STRIP, MENU_ROOT, MENU_LAYOUT, -4280, 0, 0, 0, 0);
    m[5] = place(PAGE0, STRIP, MENU_LAYOUT, -4280 + m[4].dx, 0, 100, 100, 1);
    m[6] = place(SPLIT_BG, STRIP, MENU_LAYOUT, m[4].dx, 0, 3840, 2160, 1);
    rl_hud_pane p = { LIST, MENU_LAYOUT, 0, -500, list_w, 100, 1, 1, 1, 0, 0, 1, list_w };
    rl_hud_parent(MENU_ROOT);
    rl_hud_placed(&p, &m[7]);
}

TEST(hud_extended_menus_move_out_by_the_whole_extra_width)
{
    start();
    rl_hud_shape s = shape(32.0f / 9.0f);
    s.menus = 1;
    s.page_stride = 4280.0f;
    CHECK_EQ(rl_hud_set_shape(&s), 1);
    CHECK(near(rl_hud_built(LIST, MENU_LAYOUT, 600.0f), 1200.0f));
    CHECK(rl_hud_built(MENU_ITEM, MENU_LAYOUT, 200.0f) == 0.0f);
    rl_hud_move m[8];
    menu_frame(m, 1200);
    CHECK(m[7].set_width == 0.0f);
    menu_frame(m, 600);
    rl_frame_presented();
    rl_hud_tick();
    menu_frame(m, 600);
    CHECK(near(m[1].dx, -1920.0f));
    CHECK(near(m[2].wide, 2.0f) && m[2].dx == 0.0f);
    CHECK(near(m[3].wide, (1000.0f + 3840.0f) / 1000.0f) && m[3].dx == 0.0f);
    CHECK(near(m[4].dx, -3840.0f));
    CHECK(near(m[5].dx, 0.0f));
    CHECK(near(m[6].dx, 3840.0f));
    CHECK(near(rl_hud_split(SPLIT_BG), 1920.0f));
    CHECK(rl_hud_split(PAGE0) == 0.0f);
    CHECK(near(m[7].set_width, 1200.0f) && m[7].wide == 1.0f);
    menu_frame(m, 1200);
    CHECK(m[7].set_width == 0.0f);
    s.menus = 0;
    rl_hud_set_shape(&s);
    menu_frame(m, 1200);
    rl_frame_presented();
    rl_hud_tick();
    menu_frame(m, 1200);
    CHECK(m[1].dx == 0.0f && m[2].wide == 1.0f && m[4].dx == 0.0f && m[6].dx == 0.0f);
    CHECK(rl_hud_split(SPLIT_BG) == 0.0f);
}