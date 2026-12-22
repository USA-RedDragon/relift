/**
 * @file test_framegen.c
 * @brief Frame generation's timing (framegen.h): frames per set, the lead, due times on the game's timeline, the
 * smoothed frame time. The GPU side is in test_upscale_images.c.
 */
#include "runner.h"
#include "framegen.h"
#include <relift/settings.h>

#include <math.h>
#include <stdlib.h>

#define MS 1000000ll
#define GRID_NS 6062075ll

TEST(framegen_wanted_is_read_without_a_lookup_and_follows_the_setting)
{
    unsetenv("RELIFT_FRAME_GENERATION");
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("video.frame_generation", "off"), RL_SETTING_OK);
    CHECK(!rl_fg_wanted());
    uint64_t before = rl_settings_lookups();
    for (unsigned i = 0; i < 100000; ++i)
        CHECK(!rl_fg_wanted());
    CHECK_EQ(rl_settings_lookups(), before);
    CHECK_EQ(rl_settings_set("video.frame_generation", "2x"), RL_SETTING_OK);
    CHECK(rl_fg_wanted());
    CHECK_EQ(rl_settings_set("video.frame_generation", "off"), RL_SETTING_OK);
    CHECK(!rl_fg_wanted());
    rl_settings_reset();
}

static const int64_t slow_gap[] = {
    50537169, 50549259, 50139679, 50485386, 50343849, 50585621, 50440774, 50475315,
    50647595, 50523998, 50808382,
};

static const int64_t hitch_gap[] = {
#include "fifo_hitch_intervals.inc"
};

TEST(framegen_fifo_keeps_measured_hitches_before_and_during_recovery)
{
    rl_fg_fifo f = { 0 };
    int64_t at = 1;
    CHECK(!rl_fg_fifo_update(&f, true, at, GRID_NS));
    for (size_t i = 0; i < sizeof hitch_gap / sizeof *hitch_gap; i++)
        CHECK(!rl_fg_fifo_update(&f, true, at += hitch_gap[i], GRID_NS));
    const int64_t start = at;
    for (size_t i = 0; i < sizeof slow_gap / sizeof *slow_gap; i++) {
        if (rl_fg_fifo_update(&f, true, at += slow_gap[i], GRID_NS))
            break;
    }
    CHECK(rl_fg_fifo_update(&f, true, at += GRID_NS, GRID_NS));
    CHECK(at - start < 1000 * MS);
    CHECK(!rl_fg_fifo_update(&f, false, at += 10000 * MS, GRID_NS));
    CHECK(!rl_fg_fifo_update(&f, true, at += GRID_NS, GRID_NS));
    for (size_t i = 0; i < sizeof hitch_gap / sizeof *hitch_gap; i++)
        CHECK(!rl_fg_fifo_update(&f, true, at += hitch_gap[i], GRID_NS));
    for (size_t i = 0; i < 7; i++)
        CHECK_EQ(rl_fg_fifo_update(&f, true, at += slow_gap[i], GRID_NS), i == 6);
    CHECK(!rl_fg_fifo_update(&f, false, at += 10000 * MS, GRID_NS));
}

TEST(framegen_fifo_switches_to_mailbox_promptly_after_a_healthy_run)
{
    rl_fg_fifo f = { 0 };
    int64_t at = 1;
    CHECK(!rl_fg_fifo_update(&f, true, at, GRID_NS));
    for (unsigned i = 0; i < 500; i++)
        CHECK(!rl_fg_fifo_update(&f, true, at += i % 10 == 4 ? 50 * MS : GRID_NS, GRID_NS));
    const int64_t start = at;
    for (unsigned i = 0; i < sizeof slow_gap / sizeof *slow_gap; i++) {
        if (rl_fg_fifo_update(&f, true, at += slow_gap[i], GRID_NS))
            break;
    }
    CHECK(rl_fg_fifo_update(&f, true, at += GRID_NS, GRID_NS));
    CHECK(at - start < 1000 * MS);
}

TEST(framegen_fifo_reprobes_real_flips_after_cooldown)
{
    rl_fg_fifo f = { 0 };
    int64_t at = 1;
    CHECK(!rl_fg_fifo_update(&f, true, at, GRID_NS));
    for (unsigned i = 0; i < 11; i++)
        CHECK_EQ(rl_fg_fifo_update(&f, true, at += slow_gap[i], GRID_NS), i == 10);
    CHECK(rl_fg_fifo_update(&f, true, at + 11000 * MS, GRID_NS));
    CHECK(rl_fg_fifo_update(&f, false, at += 9000 * MS, GRID_NS));
    CHECK(!rl_fg_fifo_update(&f, false, at += 1000 * MS, GRID_NS));
    CHECK(!rl_fg_fifo_update(&f, false, at += GRID_NS, GRID_NS));
    CHECK(!rl_fg_fifo_update(&f, true, at += GRID_NS, GRID_NS));
    for (unsigned i = 0; i < 11; i++)
        CHECK_EQ(rl_fg_fifo_update(&f, true, at += slow_gap[i], GRID_NS), i == 10);
    CHECK(rl_fg_fifo_update(&f, false, at += 10000 * MS, GRID_NS));
    CHECK(!rl_fg_fifo_update(&f, false, at += 50000 * MS, GRID_NS));
    for (unsigned i = 0; i < 15; i++)
        CHECK(!rl_fg_fifo_update(&f, true, at += GRID_NS, GRID_NS));
    for (unsigned i = 0; i < 7; i++)
        CHECK_EQ(rl_fg_fifo_update(&f, true, at += slow_gap[i], GRID_NS), i == 6);
    CHECK(!rl_fg_fifo_update(&f, false, at += 10000 * MS, GRID_NS));
}

TEST(framegen_fifo_backs_off_an_inconclusive_probe_and_resets_when_disabled)
{
    rl_fg_fifo f = { 0 };
    int64_t at = 1;
    CHECK(!rl_fg_fifo_update(&f, true, at, GRID_NS));
    for (unsigned i = 0; i < 11; i++)
        CHECK_EQ(rl_fg_fifo_update(&f, true, at += slow_gap[i], GRID_NS), i == 10);
    CHECK(!rl_fg_fifo_update(&f, false, at += 10000 * MS, GRID_NS));
    for (unsigned i = 0; i <= 24; i++)
        CHECK_EQ(rl_fg_fifo_update(&f, true, at += i < 15 ? GRID_NS / 2 : GRID_NS * 5 / 4, GRID_NS), i == 24);
    CHECK(!rl_fg_fifo_update(&f, false, at += GRID_NS, 0));
    CHECK(!rl_fg_fifo_update(&f, true, at += GRID_NS, GRID_NS));
}

TEST(framegen_mailbox_replacements_leave_grid_delay_unchanged)
{
    const int64_t refresh = 6062000, frame = 33400000, base = frame + refresh / 2;
    int64_t next = 0, delay = base, completion = 0, last = 0;
    for (int n = 1; n <= 600; n++) {
        int64_t ready = n * frame, due[RL_FG_MADE_MAX + 1];
        float phase[RL_FG_MADE_MAX];
        uint32_t count = rl_fg_grid(&next, ready, frame, refresh, due, phase);
        CHECK(count > 1);
        delay = rl_fg_align(delay, due[0] + delay, completion <= ready ? completion : 0, refresh, false);
        CHECK_EQ(delay, base);
        for (uint32_t i = 0; i < count; i++) {
            int64_t queued = due[i] + delay;
            if (last)
                CHECK_EQ(queued - last, refresh);
            last = queued;
        }
        completion = due[count - 2] + delay + 100000;
    }
}

TEST(framegen_fifo_flips_correct_grid_phase)
{
    const int64_t refresh = 6 * MS, base = 36 * MS, due = 100 * MS;
    CHECK_EQ(rl_fg_align(base, due, due - refresh / 2, refresh, true), base);
    CHECK_EQ(rl_fg_align(base, due, due - refresh / 4, refresh, true), base + refresh / 16);
    CHECK_EQ(rl_fg_align(base, due, 0, refresh, true), base);
}

TEST(framegen_vendor_requires_a_contiguous_pair_and_the_same_motion_source)
{
    rl_fg_history h = { 0 };
    CHECK(rl_fg_vendor_seed(&h, 4, 5, false));
    CHECK(!rl_fg_vendor_seed(&h, 5, 6, false));
    CHECK(rl_fg_vendor_seed(&h, 6, 7, true));
    CHECK(rl_fg_vendor_seed(&h, 8, 9, true));
    rl_fg_history_skip(&h, RL_FG_HITCH);
    CHECK(rl_fg_vendor_seed(&h, 9, 10, true));
}

TEST(framegen_dlss_takes_a_still_frame_as_a_field)
{
    /* DLSS gets zero motion for a still frame; FidelityFX and FSR 4 keep optical flow for it. */
    CHECK(rl_fg_still_is_field(RL_FG_METHOD_DLSSG));
    CHECK(!rl_fg_still_is_field(RL_FG_METHOD_AUTO));
    CHECK(!rl_fg_still_is_field(RL_FG_METHOD_FSR3));
    CHECK(!rl_fg_still_is_field(RL_FG_METHOD_FSR4));
}

TEST(framegen_history_accounts_for_breaks_not_each_skipped_frame)
{
    rl_fg_history h = { 0 };
    CHECK_EQ(rl_fg_history_begin(&h, 1, true), RL_FG_START);
    rl_fg_history_end(&h, 2, true);
    CHECK_EQ(rl_fg_history_begin(&h, 2, true), RL_FG_CONTINUE);
    rl_fg_history_end(&h, 3, true);
    rl_fg_history_skip(&h, RL_FG_HITCH);
    rl_fg_history_skip(&h, RL_FG_HITCH);
    CHECK_EQ(rl_fg_history_begin(&h, 5, true), RL_FG_HITCH);
    rl_fg_history_end(&h, 6, true);
    CHECK_EQ(rl_fg_history_begin(&h, 6, false), RL_FG_SOURCE);
    rl_fg_history_end(&h, 7, false);
    CHECK_EQ(rl_fg_history_begin(&h, 9, false), RL_FG_MISSED);
    CHECK_EQ(h.breaks[RL_FG_HITCH], 1u);
    CHECK_EQ(h.breaks[RL_FG_SOURCE], 1u);
    CHECK_EQ(h.breaks[RL_FG_MISSED], 1u);
}

TEST(framegen_fsr3_paces_pairs_from_interpolation_completions)
{
    rl_fg_pacer p = { 0 };
    int64_t now = 1000 * MS;
    /* A fresh epoch has no interval. Wait for ten deltas before pacing. */
    CHECK_EQ(rl_fg_interval(&p, now), 0);
    for (int i = 1; i < 10; i++)
        CHECK_EQ(rl_fg_interval(&p, now += 20 * MS), 0);
    CHECK_EQ(rl_fg_interval(&p, now += 20 * MS), 9900000);
    /* Replace the entire history: mean 20 ms, population deviation 4 ms. */
    for (int i = 0; i < 9; i++)
        rl_fg_interval(&p, now += i % 2 ? 24 * MS : 16 * MS);
    CHECK_EQ(rl_fg_interval(&p, now += 24 * MS), 9500000);
    CHECK_EQ(rl_fg_interval(&p, now += 101 * MS), 0);
    CHECK_EQ(rl_fg_interval(&p, now += 20 * MS), 0);
}

TEST(framegen_shows_the_fixed_counts_and_none_off)
{
    CHECK_EQ(rl_fg_shown(RL_FG_OFF, 16 * MS, 0), 1u);
    for (uint32_t c = 2; c < RL_FG_CHOICES; c++)
        CHECK_EQ(rl_fg_shown(c, 16 * MS, 8 * MS), c);
    CHECK_EQ(rl_fg_shown(99, 16 * MS, 0), 1u);
}

TEST(framegen_auto_fills_the_refreshes_a_game_frame_spans)
{
    int64_t hz60 = 16666667, hz120 = 8333333, hz144 = 6944444;
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, hz60), 1u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, hz120), 2u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, 4166667), 4u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, hz144), 2u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 22222222, hz60), 1u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 33333333, hz60), 2u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, hz60, 0), 1u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 100 * MS, 1 * MS), 8u);
    CHECK_EQ(rl_fg_shown(RL_FG_AUTO, 0, hz120), 1u);
}

TEST(framegen_source_timing_near_a_display_divisor_does_not_drop_a_refresh)
{
    const int64_t refresh = 8333333;
    CHECK(rl_fg_near_divisor(34153005, refresh, 1));
    CHECK(rl_fg_near_divisor(32457000, refresh, 1));
    CHECK(rl_fg_near_divisor(33333333, refresh, 1));
    CHECK(!rl_fg_near_divisor(37037037, refresh, 1));
    CHECK(!rl_fg_near_divisor(34153005, refresh, 2));
    CHECK(!rl_fg_near_divisor(34153005, 0, 1));
}

TEST(framegen_fixed_source_uses_four_ticks_for_30_on_120_even_when_a_frame_is_late)
{
    const int64_t tick = 8333333, last = 1000000000;
    CHECK_EQ(rl_fg_source_slot(last, last + 3 * tick, tick, 30), last + 4 * tick);
    CHECK_EQ(rl_fg_source_slot(last, last + 4 * tick + MS, tick, 30), last + 4 * tick);
    CHECK_EQ(rl_fg_source_slot(last, last + 20 * tick, tick, 30), last + 20 * tick);
    CHECK_EQ(rl_fg_source_slot(last, last + 2 * tick, tick, 60), last + 2 * tick);
    CHECK_EQ(rl_fg_source_slot(last, last + 3 * tick, tick, 0), 0);
    CHECK_EQ(rl_fg_source_slot(last, last + 3 * tick, 6944444, 30), 0);
}

TEST(framegen_fixed_source_hint_survives_incompatible_display_mode)
{
    uint32_t hz = rl_fg_source_hint(30, 1, true);
    CHECK_EQ(hz, 30u);
    CHECK_EQ(rl_fg_source_slot(0, MS, 6944444, hz), 0);
    CHECK_EQ(rl_fg_source_slot(0, MS, 8333333, hz), MS);
    CHECK_EQ(rl_fg_source_hint(30, 2, true), 0u);
    CHECK_EQ(rl_fg_source_hint(30, 1, false), 0u);
}

TEST(framegen_display_time_leaves_room_for_render_and_composition_without_accumulating_lag)
{
    const int64_t tick = 8333333, now = 1000000000;
    int64_t first = rl_fg_display_time(0, now, tick, 30);
    CHECK_EQ(first, now + 3 * tick);
    CHECK_EQ(rl_fg_display_time(first, now + 4 * tick + MS, tick, 30), first + 4 * tick);
    CHECK_EQ(rl_fg_display_time(first, now + 8 * tick, tick, 30), now + 11 * tick);
    CHECK_EQ(rl_fg_display_time(first, now + 4 * tick, 6944444, 30), 0);
}

TEST(framegen_timeline_uses_the_first_safe_display_deadline_then_tracks_its_phase)
{
    const int64_t tick = 8333333, now = 1000000000;

    int64_t first = rl_fg_timeline_slot(0, now, tick, 30, now + 15 * MS, now + 3 * MS);
    CHECK_EQ(first, now + 15 * MS + tick);
    CHECK_EQ(rl_fg_timeline_slot(first, now + 4 * tick + 6 * MS, tick, 30,
                                 now + 15 * MS + 4 * tick, now + 3 * MS + 4 * tick), first + 4 * tick);
    CHECK_EQ(rl_fg_timeline_slot(first, now, tick, 30, 0, 0), 0);
    CHECK_EQ(rl_fg_timeline_slot(first, now, tick, 0, now + 15 * MS, now + 3 * MS), 0);
}

TEST(framegen_timeline_recovers_at_the_next_live_latch_without_skipping_a_second_tick)
{
    const int64_t tick = 8350000, display = 1000000000, deadline = display - 15666666;
    const int64_t last = display - 4 * tick;
    CHECK_EQ(rl_fg_timeline_slot(last, deadline - 1, tick, 30, display, deadline), display);
    CHECK_EQ(rl_fg_timeline_slot(last, deadline, tick, 30, display, deadline), display + tick);
    CHECK_EQ(rl_fg_timeline_slot(last, deadline + 3 * MS, tick, 30, display, deadline), display + tick);
    CHECK_EQ(rl_fg_timeline_slot(last, deadline + tick, tick, 30, display, deadline), display + 2 * tick);
}

TEST(framegen_timeline_does_not_drift_from_the_panel_over_a_thousand_slots)
{
    const int64_t tick = 8350000, start = 1000000000;
    int64_t last = 0;
    for (int64_t i = 0; i < 1000; i++) {
        int64_t display = start + i * tick * 4;
        int64_t now = display - 23 * MS;
        int64_t measured = rl_fg_observed_tick(8440750, display - 8 * tick, display - 4 * tick);
        last = rl_fg_timeline_slot(last, now, measured, 30, display - 4 * tick, display - 4 * tick - 12 * MS);
        CHECK_EQ(last, display);
    }
}

TEST(framegen_android_rejects_stale_targets_and_tracks_only_live_divisible_timelines)
{
    const int64_t now = 1000000000, tick = 8350469;
    rl_fg_target slots[] = { { 100, now + 2 * tick, now }, { 105, now + 3 * tick, now + tick },
                             { 109, now + 4 * tick, now + 2 * tick } };
    CHECK(!rl_fg_target_for(NULL, 0, now, 0));

    CHECK(!rl_fg_target_for(slots, 3, now, now + 4 * tick));
    CHECK(rl_fg_target_for(slots, 3, now, 0) == &slots[1]);
    CHECK(rl_fg_target_for(slots, 3, now + tick, now + 4 * tick) == &slots[2]);
    CHECK(!rl_fg_target_for(slots, 3, now, now + 5 * tick));
    CHECK(!rl_fg_target_for(slots, 3, now + 2 * tick, 0));
}

TEST(framegen_android_keeps_the_previous_targets_grid_whatever_the_arrival_phase)
{
    const int64_t tick = 8350469, prev = 1000000000, lead = 15666666;
    rl_fg_target slots[7];
    for (int i = 0; i < 7; i++)
        slots[i] = (rl_fg_target){ 100 + i, prev + (i + 1) * tick, prev + (i + 1) * tick - lead };

    int64_t deadline = slots[3].deadline;
    for (int64_t ahead = tick; ahead >= 1; ahead -= tick / 4)
        CHECK(rl_fg_target_after(slots, 7, deadline - ahead, prev, 4 * tick) == &slots[3]);

    CHECK(!rl_fg_target_after(slots, 7, deadline - tick - 1, prev, 4 * tick));

    CHECK(rl_fg_target_after(slots, 7, deadline + 1, prev, 4 * tick) == &slots[4]);
    CHECK(rl_fg_target_after(slots, 7, deadline + 2 * MS, prev, 4 * tick) == &slots[4]);

    CHECK(!rl_fg_target_after(slots, 7, deadline - 1, 0, 4 * tick));
    CHECK(!rl_fg_target_after(slots, 1, deadline - 1, prev, 4 * tick));
}

TEST(framegen_vblank_or_variable_refresh)
{
    const int64_t mhz[] = { 164960, 144000, 120000, 60000 };
    for (int i = 0; i < 4; i++) {
        int64_t refresh = 1000000000000ll / mhz[i];
        for (int fps = 30; fps <= 45; fps += 15) {
            int64_t frame = 1000000000ll / fps;
            for (uint32_t shown = 1; shown <= 2; shown++) {
                CHECK_EQ(rl_fg_display_period(frame, refresh, shown, true), 0);
                int64_t period = rl_fg_display_period(frame, refresh, shown, false);
                CHECK_EQ(period % refresh, 0);
                if (shown == 1)
                    continue;
                CHECK_EQ(period, refresh);
                int64_t next = 0, last = 0, due[8];
                float phase[8];
                for (int k = 1; k <= 600; k++) {
                    uint32_t n = rl_fg_grid(&next, k * frame, frame, period, due, phase);
                    for (uint32_t m = 0; m < n; m++) {
                        CHECK_EQ(due[m], last + refresh);
                        int64_t error = due[m] - (k - 1) * frame - (int64_t)(phase[m] * (float)frame);
                        CHECK(error >= -5 && error <= 5);
                        last = due[m];
                    }
                }
                CHECK_EQ(last / refresh, 600 * frame / refresh);
            }
        }
        CHECK(!rl_fg_tracks_ready(refresh * 3, refresh * 3, refresh));
        CHECK(!rl_fg_tracks_ready(refresh * 3 / 2, refresh * 2, refresh));
        CHECK(rl_fg_tracks_ready(refresh * 3 / 2, refresh * 3 / 2, refresh));
    }
}

TEST(framegen_off_never_drops_a_game_frame_on_a_fixed_display)
{
    const int64_t mhz[] = { 165000, 164960, 144000, 120000, 60000 };
    const int64_t rates[] = { 60, 30, 28 };
    for (int i = 0; i < 5; i++)
        for (int r = 0; r < 3; r++) {
            int64_t refresh = 1000000000000ll / mhz[i], frame = 1000000000ll / rates[r];
            int64_t period = rl_fg_display_period(frame, refresh, 1, false);
            CHECK_EQ(period % refresh, 0);
            /* A cadence longer than the game's frame would drop game frames. */
            CHECK(period <= frame + frame / 200);
            int64_t next = 0, shown = 0, game = 600;
            for (int k = 1; k <= game; k++) {
                int64_t due[8];
                float phase[8];
                if (!period)
                    shown++;
                else if (rl_fg_grid(&next, k * frame, frame, period, due, phase))
                    shown++;
            }
            CHECK_EQ(shown, game);
        }
}

TEST(framegen_off_uses_a_divisor_only_within_half_a_percent)
{
    const int64_t frame = 20 * MS;
    CHECK_EQ(rl_fg_display_period(frame, 4975000, 1, false), 19900000);
    CHECK_EQ(rl_fg_display_period(frame, 4974999, 1, false), 0);
    CHECK_EQ(rl_fg_display_period(frame, 5025000, 1, false), 20100000);
    CHECK_EQ(rl_fg_display_period(frame, 5025001, 1, false), 0);
}

TEST(framegen_fixed_display_has_one_interval_across_game_frame_boundaries)
{
    const int64_t mhz[] = { 164960, 144000, 120000, 60000 };
    const int64_t frames[] = { 33333333, 22222222 };
    /* Without interpolation keep exact divisors only. With 2x choose the closest display rate. */
    const int ticks[4][2][2] = { { { 0, 3 }, { 0, 2 } }, { { 0, 2 }, { 0, 2 } },
                                 { { 4, 2 }, { 0, 2 } }, { { 2, 1 }, { 0, 1 } } };
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 2; j++)
            for (int fg = 0; fg < 2; fg++) {
                int64_t refresh = 1000000000000ll / mhz[i], frame = frames[j];
                int64_t period = rl_fg_period(frame, refresh, fg ? 2 : 1);
                CHECK_EQ(period, refresh * ticks[i][j][fg]);
                if (!period)
                    continue;
                int64_t next = 0, last = 0;
                for (int k = 1; k <= 300; k++) {
                    int64_t due[8];
                    float phase[8];
                    uint32_t n = rl_fg_grid(&next, frame * k, frame, period, due, phase);
                    CHECK(n <= (fg ? 3u : 1u));
                    for (uint32_t m = 0; m < n; m++) {
                        if (last)
                            CHECK_EQ(due[m] - last, period);
                        CHECK(phase[m] > 0 && phase[m] <= 1);
                        last = due[m];
                    }
                }
                CHECK(last > frame * 300 - period);
            }
    CHECK_EQ(rl_fg_period(33333333, 0, 2), 0);
}

TEST(framegen_sets_go_on_the_game_timeline_one_lead_late)
{
    int64_t due[8];
    int64_t frame = 16 * MS;
    CHECK_EQ(rl_fg_lead(frame, 1), 0);
    CHECK_EQ(rl_fg_lead(frame, 2), 8 * MS);
    CHECK_EQ(rl_fg_lead(frame, 4), 12 * MS);
    rl_fg_dues(100 * MS, 116 * MS, rl_fg_lead(frame, 2), 2, due);
    /* The made frame half way, the game's at its own time, both a lead later: the first is due when the game frame came. */
    CHECK_EQ(due[0], 116 * MS);
    CHECK_EQ(due[1], 124 * MS);
    rl_fg_dues(100 * MS, 116 * MS, rl_fg_lead(frame, 4), 4, due);
    CHECK_EQ(due[0], 116 * MS);
    CHECK_EQ(due[1], 120 * MS);
    CHECK_EQ(due[2], 124 * MS);
    CHECK_EQ(due[3], 128 * MS);
    /* A late game frame (20 ms after the one before) moves on its own timeline: its frames stay 5 ms apart. */
    rl_fg_dues(100 * MS, 120 * MS, rl_fg_lead(frame, 4), 4, due);
    CHECK_EQ(due[1] - due[0], 5 * MS);
    CHECK(due[0] >= 117 * MS);
}

TEST(framegen_smooths_the_frame_time)
{
    CHECK_EQ(rl_fg_smooth(0, 16 * MS), 16 * MS);
    CHECK_EQ(rl_fg_smooth(16 * MS, 24 * MS), 17 * MS);
    CHECK_EQ(rl_fg_smooth(16 * MS, 1 * MS), 16 * MS - 14 * MS / 8);
    CHECK_EQ(rl_fg_smooth(16 * MS, 900 * MS), 16 * MS + 84 * MS / 8);
}

TEST(framegen_makes_one_frame_per_game_frame_with_no_other_interpolator_left)
{
    /* FidelityFX Frame Interpolation makes the frame half-way only; RELIFT_FG_LEGACY no longer picks another. */
    setenv("RELIFT_FG_LEGACY", "1", 1);
    CHECK_EQ(rl_fg_most(), 2u);
    unsetenv("RELIFT_FG_LEGACY");
    CHECK_EQ(rl_fg_most(), 2u);
}

/* A row major view-projection: projection (focal lengths, depth row a, b, w = view z) times a view that turns about
 * y by 30 degrees and moves. */
static void view_projection(float fx, float fy, float a, float b, float out[16])
{
    const float c = cosf(0.5235988f), s = sinf(0.5235988f);
    const float view[16] = { c, 0, s, 3, 0, 1, 0, -2, -s, 0, c, 7, 0, 0, 0, 1 };
    const float proj[16] = { fx, 0, 0, 0, 0, fy, 0, 0, 0, 0, a, b, 0, 0, 1, 0 };
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            out[r * 4 + k] = 0;
            for (int j = 0; j < 4; j++)
                out[r * 4 + k] += proj[r * 4 + j] * view[j * 4 + k];
        }
}

static bool near4(const float *a, const float *b, float tol)
{
    for (int i = 0; i < 16; i++)
        if (fabsf(a[i] - b[i]) > tol)
            return false;
    return true;
}

TEST(framegen_camera_takes_the_projection_out_of_a_view_projection)
{
    const float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    float vp[16];
    rl_fg_camera cam;
    /* Reversed infinite depth, 0 to 1, a pure rotation and move in the view. */
    view_projection(1.5f, 2.0f, 0.0f, 0.1f, vp);
    CHECK(rl_fg_camera_from(vp, id, false, &cam));
    const float want[16] = { 1.5f, 0, 0, 0, 0, 2.0f, 0, 0, 0, 0, 0, 0.1f, 0, 0, 1, 0 };
    CHECK(near4(cam.view_to_clip, want, 1e-5f));
    CHECK(near4(cam.clip_to_prev, id, 1e-6f));
    CHECK(near4(cam.prev_to_clip, id, 1e-6f));
    CHECK(fabsf(cam.near_plane - 0.1f) < 1e-5f);
    CHECK(cam.far_plane >= 1e6f);
    CHECK(fabsf(cam.fov_y - 2.0f * atanf(0.5f)) < 1e-5f);
    float prod[16] = { 0 };
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++)
            for (int j = 0; j < 4; j++)
                prod[r * 4 + k] += cam.view_to_clip[r * 4 + j] * cam.clip_to_view[j * 4 + k];
    CHECK(near4(prod, id, 1e-4f));
    /* A game whose clip depth runs from -1 to 1 (NVN's default): the depth row is read as 0 to 1. */
    const float n = 0.5f, f = 200.0f;
    view_projection(1.0f, 1.0f, (f + n) / (f - n), -2.0f * f * n / (f - n), vp);
    CHECK(rl_fg_camera_from(vp, id, true, &cam));
    CHECK(fabsf(cam.view_to_clip[10] - f / (f - n)) < 1e-4f);
    CHECK(fabsf(cam.view_to_clip[11] + f * n / (f - n)) < 1e-4f);
    CHECK(fabsf(cam.near_plane - n) < 1e-3f);
    CHECK(fabsf(cam.far_plane - f) < 0.1f);
    /* The reprojection of a clip space that is -1 to 1 deep is carried into the 0 to 1 one. */
    float re[16] = { 1, 0, 0, 0.1f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    CHECK(rl_fg_camera_from(vp, re, true, &cam));
    float back[16] = { 0 };
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++)
            for (int j = 0; j < 4; j++)
                back[r * 4 + k] += cam.clip_to_prev[r * 4 + j] * cam.prev_to_clip[j * 4 + k];
    CHECK(near4(back, id, 1e-4f));
    CHECK(fabsf(cam.clip_to_prev[3] - 0.1f) < 1e-5f);
    /* Not a perspective, or a singular reprojection: no camera. */
    CHECK(!rl_fg_camera_from(id, id, false, &cam));
    const float zero[16] = { 0 };
    view_projection(1.5f, 2.0f, 0.0f, 0.1f, vp);
    CHECK(!rl_fg_camera_from(vp, zero, false, &cam));
}
