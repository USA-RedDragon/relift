/**
 * @file test_m6809.c
 * @brief The 6809 CPU layer over the core and the device scheduler with a
 * synthetic machine (IRQ and FIRQ levels, an NMI edge latch, a RESET input,
 * a timer) that is no real computer: context layout, the interrupt entry
 * through the entry blocks, the I and F masks, the NMI edge, RESET, the CWAI
 * and SYNC waits, cycle totals and crash report text. This binary links the
 * core and the 6809 layer only.
 */
#include "m6809.h"
#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "m6809-test",
    .page_size = 0x1000,
    .address_bits = 26,
    .tick_hz = 1000000,
};

#define CYC_IRQ 19
#define CYC_FIRQ 10
#define CYC_NMI 19

/** @brief The synthetic machine: the input levels and latches and what the CPU acknowledged. */
static struct {
    uint8_t irq;
    uint8_t firq;
    uint8_t nmi;
    uint8_t reset;
    uint32_t acks[8];
    int ack_count;
    rl_sched *sched;
    int release_on_ack;
} mc;

static uint8_t mc_pending(void *o)
{
    (void)o;
    return (uint8_t)((mc.irq ? RL_M6809_PEND_IRQ : 0u) | (mc.firq ? RL_M6809_PEND_FIRQ : 0u) |
                     (mc.nmi ? RL_M6809_PEND_NMI : 0u) | (mc.reset ? RL_M6809_PEND_RESET : 0u));
}

static void mc_ack(void *o, uint32_t bit)
{
    (void)o;
    mc.acks[mc.ack_count++ & 7] = bit;
    if (bit == RL_M6809_PEND_NMI) {
        mc.nmi = 0;
        rl_sched_lower(mc.sched, RL_M6809_LINE_NMI);
    } else if (bit == RL_M6809_PEND_RESET) {
        mc.reset = 0;
        rl_sched_lower(mc.sched, RL_M6809_LINE_RESET);
    } else if (bit == RL_M6809_PEND_FIRQ && mc.release_on_ack) {
        mc.firq = 0;
        rl_sched_lower(mc.sched, RL_M6809_LINE_FIRQ);
    } else if (bit == RL_M6809_PEND_IRQ && mc.release_on_ack) {
        mc.irq = 0;
        rl_sched_lower(mc.sched, RL_M6809_LINE_IRQ);
    }
}

static const rl_m6809_ints ints = {.pending = mc_pending, .ack = mc_ack};

static uint8_t ram[0x10000];

static void raise_irq(void)
{
    mc.irq = 1;
    rl_sched_raise(mc.sched, RL_M6809_LINE_IRQ);
}

static void raise_firq(void)
{
    mc.firq = 1;
    rl_sched_raise(mc.sched, RL_M6809_LINE_FIRQ);
}

static void raise_nmi(void)
{
    mc.nmi = 1;
    rl_sched_raise(mc.sched, RL_M6809_LINE_NMI);
}

static void raise_reset(void)
{
    mc.reset = 1;
    rl_sched_raise(mc.sched, RL_M6809_LINE_RESET);
}

/** @brief What the entry blocks saw. */
static struct {
    int runs;
    uint32_t kind;
    uint16_t ret;
    uint16_t s_in;
    uint8_t fi_in;
    uint8_t ff_in;
    uint16_t vec_in;
    uint16_t rewrite_to;
    int landed;
    int resets;
} hs;

/**
 * @brief An entry block as lifted code behaves (the generated template):
 * pushes the return address (low byte first, so the high byte is at the
 * lower address), sets the masks, charges its cycles, and "runs" the handler,
 * whose RTI pulls the address back.
 */
static int entry(rl_ctx *c, uint8_t *mem, uint32_t kind, int cycles, int mask_f)
{
    hs.kind = kind;
    hs.ret = c->pc;
    hs.s_in = c->s;
    hs.fi_in = c->fi;
    hs.ff_in = c->ff;
    hs.vec_in = c->vec;
    hs.runs++;
    mem[--c->s] = (uint8_t)c->pc;
    mem[--c->s] = (uint8_t)(c->pc >> 8);
    c->fi = 1;
    if (mask_f)
        c->ff = 1;
    c->time.budget -= cycles;
    if (hs.rewrite_to) {
        mem[c->s] = (uint8_t)(hs.rewrite_to >> 8);
        mem[(uint16_t)(c->s + 1u)] = (uint8_t)hs.rewrite_to;
    }
    c->s = (uint16_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_M6809_ENTRY_IRQ, CYC_IRQ, 0); }
static uint64_t entry_firq(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_M6809_ENTRY_FIRQ, CYC_FIRQ, 1); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_M6809_ENTRY_NMI, CYC_NMI, 1); }
static uint64_t entry_wake(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_M6809_ENTRY_WAKE, 3, c->vec != RL_M6809_VEC_IRQ); }

static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.resets++;
    hs.ret = c->pc;
    c->dp = 0;
    c->fi = 1;
    c->ff = 1;
    return RL_OK;
}

static uint64_t task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.landed++;
    c->x = 0x7777;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x3000, 4, 0, task},
    {RL_M6809_ENTRY + RL_M6809_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_M6809_ENTRY + RL_M6809_ENTRY_FIRQ, 1, 0, entry_firq},
    {RL_M6809_ENTRY + RL_M6809_ENTRY_NMI, 1, 0, entry_nmi},
    {RL_M6809_ENTRY + RL_M6809_ENTRY_RESET, 1, 0, entry_reset},
    {RL_M6809_ENTRY + RL_M6809_ENTRY_WAKE, 1, 0, entry_wake},
};

static int boot(struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    if (rl_core_init(&test_guest, rl_m6809_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "m6809-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(&hs, 0, sizeof hs);
    memset(ram, 0, sizeof ram);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    if (!t || !s || !k || rl_m6809_attach(k, t, &ints) != 0)
        return -1;
    mc.sched = s;
    t->ctx->s = 0x8000;
    rl_sched_run(k);
    *out = t;
    *sout = s;
    *kout = k;
    return 0;
}

static int capture_begin(int fds[2])
{
    fflush(stderr);
    if (pipe(fds) != 0)
        return -1;
    int saved = dup(2);
    dup2(fds[1], 2);
    return saved;
}

static void capture_end(int fds[2], int saved, char *buf, size_t n)
{
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fds[1]);
    ssize_t got = read(fds[0], buf, n - 1);
    buf[got > 0 ? got : 0] = 0;
    close(fds[0]);
}

static void irq_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    (void)when;
    raise_irq();
}

static void firq_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    (void)when;
    raise_firq();
}

static void nmi_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    (void)when;
    raise_nmi();
}

static void reset_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    (void)when;
    raise_reset();
}

TEST(m6809_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_m6809_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_size, 120);
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(!d->big_endian);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK(rl_ctx_time(c) == &c->time);
    CHECK((void *)rl_common(c) == (void *)&c->pend);
    CHECK(rl_common(c)->thread == t);
    CHECK_EQ(c->fi, 1);
    CHECK_EQ(c->ff, 1);
    CHECK_EQ(c->state, RL_M6809_RUN);
    rl_thread_free(t);
}

/** @brief The register slots of cpus/m6809/src/regs.rs, in order: name, width in bytes, offset and size in the context. */
TEST(m6809_context_holds_the_slots_in_the_model_order)
{
    static const struct {
        const char *slot;
        size_t off, size;
    } slots[] = {
        {"a", offsetof(rl_ctx, a), sizeof(((rl_ctx *)0)->a)},
        {"b", offsetof(rl_ctx, b), sizeof(((rl_ctx *)0)->b)},
        {"dp", offsetof(rl_ctx, dp), sizeof(((rl_ctx *)0)->dp)},
        {"fe", offsetof(rl_ctx, fe), sizeof(((rl_ctx *)0)->fe)},
        {"ff", offsetof(rl_ctx, ff), sizeof(((rl_ctx *)0)->ff)},
        {"fh", offsetof(rl_ctx, fh), sizeof(((rl_ctx *)0)->fh)},
        {"fi", offsetof(rl_ctx, fi), sizeof(((rl_ctx *)0)->fi)},
        {"fn", offsetof(rl_ctx, fn), sizeof(((rl_ctx *)0)->fn)},
        {"fz", offsetof(rl_ctx, fz), sizeof(((rl_ctx *)0)->fz)},
        {"fv", offsetof(rl_ctx, fv), sizeof(((rl_ctx *)0)->fv)},
        {"fc", offsetof(rl_ctx, fc), sizeof(((rl_ctx *)0)->fc)},
        {"x", offsetof(rl_ctx, x), sizeof(((rl_ctx *)0)->x)},
        {"y", offsetof(rl_ctx, y), sizeof(((rl_ctx *)0)->y)},
        {"u", offsetof(rl_ctx, u), sizeof(((rl_ctx *)0)->u)},
        {"s", offsetof(rl_ctx, s), sizeof(((rl_ctx *)0)->s)},
        {"pc", offsetof(rl_ctx, pc), sizeof(((rl_ctx *)0)->pc)},
        {"vec", offsetof(rl_ctx, vec), sizeof(((rl_ctx *)0)->vec)},
    };
    size_t at = 0;
    for (size_t i = 0; i < sizeof slots / sizeof slots[0]; i++) {
        CHECK(slots[i].off >= at);
        CHECK_EQ(slots[i].off % slots[i].size, 0);
        at = slots[i].off + slots[i].size;
    }
    CHECK_EQ(sizeof slots / sizeof slots[0], 17);
    CHECK(at <= offsetof(rl_ctx, state));
}

TEST(m6809_abi_constants_match_the_lifter)
{
    CHECK_EQ(RL_M6809_HALF, 0x10000);
    CHECK_EQ(RL_M6809_OTHER, 0x20000);
    CHECK_EQ(RL_M6809_ENTRY, 0x40000);
    CHECK_EQ(RL_M6809_ENTRY_IRQ, 0);
    CHECK_EQ(RL_M6809_ENTRY_FIRQ, 1);
    CHECK_EQ(RL_M6809_ENTRY_NMI, 2);
    CHECK_EQ(RL_M6809_ENTRY_RESET, 3);
    CHECK_EQ(RL_M6809_ENTRY_WAKE, 4);
    CHECK_EQ(RL_M6809_VEC_IRQ, 0xFFF8);
    CHECK_EQ(RL_M6809_VEC_FIRQ, 0xFFF6);
    CHECK_EQ(RL_M6809_VEC_NMI, 0xFFFC);
    CHECK_EQ(RL_M6809_VEC_RESET, 0xFFFE);
}

TEST(m6809_cc_packs_the_flags)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_m6809_cc(&c), 0x00);
    rl_m6809_set_cc(&c, 0xFF);
    CHECK_EQ(c.fe, 1);
    CHECK_EQ(c.ff, 1);
    CHECK_EQ(c.fh, 1);
    CHECK_EQ(c.fi, 1);
    CHECK_EQ(c.fn, 1);
    CHECK_EQ(c.fz, 1);
    CHECK_EQ(c.fv, 1);
    CHECK_EQ(c.fc, 1);
    CHECK_EQ(rl_m6809_cc(&c), 0xFF);
    rl_m6809_set_cc(&c, 0x50);
    CHECK_EQ(c.ff, 1);
    CHECK_EQ(c.fi, 1);
    CHECK_EQ(c.fe, 0);
    CHECK_EQ(rl_m6809_cc(&c), 0x50);
    char buf[9];
    CHECK(!strcmp(rl_m6809_flags_str(0xFF, buf), "EFHINZVC"));
    CHECK(!strcmp(rl_m6809_flags_str(0x50, buf), "-F-I----"));
}

TEST(m6809_irq_with_i_clear_runs_the_irq_entry_with_the_return_address)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    mc.release_on_ack = 1;
    raise_irq();
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0234), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_IRQ);
    CHECK_EQ(hs.ret, 0x0234);
    CHECK_EQ(hs.s_in, 0x8000);
    CHECK_EQ(hs.fi_in, 0);
    CHECK_EQ(c->s, 0x8000);
    CHECK_EQ(rl_sched_cycles(k), CYC_IRQ);
    CHECK_EQ(rl_sched_get_stats(s)->irqs, 1);
    CHECK_EQ(mc.ack_count, 1);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_irq_is_masked_by_i_and_taken_once_i_clears)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->ff = 0;
    mc.release_on_ack = 1;
    raise_irq();
    CHECK_EQ(rl_sync(c, ram, 0x0300), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(mc.ack_count, 0);
    CHECK_EQ(mc.irq, 1);
    CHECK(rl_sched_clock(k)->budget <= 0);
    c->fi = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0301), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret, 0x0301);
    CHECK_EQ(mc.irq, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0302), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_firq_with_f_clear_runs_the_firq_entry_and_leaves_i)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->ff = 0;
    mc.release_on_ack = 1;
    raise_firq();
    CHECK_EQ(rl_sync(c, ram, 0x0400), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_FIRQ);
    CHECK_EQ(hs.ret, 0x0400);
    CHECK_EQ(hs.ff_in, 0);
    CHECK_EQ(c->ff, 1);
    CHECK_EQ(rl_sched_cycles(k), CYC_FIRQ);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_FIRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_firq_is_masked_by_f_and_irq_by_i_independently)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    mc.release_on_ack = 1;
    raise_firq();
    CHECK_EQ(rl_sync(c, ram, 0x0500), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(mc.firq, 1);
    c->fi = 1;
    c->ff = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0501), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_FIRQ);
    CHECK_EQ(mc.firq, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_firq_comes_before_irq)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    c->ff = 0;
    mc.release_on_ack = 1;
    raise_irq();
    raise_firq();
    CHECK_EQ(rl_sync(c, ram, 0x0600), RL_OK);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_FIRQ);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_FIRQ);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(mc.irq, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_nmi_is_one_edge_taken_with_the_masks_set)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->fi, 1);
    CHECK_EQ(c->ff, 1);
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0700), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_NMI);
    CHECK_EQ(hs.ret, 0x0700);
    CHECK_EQ(mc.nmi, 0);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_NMI);
    CHECK_EQ(rl_sched_cycles(k), CYC_NMI);
    CHECK_EQ(rl_sync(c, ram, 0x0701), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_nmi_comes_before_firq_and_irq)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    c->ff = 0;
    mc.release_on_ack = 1;
    raise_irq();
    raise_firq();
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0800), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_NMI);
    CHECK_EQ(mc.irq, 1);
    CHECK_EQ(mc.firq, 1);
    c->fi = 0;
    c->ff = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0801), RL_OK);
    CHECK_EQ(hs.runs, 2);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_FIRQ);
    c->fi = 0;
    c->ff = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0802), RL_OK);
    CHECK_EQ(hs.runs, 3);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_NMI);
    CHECK_EQ(mc.acks[1], RL_M6809_PEND_FIRQ);
    CHECK_EQ(mc.acks[2], RL_M6809_PEND_IRQ);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_IRQ);
    CHECK_EQ(rl_sched_cycles(k), CYC_NMI + CYC_FIRQ + CYC_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_a_handler_that_returns_elsewhere_redirects)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    hs.rewrite_to = 0x3000;
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0900), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x3000);
    CHECK_EQ(rl_sched_get_stats(s)->redirects, 1);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_m6809_run(c, ram, 0x3000), RL_OK);
    CHECK_EQ(hs.landed, 1);
    CHECK_EQ(c->x, 0x7777);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_reset_redirects_to_the_reset_entry_before_everything)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->dp = 0x55;
    raise_reset();
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0A00), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, RL_M6809_ENTRY + RL_M6809_ENTRY_RESET);
    CHECK_EQ(mc.reset, 0);
    CHECK_EQ(mc.nmi, 1);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_m6809_run(c, ram, RL_M6809_ENTRY + RL_M6809_ENTRY_RESET), RL_OK);
    CHECK_EQ(hs.resets, 1);
    CHECK_EQ(hs.ret, 0x0A00);
    CHECK_EQ(c->dp, 0);
    CHECK_EQ(c->fi, 1);
    CHECK_EQ(c->ff, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_cwai_waits_for_an_unmasked_irq_and_returns_its_vector_for_the_wake_entry)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    c->ff = 1;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = irq_fire, .dev = &dev};
    rl_sched_post(s, &ev, 4000);
    mc.release_on_ack = 1;
    uint64_t before = rl_sched_cycles(k);
    uint16_t vec = rl_m6809_wait_cwai(c, ram);
    CHECK(rl_sched_cycles(k) - before >= 4000);
    CHECK_EQ(vec, RL_M6809_VEC_IRQ);
    CHECK_EQ(c->state, RL_M6809_RUN);
    CHECK_EQ(mc.ack_count, 1);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_IRQ);
    CHECK_EQ(mc.irq, 0);
    c->vec = vec;
    c->pc = 0x0B00;
    rl_fn wake = rl_find(c, RL_M6809_ENTRY + RL_M6809_ENTRY_WAKE);
    CHECK(wake != NULL);
    uint64_t at = rl_sched_cycles(k);
    CHECK_EQ(wake(c, ram), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_WAKE);
    CHECK_EQ(hs.vec_in, RL_M6809_VEC_IRQ);
    CHECK_EQ(rl_sched_cycles(k) - at, 3);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_cwai_ignores_a_masked_irq_and_wakes_on_the_firq_after_it)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 1;
    c->ff = 0;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event e1 = {.fire = irq_fire, .dev = &dev};
    rl_event e2 = {.fire = firq_fire, .dev = &dev};
    rl_sched_post(s, &e1, 1000);
    rl_sched_post(s, &e2, 3000);
    mc.release_on_ack = 1;
    uint16_t vec = rl_m6809_wait_cwai(c, ram);
    CHECK(rl_sched_now(k) >= 3000);
    CHECK_EQ(vec, RL_M6809_VEC_FIRQ);
    CHECK_EQ(mc.ack_count, 1);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_FIRQ);
    CHECK_EQ(mc.irq, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_cwai_wakes_on_nmi_with_every_mask_set)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = nmi_fire, .dev = &dev};
    rl_sched_post(s, &ev, 2500);
    uint16_t vec = rl_m6809_wait_cwai(c, ram);
    CHECK(rl_sched_now(k) >= 2500);
    CHECK_EQ(vec, RL_M6809_VEC_NMI);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_NMI);
    CHECK_EQ(mc.nmi, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_cwai_with_nothing_to_wake_it_stops_the_guest)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    int fds[2];
    char out[1024];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    uint16_t vec = rl_m6809_wait_cwai(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(vec, RL_M6809_VEC_RESET);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "CWAI with no interrupt that can wake the CPU") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_sync_wakes_on_a_masked_irq_and_continues_without_taking_it)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->fi, 1);
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = irq_fire, .dev = &dev};
    rl_sched_post(s, &ev, 4000);
    mc.release_on_ack = 1;
    uint64_t before = rl_sched_cycles(k);
    rl_m6809_wait_sync(c, ram);
    CHECK(rl_sched_cycles(k) - before >= 4000);
    CHECK_EQ(c->state, RL_M6809_RUN);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0C00), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(mc.ack_count, 0);
    CHECK_EQ(mc.irq, 1);
    c->fi = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0C01), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_sync_wakes_on_a_firq_and_takes_it_when_f_is_clear)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->ff = 0;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = firq_fire, .dev = &dev};
    rl_sched_post(s, &ev, 1500);
    mc.release_on_ack = 1;
    rl_m6809_wait_sync(c, ram);
    CHECK(rl_sched_now(k) >= 1500);
    CHECK_EQ(rl_sync(c, ram, 0x0D00), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_M6809_ENTRY_FIRQ);
    CHECK_EQ(hs.ret, 0x0D00);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_sync_with_nothing_to_wake_it_stops_the_guest)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    int fds[2];
    char out[1024];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_m6809_wait_sync(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "SYNC with no interrupt that can wake the CPU") != NULL);
    CHECK_EQ(rl_sync(c, ram, 0x0E00), RL_PENDING);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_reset_wakes_a_waiting_cwai_and_clears_dp)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->dp = 0x40;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = reset_fire, .dev = &dev};
    rl_sched_post(s, &ev, 900);
    uint16_t vec = rl_m6809_wait_cwai(c, ram);
    CHECK_EQ(vec, RL_M6809_VEC_RESET);
    CHECK_EQ(c->dp, 0);
    CHECK_EQ(mc.acks[0], RL_M6809_PEND_RESET);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(m6809_a_miss_reports_the_target)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK(rl_find(c, 0x3000) != NULL);
    CHECK(rl_find(c, 0x3001) == NULL);
    CHECK(rl_lookup(c, 0x3001) == rl_dispatch_miss);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int r = rl_indirect(c, 0x4567)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(r, RL_PENDING);
    CHECK(strstr(out, "4567") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}
