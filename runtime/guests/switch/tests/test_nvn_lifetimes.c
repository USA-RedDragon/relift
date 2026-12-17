/**
 * @file test_nvn_lifetimes.c
 * @brief Object lifetimes and the replay worker: a program's or sampler's finalize reaches queued replay only after
 * the work queued before it (which still finds the object) and the game waits for none of it; an initialize waits only
 * when an object still lives at its address; a program's stages change without a wait until a bind of it is recorded;
 * a pool's finalize returns after the work queued before it.
 */
#include "nvn/nvn_async.h"
#include "nvn/nvn_priv.h"
#include "tc.h"

#include <stdatomic.h>
#include <time.h>

#define RET 0x7000000ull
#define SLOW_MS 150

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[30] = RET;
    return fn(c, t_mem());
}

static int64_t ms_since(int64_t t0) { return (rl_clock_ns() - t0) / 1000000; }

/** @brief A queued replay item: sleeps, then looks the object up by address as replay does. */
typedef struct lookup {
    uint64_t addr;
    uint32_t kind;
    atomic_int found;
} lookup;

static void lookup_item(void *arg)
{
    lookup *l = arg;
    struct timespec ts = { 0, SLOW_MS * 1000 * 1000 };
    nanosleep(&ts, NULL);
    atomic_store(&l->found, nvn_obj_get(l->addr, l->kind) ? 1 : 2);
}

static void slow_item(void *arg)
{
    (void)arg;
    struct timespec ts = { 0, SLOW_MS * 1000 * 1000 };
    nanosleep(&ts, NULL);
}

/** @brief Finalizes obj (kind) behind a queued item that looks it up: the item still finds it, the call returns at once. */
static void finalize_behind_lookup(rl_ctx *c, nvn_proc_fn *fin, uint64_t obj, uint32_t kind)
{
    static lookup l;
    l.addr = obj;
    l.kind = kind;
    atomic_store(&l.found, 0);
    CHECK(nvn_obj_get(obj, kind) != NULL);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", lookup_item, &l));
    int64_t t0 = rl_clock_ns();
    CHECK_EQ(call(c, fin, obj, 0, 0), RET);
    CHECK(ms_since(t0) < SLOW_MS / 2);
    nvn_async_drain();
    CHECK_EQ(atomic_load(&l.found), 1);
    CHECK(nvn_obj_get(obj, kind) == NULL);
}

TEST(nvn_program_finalize_reaches_queued_replay_after_the_work_before_it)
{
    rl_ctx *c = t_boot(NULL);
    nvn_render_thread_force(0);
    uint64_t prog = t_heap(c, 0x1000);
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, prog, 0, 0), RET);
    finalize_behind_lookup(c, nvnh_nvnProgramFinalize, prog, NVN_PROGRAM);
    nvn_render_thread_force(-1);
}

TEST(nvn_program_initialize_waits_only_for_a_program_still_at_its_address)
{
    rl_ctx *c = t_boot(NULL);
    nvn_render_thread_force(0);
    uint64_t a = t_heap(c, 0x1000), b = t_heap(c, 0x1000);
    /* unrelated queued work: a fresh address does not wait for it */
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", slow_item, NULL));
    int64_t t0 = rl_clock_ns();
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, a, 0, 0), RET);
    CHECK(ms_since(t0) < SLOW_MS / 2);
    CHECK(nvn_async_pending() > 0);
    nvn_async_drain();
    /* made again while its queued free has not run: waits for it, and the new program survives that free */
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, b, 0, 0), RET);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", slow_item, NULL));
    CHECK_EQ(call(c, nvnh_nvnProgramFinalize, b, 0, 0), RET);
    t0 = rl_clock_ns();
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, b, 0, 0), RET);
    CHECK(ms_since(t0) >= SLOW_MS / 2);
    CHECK_EQ(nvn_async_pending(), 0u);
    CHECK(nvn_obj_get(b, NVN_PROGRAM) != NULL);
    call(c, nvnh_nvnProgramFinalize, a, 0, 0);
    call(c, nvnh_nvnProgramFinalize, b, 0, 0);
    nvn_render_thread_force(-1);
}

TEST(nvn_sampler_finalize_reaches_queued_replay_after_the_work_before_it)
{
    rl_ctx *c = t_boot(NULL);
    nvn_render_thread_force(0);
    uint64_t s = t_heap(c, 0x1000);
    /* nvnSamplerInitialize's object (the driver call it makes first needs a booted driver) */
    nvn_obj *o = nvn_obj_new(s, NVN_SAMPLER, 256);
    CHECK(o && nvn_obj_publish(o));
    finalize_behind_lookup(c, nvnh_nvnSamplerFinalize, s, NVN_SAMPLER);
    nvn_render_thread_force(-1);
}

TEST(nvn_pool_finalize_returns_after_the_work_queued_before_it)
{
    rl_ctx *c = t_boot(NULL);
    nvn_render_thread_force(0);
    uint64_t heap = t_heap(c, 0x200000), pool = heap, storage = heap + 0x100000;
    CHECK(nvn_pool_make(pool, storage, 0x40000, 0x18c));
    static lookup l;
    l.addr = pool;
    l.kind = NVN_POOL;
    atomic_store(&l.found, 0);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", lookup_item, &l));
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolFinalize, pool, 0, 0), RET);
    /* the pages go back to the game when it returns: the work queued before it ran, with the pool there */
    CHECK_EQ(atomic_load(&l.found), 1);
    CHECK_EQ(nvn_async_pending(), 0u);
    CHECK(nvn_obj_get(pool, NVN_POOL) == NULL);
    nvn_render_thread_force(-1);
}

TEST(nvn_program_set_shaders_waits_only_once_a_bind_of_it_was_recorded)
{
    rl_ctx *c = t_boot(NULL);
    nvn_render_thread_force(0);
    uint64_t prog = t_heap(c, 0x1000);
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, prog, 0, 0), RET);
    /* nothing bound it: queued work cannot read its stages, so it does not wait */
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", slow_item, NULL));
    int64_t t0 = rl_clock_ns();
    call(c, nvnh_nvnProgramSetShaders, prog, 0, 0);
    CHECK(ms_since(t0) < SLOW_MS / 2);
    CHECK(nvn_async_pending() > 0);
    nvn_async_drain();
    /* a bind of it recorded: the queued work that may replay it finishes before its stages change */
    nvn_program_bound(prog);
    CHECK(nvn_async_post_at("nvnQueueSubmitCommands", slow_item, NULL));
    t0 = rl_clock_ns();
    call(c, nvnh_nvnProgramSetShaders, prog, 0, 0);
    CHECK(ms_since(t0) >= SLOW_MS / 2);
    CHECK_EQ(nvn_async_pending(), 0u);
    call(c, nvnh_nvnProgramFinalize, prog, 0, 0);
    nvn_async_drain();
    nvn_render_thread_force(-1);
}
