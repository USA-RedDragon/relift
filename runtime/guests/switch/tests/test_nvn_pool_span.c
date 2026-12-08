/**
 * @file test_nvn_pool_span.c
 * @brief Pool span waits (RELIFT_NVN_POOL_SPAN): a pool initialize or finalize waits for the queued items that may
 * reach its span, not for the whole queue.
 */
#include "nvn/nvn_async.h"
#include "nvn/nvn_priv.h"
#include "tc.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SPAN_LO 0x40000ull
#define SPAN_HI 0x48000ull
#define QUEUE 0x7000ull

typedef struct span_job {
    int ms;
    atomic_int done;
} span_job;

static void span_job_run(void *arg)
{
    span_job *j = arg;
    struct timespec ts = { 0, (long)j->ms * 1000 * 1000 };
    nanosleep(&ts, NULL);
    atomic_store(&j->done, 1);
}

/** @brief A command set of n commands (op, x[1], x[2], x[3]) per row, held once by the test. */
static nvn_cmdset *span_set(uint32_t n, const uint64_t (*rows)[4])
{
    nvn_cmdset *s = calloc(1, sizeof *s + n * sizeof(nvn_cmd));
    if (!s)
        return NULL;
    atomic_init(&s->refs, 1);
    s->n = n;
    for (uint32_t i = 0; i < n; i++) {
        s->cmds[i].op = (uint32_t)rows[i][0];
        s->cmds[i].x[1] = rows[i][1];
        s->cmds[i].x[2] = rows[i][2];
        s->cmds[i].x[3] = rows[i][3];
    }
    return s;
}

/* a uniform buffer at an address outside the span, then a draw */
static const uint64_t other_rows[][4] = { { NVN_CMD_BIND_UNIFORM_BUFFER, 0, 0, 0x900000 }, { NVN_CMD_DRAW_ARRAYS, 0, 0, 3 } };
/* a uniform buffer inside the span, then a draw */
static const uint64_t named_rows[][4] = { { NVN_CMD_BIND_UNIFORM_BUFFER, 0, 0, SPAN_LO + 0x1000 }, { NVN_CMD_DRAW_ARRAYS, 0, 0, 3 } };
/* only a draw: it runs with whatever the queue has bound */
static const uint64_t draw_rows[][4] = { { NVN_CMD_DRAW_ARRAYS, 0, 0, 3 } };
/* a compute program the replay has not met (not a program object here), then a dispatch */
static const uint64_t wide_rows[][4] = { { NVN_CMD_BIND_PROGRAM, 0x123450, 1u << 5, 0 }, { NVN_CMD_DISPATCH_COMPUTE, 1, 1, 1 } };

static void span_begin(void)
{
    nvn_render_thread_force(0);
    nvn_pool_span_force(1);
}

static void span_end(void)
{
    nvn_async_drain();
    nvn_pool_span_force(-1);
    nvn_render_thread_force(-1);
}

TEST(nvn_pool_span_wait_skips_queued_work_on_other_spans)
{
    span_begin();
    span_job a = { .ms = 50 }, b = { .ms = 300 };
    nvn_cmdset *sa = span_set(2, other_rows), *sb = span_set(2, other_rows);
    CHECK(sa && sb);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE, sb));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", SPAN_LO, SPAN_HI, 0, &w);
    CHECK(w.narrow);
    /* the running item is waited for (the queue state it leaves); the queued one on another span is not */
    CHECK(!atomic_load(&b.done));
    CHECK_EQ(w.upto, 0ull);
    CHECK(!strcmp(w.ended_by, "none"));
    span_end();
    CHECK(atomic_load(&b.done));
    nvn_cmdset_release(sa);
    nvn_cmdset_release(sb);
}

TEST(nvn_pool_span_wait_waits_for_queued_work_naming_the_span)
{
    span_begin();
    span_job a = { .ms = 20 }, b = { .ms = 60 }, c = { .ms = 60 }, d = { .ms = 300 };
    nvn_cmdset *sa = span_set(2, other_rows), *sb = span_set(2, named_rows), *sc = span_set(2, other_rows);
    CHECK(sa && sb && sc);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE, sb));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &c, QUEUE, sc));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolInitialize", SPAN_LO, SPAN_HI, 0, &w);
    CHECK(w.narrow);
    CHECK(atomic_load(&b.done));
    /* c draws after b bound the span on the same queue: the binding it inherits names the span */
    CHECK(atomic_load(&c.done));
    CHECK(!strcmp(w.ended_by, "carried"));
    CHECK_EQ(w.named, 1u);
    CHECK_EQ(w.carried, 1u);
    span_end();

    /* the same with a set that names the span last, and work after it on another queue */
    span_begin();
    atomic_store(&a.done, 0);
    atomic_store(&b.done, 0);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE, sb));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &d, QUEUE + 1, sc));
    nvn_async_wait_span("nvnMemoryPoolInitialize", SPAN_LO, SPAN_HI, 0, &w);
    CHECK(w.narrow);
    CHECK(atomic_load(&b.done));
    CHECK(!atomic_load(&d.done));
    CHECK(!strcmp(w.ended_by, "named"));
    span_end();
    nvn_cmdset_release(sa);
    nvn_cmdset_release(sb);
    nvn_cmdset_release(sc);
}

TEST(nvn_pool_span_wait_says_where_its_time_went)
{
    span_begin();
    span_job a = { .ms = 30 }, b = { .ms = 10 }, c = { .ms = 80 };
    nvn_cmdset *sa = span_set(2, other_rows), *sb = span_set(2, other_rows), *sc = span_set(2, named_rows);
    CHECK(sa && sb && sc);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE + 4, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE + 4, sb));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &c, QUEUE + 4, sc));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", SPAN_LO, SPAN_HI, 0, &w);
    CHECK(atomic_load(&c.done));
    /* a runs at the call, then b and c are the items ahead: c is the longest */
    CHECK(w.running_ms > 5 && w.running_ms < 40);
    CHECK(w.items_ms >= 85 && w.items_ms < 140);
    CHECK(w.top[0].ms >= 75 && w.top[0].pos == 2 && w.top[0].cmds == 2);
    CHECK(w.top[1].ms >= 8 && w.top[1].pos == 1);
    CHECK(w.gap_ms > -1 && w.gap_ms < 15);
    span_end();
    nvn_cmdset_release(sa);
    nvn_cmdset_release(sb);
    nvn_cmdset_release(sc);
}

TEST(nvn_pool_span_wait_waits_for_a_wide_item)
{
    span_begin();
    span_job a = { .ms = 20 }, b = { .ms = 60 }, c = { .ms = 300 };
    nvn_cmdset *sa = span_set(2, other_rows), *sb = span_set(2, wide_rows), *sc = span_set(1, draw_rows);
    CHECK(sa && sb && sc);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE, sb));
    /* a draw after it: the wide program is a compute one, so the draw does not count as wide */
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &c, QUEUE, sc));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", SPAN_LO, SPAN_HI, 0, &w);
    CHECK(w.narrow);
    CHECK(atomic_load(&b.done));
    CHECK(!atomic_load(&c.done));
    CHECK(!strcmp(w.ended_by, "wide"));
    CHECK_EQ(w.wide, 1u);
    span_end();
    nvn_cmdset_release(sa);
    nvn_cmdset_release(sb);
    nvn_cmdset_release(sc);
}

TEST(nvn_pool_span_wait_waits_only_for_binds_of_code_in_a_code_span)
{
    span_begin();
    /* program code at 0xc0000 (a code pool): one queued set binds a program whose code is there, a later one another */
    nvn_span_indirect(NVN_IND_CODE, 0xc0000, 0xc1000);
    CHECK(nvn_program_test_make(0x5100, 0xc0400));
    CHECK(nvn_program_test_make(0x5200, 0x900400));
    const uint64_t in_rows[][4] = { { NVN_CMD_BIND_PROGRAM, 0x5100, 1u << 0, 0 } };
    const uint64_t out_rows[][4] = { { NVN_CMD_BIND_PROGRAM, 0x5200, 1u << 0, 0 } };
    span_job a = { .ms = 20 }, b = { .ms = 60 }, c = { .ms = 300 };
    nvn_cmdset *sa = span_set(2, other_rows), *sb = span_set(1, in_rows), *sc = span_set(1, out_rows);
    CHECK(sa && sb && sc);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE + 2, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE + 2, sb));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &c, QUEUE + 3, sc));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", 0xc0000, 0xc1000, 0, &w);
    CHECK(w.narrow);
    CHECK(atomic_load(&b.done));
    CHECK(!atomic_load(&c.done));
    CHECK(!strcmp(w.ended_by, "named"));
    span_end();
    nvn_cmdset_release(sa);
    nvn_cmdset_release(sb);
    nvn_cmdset_release(sc);
}

TEST(nvn_pool_span_wait_keeps_the_full_drain_for_texture_spans)
{
    span_begin();
    nvn_span_indirect(NVN_IND_TEXTURE, 0x80000, 0x81000);
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", 0x80800, 0x90000, 0, &w);
    CHECK(!w.narrow);
    span_end();
}
