/**
 * @file test_nvn_drain_why.c
 * @brief RELIFT_NVN_DRAIN_WHY: each wait made for the guest records the rule that forced it.
 */
#include "nvn/nvn_async.h"
#include "tc.h"

#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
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
static atomic_int drain_scope_a, drain_scope_b, drain_scope_seen_a, drain_scope_seen_b;

static void drain_scope_item(void *arg)
{
    atomic_int *done = arg;
    struct timespec ts = { 0, (done == &drain_scope_a ? 100 : 300) * 1000 * 1000 };
    nanosleep(&ts, NULL);
    atomic_store(done, 1);
}

static void *drain_scope_thread(void *arg)
{
    (void)arg;
    nvn_async_drain();
    atomic_store(&drain_scope_seen_a, atomic_load(&drain_scope_a));
    atomic_store(&drain_scope_seen_b, atomic_load(&drain_scope_b));
    return NULL;
}

TEST(nvn_drain_waits_for_items_posted_before_it_not_after)
{
    nvn_render_thread_force(0);
    atomic_store(&drain_scope_a, 0);
    atomic_store(&drain_scope_b, 0);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", drain_scope_item, &drain_scope_a));
    pthread_t th;
    CHECK(pthread_create(&th, NULL, drain_scope_thread, NULL) == 0);
    struct timespec ts = { 0, 30 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    /* posted by another thread while the drain waits: the drain must not wait for it */
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", drain_scope_item, &drain_scope_b));
    pthread_join(th, NULL);
    CHECK(atomic_load(&drain_scope_seen_a));
    CHECK(!atomic_load(&drain_scope_seen_b));
    nvn_async_drain();
    CHECK(atomic_load(&drain_scope_b));
    nvn_render_thread_force(-1);
}


/* Span checks: an item that resolves an address in the span is named; one that resolves only other bytes is not. */
static void span_touch_item(void *arg)
{
    uint64_t at = (uint64_t)(uintptr_t)arg;
    struct timespec ts = { 0, 5 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    nvn_span_cmd(7);
    nvn_span_touch(at, 0x100);
}

static void span_wide_item(void *arg)
{
    (void)arg;
    nvn_span_wide(true, false, false);
}

TEST(nvn_span_check_names_the_item_that_touched_the_span)
{
    nvn_render_thread_force(0);
    nvn_why_force(0);
    nvn_span_force(1);
    nvn_async_drain();
    uint64_t before = nvn_async_posted();
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", span_touch_item, (void *)(uintptr_t)0x900000));
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", span_touch_item, (void *)(uintptr_t)0x40100));
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", span_wide_item, NULL));
    nvn_span_check_begin("nvnMemoryPoolFinalize", 0x40000, 0x48000);
    nvn_async_drain();
    nvn_span_check_end();
    nvn_span_result r;
    CHECK(nvn_span_last(&r));
    CHECK_EQ(r.hits, 1u);
    CHECK_EQ(r.first_seq, before + 2);
    CHECK_EQ(r.first_op, 7u);
    CHECK_EQ(r.wide, 1u);
    CHECK(r.items >= 2u);
    /* nothing in the span: no hit */
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", span_touch_item, (void *)(uintptr_t)0x900000));
    nvn_span_check_begin("nvnMemoryPoolInitialize", 0x40000, 0x48000);
    nvn_async_drain();
    nvn_span_check_end();
    CHECK(nvn_span_last(&r));
    CHECK_EQ(r.hits, 0u);
    CHECK_EQ(r.first_seq, 0ull);
    nvn_span_force(-1);
    nvn_why_force(-1);
    nvn_render_thread_force(-1);
}
