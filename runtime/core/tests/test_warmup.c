/**
 * @file test_warmup.c
 * @brief The compile screen: the rate and time left from measured counts, the words, the state machine from
 * compiling to done, the blocking wait and its answers, the corner card's life, and the pixels the screen draws.
 */
#include "runner.h"

#include <relift/ports.h>
#include <relift/warmup.h>

#include "warmup_int.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define SEC 1000000000ull

static uint64_t g_now;
static int g_quits, g_bases, g_wakes;
static bool g_base_on;

static uint64_t fake_clock(void) { return g_now; }
static void host_quit(void) { g_quits++; }
static void host_wake(void) { g_wakes++; }
static void host_base(bool on)
{
    g_bases++;
    g_base_on = on;
}

/** @brief A fresh screen on a fake clock at 100 s, with a host that counts what it is asked. */
static void fresh(void)
{
    rl_warmup_reset();
    rl_wu_test_clock(fake_clock);
    g_now = 100 * SEC;
    g_quits = g_bases = g_wakes = 0;
    g_base_on = false;
    rl_warmup_host h = { .base = host_base, .quit = host_quit, .wake = host_wake };
    rl_warmup_set_host(&h);
    rl_warmup_view(1920, 1080);
}

static const uint8_t *draw(int32_t dirty[4])
{
    uint32_t w, h;
    return rl_warmup_pixels(g_now, &w, &h, dirty);
}

static uint32_t alpha_at(const uint8_t *px, uint32_t x, uint32_t y) { return px[((size_t)y * 1920 + x) * 4 + 3]; }

TEST(the_time_left_is_the_average_rate_so_far_rounded_up)
{
    uint32_t s = 0;
    CHECK(rl_wu_eta(100, 1000, 10 * SEC, &s));
    CHECK_EQ(s, 90);
    CHECK(rl_wu_eta(333, 1000, 10 * SEC, &s));
    CHECK_EQ(s, 21);
    CHECK(rl_wu_eta(1240, 2077, 134 * SEC, &s));
    CHECK_EQ(s, 91);
}

TEST(no_time_is_given_before_five_seconds_or_twenty_shaders)
{
    uint32_t s = 7;
    CHECK(!rl_wu_eta(100, 1000, 4 * SEC + 999999999, &s));
    CHECK(rl_wu_eta(100, 1000, 5 * SEC, &s));
    CHECK(!rl_wu_eta(19, 1000, 60 * SEC, &s));
    CHECK(rl_wu_eta(20, 1000, 60 * SEC, &s));
    CHECK(!rl_wu_eta(0, 1000, 60 * SEC, &s));
    CHECK_EQ(s, 2940);
}

TEST(a_small_queue_trusts_half_of_it_and_a_finished_one_has_no_time_left)
{
    uint32_t s = 0;
    CHECK(!rl_wu_eta(4, 10, 30 * SEC, &s));
    CHECK(rl_wu_eta(5, 10, 30 * SEC, &s));
    CHECK_EQ(s, 30);
    CHECK(!rl_wu_eta(10, 10, 30 * SEC, &s));
    CHECK(!rl_wu_eta(0, 1, 30 * SEC, &s));
    CHECK(rl_wu_eta(1, 2, 30 * SEC, &s));
    CHECK(!rl_wu_eta(1, 0, 30 * SEC, &s));
}

TEST(the_time_left_reads_in_seconds_under_a_minute_and_whole_minutes_above)
{
    char b[64];
    rl_wu_eta_text(1, b, sizeof b);
    CHECK(strcmp(b, "About 1 second left") == 0);
    rl_wu_eta_text(40, b, sizeof b);
    CHECK(strcmp(b, "About 40 seconds left") == 0);
    rl_wu_eta_text(59, b, sizeof b);
    CHECK(strcmp(b, "About 59 seconds left") == 0);
    rl_wu_eta_text(60, b, sizeof b);
    CHECK(strcmp(b, "About 1 minute left") == 0);
    rl_wu_eta_text(89, b, sizeof b);
    CHECK(strcmp(b, "About 1 minute left") == 0);
    rl_wu_eta_text(91, b, sizeof b);
    CHECK(strcmp(b, "About 2 minutes left") == 0);
    rl_wu_eta_text(7000, b, sizeof b);
    CHECK(strcmp(b, "About 117 minutes left") == 0);
    rl_wu_eta_text(7200, b, sizeof b);
    CHECK(strcmp(b, "About 2 hours left") == 0);
}

TEST(counts_times_and_percents_are_written_plainly)
{
    char b[64];
    rl_wu_count_text(0, b, sizeof b);
    CHECK(strcmp(b, "0") == 0);
    rl_wu_count_text(999, b, sizeof b);
    CHECK(strcmp(b, "999") == 0);
    rl_wu_count_text(2077, b, sizeof b);
    CHECK(strcmp(b, "2,077") == 0);
    rl_wu_count_text(12255, b, sizeof b);
    CHECK(strcmp(b, "12,255") == 0);
    rl_wu_count_text(1234567, b, sizeof b);
    CHECK(strcmp(b, "1,234,567") == 0);
    rl_wu_time_text(0, b, sizeof b);
    CHECK(strcmp(b, "0:00") == 0);
    rl_wu_time_text(134, b, sizeof b);
    CHECK(strcmp(b, "2:14") == 0);
    rl_wu_time_text(3725, b, sizeof b);
    CHECK(strcmp(b, "1:02:05") == 0);
    CHECK_EQ(rl_wu_percent(1240, 2077), 59);
    CHECK_EQ(rl_wu_percent(2077, 2077), 100);
    CHECK_EQ(rl_wu_percent(1, 0), 0);
    CHECK_EQ(rl_wu_percent(1, 1000), 0);
}

TEST(nothing_shows_until_a_compile_begins)
{
    fresh();
    int32_t d[4];
    CHECK(!rl_warmup_active());
    CHECK(draw(d) == NULL);
    rl_warmup_begin(0, RL_WARMUP_BLOCKING);
    CHECK(!rl_warmup_active());
    CHECK(draw(d) == NULL);
    rl_warmup_reset();
}

TEST(the_blocking_screen_covers_the_window_and_asks_the_host_for_a_base)
{
    fresh();
    rl_warmup_begin(2077, RL_WARMUP_BLOCKING);
    CHECK(rl_warmup_blocking());
    CHECK(g_base_on);
    int32_t d[4];
    const uint8_t *px = draw(d);
    CHECK(px != NULL);
    CHECK_EQ(alpha_at(px, 0, 0), 255);
    CHECK_EQ(alpha_at(px, 1919, 1079), 255);
    CHECK_EQ(d[0], 0);
    CHECK_EQ(d[2], 1920);
    CHECK_EQ(d[3], 1080);
    rl_warmup_game_started();
    CHECK(!g_base_on);
    rl_warmup_reset();
}

static void *redraw_corner(void *arg)
{
    int32_t dirty[4];
    const uint8_t *px = draw(dirty);
    *(bool *)arg = px && !alpha_at(px, 10, 1070);
    return NULL;
}

TEST(warmup_reader_keeps_pixels_during_another_threads_redraw)
{
    fresh();
    rl_warmup_begin(2077, RL_WARMUP_BACKGROUND);
    int32_t dirty[4];
    const uint8_t *first = draw(dirty);
    CHECK(first && alpha_at(first, 10, 1070) == 255);
    rl_warmup_game_started();
    bool changed = false;
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, redraw_corner, &changed), 0);
    CHECK_EQ(pthread_join(worker, NULL), 0);
    CHECK(changed);
    CHECK_EQ(alpha_at(first, 10, 1070), 255);
    CHECK(draw(dirty));
    CHECK_EQ(dirty[2], 1920);
    CHECK_EQ(dirty[3], 1080);
    rl_warmup_reset();
}

TEST(the_corner_card_draws_only_itself_and_leaves_the_game_visible)
{
    fresh();
    rl_warmup_begin(2077, RL_WARMUP_BACKGROUND);
    CHECK(g_base_on);
    CHECK(!rl_warmup_blocking());
    int32_t d[4];
    const uint8_t *px = draw(d);
    CHECK(px != NULL);
    CHECK_EQ(alpha_at(px, 10, 1070), 255);
    /* Held first submit: the card takes no key or tap, the game has not started to take them either. */
    CHECK(!rl_warmup_key(RL_WARMUP_KEY_ESCAPE));
    CHECK_EQ(g_quits, 0);
    rl_warmup_game_started();
    CHECK(!g_base_on);
    px = draw(d);
    CHECK(px != NULL);
    CHECK_EQ(alpha_at(px, 10, 1070), 0);
    CHECK_EQ(alpha_at(px, 960, 540), 0);
    int32_t e[4];
    rl_warmup_extent(e);
    CHECK(e[2] - e[0] > 0 && e[2] - e[0] < 1920 / 2);
    CHECK(e[3] - e[1] > 0 && e[3] - e[1] < 1080 / 2);
    CHECK(e[0] > 1920 / 2);
    rl_warmup_reset();
}

TEST(repeated_game_started_notices_do_not_wake_an_unchanged_corner_card)
{
    fresh();
    rl_warmup_begin(20, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    int32_t dirty[4];
    CHECK(draw(dirty));
    int wakes = g_wakes;
    rl_warmup_game_started();
    CHECK_EQ(g_wakes, wakes);
    CHECK_EQ(g_bases, 2);
    rl_warmup_reset();
}

TEST(repeated_game_started_reuses_the_finished_corner_card_pixels)
{
    fresh();
    rl_warmup_game_started();
    rl_warmup_queue(1);
    g_now += 2 * SEC;
    int32_t dirty[4];
    CHECK(draw(dirty) != NULL);
    rl_warmup_end();
    g_now += SEC;
    CHECK(draw(dirty) != NULL);
    CHECK(dirty[2] > 0 && dirty[3] > 0);
    int wakes = g_wakes;
    for (unsigned i = 0; i < 30; i++) {
        g_now += SEC / 30;
        rl_warmup_game_started();
        CHECK(draw(dirty) != NULL);
        CHECK_EQ(dirty[2], 0);
        CHECK_EQ(dirty[3], 0);
    }
    CHECK_EQ(g_wakes, wakes);
    g_now += RL_WU_READY_NS;
    CHECK(draw(dirty) == NULL);
    rl_warmup_reset();
}

TEST(the_corner_card_is_centered_on_a_tall_window)
{
    fresh();
    rl_warmup_view(1080, 2400);
    rl_warmup_begin(2077, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    int32_t d[4];
    uint32_t w, h;
    const uint8_t *px = rl_warmup_pixels(g_now, &w, &h, d);
    CHECK(px != NULL);
    CHECK_EQ(w, 1080);
    int32_t e[4];
    rl_warmup_extent(e);
    CHECK(e[0] > 0 && e[2] < 1080);
    CHECK((e[0] + e[2]) / 2 > 1080 / 2 - 8 && (e[0] + e[2]) / 2 < 1080 / 2 + 8);
    rl_warmup_reset();
}

TEST(the_compile_count_shows_at_once_and_the_estimate_only_when_ready)
{
    fresh();
    rl_warmup_begin(5796, RL_WARMUP_BLOCKING);
    rl_wu_scene s;
    rl_wu_test_scene(&s);
    CHECK_EQ(s.state, RL_WU_COMPILING);
    CHECK_EQ(s.total, 5796u);
    CHECK_EQ(s.done, 0u);
    CHECK_EQ(s.eta_s, 0u);
    g_now += 111 * SEC;
    rl_warmup_done(1, 0);
    rl_wu_test_scene(&s);
    CHECK_EQ(s.state, RL_WU_COMPILING);
    CHECK_EQ(s.done, 1u);
    CHECK_EQ(s.eta_s, 0u);
    char words[64];
    CHECK(!rl_wu_right_words(&s, words, sizeof words));
    CHECK(!strcmp(words, "Elapsed 1:51"));
    rl_warmup_done(19, 0);
    rl_wu_test_scene(&s);
    CHECK_EQ(s.done, 20u);
    CHECK_EQ(s.eta_s, 0u);
    for (int i = 0; i < 40; i++) {
        g_now += SEC;
        rl_warmup_done(10, 0);
    }
    rl_wu_test_scene(&s);
    CHECK_EQ(s.eta_s, 538u);
    CHECK(rl_wu_right_words(&s, words, sizeof words));
    CHECK(strstr(words, "left") != NULL);
    rl_warmup_reset();
}

TEST(the_estimate_waits_for_a_steady_recent_rate_and_expires_when_stalled)
{
    fresh();
    rl_warmup_begin(6129, RL_WARMUP_BLOCKING);
    rl_wu_scene s;
    for (int i = 0; i < 22; i++) {
        g_now += 2 * SEC;
        rl_warmup_done(1, 0);
    }
    rl_wu_test_scene(&s);
    CHECK_EQ(s.eta_s, 0u);
    for (int i = 0; i < 40; i++) {
        g_now += SEC;
        rl_warmup_done(i < 30 ? 10 : 100, 0);
    }
    rl_wu_test_scene(&s);
    CHECK_EQ(s.eta_s, 0u);
    g_now += 40 * SEC;
    rl_wu_test_scene(&s);
    CHECK_EQ(s.eta_s, 0u);
    rl_warmup_reset();
}

TEST(the_corner_card_redraws_when_the_estimate_arrives)
{
    fresh();
    rl_warmup_begin(1000, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    rl_warmup_progress(100, 0);
    int32_t d[4];
    g_now += 4 * SEC;
    CHECK(draw(d) != NULL);
    uint64_t first = (uint64_t)d[2] * (uint64_t)d[3];
    CHECK(first > 0);
    g_now += 2 * SEC;
    rl_warmup_progress(150, 0);
    CHECK(draw(d) != NULL);
    CHECK(d[2] > 0);
    rl_warmup_reset();
}

TEST(progress_after_the_end_does_not_move_a_finished_screen)
{
    fresh();
    rl_warmup_begin(10, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    int32_t d[4];
    CHECK(draw(d) != NULL);
    rl_warmup_progress(10, 0);
    rl_warmup_saving();
    rl_warmup_end();
    rl_warmup_progress(3, 3);
    CHECK(draw(d) != NULL);
    g_now += RL_WU_READY_NS - 1;
    CHECK(rl_warmup_active());
    rl_warmup_reset();
}

TEST(the_ready_card_goes_away_after_five_seconds)
{
    fresh();
    rl_warmup_begin(50, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    int32_t d[4];
    CHECK(draw(d) != NULL);
    rl_warmup_progress(50, 0);
    rl_warmup_saving();
    rl_warmup_end();
    CHECK(draw(d) != NULL);
    g_now += 4 * SEC;
    CHECK(draw(d) != NULL);
    g_now += 2 * SEC;
    CHECK(draw(d) == NULL);
    CHECK(!rl_warmup_active());
    rl_warmup_reset();
}

TEST(a_compile_that_ends_before_the_corner_card_shows_leaves_nothing_to_say)
{
    fresh();
    rl_warmup_begin(50, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    rl_warmup_progress(50, 0);
    rl_warmup_saving();
    rl_warmup_end();
    int32_t d[4];
    CHECK(!rl_warmup_active());
    CHECK(draw(d) == NULL);
    fresh();
    rl_warmup_begin(50, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    rl_warmup_progress(50, 2);
    rl_warmup_saving();
    rl_warmup_end();
    CHECK(rl_warmup_active());
    CHECK(draw(d) != NULL);
    rl_warmup_reset();
}

TEST(a_corner_card_with_failures_stays_until_it_is_tapped_or_escaped)
{
    fresh();
    rl_warmup_begin(50, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    rl_warmup_progress(50, 3);
    rl_warmup_saving();
    rl_warmup_end();
    int32_t d[4];
    CHECK(draw(d) != NULL);
    float cx = (float)d[0] + (float)d[2] / 2, cy = (float)d[1] + (float)d[3] / 2;
    g_now += 600 * SEC;
    CHECK(draw(d) != NULL);
    CHECK(!rl_warmup_tap(5, 1075));
    CHECK(rl_warmup_active());
    CHECK(rl_warmup_tap(cx, cy));
    CHECK(draw(d) == NULL);
    fresh();
    rl_warmup_begin(50, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    rl_warmup_progress(50, 3);
    rl_warmup_saving();
    rl_warmup_end();
    CHECK(draw(d) != NULL);
    CHECK(rl_warmup_key(RL_WARMUP_KEY_ESCAPE));
    CHECK(draw(d) == NULL);
    CHECK_EQ(g_quits, 0);
    rl_warmup_reset();
}

TEST(the_corner_card_does_not_take_a_key_or_tap_meant_for_the_game)
{
    fresh();
    rl_warmup_begin(500, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    int32_t d[4];
    CHECK(draw(d) != NULL);
    CHECK(!rl_warmup_key(RL_WARMUP_KEY_ESCAPE));
    CHECK(!rl_warmup_key(RL_WARMUP_KEY_ENTER));
    CHECK(!rl_warmup_tap((float)d[0] + (float)d[2] / 2, (float)d[1] + (float)d[3] / 2));
    CHECK_EQ(g_quits, 0);
    rl_warmup_reset();
}

TEST(escape_quits_from_the_blocking_screen_and_ends_the_wait)
{
    fresh();
    rl_warmup_begin(500, RL_WARMUP_BLOCKING);
    CHECK(rl_warmup_key(RL_WARMUP_KEY_ESCAPE));
    CHECK_EQ(g_quits, 1);
    rl_warmup_progress(500, 0);
    rl_warmup_saving();
    rl_warmup_end();
    CHECK_EQ(rl_warmup_wait(), RL_WARMUP_QUIT);
    rl_warmup_reset();
}

TEST(the_quit_button_quits_and_a_tap_elsewhere_is_taken_and_ignored)
{
    fresh();
    rl_warmup_begin(500, RL_WARMUP_BLOCKING);
    int32_t d[4];
    CHECK(draw(d) != NULL);
    CHECK(rl_warmup_tap(3, 3));
    CHECK_EQ(g_quits, 0);
    /* The card's bottom right holds the Quit button: scan for the tap that quits. */
    bool quit = false;
    for (float y = 1080; y > 0 && !quit; y -= 8)
        for (float x = 1920; x > 0 && !quit; x -= 8) {
            rl_warmup_tap(x, y);
            quit = g_quits > 0;
        }
    CHECK(quit);
    rl_warmup_reset();
}

TEST(a_blocking_screen_after_a_good_run_waits_a_moment_and_starts)
{
    fresh();
    rl_warmup_begin(40, RL_WARMUP_BLOCKING);
    rl_warmup_progress(40, 0);
    rl_warmup_saving();
    rl_warmup_end();
    g_now += RL_WU_DONE_NS;
    CHECK_EQ(rl_warmup_wait(), RL_WARMUP_START);
    CHECK_EQ(g_quits, 0);
    rl_warmup_game_started();
    CHECK(!rl_warmup_active());
    rl_warmup_reset();
}

TEST(a_blocking_screen_after_failures_waits_for_start_anyway)
{
    fresh();
    rl_warmup_begin(40, RL_WARMUP_BLOCKING);
    rl_warmup_progress(40, 2);
    rl_warmup_saving();
    rl_warmup_end();
    CHECK(rl_warmup_key(RL_WARMUP_KEY_ENTER));
    CHECK_EQ(rl_warmup_wait(), RL_WARMUP_START);
    CHECK_EQ(g_quits, 0);
    rl_warmup_reset();
}

TEST(a_blocking_screen_after_failures_starts_by_itself_when_an_input_script_drives_the_run)
{
    fresh();
    CHECK(rl_ports_set_script("100:p1.a"));
    rl_warmup_begin(40, RL_WARMUP_BLOCKING);
    rl_warmup_progress(40, 2);
    rl_warmup_saving();
    rl_warmup_end();
    g_now += RL_WU_DONE_NS;
    CHECK_EQ(rl_warmup_wait(), RL_WARMUP_START);
    CHECK_EQ(g_quits, 0);
    rl_ports_script_reset();
    rl_warmup_reset();
}

TEST(the_blocking_screen_does_not_quit_while_the_cache_is_saved)
{
    fresh();
    rl_warmup_begin(40, RL_WARMUP_BLOCKING);
    rl_warmup_progress(40, 0);
    rl_warmup_saving();
    CHECK(rl_warmup_key(RL_WARMUP_KEY_ESCAPE));
    CHECK_EQ(g_quits, 0);
    rl_warmup_reset();
}

TEST(the_note_shows_for_the_first_eight_seconds_of_the_corner_card)
{
    fresh();
    rl_warmup_begin(5000, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    rl_warmup_progress(10, 0);
    int32_t d[4];
    CHECK(draw(d) != NULL);
    int32_t with_note = d[3];
    g_now += 9 * SEC;
    rl_warmup_progress(500, 0);
    CHECK(draw(d) != NULL);
    CHECK(d[3] > 0);
    CHECK(with_note > 0);
    rl_warmup_reset();
}

TEST(the_blocking_card_places_its_buttons_by_state)
{
    rl_wu_scene s;
    memset(&s, 0, sizeof s);
    s.mode = RL_WARMUP_BLOCKING;
    s.state = RL_WU_COMPILING;
    s.total = 2077;
    s.done = 1240;
    s.elapsed_ns = 134 * SEC;
    s.eta_s = 91;
    s.dark = true;
    static uint8_t px[1920 * 1080 * 4];
    rl_wu_canvas c = { .px = px, .w = 1920, .h = 1080 };
    rl_wu_hits hits;
    rl_wu_draw(&c, &s, &hits);
    CHECK(hits.quit[2] > 0 && hits.quit[3] > 0);
    CHECK(hits.start[2] == 0);
    CHECK(hits.card[2] > 0 && hits.card[0] + hits.card[2] / 2 > 1920 / 2 - 2 && hits.card[0] + hits.card[2] / 2 < 1920 / 2 + 2);
    s.state = RL_WU_ERROR;
    s.done = s.total;
    s.failed = 12;
    rl_wu_clear(&c);
    rl_wu_draw(&c, &s, &hits);
    CHECK(hits.quit[2] > 0 && hits.start[2] > 0);
    CHECK(hits.start[0] > hits.quit[0]);
    s.state = RL_WU_FINISHING;
    rl_wu_clear(&c);
    rl_wu_draw(&c, &s, &hits);
    CHECK(hits.quit[2] == 0 && hits.start[2] == 0);
}

TEST(queued_compiles_start_a_pass_whose_card_shows_after_a_second)
{
    fresh();
    rl_warmup_game_started();
    int32_t d[4];
    rl_warmup_queue(3);
    rl_warmup_done(1, 0);
    CHECK(draw(d) == NULL);
    g_now += SEC / 2;
    rl_warmup_queue(2);
    CHECK(draw(d) == NULL);
    CHECK(!rl_warmup_window_due());
    g_now += SEC;
    CHECK(draw(d) != NULL);
    rl_warmup_reset();
}

TEST(a_pass_the_queue_started_has_an_open_total_and_ends_when_all_is_done)
{
    fresh();
    rl_warmup_game_started();
    rl_warmup_queue(10);
    g_now += 2 * SEC;
    int32_t d[4];
    CHECK(draw(d) != NULL);
    rl_warmup_done(10, 0);
    g_now += RL_WU_READY_NS / 2;
    CHECK(draw(d) != NULL);
    g_now += 20 * SEC;
    CHECK(draw(d) == NULL);
    CHECK(!rl_warmup_active());
    rl_warmup_reset();
}

TEST(a_short_pass_leaves_nothing_behind_and_the_window_is_asked_for_before_the_game)
{
    fresh();
    rl_warmup_queue(4);
    CHECK(g_base_on);
    g_now += 2 * SEC;
    CHECK(rl_warmup_window_due());
    rl_warmup_game_started();
    CHECK(!rl_warmup_window_due());
    rl_warmup_reset();
    fresh();
    rl_warmup_game_started();
    rl_warmup_queue(4);
    rl_warmup_done(4, 0);
    g_now += 10 * SEC;
    int32_t d[4];
    CHECK(draw(d) == NULL);
    CHECK(!rl_warmup_active());
    rl_warmup_reset();
}

TEST(failed_compiles_of_a_queued_pass_show_as_failures_that_stay)
{
    fresh();
    rl_warmup_game_started();
    rl_warmup_queue(5);
    g_now += 2 * SEC;
    int32_t d[4];
    CHECK(draw(d) != NULL);
    rl_warmup_done(5, 2);
    g_now += 3 * SEC;
    CHECK(draw(d) != NULL);
    g_now += 600 * SEC;
    CHECK(draw(d) != NULL);
    rl_warmup_reset();
}

TEST(a_launch_warm_up_with_late_compiles_beside_it_counts_up_on_the_screen)
{
    fresh();
    rl_warmup_begin(1000, RL_WARMUP_BACKGROUND);
    rl_warmup_game_started();
    g_now += 2 * SEC;
    int32_t d[4];
    CHECK(draw(d) != NULL);
    uint32_t last_done = 0;
    for (int step = 1; step <= 20; step++) {
        /* A draw's late compile queues and finishes one; the warm-up's workers finish fifty. */
        rl_warmup_queue(1);
        rl_warmup_done(1, 0);
        rl_warmup_done(50, 0);
        g_now += SEC / 4;
        CHECK(draw(d) != NULL);
        CHECK(d[2] > 0 && d[3] > 0);
        rl_wu_scene s;
        rl_wu_test_scene(&s);
        CHECK(s.done > last_done);
        CHECK_EQ(s.total, 1000u + (uint32_t)step);
        CHECK_EQ(s.done, (uint32_t)step * 51u);
        last_done = s.done;
    }
    rl_warmup_reset();
}

/** @brief The corner card's rectangle (x, y, width, height) for a scene on a canvas of w by h. */
static void card_rect(const rl_wu_scene *s, uint32_t w, uint32_t h, float out[4])
{
    rl_wu_hits hits;
    rl_wu_test_corner_layout(s, w, h, &hits);
    memcpy(out, hits.card, sizeof hits.card);
}

/** @brief Checks that the card for s keeps the size of want, and the right edge's place on a wide canvas. */
static void same_card(const rl_wu_scene *s, uint32_t w, uint32_t h, const float want[4])
{
    float got[4];
    card_rect(s, w, h, got);
    CHECK_EQ((int)got[2], (int)want[2]);
    CHECK_EQ((int)got[3], (int)want[3]);
}

TEST(the_corner_card_keeps_one_size_for_every_count_and_time_left)
{
    static const uint32_t totals[] = { 2077, 12280, 12487, 99999 };
    static const uint32_t etas[] = { 1, 2, 9, 59, 60, 89, 91, 150, 3599, 3600, 7199, 7200, 36000, 359999 };
    static const uint32_t sizes[][2] = { { 1920, 1080 }, { 1280, 800 }, { 480, 800 }, { 400, 300 } };
    const size_t ne = sizeof etas / sizeof etas[0];
    for (size_t k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
        uint32_t w = sizes[k][0], h = sizes[k][1];
        {
            for (size_t ti = 0; ti < sizeof totals / sizeof totals[0]; ti++) {
                rl_wu_scene s;
                memset(&s, 0, sizeof s);
                s.mode = RL_WARMUP_BACKGROUND;
                s.state = RL_WU_COMPILING;
                s.total = totals[ti];
                s.dark = ((k + ti) & 1) != 0;
                float want[4];
                card_rect(&s, w, h, want);
                CHECK(want[3] > 0);
                size_t n = 0;
                /* Every count to 40, then a stride that still lands on every digit width and every length. */
                for (uint32_t d = 0; d <= totals[ti]; d += d < 40 ? 1 : d / 9 + 1) {
                    s.done = d;
                    s.eta_s = etas[n++ % ne];
                    same_card(&s, w, h, want);
                }
                s.done = totals[ti];
                for (size_t e = 0; e < ne; e++) {
                    s.eta_s = etas[e];
                    same_card(&s, w, h, want);
                }
                s.open = true;
                same_card(&s, w, h, want);
            }
        }
    }
}
TEST(the_corner_card_layout_matches_real_pixels_at_extremes)
{
    static uint8_t px[1920 * 1080 * 4];
    static const uint32_t sizes[][2] = { { 1920, 1080 }, { 1280, 800 }, { 480, 800 }, { 400, 300 } };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        float first[4] = { 0 };
        for (int j = 0; j < 2; j++) {
            rl_wu_scene s = { .mode = RL_WARMUP_BACKGROUND, .state = RL_WU_COMPILING,
                              .total = 99999, .done = j ? 99999 : 0, .eta_s = j ? 359999 : 1 };
            rl_wu_canvas c = { .px = px, .w = sizes[i][0], .h = sizes[i][1] };
            rl_wu_hits measured, drawn;
            memset(px, 0, (size_t)c.w * c.h * 4);
            rl_wu_test_corner_layout(&s, c.w, c.h, &measured);
            rl_wu_draw(&c, &s, &drawn);
            for (int n = 0; n < 4; n++) {
                CHECK_EQ((int)drawn.card[n], (int)measured.card[n]);
                if (j)
                    CHECK_EQ((int)drawn.card[n], (int)first[n]);
                else
                    first[n] = drawn.card[n];
            }
            CHECK(c.x1 > c.x0 && c.y1 > c.y0);
            int x = (int)(drawn.card[0] + drawn.card[2] / 2);
            int y = (int)(drawn.card[1] + drawn.card[3] / 2);
            CHECK(px[((size_t)y * c.w + x) * 4 + 3] != 0);
        }
    }
}