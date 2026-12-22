/**
 * @file test_nvn_shadow.c
 * @brief Shadow state with generations (RELIFT_NVN_SHADOW_STATE, render rebuild S1): a state object rebound with
 * changed bytes changes the pipeline key, the same bytes again keep its stamp and call no getter, and a guest write to
 * the object after it was bound does not change the recorded draw. The driver's getters are stand-ins that decode the
 * object bytes the layer copies onto the stack.
 */
#include "nvn/nvn.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_pipe.h"
#include "t.h"
#include "tc.h"

#include <stdlib.h>
#include <string.h>

#define RET 0x7000000ull

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[30] = RET;
    return fn(c, t_mem());
}

/* Stand-in getters over the object's first bytes: polygon byte 0 cull, byte 1 front face, fill mode, no offset;
 * depth-stencil byte 0 test, byte 1 write, byte 2 the function (1 to 8), no stencil test. */
static uint64_t g_cull(rl_ctx *c, uint8_t *mem) { c->x[0] = mem[c->x[0]] & 3; return c->x[30]; }
static uint64_t g_front(rl_ctx *c, uint8_t *mem) { c->x[0] = mem[c->x[0] + 1] & 1; return c->x[30]; }
static uint64_t g_mode(rl_ctx *c, uint8_t *mem) { (void)mem; c->x[0] = 2; return c->x[30]; }
static uint64_t g_zero(rl_ctx *c, uint8_t *mem) { (void)mem; c->x[0] = 0; return c->x[30]; }
static uint64_t g_dtest(rl_ctx *c, uint8_t *mem) { c->x[0] = mem[c->x[0]]; return c->x[30]; }
static uint64_t g_dwrite(rl_ctx *c, uint8_t *mem) { c->x[0] = mem[c->x[0] + 1]; return c->x[30]; }
static uint64_t g_dfunc(rl_ctx *c, uint8_t *mem) { c->x[0] = mem[c->x[0] + 2]; return c->x[30]; }
/* The byte of the object at the index in the first argument, and how many times the guest was asked. */
static uint64_t byte_at_calls;
static uint64_t g_byte_at(rl_ctx *c, uint8_t *mem)
{
    byte_at_calls++;
    c->x[0] = mem[c->x[0] + c->x[1]];
    return c->x[30];
}

static const char *const getter_names[] = {
    "nvnPolygonStateGetCullFace",          "nvnPolygonStateGetFrontFace",
    "nvnPolygonStateGetPolygonMode",       "nvnPolygonStateGetPolygonOffsetEnables",
    "nvnDepthStencilStateGetDepthTestEnable", "nvnDepthStencilStateGetDepthWriteEnable",
    "nvnDepthStencilStateGetDepthFunc",    "nvnDepthStencilStateGetStencilTestEnable",
    "nvnBlendStateGetAdvancedOverlap",
};
#define NGETTERS (sizeof getter_names / sizeof getter_names[0])

/** @brief The stand-in driver loader: each getter above at t_code(1 + its index). */
static uint64_t loader(rl_ctx *c, uint8_t *mem)
{
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = 0;
    for (uint32_t i = 0; i < NGETTERS; i++)
        if (!strcmp(name, getter_names[i]))
            c->x[0] = t_code(1 + i);
    return c->x[30];
}

/** @brief Boots *cp with the stand-in driver, a heap (*heap) and a command buffer (*cb) recording. */
static void boot(rl_ctx **cp, uint64_t *heap, uint64_t *cb)
{
    rl_ctx *c = *cp = t_boot(NULL);
    *heap = t_heap(c, 0x200000);
    c->sp = *heap + 0x100000;
    static rl_fn const fns[1 + NGETTERS] = { loader, g_cull, g_front, g_mode, g_zero, g_dtest, g_dwrite, g_dfunc, g_zero,
                                                  g_byte_at };
    uint64_t addrs[1 + NGETTERS];
    for (uint32_t i = 0; i < 1 + NGETTERS; i++)
        addrs[i] = t_code(i);
    t_guest_fns(addrs, fns, 1 + NGETTERS);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    *cb = *heap + 0x400;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferInitialize, *cb, *heap, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferAddCommandMemory, *cb, *heap, 0, 0x4000), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBeginRecording, *cb, 0, 0, 0), RET);
}

/** @brief Declares c, heap and cb: a booted context recording (see boot). */
#define BOOT(c, heap, cb)                                                                                              \
    rl_ctx *c = NULL;                                                                                                  \
    uint64_t heap = 0, cb = 0;                                                                                         \
    boot(&c, &heap, &cb);                                                                                              \
    CHECK(c != NULL && cb != 0)

/** @brief Declares s: the command set the recording ended with. */
#define FINISH(s, c, cb)                                                                                               \
    CHECK_EQ(call(c, nvnh_nvnCommandBufferEndRecording, cb, 0, 0, 0), RET);                                            \
    const nvn_cmdset *s = nvn_cmdset_of(c->x[0]);                                                                      \
    CHECK(s != NULL)

static uint64_t getters_now(void) { return __atomic_load_n(&nvn_s1.getters, __ATOMIC_RELAXED); }

TEST(nvn_shadow_a_state_object_rebound_with_changed_bytes_changes_the_pipeline_key)
{
    nvn_draw_shadow_force(1);
    BOOT(c, heap, cb);
    uint64_t poly = heap + 0x2000;
    t_mem()[poly] = 1; /* cull front */
    t_mem()[poly + 1] = 0;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindPolygonState, cb, poly, 0, 0), RET);
    uint8_t *m = t_mem();
    m[poly] = 2; /* cull back: recorded as a second bind of other bytes */
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindPolygonState, cb, poly, 0, 0), RET);
    FINISH(s, c, cb);
    CHECK_EQ(s->n, 2);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .s = s, .st = &st };
    nvn_pipe_key k1, k2;
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[0]), RL_OK);
    rl_gen g1 = st.gen_polygon;
    CHECK(g1 != 0);
    CHECK_EQ(nvn_draw_fixed_key(&r, &k1), RL_OK);
    CHECK_EQ(k1.cull, 1);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[1]), RL_OK);
    CHECK(st.gen_polygon != g1);
    CHECK_EQ(nvn_draw_fixed_key(&r, &k2), RL_OK);
    CHECK_EQ(k2.cull, 2);
    nvn_draw_shadow_force(-1);
}

TEST(nvn_shadow_a_state_object_rebound_with_the_same_bytes_keeps_its_stamp_and_calls_no_getter)
{
    unsetenv("RELIFT_NVN_SHADOW_STATE");
    nvn_draw_shadow_force(-1);
    BOOT(c, heap, cb);
    uint64_t poly = heap + 0x2000, ds = heap + 0x2100;
    t_mem()[poly] = 1;
    t_mem()[poly + 1] = 1;
    t_mem()[ds] = 1;
    t_mem()[ds + 1] = 1;
    t_mem()[ds + 2] = 4;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindPolygonState, cb, poly, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindDepthStencilState, cb, ds, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindPolygonState, cb, poly, 0, 0), RET);
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindDepthStencilState, cb, ds, 0, 0), RET);
    FINISH(s, c, cb);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .s = s, .st = &st };
    nvn_pipe_key k1, k2;
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[0]), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[1]), RL_OK);
    rl_gen gp = st.gen_polygon, gd = st.gen_depth_stencil;
    uint64_t before = getters_now();
    CHECK_EQ(nvn_draw_fixed_key(&r, &k1), RL_OK);
    CHECK_EQ(getters_now() - before, 8);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[2]), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[3]), RL_OK);
    CHECK_EQ(st.gen_polygon, gp);
    CHECK_EQ(st.gen_depth_stencil, gd);
    before = getters_now();
    CHECK_EQ(nvn_draw_fixed_key(&r, &k2), RL_OK);
    CHECK_EQ(getters_now() - before, 0);
    CHECK(!memcmp(&k1, &k2, sizeof k1));
    CHECK_EQ(k2.depth_test, 1);
    CHECK_EQ(k2.depth_func, 3);
    nvn_draw_shadow_force(0);
    before = getters_now();
    CHECK_EQ(nvn_draw_fixed_key(&r, &k2), RL_OK);
    CHECK_EQ(getters_now() - before, 8);
    CHECK(!memcmp(&k1, &k2, sizeof k1));
    /* the getters' own key, in check mode, is the same and counts no mismatch */
    nvn_draw_shadow_force(2);
    uint64_t mm = __atomic_load_n(&nvn_s1.mismatches, __ATOMIC_RELAXED);
    nvn_pipe_key k3;
    CHECK_EQ(nvn_draw_fixed_key(&r, &k3), RL_OK);
    CHECK(!memcmp(&k1, &k3, sizeof k1));
    CHECK_EQ(__atomic_load_n(&nvn_s1.mismatches, __ATOMIC_RELAXED), mm);
    nvn_draw_shadow_force(-1);
}

TEST(nvn_shadow_a_guest_write_to_the_object_after_its_bind_does_not_change_the_recorded_draw)
{
    nvn_draw_shadow_force(1);
    BOOT(c, heap, cb);
    uint64_t poly = heap + 0x2000;
    t_mem()[poly] = 1;
    CHECK_EQ(call(c, nvnh_nvnCommandBufferBindPolygonState, cb, poly, 0, 0), RET);
    FINISH(s, c, cb);
    /* the game reuses its object before the submit is replayed */
    t_mem()[poly] = 3;
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .s = s, .st = &st };
    CHECK_EQ(nvn_draw_cmd(&r, &s->cmds[0]), RL_OK);
    nvn_pipe_key k;
    CHECK_EQ(nvn_draw_fixed_key(&r, &k), RL_OK);
    CHECK_EQ(k.cull, 1);
    /* and after a kept answer, a write still changes nothing */
    t_mem()[poly] = 2;
    CHECK_EQ(nvn_draw_fixed_key(&r, &k), RL_OK);
    CHECK_EQ(k.cull, 1);
    nvn_draw_shadow_force(-1);
}
/* The getter memo keeps an answer by the getter, the object's bytes and the arguments: for every object size it may
 * hold, a change in the last byte alone (a part of the bytes no whole word covers) asks the guest again, and the
 * same bytes again take the kept answer without a guest call. */
TEST(nvn_getter_memo_tells_objects_apart_by_their_last_byte_at_every_size)
{
    unsetenv("RELIFT_NVN_GETTER_MEMO");
    BOOT(c, heap, cb);
    FINISH(s, c, cb);
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .s = s, .st = &st };
    uint8_t blob[256];
    for (uint32_t n = 1; n <= sizeof blob; n++) {
        memset(blob, 0x5a, sizeof blob);
        uint64_t at = n - 1, got = 99;
        for (uint32_t v = 0; v < 3; v++) {
            blob[n - 1] = (uint8_t)(n * 3 + v);
            uint64_t calls = byte_at_calls;
            CHECK_EQ(nvn_vk_getter(&r, "nvnBlendStateGetAdvancedOverlap", blob, n, &at, 1, 0, NULL, &got), RL_OK);
            CHECK_EQ(got, (uint8_t)(n * 3 + v));
            CHECK_EQ(byte_at_calls - calls, 1);
            calls = byte_at_calls;
            got = 99;
            CHECK_EQ(nvn_vk_getter(&r, "nvnBlendStateGetAdvancedOverlap", blob, n, &at, 1, 0, NULL, &got), RL_OK);
            CHECK_EQ(got, (uint8_t)(n * 3 + v));
            CHECK_EQ(byte_at_calls - calls, 0);
        }
    }
}
