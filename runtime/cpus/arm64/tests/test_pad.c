/**
 * @file test_pad.c
 * @brief A computed jump to a landing pad that no function enters (an
 * unwinder's install step, in a shape that is not any one library's)
 * reaches the table's rl_pad_resume entry, and the host stack unwinds to
 * the frame whose landing-pad dispatch owns the pad (docs/abi.md section 7).
 * A function that returns to a pad (a `ret` with a restored link register,
 * which an unwinder's `jumpto` and a `longjmp` end with) reaches the same
 * frame through the call site's return check.
 */
#include "arm64.h"
#include "runner.h"

static const rl_guest_desc pad_guest = {
    .name = "arm64-pad-test",
    .page_size = 0x4000,
    .address_bits = 40,
    .tick_hz = 1000000,
};

static _Alignas(16) uint8_t g_mem[0x10000];

enum {
    OUTER = 0x1000,
    OUTER_PAD = 0x1010,
    MIDDLE = 0x1100,
    MIDDLE_PAD = 0x1110,
    INSTALL = 0x2000,
    STACK_TOP = 0xF000,
};

static uint64_t g_target_sp;
static uint64_t g_target_pad;
static int g_middle_ran_after;
static int g_outer_ran_after;
static int g_outer_caught;
static uint64_t g_outer_x0;
static int g_by_return;
static int g_pad_entered;
static uint64_t g_pad_entry_x0;
static uint64_t g_pad_entry_sp;
static int g_with_pad_entry;

static RL_LIFTED(g_outer_pad_entry)
{
    (void)mem;
    g_pad_entered++;
    g_pad_entry_x0 = c->x[0];
    g_pad_entry_sp = c->sp;
    c->x[0] = 0x55;
    return 0;
}

static RL_LIFTED(g_install)
{
    c->x[0] = 0x77;
    c->sp = g_target_sp;
    if (g_by_return)
        return g_target_pad;
    return rl_indirect(c, g_target_pad)(c, mem);
}

static RL_LIFTED(g_middle)
{
    uint64_t ra = c->x[30];
    uint64_t sp = c->sp - 32;
    c->sp = sp;
    c->x[30] = 0x1108;
    uint64_t rc = g_install(c, mem);
    if (RL_UNLIKELY(rc != 0x1108)) {
        rl_arm64_ret_elsewhere(c, rc, 0x1104);
        if (c->pend.sp == sp)
            goto lp_dispatch;
        return RL_PENDING;
    }
    g_middle_ran_after++;
    c->sp = sp + 32;
    c->x[30] = ra;
    return ra;
lp_dispatch:
    sp = c->sp;
    switch (c->pend.pc) {
    case MIDDLE_PAD:
        c->pend.kind = RL_PEND_NONE;
        g_middle_ran_after += 100;
        c->sp = sp + 32;
        c->x[30] = ra;
        return ra;
    default:
        rl_bad_resume(c, mem, MIDDLE);
    }
}

static RL_LIFTED(g_outer)
{
    uint64_t ra = c->x[30];
    uint64_t sp = c->sp - 48;
    c->sp = sp;
    c->x[30] = 0x1008;
    uint64_t rc = g_middle(c, mem);
    if (RL_UNLIKELY(rc != 0x1008)) {
        rl_arm64_ret_elsewhere(c, rc, 0x1004);
        if (c->pend.sp == sp)
            goto lp_dispatch;
        return RL_PENDING;
    }
    g_outer_ran_after++;
    c->sp = sp + 48;
    c->x[30] = ra;
    return ra;
lp_dispatch:
    sp = c->sp;
    switch (c->pend.pc) {
    case OUTER_PAD:
        c->pend.kind = RL_PEND_NONE;
        g_outer_caught++;
        g_outer_x0 = c->x[0];
        c->sp = sp + 48;
        c->x[30] = ra;
        return ra;
    default:
        rl_bad_resume(c, mem, OUTER);
    }
}

static rl_ctx *boot(uint64_t pad, uint64_t sp)
{
    static const rl_fn_entry fns[] = {
        { OUTER, 0x20, RL_FN_MAY_UNWIND | RL_FN_LANDING_PADS, g_outer },
        { OUTER_PAD, 0, RL_FN_MAY_UNWIND | RL_FN_FRAGMENT, rl_pad_resume },
        { MIDDLE, 0x20, RL_FN_MAY_UNWIND | RL_FN_LANDING_PADS, g_middle },
        { MIDDLE_PAD, 0, RL_FN_MAY_UNWIND | RL_FN_FRAGMENT, rl_pad_resume },
        { INSTALL, 0x20, RL_FN_MAY_UNWIND, g_install },
    };
    static const rl_fn_entry pads[] = {
        { OUTER_PAD, 0, RL_FN_MAY_UNWIND | RL_FN_FRAGMENT, g_outer_pad_entry },
    };
    rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = sizeof fns / sizeof fns[0];
    u.fns = fns;
    u.name = "pad-test";
    if (g_with_pad_entry) {
        u.pad_count = 1;
        u.pads = pads;
    }
    const rl_unit *list[] = { &u };
    if (rl_core_init(&pad_guest, rl_arm64_cpu()) != 0 || rl_units_register(list, 1) != 0)
        return NULL;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    memset(g_mem, 0, sizeof g_mem);
    g_target_pad = pad;
    g_target_sp = sp;
    g_middle_ran_after = 0;
    g_outer_ran_after = 0;
    g_outer_caught = 0;
    g_outer_x0 = 0;
    g_pad_entered = 0;
    g_pad_entry_x0 = 0;
    g_pad_entry_sp = 0;
    t->ctx->sp = STACK_TOP;
    return t->ctx;
}

TEST(pad_jump_resumes_the_frame_that_owns_the_pad)
{
    rl_ctx *c = boot(OUTER_PAD, STACK_TOP - 48);
    CHECK(c != NULL);
    c->x[30] = 0x9990;
    CHECK_EQ(g_outer(c, g_mem), 0x9990);
    CHECK_EQ(g_outer_caught, 1);
    CHECK_EQ(g_outer_x0, 0x77);
    CHECK_EQ(g_middle_ran_after, 0);
    CHECK_EQ(g_outer_ran_after, 0);
    CHECK_EQ(c->sp, STACK_TOP);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
}

TEST(a_return_to_a_pad_unwinds_to_the_frame_that_owns_it)
{
    g_by_return = 1;
    rl_ctx *c = boot(OUTER_PAD, STACK_TOP - 48);
    CHECK(c != NULL);
    c->x[30] = 0x9990;
    CHECK_EQ(g_outer(c, g_mem), 0x9990);
    CHECK_EQ(g_outer_caught, 1);
    CHECK_EQ(g_outer_x0, 0x77);
    CHECK_EQ(g_middle_ran_after, 0);
    CHECK_EQ(c->sp, STACK_TOP);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
}

TEST(pad_jump_stops_at_the_nearest_frame_with_that_sp)
{
    rl_ctx *c = boot(MIDDLE_PAD, STACK_TOP - 48 - 32);
    CHECK(c != NULL);
    c->x[30] = 0x9990;
    CHECK_EQ(g_outer(c, g_mem), 0x9990);
    CHECK_EQ(g_middle_ran_after, 100);
    CHECK_EQ(g_outer_caught, 0);
    CHECK_EQ(g_outer_ran_after, 1);
}

TEST(pad_jump_with_no_frame_reaches_the_thread_entry)
{
    rl_ctx *c = boot(OUTER_PAD, 0x1230);
    CHECK(c != NULL);
    CHECK_EQ(g_outer(c, g_mem), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_UNWIND);
    CHECK_EQ(c->pend.pc, OUTER_PAD);
    CHECK_EQ(c->pend.sp, 0x1230);
    CHECK_EQ(g_outer_caught, 0);
}

TEST(the_host_entry_enters_the_pad_entry_of_a_pad_whose_frame_is_gone)
{
    g_with_pad_entry = 1;
    rl_ctx *c = boot(OUTER_PAD, 0x1230);
    g_with_pad_entry = 0;
    CHECK(c != NULL);
    CHECK(rl_dispatch_pad_entry(OUTER_PAD) == g_outer_pad_entry);
    CHECK(rl_dispatch_pad_entry(MIDDLE_PAD) == NULL);
    CHECK(rl_dispatch_find(OUTER_PAD) == rl_pad_resume);
    c->x[30] = 0;
    CHECK_EQ(rl_call_guest(c, g_mem, MIDDLE), RL_OK);
    CHECK_EQ(g_pad_entered, 1);
    CHECK_EQ(g_pad_entry_x0, 0x77);
    CHECK_EQ(g_pad_entry_sp, 0x1230);
    CHECK_EQ(g_middle_ran_after, 0);
    CHECK_EQ(c->x[0], 0x55);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
}

TEST(without_a_pad_entry_an_unwind_no_frame_takes_still_reaches_the_thread_entry)
{
    rl_ctx *c = boot(OUTER_PAD, 0x1230);
    CHECK(c != NULL);
    CHECK(rl_dispatch_pad_entry(OUTER_PAD) == NULL);
    c->x[30] = 0;
    CHECK_EQ(rl_call_guest(c, g_mem, MIDDLE), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_UNWIND);
    CHECK_EQ(c->pend.pc, OUTER_PAD);
    CHECK_EQ(g_pad_entered, 0);
}

TEST(a_nested_host_entry_leaves_the_unwind_to_the_frames_outside_it)
{
    g_with_pad_entry = 1;
    rl_ctx *c = boot(OUTER_PAD, 0x1230);
    g_with_pad_entry = 0;
    CHECK(c != NULL);
    c->entry_set = 1;
    c->entry_ra = 0x9990;
    c->x[30] = 0;
    CHECK_EQ(rl_call_guest(c, g_mem, MIDDLE), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_UNWIND);
    CHECK_EQ(g_pad_entered, 0);
    c->entry_set = 0;
}

TEST(a_pad_entry_needs_the_unwind_sp_in_the_context)
{
    g_with_pad_entry = 1;
    rl_ctx *c = boot(OUTER_PAD, 0x1230);
    g_with_pad_entry = 0;
    CHECK(c != NULL);
    c->pend = (rl_pending){ OUTER_PAD, 0x1230, RL_PEND_UNWIND, 0 };
    c->sp = 0x1240;
    CHECK(rl_unwind_entry(c, c->sp, rl_pad_resume) == NULL);
    c->sp = 0x1230;
    CHECK(rl_unwind_entry(c, c->sp, rl_pad_resume) == g_outer_pad_entry);
    c->pend.kind = RL_PEND_REDIRECT;
    CHECK(rl_unwind_entry(c, c->sp, rl_pad_resume) == NULL);
    c->pend = (rl_pending){ MIDDLE, 0x1230, RL_PEND_UNWIND, 0 };
    CHECK(rl_unwind_entry(c, c->sp, rl_pad_resume) == g_middle);
    c->pend.kind = RL_PEND_NONE;
}
