/**
 * @file test_nvn_drain_why.c
 * @brief RELIFT_NVN_DRAIN_WHY: each wait made for the guest records the rule that forced it.
 */
#include "nvn/nvn_async.h"
#include "tc.h"

#include <string.h>
#include <time.h>

static void why_slow_item(void *arg)
{
    (void)arg;
    struct timespec ts = { 0, 20 * 1000 * 1000 };
    nanosleep(&ts, NULL);
}

TEST(nvn_drain_why_names_the_queued_range_and_command)
{
    nvn_render_thread_force(0);
    nvn_why_force(0);
    nvn_async_range r[2] = { { 0x10000, 0x11000, 2 }, { 0x40000, 0x48000, 7 } };
    CHECK(nvn_async_post_ranges("nvnQueueSubmitCommands", why_slow_item, NULL, r, 2));
    nvn_why_proc("nvnMemoryPoolInitialize");
    CHECK(nvn_why_object(0x47000, 0x2000));
    nvn_async_drain();
    nvn_why_rec rec;
    CHECK(nvn_why_last(&rec));
    CHECK_EQ((int)rec.kind, (int)NVN_WHY_RANGE);
    CHECK_EQ(rec.lo, 0x40000ull);
    CHECK_EQ(rec.hi, 0x48000ull);
    CHECK_EQ(rec.cmd, 7ll);
    CHECK(rec.what && !strcmp(rec.what, "nvnQueueSubmitCommands"));
    CHECK(rec.proc && !strcmp(rec.proc, "nvnMemoryPoolInitialize"));
    CHECK(rec.wait_ns > 1000000ull);
    CHECK_EQ(rec.queued, 1u);
    nvn_why_force(-1);
    nvn_render_thread_force(-1);
}

TEST(nvn_drain_why_labels_a_drain_with_no_rule_unconditional)
{
    nvn_render_thread_force(0);
    nvn_why_force(0);
    CHECK(nvn_async_post_at("nvnQueuePresentTexture", why_slow_item, NULL));
    /* a range no queued item names leaves no reason */
    nvn_why_proc("nvnTexturePoolInitialize");
    CHECK(!nvn_why_object(0x900000, 0x1000));
    nvn_async_drain();
    nvn_why_rec rec;
    CHECK(nvn_why_last(&rec));
    CHECK_EQ((int)rec.kind, (int)NVN_WHY_UNCOND);
    CHECK(rec.proc && !strcmp(rec.proc, "nvnTexturePoolInitialize"));
    CHECK(rec.oldest && !strcmp(rec.oldest, "nvnQueuePresentTexture"));
    CHECK(rec.wait_ns > 1000000ull);
    nvn_why_force(-1);
    nvn_render_thread_force(-1);
}
