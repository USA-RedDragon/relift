/**
 * @file test_frame.c
 * @brief The measured frame time (relift/frame.h) and the published pads (relift/pad.h).
 */
#include "runner.h"

#include <relift/frame.h>
#include <relift/pad.h>
#include <relift/settings.h>

#include <pthread.h>

static uint64_t g_now;

static uint64_t fake_clock(void) { return g_now; }

static void fresh(void)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_frame_reset();
}

TEST(frame_seconds_before_a_frame_is_one_cap_period)
{
    fresh();
    CHECK_EQ(rl_frame_seconds() == 1.0f / 60.0f, 1);
    CHECK_EQ(rl_frame_count(), 0);
    CHECK_EQ(rl_settings_set("video.frame_cap", "144"), RL_SETTING_OK);
    rl_frame_reset();
    CHECK_EQ(rl_frame_seconds() == 1.0f / 144.0f, 1);
    CHECK_EQ(rl_settings_set("video.frame_cap", "10"), RL_SETTING_INVALID);
    fresh();
}

TEST(frame_seconds_is_the_time_between_the_last_two_frames)
{
    fresh();
    rl_set_guest_clock(fake_clock);
    g_now = 5000000000ull;
    CHECK_EQ(rl_time_seconds() == 5.0, 1);
    rl_frame_presented();
    CHECK_EQ(rl_frame_count(), 1);
    CHECK_EQ(rl_frame_seconds() == 1.0f / 60.0f, 1);
    g_now += 33333333;
    rl_frame_presented();
    CHECK(rl_frame_seconds() > 0.0333f && rl_frame_seconds() < 0.0334f);
    g_now += 8000000;
    rl_frame_presented();
    CHECK(rl_frame_seconds() > 0.00799f && rl_frame_seconds() < 0.00801f);
    CHECK_EQ(rl_frame_count(), 3);
    rl_frame_reset();
    CHECK_EQ(rl_frame_count(), 0);
    CHECK_EQ(rl_frame_seconds() == 1.0f / 60.0f, 1);
    rl_set_guest_clock(NULL);
}

static volatile int g_stop;

static void *writer(void *arg)
{
    (void)arg;
    for (uint32_t i = 1; !g_stop; i++) {
        float v = (float)(i % 1000) / 1000.0f;
        rl_pad_state s = { true, i & RL_PAD_ALL, v, v, v, v };
        rl_pad_publish(2, &s);
    }
    return NULL;
}

TEST(pad_reads_are_whole_snapshots)
{
    rl_pad_state none = rl_pad_read(3);
    CHECK_EQ(none.connected, 0);
    CHECK_EQ(none.buttons, 0);
    CHECK_EQ(rl_pad_read(RL_PAD_PLAYERS).connected, 0);
    rl_pad_state s = { true, RL_PAD_A | RL_PAD_ZL | 0x10000u, -1.0f, 0.5f, 0.25f, 1.0f };
    rl_pad_publish(0, &s);
    rl_pad_state r = rl_pad_read(0);
    CHECK(r.connected);
    CHECK_EQ(r.buttons, RL_PAD_A | RL_PAD_ZL);
    CHECK_EQ(r.lx == -1.0f && r.ly == 0.5f && r.rx == 0.25f && r.ry == 1.0f, 1);
    pthread_t t;
    g_stop = 0;
    CHECK_EQ(pthread_create(&t, NULL, writer, NULL), 0);
    int torn = 0;
    for (int i = 0; i < 200000; i++) {
        rl_pad_state p = rl_pad_read(2);
        if (p.connected && (p.lx != p.ly || p.lx != p.rx || p.lx != p.ry))
            torn++;
    }
    g_stop = 1;
    pthread_join(t, NULL);
    CHECK_EQ(torn, 0);
}
