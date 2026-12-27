/**
 * @file test_rsp.c
 * @brief The RSP layer over hand-written functions shaped like lifted code:
 * binding an image only where IMEM holds its bytes, the slices and their
 * cycles, BREAK and the bus, IMEM writes that send the next entry back to
 * the check, one image bound at several places, across the end of IMEM, and
 * the pipeline a halt holds, charged at the next start.
 */
#include "crash.h"
#include "pipe.h"
#include "rsp.h"

#include "runner.h"

#include <relift/rsp/abi.h>

#include <string.h>

/** @brief The test's bus: SP registers it records, halted after BREAK. */
typedef struct bus_state {
    bool halted;
    uint32_t breaks;
    uint64_t break_cycle;
    uint32_t last_rd, last_value;
    uint32_t writes;
} bus_state;

static uint32_t t_mfc0(void *user, uint32_t rd, uint64_t cycle)
{
    (void)user;
    return rd * 0x100u + (uint32_t)cycle;
}

static void t_mtc0(void *user, uint32_t rd, uint32_t value, uint64_t cycle)
{
    (void)cycle;
    bus_state *b = user;
    b->last_rd = rd;
    b->last_value = value;
    b->writes++;
}

static void t_brk(void *user, uint64_t cycle)
{
    bus_state *b = user;
    b->halted = true;
    b->breaks++;
    b->break_cycle = cycle;
}

static bool t_halted(void *user) { return ((bus_state *)user)->halted; }

static const rl_rsp_bus g_bus = {t_mfc0, t_mtc0, t_brk, t_halted};

/*
 * The loop image: 0x0 addiu r1, r1, 1; 0x4 b 0x0 (slot at 0x8 addiu r2,
 * r2, 1); 0xC break. The loop runs until the budget ends.
 */
static const uint8_t g_loop_bytes[16] = {0x24, 0x21, 0x00, 0x01, 0x10, 0x00, 0xFF, 0xFE,
                                         0x24, 0x42, 0x00, 0x01, 0x00, 0x00, 0x00, 0x0D};
static const uint16_t g_loop_succ[12] = {1, RL_RSP_NO_SUCC, 0, 0, RL_RSP_NO_SUCC, RL_RSP_SUCC_SLOT,
                                         RL_RSP_NO_SUCC, RL_RSP_NO_SUCC, 0, RL_RSP_NO_SUCC, RL_RSP_NO_SUCC, 0};

static uint32_t g_entries;

static uint64_t loop_fn(rl_ctx *c, uint8_t *mem)
{
    g_entries++;
    int rc;
    switch (c->pc) {
    case 0x4:
        goto L_4;
    case 0x8:
        c->r[2]++;
        c->time.budget--;
        if (rl_rsp_sync(c, mem, 0xC) != RL_OK)
            return RL_PENDING;
        goto L_c;
    case 0xC:
        goto L_c;
    default:
        break;
    }
    for (;;) {
        c->r[1]++;
        c->time.budget -= 1;
        if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0x4)) != RL_OK)
            return rc;
    L_4:
        c->r[2]++;
        c->time.budget -= 2;
        if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0x0)) != RL_OK)
            return rc;
    }
L_c:
    rl_rsp_break(c, 1);
    c->time.budget -= 1;
    if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0x10)) != RL_OK)
        return rc;
    return rl_indirect(c, 0x10)(c, mem);
}

static const rl_fn_entry g_loop_fns[1] = {{0x0, 16, RL_FN_RANGE, loop_fn}};

static const rl_unit g_loop_unit = {
    .abi_version = RL_ABI_VERSION,
    .ctx_size = sizeof(rl_ctx),
    .fn_count = 1,
    .fns = g_loop_fns,
    .name = "loop",
};

static int loop_step(rl_ctx *c) { return rl_rsp_step_branch(c, 4, c->base, 0); }

static const rl_rsp_step_entry g_steps[] = {{4, loop_step}};

static const rl_rsp_image g_loop = {&g_loop_unit, 16, 0x1234, g_loop_bytes, g_loop_succ, NULL, NULL, g_steps, 1};

typedef struct fixture {
    uint8_t dmem[0x1000];
    uint8_t imem[0x1000];
    bus_state bus;
    rl_rsp *r;
} fixture;

static void setup(fixture *f, const rl_rsp_image *const *images, uint32_t n)
{
    memset(f, 0, sizeof *f);
    memcpy(f->imem + 0x100, g_loop_bytes, sizeof g_loop_bytes);
    f->r = rl_rsp_create(f->dmem, f->imem, images, n, &g_bus, &f->bus);
    g_entries = 0;
}

TEST(rsp_images_are_checked_against_the_runtime)
{
    const rl_rsp_image *imgs[1] = {&g_loop};
    char why[128];
    CHECK(rl_rsp_images_ok(imgs, 1, why, sizeof why));
    rl_unit bad = g_loop_unit;
    bad.ctx_size = 8;
    rl_rsp_image im = g_loop;
    im.unit = &bad;
    const rl_rsp_image *bads[1] = {&im};
    CHECK(!rl_rsp_images_ok(bads, 1, why, sizeof why));
    CHECK(strstr(why, "another runtime") != NULL);
    im = g_loop;
    im.len = 0x1004;
    bads[0] = &im;
    CHECK(!rl_rsp_images_ok(bads, 1, why, sizeof why));
}

TEST(rsp_create_rejects_a_later_bad_map_without_publishing)
{
    rl_fn_maps_reset();
    rl_fn_info first_info = {0, 0, 4, 0, loop_fn, "first", "first"};
    rl_fn_info second_info = {4, 4, 4, 0, loop_fn, "second", "second"};
    rl_fn_map first_map = {RL_FN_MAP_VERSION, 1, &first_info, "first", "first", 0, NULL, NULL};
    rl_fn_map second_map = {0, 1, &second_info, "second", "second", 4, NULL, NULL};
    const rl_fn_map *first_maps[] = {&first_map}, *second_maps[] = {&second_map};
    rl_unit first = g_loop_unit, second = g_loop_unit;
    first.maps = first_maps;
    first.map_count = 1;
    second.maps = second_maps;
    second.map_count = 1;
    rl_rsp_image first_image = g_loop, second_image = g_loop;
    first_image.unit = &first;
    second_image.unit = &second;
    const rl_rsp_image *imgs[] = {&first_image, &second_image};
    fixture f;
    setup(&f, imgs, 2);
    CHECK(f.r == NULL);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(0, &hit));
    CHECK(!rl_fn_find_host((uintptr_t)loop_fn, &hit));
    second_map.version = RL_FN_MAP_VERSION;
    rl_startup *tx = rl_startup_begin();
    CHECK(tx);
    setup(&f, imgs, 2);
    CHECK(f.r != NULL);
    CHECK(!rl_fn_find_guest(0, &hit) && !rl_fn_find_guest(4, &hit));
    rl_startup_abort(tx);
    rl_rsp_destroy(f.r);
    CHECK(!rl_fn_find_guest(0, &hit) && !rl_fn_find_guest(4, &hit));
    setup(&f, imgs, 2);
    CHECK(f.r != NULL);
    CHECK(rl_fn_find_guest(0, &hit) && hit.map == &first_map);
    CHECK(rl_fn_find_guest(4, &hit) && hit.map == &second_map);
    rl_rsp_destroy(f.r);
    rl_fn_maps_reset();
}

TEST(rsp_a_slice_runs_its_cycles_and_binds_once)
{
    const rl_rsp_image *imgs[1] = {&g_loop};
    fixture f;
    setup(&f, imgs, 1);
    uint32_t pc = 0x100;
    uint64_t at = rl_rsp_run(f.r, &pc, 10, 40);
    CHECK_EQ(at, 40);
    CHECK_EQ(rl_rsp_gpr(f.r, 1), 10);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 10);
    CHECK_EQ(pc, 0x100);
    CHECK_EQ(rl_rsp_get_stats(f.r)->binds, 1);
    at = rl_rsp_run(f.r, &pc, at, at + 4);
    CHECK_EQ(at, 44);
    CHECK_EQ(pc, 0x104);
    CHECK_EQ(rl_rsp_get_stats(f.r)->binds, 1);
    CHECK_EQ(rl_rsp_get_stats(f.r)->cycles, 34);
    CHECK_EQ(rl_rsp_get_stats(f.r)->slices, 2);
    rl_rsp_destroy(f.r);
}

TEST(rsp_a_pc_write_discards_the_delayed_branch_even_when_it_rewrites_the_slot_pc)
{
    const rl_rsp_image *imgs[1] = {&g_loop};
    fixture f;
    setup(&f, imgs, 1);
    uint32_t pc = 0x104;
    uint64_t at = rl_rsp_run_mode(f.r, &pc, 0, 40, true, false);
    CHECK_EQ(pc, 0x108);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 0);
    at = rl_rsp_run_mode(f.r, &pc, at, at + 40, true, false);
    CHECK_EQ(pc, 0x100);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 1);
    pc = 0x104;
    at = rl_rsp_run_mode(f.r, &pc, at, at + 40, true, true);
    CHECK_EQ(pc, 0x108);
    rl_rsp_run_mode(f.r, &pc, at, at + 40, true, true);
    CHECK_EQ(pc, 0x10C);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 2);
    CHECK(!f.bus.halted);
    rl_rsp_destroy(f.r);
}

TEST(rsp_break_halts_at_the_blocks_sync_point)
{
    const rl_rsp_image *imgs[1] = {&g_loop};
    fixture f;
    setup(&f, imgs, 1);
    uint32_t pc = 0x10C;
    uint64_t at = rl_rsp_run(f.r, &pc, 0, 1000);
    CHECK(f.bus.halted);
    CHECK_EQ(f.bus.breaks, 1);
    CHECK_EQ(f.bus.break_cycle, 0);
    CHECK_EQ(at, 1);
    CHECK_EQ(pc, 0x110);
    rl_rsp_destroy(f.r);
}

TEST(rsp_imem_writes_send_the_next_entry_back_to_the_check)
{
    const rl_rsp_image *imgs[1] = {&g_loop};
    fixture f;
    setup(&f, imgs, 1);
    uint32_t pc = 0x100;
    uint64_t at = rl_rsp_run(f.r, &pc, 0, 6);
    CHECK_EQ(g_entries, 1);
    rl_rsp_imem_written(f.r, 0x800, 8);
    CHECK_EQ(rl_rsp_get_stats(f.r)->invalidations, 1);
    rl_rsp_run(f.r, &pc, at, at + 6);
    CHECK_EQ(rl_rsp_get_stats(f.r)->binds, 2);
    CHECK_EQ(g_entries, 2);
    rl_rsp_destroy(f.r);
}

/* The COP0 image: mtc0 r1, c4; mfc0 r3, c5; break. */
static const uint8_t g_cop0_bytes[12] = {0x40, 0x81, 0x20, 0x00, 0x40, 0x03, 0x28, 0x00, 0x00, 0x00, 0x00, 0x0D};
static const uint16_t g_cop0_succ[9] = {1, RL_RSP_NO_SUCC, 0, 2, RL_RSP_NO_SUCC, 0, RL_RSP_NO_SUCC, RL_RSP_NO_SUCC, 0};

static uint64_t cop0_fn(rl_ctx *c, uint8_t *mem)
{
    int rc;
    rl_rsp_mtc0(c, 4, c->r[1], 1);
    c->time.budget -= 1;
    if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0x4)) != RL_OK)
        return rc;
    c->r[3] = rl_rsp_mfc0(c, 5);
    c->time.budget -= 1;
    if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0x8)) != RL_OK)
        return rc;
    rl_rsp_break(c, 1);
    c->time.budget -= 1;
    if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0xC)) != RL_OK)
        return rc;
    return rl_indirect(c, 0xC)(c, mem);
}

static const rl_fn_entry g_cop0_fns[1] = {{0x0, 12, RL_FN_RANGE, cop0_fn}};

static const rl_unit g_cop0_unit = {
    .abi_version = RL_ABI_VERSION,
    .ctx_size = sizeof(rl_ctx),
    .fn_count = 1,
    .fns = g_cop0_fns,
    .name = "cop0",
};

static const rl_rsp_image g_cop0 = {&g_cop0_unit, 12, 0x5678, g_cop0_bytes, g_cop0_succ, NULL, NULL, NULL, 0};

TEST(rsp_cop0_goes_to_the_bus_at_the_rsp_cycle)
{
    const rl_rsp_image *imgs[2] = {&g_loop, &g_cop0};
    fixture f;
    setup(&f, imgs, 2);
    memcpy(f.imem + 0x200, g_cop0_bytes, sizeof g_cop0_bytes);
    uint32_t pc = 0x200;
    uint64_t at = rl_rsp_run(f.r, &pc, 100, 1000);
    CHECK_EQ(f.bus.writes, 1);
    CHECK_EQ(f.bus.last_rd, 4);
    CHECK_EQ(rl_rsp_gpr(f.r, 3), 0x500u + 101u);
    CHECK(f.bus.halted);
    CHECK_EQ(f.bus.break_cycle, 102);
    CHECK_EQ(at, 103);
    rl_rsp_destroy(f.r);
}

TEST(rsp_one_image_runs_at_several_places_and_across_the_end_of_imem)
{
    const rl_rsp_image *imgs[1] = {&g_loop};
    fixture f;
    setup(&f, imgs, 1);
    memcpy(f.imem + 0x300, g_loop_bytes, sizeof g_loop_bytes);
    uint32_t pc = 0x300;
    uint64_t at = rl_rsp_run(f.r, &pc, 0, 3);
    CHECK_EQ(pc, 0x300);
    CHECK_EQ(rl_rsp_gpr(f.r, 1), 1);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 1);
    pc = 0x10C;
    at = rl_rsp_run(f.r, &pc, at, at + 100);
    CHECK(f.bus.halted);
    CHECK_EQ(pc, 0x110);
    CHECK_EQ(rl_rsp_get_stats(f.r)->binds, 2);
    f.bus.halted = false;
    memcpy(f.imem + 0xFF8, g_loop_bytes, 8);
    memcpy(f.imem, g_loop_bytes + 8, 8);
    pc = 0xFF8;
    at = rl_rsp_run(f.r, &pc, at, at + 1);
    CHECK_EQ(pc, 0xFFC);
    at = rl_rsp_run(f.r, &pc, at, at + 2);
    CHECK_EQ(pc, 0xFF8);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 2);
    CHECK_EQ(rl_rsp_get_stats(f.r)->binds, 3);
    rl_rsp_destroy(f.r);
}

/*
 * A whole-IMEM image whose last word is a jump with its delay slot in the
 * first word: 0xFF8 addiu r1, r1, 1; 0xFFC j 0xFF8 (slot at 0x0 addiu r2,
 * r2, 1).
 */
static uint8_t g_wrap_bytes[0x1000];
static uint16_t g_wrap_succ[3 * 0x400];

static uint64_t wrap_fn(rl_ctx *c, uint8_t *mem)
{
    int rc;
    if (c->pc == 0xFFC)
        goto L_ffc;
    c->r[1]++;
    c->time.budget -= 1;
    if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0xFFC)) != RL_OK)
        return rc;
L_ffc:
    c->r[2]++;
    c->time.budget -= 2;
    if (c->time.budget <= 0 && (rc = rl_rsp_sync(c, mem, 0xFF8)) != RL_OK)
        return rc;
    return rl_indirect(c, 0xFF8)(c, mem);
}

static const rl_fn_entry g_wrap_fns[1] = {{0xFF8, 8, RL_FN_RANGE, wrap_fn}};

static const rl_unit g_wrap_unit = {
    .abi_version = RL_ABI_VERSION,
    .ctx_size = sizeof(rl_ctx),
    .fn_count = 1,
    .fns = g_wrap_fns,
    .name = "wrap",
};

static const rl_rsp_image g_wrap = {&g_wrap_unit, 0x1000, 0x9abc, g_wrap_bytes, g_wrap_succ, NULL, NULL, NULL, 0};

TEST(rsp_a_delay_slot_past_the_end_of_imem_is_checked_at_its_start)
{
    static const uint8_t words[3][4] = {{0x24, 0x21, 0x00, 0x01}, {0x08, 0x00, 0x03, 0xFE}, {0x24, 0x42, 0x00, 0x01}};
    memcpy(g_wrap_bytes + 0xFF8, words[0], 4);
    memcpy(g_wrap_bytes + 0xFFC, words[1], 4);
    memcpy(g_wrap_bytes, words[2], 4);
    for (uint32_t i = 0; i < 0x400; i++) {
        g_wrap_succ[3 * i] = RL_RSP_NO_SUCC;
        g_wrap_succ[3 * i + 1] = RL_RSP_NO_SUCC;
        g_wrap_succ[3 * i + 2] = 0;
    }
    g_wrap_succ[3 * 0x3FE] = 0x3FF;
    g_wrap_succ[3 * 0x3FF + 2] = RL_RSP_SUCC_SLOT;
    const rl_rsp_image *imgs[1] = {&g_wrap};
    fixture f;
    setup(&f, imgs, 1);
    memcpy(f.imem, g_wrap_bytes, sizeof f.imem);
    uint32_t pc = 0xFFC;
    uint64_t at = rl_rsp_run(f.r, &pc, 0, 2);
    CHECK_EQ(at, 2);
    CHECK_EQ(pc, 0xFF8);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 1);
    at = rl_rsp_run(f.r, &pc, at, at + 3);
    CHECK_EQ(rl_rsp_gpr(f.r, 1), 1);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 2);
    CHECK_EQ(rl_rsp_get_stats(f.r)->binds, 2);
    rl_rsp_destroy(f.r);
}

/* A halt that holds a pipeline whose newest group wrote r1: 0x0 break 1. */
static const uint8_t g_hold_bytes[4] = {0x00, 0x00, 0x00, 0x4D};
static const uint16_t g_hold_succ[3] = {RL_RSP_NO_SUCC, RL_RSP_NO_SUCC, 0};

static uint64_t hold_fn(rl_ctx *c, uint8_t *mem)
{
    rl_rsp_pipe_hold(c, 1u << 1, 0, 0);
    rl_rsp_break(c, 1);
    c->time.budget -= 1;
    int rc = rl_rsp_sync(c, mem, 0x4);
    return rc ? rc : rl_indirect(c, 0x4)(c, mem);
}

static const rl_fn_entry g_hold_fns[1] = {{0x0, 4, RL_FN_RANGE, hold_fn}};

static const rl_unit g_hold_unit = {
    .abi_version = RL_ABI_VERSION,
    .ctx_size = sizeof(rl_ctx),
    .fn_count = 1,
    .fns = g_hold_fns,
    .name = "hold",
};

static const uint64_t g_empty_pipe[3] = {0, 0, 0};
static const uint16_t g_loop_pipe_at[4] = {0, 0, 0, 0};
static const rl_rsp_image g_loop_piped = {&g_loop_unit,  16,           0x1235,        g_loop_bytes,
                                          g_loop_succ,   g_empty_pipe, g_loop_pipe_at, g_steps, 1};
static const rl_rsp_image g_hold = {&g_hold_unit, 4, 0x4321, g_hold_bytes, g_hold_succ, NULL, NULL, NULL, 0};

TEST(rsp_a_pipeline_held_at_a_halt_is_charged_at_the_next_start)
{
    const rl_rsp_image *imgs[2] = {&g_loop_piped, &g_hold};
    fixture f;
    setup(&f, imgs, 2);
    memcpy(f.imem + 0x200, g_hold_bytes, 4);
    uint32_t pc = 0x200;
    uint64_t at = rl_rsp_run(f.r, &pc, 0, 10);
    CHECK(f.bus.halted);
    f.bus.halted = false;
    pc = 0x100;
    rl_rsp_run(f.r, &pc, at, at + 10);
    CHECK_EQ(rl_rsp_gpr(f.r, 1), 3);
    CHECK_EQ(rl_rsp_gpr(f.r, 2), 3);
    CHECK_EQ(rl_rsp_get_stats(f.r)->pipe_unmet, 0);
    rl_rsp_destroy(f.r);
}

TEST(rsp_pipeline_deltas_follow_the_words_until_the_pipelines_meet)
{
    static uint8_t imem[0x1000];
    static const uint8_t lw_then_use[8] = {0x00, 0x08, 0x40, 0x80, 0x00, 0x00, 0x00, 0x00};
    memcpy(imem, lw_then_use, sizeof lw_then_use);
    rl_rsp_pipe_state e = rl_rsp_pipe_unpack(0, 0, 0);
    rl_rsp_pipe_state x = rl_rsp_pipe_unpack(1u << 8, 0, 1ull << 32);
    bool met = false;
    CHECK_EQ(rl_rsp_pipe_delta(x, e, 0, imem, &met), 2);
    CHECK(met);
    x = rl_rsp_pipe_unpack(0, 0, 0);
    CHECK_EQ(rl_rsp_pipe_delta(x, e, 0, imem, &met), 0);
    CHECK(met);
}
