/**
 * @file test_r3000a.c
 * @brief The R3000A CPU layer over the core with hand-written lifted
 * functions: context layout, exception entry with the Status stack, BD and
 * EPC in a delay slot, CE, the vectors, RFE, the guard entry, a load in
 * flight landing at an exception, interrupt masking by IEc and IM, and an
 * interrupt entered and returned from through the dispatch and the frame
 * stack. Known answers: the R3000 manual and psx-spx "COP0 Exception
 * Handling". This binary links the core and the R3000A layer only.
 */
#include "r3000a.h"

#include "runner.h"

static const rl_guest_desc test_guest = {
    .name = "r3000a-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = 33868800,
};

static struct {
    int handler_runs;
    int after;
    uint32_t epc_seen;
} hs;

/** @brief An interrupt handler: clears the software line IP0 it was raised by, then returns to EPC with RFE in the delay slot. */
static uint64_t handler(rl_ctx *c, uint8_t *mem)
{
    hs.handler_runs++;
    hs.epc_seen = c->cp0_epc;
    c->cp0_cause &= ~(uint32_t)RL_R3000A_CAUSE_IP0;
    uint32_t back = c->cp0_epc;
    rl_r3000a_rfe(c);
    RL_MUSTTAIL return rl_indirect(c, back)(c, mem);
}

static uint64_t leaf(rl_ctx *c, uint8_t *mem)
{
    c->r[2] += 1;
    RL_MUSTTAIL return rl_indirect(c, c->r[31])(c, mem);
}

static uint64_t caller(rl_ctx *c, uint8_t *mem)
{
    c->r[31] = 0x80001008u;
    rl_r3000a_call(c, 0x80001008u);
    if (rl_indirect(c, 0x80002000u)(c, mem))
        return RL_PENDING;
    c->r[31] = 0x80001010u;
    rl_r3000a_call(c, 0x80001010u);
    if (rl_indirect(c, 0x80002000u)(c, mem))
        return RL_PENDING;
    hs.after = 1;
    return rl_pend_exit_process(c, 0);
}

static uint32_t g_ip;

static uint64_t syncing(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = rl_r3000a_irq_enter(c, 0x80004004u, g_ip);
    if (v != RL_NO_IRQ) {
        int r = rl_indirect(c, v)(c, mem);
        if (r)
            return RL_PENDING;
    }
    hs.after++;
    return rl_pend_exit_process(c, 0);
}

static const rl_fn_entry fns[] = {
    {0x80000080u, 4, 0, handler},
    {0x80001000u, 16, 0, caller},
    {0x80002000u, 8, 0, leaf},
    {0x80004000u, 8, 0, syncing},
};

static rl_ctx *boot(void)
{
    if (rl_core_init(&test_guest, rl_r3000a_cpu()) != 0)
        return NULL;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "r3000a-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return NULL;
    memset(&hs, 0, sizeof hs);
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    c->time.deadline = 1000;
    c->time.budget = 1000;
    return c;
}

#define SLOT_OFFSET(name, field, bits) offsetof(rl_ctx, field),
static const size_t slot_offsets[] = {RL_R3000A_SLOTS(SLOT_OFFSET)};
#undef SLOT_OFFSET

TEST(r3000a_context_slots_are_in_slot_order)
{
    CHECK_EQ(sizeof slot_offsets / sizeof slot_offsets[0], 110);
    for (unsigned i = 1; i < 110; i++)
        CHECK(slot_offsets[i] > slot_offsets[i - 1]);
    CHECK_EQ(slot_offsets[32], offsetof(rl_ctx, hi));
    CHECK_EQ(slot_offsets[35], offsetof(rl_ctx, cp0_status));
    CHECK_EQ(slot_offsets[38], offsetof(rl_ctx, load_reg));
    CHECK_EQ(slot_offsets[46], offsetof(rl_ctx, gd));
    CHECK_EQ(slot_offsets[78], offsetof(rl_ctx, gc));
    CHECK_EQ(slot_offsets[109], offsetof(rl_ctx, gc) + 31 * 4);
}

TEST(r3000a_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_r3000a_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 2);
    CHECK(!d->big_endian);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(c->cp0_status, RL_R3000A_SR_BEV);
    CHECK_EQ(rl_r3000a_reset(c), 0xBFC00000u);
}

TEST(r3000a_exception_pushes_the_status_stack)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->cp0_status = 0x0000FF01u;
    c->cp0_cause = 0x0000FF00u | 7u << 2;
    uint32_t v = rl_r3000a_exception(c, RL_R3000A_EXC_SYS, 0x80001234u, false, 0);
    CHECK_EQ(v, 0x80000080u);
    CHECK_EQ(c->cp0_epc, 0x80001234u);
    CHECK_EQ(c->cp0_cause, 0x0000FF00u | RL_R3000A_EXC_SYS << 2);
    CHECK_EQ(c->cp0_status, 0x0000FF04u);
    c->cp0_status = 0x0000FF2Du;
    rl_r3000a_exception(c, RL_R3000A_EXC_BP, 0x80001238u, false, 0);
    CHECK_EQ(c->cp0_status, 0x0000FF34u);
    rl_r3000a_rfe(c);
    CHECK_EQ(c->cp0_status, 0x0000FF3Du);
    rl_r3000a_rfe(c);
    CHECK_EQ(c->cp0_status, 0x0000FF3Fu);
    rl_r3000a_rfe(c);
    CHECK_EQ(c->cp0_status, 0x0000FF3Fu);
}

TEST(r3000a_delay_slot_exception_reports_the_branch)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->cp0_status = RL_R3000A_SR_IEC;
    rl_r3000a_exception(c, RL_R3000A_EXC_OV, 0x80002004u, true, 0);
    CHECK_EQ(c->cp0_epc, 0x80002000u);
    CHECK_EQ(c->cp0_cause, RL_R3000A_CAUSE_BD | RL_R3000A_EXC_OV << 2);
    rl_r3000a_exception(c, RL_R3000A_EXC_SYS, 0x80003000u, false, 0);
    CHECK_EQ(c->cp0_cause, RL_R3000A_EXC_SYS << 2);
    CHECK_EQ(c->cp0_epc, 0x80003000u);
}

TEST(r3000a_coprocessor_unusable_sets_ce_and_bev_picks_the_rom_vector)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->cp0_status = RL_R3000A_SR_BEV;
    uint32_t v = rl_r3000a_guard(c, RL_R3000A_GUARD_EXC + RL_R3000A_EXC_CPU, 0x80001000u, 0x4A000028u, 0);
    CHECK_EQ(v, 0xBFC00180u);
    CHECK_EQ(c->cp0_cause, 2u << 28 | RL_R3000A_EXC_CPU << 2);
    c->cp0_status = 0;
    v = rl_r3000a_guard(c, RL_R3000A_GUARD_EXC + RL_R3000A_EXC_CPU + RL_R3000A_GUARD_IN_DELAY, 0x80001004u, 0x4C000000u, 0);
    CHECK_EQ(v, 0x80000080u);
    CHECK_EQ(c->cp0_cause, RL_R3000A_CAUSE_BD | 3u << 28 | RL_R3000A_EXC_CPU << 2);
    CHECK_EQ(c->cp0_epc, 0x80001000u);
}

TEST(r3000a_address_error_sets_badvaddr)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_r3000a_guard(c, RL_R3000A_GUARD_EXC + RL_R3000A_EXC_ADEL, 0x80001000u, 0x8C820001u, 0x00001001u);
    CHECK_EQ(c->cp0_bad_vaddr, 0x1001u);
    CHECK_EQ(c->cp0_cause & RL_R3000A_CAUSE_EXC, RL_R3000A_EXC_ADEL << 2);
    rl_r3000a_guard(c, RL_R3000A_GUARD_EXC + RL_R3000A_EXC_SYS, 0x80001000u, 0x0000000Cu, 0x12345678u);
    CHECK_EQ(c->cp0_bad_vaddr, 0x1001u);
}

TEST(r3000a_an_exception_lands_the_load_in_flight)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->r[5] = 1;
    c->load_reg = 5;
    c->load_val = 0xABCD1234u;
    rl_r3000a_exception(c, RL_R3000A_EXC_SYS, 0x80001000u, false, 0);
    CHECK_EQ(c->r[5], 0xABCD1234u);
    CHECK_EQ(c->load_reg, 0u);
    c->load_reg = 0;
    c->load_val = 77;
    rl_r3000a_land_load(c);
    CHECK_EQ(c->r[0], 0u);
}

TEST(r3000a_interrupts_need_iec_and_the_im_bit)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->cp0_status = RL_R3000A_SR_IEC | 0x0400u;
    c->cp0_cause = 0;
    CHECK(!rl_r3000a_irq_pending(c));
    rl_r3000a_set_ip(c, 1u << 2);
    CHECK(rl_r3000a_irq_pending(c));
    CHECK_EQ(c->cp0_cause, 0x0400u);
    CHECK_EQ(c->time.budget, 0);
    c->cp0_status = 0x0400u;
    CHECK(!rl_r3000a_irq_pending(c));
    c->cp0_status = RL_R3000A_SR_IEC | 0x0800u;
    CHECK(!rl_r3000a_irq_pending(c));
    c->cp0_status = RL_R3000A_SR_IEC | 0x0100u;
    c->cp0_cause = RL_R3000A_CAUSE_IP0;
    CHECK(rl_r3000a_irq_pending(c));
    c->cp0_cause = RL_R3000A_CAUSE_IP1;
    CHECK(!rl_r3000a_irq_pending(c));
    rl_r3000a_set_ip(c, 0);
    CHECK_EQ(c->cp0_cause & RL_R3000A_CAUSE_IP2, 0u);
}

TEST(r3000a_calls_and_returns_use_the_frame_stack)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int r = rl_r3000a_run(c, NULL, 0x80001000u);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(hs.after, 1);
    CHECK_EQ(c->r[2], 2u);
    CHECK_EQ(c->depth, 0u);
}

TEST(r3000a_an_interrupt_is_entered_and_returned_from)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->cp0_status = RL_R3000A_SR_IEC | 0x0100u;
    c->cp0_cause = RL_R3000A_CAUSE_IP0;
    g_ip = 0;
    int r = rl_r3000a_run(c, NULL, 0x80004000u);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(hs.handler_runs, 1);
    CHECK_EQ(hs.epc_seen, 0x80004004u);
    CHECK_EQ(hs.after, 1);
    CHECK_EQ(c->cp0_status, RL_R3000A_SR_IEC | 0x0100u);
    CHECK_EQ(c->cp0_cause & RL_R3000A_CAUSE_EXC, 0u);
    CHECK_EQ(c->irq_open, 0u);
    CHECK_EQ(c->depth, 0u);
}

TEST(r3000a_a_masked_interrupt_is_not_taken)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->cp0_status = 0x0100u;
    c->cp0_cause = RL_R3000A_CAUSE_IP0;
    g_ip = 0;
    int r = rl_r3000a_run(c, NULL, 0x80004000u);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(hs.handler_runs, 0);
    CHECK_EQ(hs.after, 1);
}

TEST(r3000a_bad_vaddr_is_base_plus_the_signed_offset)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->r[4] = 0x80001000u;
    CHECK_EQ(rl_r3000a_bad_vaddr(c, 0x8C830003u), 0x80001003u);
    CHECK_EQ(rl_r3000a_bad_vaddr(c, 0x8C83FFFFu), 0x80000FFFu);
    c->r[0] = 0;
    CHECK_EQ(rl_r3000a_bad_vaddr(c, 0x8C000005u), 5u);
}
