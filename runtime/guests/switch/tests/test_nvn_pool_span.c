/**
 * @file test_nvn_pool_span.c
 * @brief Pool span waits (RELIFT_NVN_POOL_SPAN): a pool initialize or finalize waits for the queued items that may
 * reach its span, not for the whole queue.
 */
#include "nvn/nvn.h"
#include "nvn/nvn_async.h"
#include "nvn/nvn_module.h"
#include "nvn/nvn_priv.h"
#include "t.h"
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
    /* a ends during the wait, then b and c are the items ahead. Sleeps only set lower bounds: a loaded host can
     * start a late or stretch any of them, so the parts are checked against each other, not against a clock. */
    CHECK(w.running_ms > 0 && w.running_ms <= w.total_ms);
    CHECK(w.items_ms >= 90 && w.items_ms <= w.total_ms - w.running_ms + 1e-3);
    CHECK(w.gap_ms > -1e-3);
    CHECK(w.top[0].ms >= w.top[1].ms && !w.top[2].entry);
    CHECK(w.top[0].cmds == 2 && w.top[1].cmds == 2);
    CHECK((w.top[0].pos == 2 && w.top[1].pos == 1) || (w.top[0].pos == 1 && w.top[1].pos == 2));
    for (int k = 0; k < 2; k++)
        CHECK(w.top[k].ms >= (w.top[k].pos == 2 ? 80 : 10));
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

#define TRET 0x7000000ull

static uint64_t tcall(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[30] = TRET;
    return fn(c, t_mem());
}

/**
 * @brief Two textures registered as ids 300 (storage in the pool at storage) and 301 (storage in another pool), with
 * their objects at heap + 0x800 and + 0x900; the pool's guest span in *lo, *hi.
 */
static bool tex_span_setup(rl_ctx *c, uint64_t heap, uint64_t *lo, uint64_t *hi)
{
    uint64_t pool = heap, other = heap + 0x100, ta = heap + 0x800, tb = heap + 0x900;
    uint64_t storage = heap + 0x100000, storage2 = heap + 0x200000;
    if (!nvn_pool_make(pool, storage, 0x40000, 0x24) || !nvn_pool_make(other, storage2, 0x40000, 0x24))
        return false;
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 8, .height = 8, .depth = 1, .levels = 1, .flags = 1u << 4,
                       .stride = 32, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x1000 };
    if (!nvn_tex_layout(&d))
        return false;
    d.storage = storage + 0x1000;
    if (!nvn_texture_record(ta, &d, NULL))
        return false;
    d.pool = other;
    d.storage = storage2 + 0x1000;
    if (!nvn_texture_record(tb, &d, NULL))
        return false;
    uint64_t texpool = heap + 0x1800, view = 0;
    if (tcall(c, nvnh_nvnTexturePoolRegisterTexture, texpool, 300, ta, view) != TRET ||
        tcall(c, nvnh_nvnTexturePoolRegisterTexture, texpool, 301, tb, view) != TRET)
        return false;
    *lo = storage;
    *hi = storage + 0x40000;
    return true;
}

static void tex_span_teardown(rl_ctx *c, uint64_t heap)
{
    tcall(c, nvnh_nvnMemoryPoolFinalize, heap, 0, 0, 0);
    tcall(c, nvnh_nvnMemoryPoolFinalize, heap + 0x100, 0, 0, 0);
}

TEST(nvn_pool_span_texture_wait_skips_queued_work_on_other_textures)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), lo, hi;
    CHECK(tex_span_setup(c, heap, &lo, &hi));
    span_begin();
    /* texture 301 (storage in the other pool) bound and drawn with, then a draw */
    const uint64_t bind_rows[][4] = { { NVN_CMD_BIND_TEXTURE, 0, 0, 301 }, { NVN_CMD_DRAW_ARRAYS, 0, 0, 3 } };
    span_job a = { .ms = 30 }, b = { .ms = 300 }, d = { .ms = 300 };
    nvn_cmdset *sa = span_set(2, other_rows), *sb = span_set(2, bind_rows), *sd = span_set(1, draw_rows);
    CHECK(sa && sb && sd);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE + 6, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE + 6, sb));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &d, QUEUE + 6, sd));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", lo, hi, 0, &w);
    CHECK(w.narrow);
    CHECK(w.texture);
    CHECK(!atomic_load(&b.done));
    CHECK(!strcmp(w.ended_by, "none"));
    span_end();
    nvn_cmdset_release(sa);
    nvn_cmdset_release(sb);
    nvn_cmdset_release(sd);
    tex_span_teardown(c, heap);
}

static void record_draw_texture_span(rl_ctx *c, uint64_t heap, uint32_t id, const nvn_cmdset **set)
{
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t free_code = 0x9000000ull, dst = heap + 0x400, rect = heap + 0x3000, handle = 0;
    CHECK_EQ(h->start(h->user, &free_code), 0);
    rl_dispatch_view(c);
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferInitialize", (uint64_t[]){dst, heap}, 2, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferBeginRecording", &dst, 1, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferDrawTexture", (uint64_t[]){dst, id, rect, rect + 16}, 4, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferEndRecording", &dst, 1, &handle), RL_OK);
    *set = nvn_cmdset_acquire(handle);
}

static void draw_texture_span(bool target)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), lo, hi;
    CHECK(tex_span_setup(c, heap, &lo, &hi));
    const nvn_cmdset *rect = NULL;
    record_draw_texture_span(c, heap, target ? 301 : 300 | (5u << 20), &rect);
    CHECK(rect);
    span_begin();
    const uint64_t target_rows[][4] = { { NVN_CMD_SET_RENDER_TARGETS, 0, 0, 0 } };
    nvn_cmdset *first = span_set(target ? 1 : 2, target ? target_rows : other_rows);
    nvn_cmdset *last = span_set(2, other_rows);
    CHECK(first && last);
    if (target)
        first->cmds[0].x[4] = heap + 0x800;
    span_job before = { .ms = 40 }, setup = { .ms = 40 }, draw = { .ms = 60 }, after = { .ms = 300 };
    if (target)
        CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &before, QUEUE, last));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &setup, QUEUE, first));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &draw, QUEUE, rect));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &after, target ? QUEUE + 1 : QUEUE, last));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", lo, hi, 0, &w);
    bool found = atomic_load(&draw.done), extra = atomic_load(&after.done);
    span_end();
    nvn_cmdset_release(first);
    nvn_cmdset_release(rect);
    nvn_cmdset_release(last);
    tex_span_teardown(c, heap);
    CHECK(w.narrow && w.texture && found && !extra);
    CHECK(!strcmp(w.ended_by, target ? "carried" : "named"));
}

TEST(nvn_draw_texture_span_confines_explicit_sampled_source)
{
    draw_texture_span(false);
}

TEST(nvn_draw_texture_span_identifies_active_render_target)
{
    draw_texture_span(true);
}

TEST(nvn_pool_span_texture_wait_waits_for_work_binding_a_texture_in_the_span)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), lo, hi;
    CHECK(tex_span_setup(c, heap, &lo, &hi));
    span_begin();
    /* texture 300 (storage in the span) bound in one set, drawn with in the next; then other work */
    const uint64_t bind_rows[][4] = { { NVN_CMD_BIND_TEXTURE, 0, 0, 300 | 5u << 20 } };
    span_job a = { .ms = 30 }, b = { .ms = 40 }, d = { .ms = 60 }, e = { .ms = 300 };
    nvn_cmdset *sa = span_set(2, other_rows), *sb = span_set(1, bind_rows), *sd = span_set(1, draw_rows);
    nvn_cmdset *se = span_set(2, other_rows);
    CHECK(sa && sb && sd && se);
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &a, QUEUE + 7, sa));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &b, QUEUE + 7, sb));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &d, QUEUE + 7, sd));
    CHECK(nvn_async_post_submit("nvnQueueSubmitCommands", span_job_run, &e, QUEUE + 8, se));
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolInitialize", lo, hi, 0, &w);
    CHECK(w.narrow);
    CHECK(w.texture);
    CHECK(atomic_load(&b.done));
    /* the draw runs with the bound texture: carried */
    CHECK(atomic_load(&d.done));
    CHECK(!strcmp(w.ended_by, "carried"));
    CHECK(!atomic_load(&e.done));
    span_end();
    nvn_cmdset_release(sa);
    nvn_cmdset_release(sb);
    nvn_cmdset_release(sd);
    nvn_cmdset_release(se);
    tex_span_teardown(c, heap);
}

TEST(nvn_pool_span_wait_keeps_the_full_drain_for_descriptor_spans)
{
    span_begin();
    nvn_span_indirect(NVN_IND_DESCRIPTORS, 0x80000, 0x81000);
    nvn_span_wait w;
    nvn_async_wait_span("nvnMemoryPoolFinalize", 0x80800, 0x90000, 0, &w);
    CHECK(!w.narrow);
    span_end();
}

TEST(nvn_pool_span_a_built_address_reader_is_wide)
{
    /* a program whose only reach past its binds is loads through built addresses: a pending read of a span being
     * finalized reads freed pages, so its draws and dispatches must be waited for */
    nvn_iface_rec recs[1] = { { .kind = NVN_IFACE_GLOBAL_MEMORY } };
    nvn_module m;
    memset(&m, 0, sizeof m);
    m.recs = recs;
    m.nrecs = 1;
    CHECK(nvn_span_module_wide(&m));
    recs[0].kind = NVN_IFACE_TEXTURE;
    recs[0].bank = 2;
    CHECK(!nvn_span_module_wide(&m));
    m.global_store = true;
    CHECK(nvn_span_module_wide(&m));
}

enum { LOAD_UBO = 2, LOAD_SSBO = 3, FIXED_LO = -12, FIXED_HI = -5,
       ROW_STEP = 96, LANE_STEP = 24, ELEMENT_LO = 8, ELEMENT_HI = 15 };
static const uint32_t span_load_dims[6] = { 1, 3, 1, 4, 1, 1 };

/** @brief Eight bytes before a fixed base, and eight payload bytes per element of a strided 2D array. */
static void span_loads(nvn_span_load ld[2])
{
    memset(ld, 0, 2 * sizeof *ld);
    ld[0] = (nvn_span_load){ .from = NVN_SPAN_LOAD_UBO, .slot = LOAD_UBO, .lo = FIXED_LO, .hi = FIXED_HI };
    const nvn_iface_rec a[5] = {
        { NVN_IFACE_LOAD_AFFINE, 0x50u, ELEMENT_LO, ELEMENT_LO },
        { NVN_IFACE_LOAD_AFFINE, 0x10050u, ELEMENT_LO, ELEMENT_HI },
        { NVN_IFACE_LOAD_AFFINE, 0x20050u, 0, ROW_STEP },
        { NVN_IFACE_LOAD_AFFINE, 0x30050u, 0, LANE_STEP },
        { NVN_IFACE_LOAD_AFFINE, 0x40050u, 0, 0 },
    };
    ld[1] = (nvn_span_load){ .from = NVN_SPAN_LOAD_STORAGE, .slot = LOAD_SSBO, .affine = true };
    memcpy(ld[1].recs, a, sizeof a);
}

TEST(nvn_pool_span_a_ranged_load_outside_the_span_is_not_waited_for)
{
    nvn_span_load ld[2];
    span_loads(ld);
    uint64_t ubo[NVN_UBO_SLOTS] = { 0 }, ssbo[NVN_STORAGE_SLOTS] = { 0 }, lo = SPAN_LO, hi = SPAN_HI;
    ubo[LOAD_UBO] = hi + 0x1000;
    ssbo[LOAD_SSBO] = hi + 0x2000;
    CHECK(nvn_span_loads_clear(ld, 2, ubo, ~0u, ssbo, ~0u, span_load_dims, &lo, &hi, 1));
}

TEST(nvn_pool_span_a_ranged_load_inside_the_span_is_waited_for)
{
    nvn_span_load ld[2];
    span_loads(ld);
    uint64_t ubo[NVN_UBO_SLOTS] = { 0 }, ssbo[NVN_STORAGE_SLOTS] = { 0 }, lo = SPAN_LO, hi = SPAN_HI;
    /* The inclusive fixed range ends one byte before the span, then overlaps by one byte. */
    ubo[LOAD_UBO] = lo + (-FIXED_HI - 1);
    ssbo[LOAD_SSBO] = hi + 0x2000;
    CHECK(nvn_span_loads_clear(ld, 2, ubo, ~0u, ssbo, ~0u, span_load_dims, &lo, &hi, 1));
    ubo[LOAD_UBO]++;
    CHECK(!nvn_span_loads_clear(ld, 2, ubo, ~0u, ssbo, ~0u, span_load_dims, &lo, &hi, 1));
    ubo[LOAD_UBO]--;
    /* The last payload at row 2, lane 3 has the same touching/overlap boundary. */
    ssbo[LOAD_SSBO] = lo - (2 * ROW_STEP + 3 * LANE_STEP + ELEMENT_HI + 1);
    CHECK(nvn_span_loads_clear(ld, 2, ubo, ~0u, ssbo, ~0u, span_load_dims, &lo, &hi, 1));
    ssbo[LOAD_SSBO]++;
    CHECK(!nvn_span_loads_clear(ld, 2, ubo, ~0u, ssbo, ~0u, span_load_dims, &lo, &hi, 1));
}

TEST(nvn_pool_span_a_load_whose_base_the_gpu_may_write_stays_wide)
{
    nvn_span_load ld[2];
    span_loads(ld);
    uint64_t ubo[NVN_UBO_SLOTS] = { 0 }, ssbo[NVN_STORAGE_SLOTS] = { 0 }, lo = SPAN_LO, hi = SPAN_HI;
    ubo[LOAD_UBO] = hi + 0x1000;
    ssbo[LOAD_SSBO] = hi + 0x2000;
    /* after a deferred bind the slot's address is read at the replay from guest memory the GPU may write: unknown */
    CHECK(!nvn_span_loads_clear(ld, 2, ubo, ~(1u << LOAD_UBO), ssbo, ~0u, span_load_dims, &lo, &hi, 1));
    CHECK(!nvn_span_loads_clear(ld, 2, ubo, ~0u, ssbo, ~(1u << LOAD_SSBO), span_load_dims, &lo, &hi, 1));
    /* an indirect dispatch (counts in GPU memory): no affine range */
    CHECK(!nvn_span_loads_clear(ld, 2, ubo, ~0u, ssbo, ~0u, NULL, &lo, &hi, 1));
    /* a load the translator could not bound (a base loaded from memory, or a c[1] word): the program is wide */
    nvn_iface_rec recs[1] = { { .kind = NVN_IFACE_GLOBAL_MEMORY, .bank = 0 } };
    nvn_module m;
    memset(&m, 0, sizeof m);
    m.recs = recs;
    m.nrecs = 1;
    CHECK(!nvn_loads_ranged(&m));
    recs[0].bank = 1;
    CHECK(nvn_loads_ranged(&m));
}
