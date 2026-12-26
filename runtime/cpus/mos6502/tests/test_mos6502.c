/**
 * @file test_mos6502.c
 * @brief The 6502 family CPU layer over the core and the device scheduler
 * with a synthetic machine (an IRQ level, an NMI edge latch, a RESET input,
 * a timer) that is no real computer: context layout, the interrupt entry
 * through the entry blocks, I masking, the NMI edge, the redirect path, JAM,
 * WAI, STP and crash report text. This binary links the core and the 6502
 * layer only.
 */
#include "mos6502.h"
#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "mos6502-test",
    .page_size = 0x1000,
    .address_bits = 26,
    .tick_hz = 1789773,
};

/** @brief The synthetic machine: the IRQ level, the NMI latch, the RESET input and what the CPU acknowledged. */
static struct {
    uint8_t level;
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
    return (uint8_t)((mc.level ? RL_MOS6502_PEND_IRQ : 0u) | (mc.nmi ? RL_MOS6502_PEND_NMI : 0u) |
                     (mc.reset ? RL_MOS6502_PEND_RESET : 0u));
}

static void mc_ack(void *o, uint32_t bit)
{
    (void)o;
    mc.acks[mc.ack_count++ & 7] = bit;
    if (bit == RL_MOS6502_PEND_NMI) {
        mc.nmi = 0;
        rl_sched_lower(mc.sched, RL_MOS6502_LINE_NMI);
    } else if (bit == RL_MOS6502_PEND_RESET) {
        mc.reset = 0;
        rl_sched_lower(mc.sched, RL_MOS6502_LINE_RESET);
    } else if (mc.release_on_ack) {
        mc.level = 0;
        rl_sched_lower(mc.sched, RL_MOS6502_LINE_IRQ);
    }
}

static const rl_mos6502_ints ints = {.pending = mc_pending, .ack = mc_ack};

static uint8_t ram[0x10000];

static void raise_irq(void)
{
    mc.level = 1;
    rl_sched_raise(mc.sched, RL_MOS6502_LINE_IRQ);
}

static void raise_nmi(void)
{
    mc.nmi = 1;
    rl_sched_raise(mc.sched, RL_MOS6502_LINE_NMI);
}

static void raise_reset(void)
{
    mc.reset = 1;
    rl_sched_raise(mc.sched, RL_MOS6502_LINE_RESET);
}

/** @brief What the entry blocks saw. */
static struct {
    int runs;
    uint32_t kind;
    uint16_t ret;
    uint8_t s_in;
    uint8_t fi_in;
    uint8_t pushed_p;
    uint16_t rewrite_to;
    int landed;
    int resets;
} hs;

/**
 * @brief An entry block as lifted code behaves (the generated template):
 * pushes ret and P with B clear, sets I, charges 7 cycles, and "runs" the
 * handler, whose RTI pulls P and the return address.
 */
static int entry(rl_ctx *c, uint8_t *mem, uint32_t kind)
{
    hs.kind = kind;
    hs.ret = c->ret;
    hs.s_in = c->s;
    hs.fi_in = c->fi;
    hs.runs++;
    uint8_t p = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    hs.pushed_p = p;
    mem[0x100u | c->s] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem[0x100u | c->s] = (uint8_t)c->ret;
    c->s--;
    mem[0x100u | c->s] = p;
    c->s--;
    c->fi = 1;
    c->time.budget -= 7;
    if (hs.rewrite_to) {
        mem[0x100u | (uint8_t)(c->s + 2u)] = (uint8_t)hs.rewrite_to;
        mem[0x100u | (uint8_t)(c->s + 3u)] = (uint8_t)(hs.rewrite_to >> 8);
    }
    c->s++;
    rl_mos6502_set_p(c, mem[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_MOS6502_ENTRY_IRQ); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_MOS6502_ENTRY_NMI); }

static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.resets++;
    hs.ret = c->ret;
    c->s = (uint8_t)(c->s - 3u);
    c->fi = 1;
    return RL_OK;
}

static uint64_t task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.landed++;
    c->x = 77;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x3000, 4, 0, task},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET, 1, 0, entry_reset},
};

static int boot(struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    if (rl_core_init(&test_guest, rl_mos6502_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "mos6502-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(&hs, 0, sizeof hs);
    memset(ram, 0, sizeof ram);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    if (!t || !s || !k || rl_mos6502_attach(k, t, &ints) != 0)
        return -1;
    mc.sched = s;
    t->ctx->s = 0xFD;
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

TEST(mos6502_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_mos6502_cpu();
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
    CHECK_EQ(c->state, RL_MOS6502_RUN);
    rl_thread_free(t);
}
TEST(mos6502_irq_after_cli_waits_for_the_next_instruction)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->fi, 1);
    mc.release_on_ack = 1;
    raise_irq();
    c->fi = 0;
    rl_mos6502_poll(c, ram, 1);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0301), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(c->ipoll, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0303), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret, 0x0303);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_irq_pending_at_sei_is_taken_after_it_with_i_pushed_set)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    mc.release_on_ack = 1;
    raise_irq();
    c->fi = 1;
    rl_mos6502_poll(c, ram, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0401), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret, 0x0401);
    CHECK_EQ(hs.pushed_p & 0x04, 0x04);
    CHECK_EQ(c->ipoll, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}


/** @brief The register slots of cpus/mos6502/src/regs.rs, in order: name, offset and size in the context. */
TEST(mos6502_context_holds_the_slots_in_the_model_order)
{
    static const struct {
        const char *slot;
        size_t off, size;
    } slots[] = {
        {"a", offsetof(rl_ctx, a), sizeof(((rl_ctx *)0)->a)},
        {"x", offsetof(rl_ctx, x), sizeof(((rl_ctx *)0)->x)},
        {"y", offsetof(rl_ctx, y), sizeof(((rl_ctx *)0)->y)},
        {"s", offsetof(rl_ctx, s), sizeof(((rl_ctx *)0)->s)},
        {"fn", offsetof(rl_ctx, fn), sizeof(((rl_ctx *)0)->fn)},
        {"fv", offsetof(rl_ctx, fv), sizeof(((rl_ctx *)0)->fv)},
        {"fd", offsetof(rl_ctx, fd), sizeof(((rl_ctx *)0)->fd)},
        {"fi", offsetof(rl_ctx, fi), sizeof(((rl_ctx *)0)->fi)},
        {"fz", offsetof(rl_ctx, fz), sizeof(((rl_ctx *)0)->fz)},
        {"fc", offsetof(rl_ctx, fc), sizeof(((rl_ctx *)0)->fc)},
        {"ea", offsetof(rl_ctx, ea), sizeof(((rl_ctx *)0)->ea)},
        {"pc", offsetof(rl_ctx, ret), sizeof(((rl_ctx *)0)->ret)},
        {"dl", offsetof(rl_ctx, dl), sizeof(((rl_ctx *)0)->dl)},
        {"ft", offsetof(rl_ctx, ft), sizeof(((rl_ctx *)0)->ft)},
        {"spd", offsetof(rl_ctx, spd), sizeof(((rl_ctx *)0)->spd)},
        {"mpr0", offsetof(rl_ctx, mpr0), 1},
        {"mpr1", offsetof(rl_ctx, mpr1), 1},
        {"mpr2", offsetof(rl_ctx, mpr2), 1},
        {"mpr3", offsetof(rl_ctx, mpr3), 1},
        {"mpr4", offsetof(rl_ctx, mpr4), 1},
        {"mpr5", offsetof(rl_ctx, mpr5), 1},
        {"mpr6", offsetof(rl_ctx, mpr6), 1},
        {"mpr7", offsetof(rl_ctx, mpr7), 1},
    };
    size_t at = 0;
    for (size_t i = 0; i < sizeof slots / sizeof slots[0]; i++) {
        CHECK(slots[i].off >= at);
        CHECK_EQ(slots[i].off % slots[i].size, 0);
        at = slots[i].off + slots[i].size;
    }
    CHECK_EQ(sizeof slots / sizeof slots[0], 23);
    CHECK(at <= offsetof(rl_ctx, state));
}

TEST(mos6502_p_packs_the_flags_with_b_and_bit_5)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_mos6502_p(&c), 0x30);
    rl_mos6502_set_p(&c, 0xCF);
    CHECK_EQ(c.fn, 1);
    CHECK_EQ(c.fv, 1);
    CHECK_EQ(c.fd, 1);
    CHECK_EQ(c.fi, 1);
    CHECK_EQ(c.fz, 1);
    CHECK_EQ(c.fc, 1);
    CHECK_EQ(rl_mos6502_p(&c), 0xFF);
    char buf[9];
    CHECK(!strcmp(rl_mos6502_flags_str(0xFF, buf), "NV1BDIZC"));
    CHECK(!strcmp(rl_mos6502_flags_str(0x24, buf), "--1--I--"));
}

TEST(mos6502_irq_with_i_clear_runs_the_irq_entry_with_the_return_address)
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
    CHECK_EQ(hs.kind, RL_MOS6502_ENTRY_IRQ);
    CHECK_EQ(hs.ret, 0x0234);
    CHECK_EQ(hs.s_in, 0xFD);
    CHECK_EQ(hs.fi_in, 0);
    CHECK_EQ(hs.pushed_p & 0x10, 0);
    CHECK_EQ(c->s, 0xFD);
    CHECK_EQ(c->fi, 0);
    CHECK_EQ(rl_sched_cycles(k), 7);
    CHECK_EQ(rl_sched_get_stats(s)->irqs, 1);
    CHECK_EQ(mc.ack_count, 1);
    CHECK_EQ(mc.acks[0], RL_MOS6502_PEND_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_irq_is_masked_by_i_and_taken_once_i_clears)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->fi, 1);
    mc.release_on_ack = 1;
    raise_irq();
    CHECK_EQ(rl_sync(c, ram, 0x0300), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(mc.ack_count, 0);
    CHECK(rl_sched_clock(k)->budget <= 0);
    c->fi = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0301), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret, 0x0301);
    CHECK_EQ(mc.level, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0302), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_nmi_is_one_edge_taken_with_i_set)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0400), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_MOS6502_ENTRY_NMI);
    CHECK_EQ(hs.ret, 0x0400);
    CHECK_EQ(hs.fi_in, 1);
    CHECK_EQ(mc.nmi, 0);
    CHECK_EQ(mc.acks[0], RL_MOS6502_PEND_NMI);
    CHECK_EQ(rl_sync(c, ram, 0x0401), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_nmi_comes_before_irq)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    mc.release_on_ack = 1;
    raise_irq();
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0500), RL_OK);
    CHECK_EQ(hs.runs, 2);
    CHECK_EQ(mc.acks[0], RL_MOS6502_PEND_NMI);
    CHECK_EQ(mc.acks[1], RL_MOS6502_PEND_IRQ);
    CHECK_EQ(hs.kind, RL_MOS6502_ENTRY_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_a_handler_that_returns_elsewhere_redirects)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    hs.rewrite_to = 0x3000;
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0600), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x3000);
    CHECK_EQ(rl_sched_get_stats(s)->redirects, 1);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_mos6502_run(c, ram, 0x3000), RL_OK);
    CHECK_EQ(hs.landed, 1);
    CHECK_EQ(c->x, 77);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_reset_redirects_to_the_reset_entry)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    raise_reset();
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x0700), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    CHECK_EQ(mc.reset, 0);
    CHECK_EQ(mc.nmi, 1);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_mos6502_run(c, ram, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET), RL_OK);
    CHECK_EQ(hs.resets, 1);
    CHECK_EQ(hs.ret, 0x0700);
    CHECK_EQ(c->s, 0xFA);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_jam_stops_with_a_report_at_the_next_sync_point)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    ram[0x0812] = 0x02;
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_mos6502_jam(c, ram);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(c->state, RL_MOS6502_JAMMED);
    int r = rl_sync(c, ram, 0x0812);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "JAM opcode 0x02 at guest pc 0x0812") != NULL);
    CHECK(strstr(out, "jammed") != NULL);
    CHECK_EQ(hs.runs, 0);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_wai_wakes_on_a_masked_irq_without_taking_it)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = irq_fire, .dev = &dev};
    rl_sched_post(s, &ev, 4000);
    mc.release_on_ack = 1;
    uint64_t before = rl_sched_cycles(k);
    rl_mos6502_wai(c, ram);
    CHECK(rl_sched_cycles(k) - before >= 4000);
    CHECK_EQ(c->state, RL_MOS6502_RUN);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0900), RL_OK);
    CHECK_EQ(hs.runs, 0);
    c->fi = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0901), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_MOS6502_ENTRY_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_wai_wakes_on_nmi_and_takes_it)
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
    rl_mos6502_wai(c, ram);
    CHECK(rl_sched_now(k) >= 2500);
    CHECK_EQ(rl_sync(c, ram, 0x0A00), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_MOS6502_ENTRY_NMI);
    CHECK_EQ(hs.ret, 0x0A00);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_wai_with_nothing_to_wake_it_stops_the_guest)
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
    rl_mos6502_wai(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "WAI with no interrupt that can wake the CPU") != NULL);
    CHECK_EQ(rl_sync(c, ram, 0x0B00), RL_PENDING);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_stp_ignores_irq_and_nmi_until_reset)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event e1 = {.fire = irq_fire, .dev = &dev};
    rl_event e2 = {.fire = nmi_fire, .dev = &dev};
    rl_event e3 = {.fire = reset_fire, .dev = &dev};
    rl_sched_post(s, &e1, 1000);
    rl_sched_post(s, &e2, 2000);
    rl_sched_post(s, &e3, 6000);
    rl_mos6502_stp(c, ram);
    CHECK(rl_sched_now(k) >= 6000);
    CHECK_EQ(c->state, RL_MOS6502_STOP);
    CHECK_EQ(rl_sync(c, ram, 0x0C00), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    CHECK_EQ(c->state, RL_MOS6502_RUN);
    CHECK_EQ(hs.runs, 0);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(mos6502_a_miss_reports_the_target)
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

TEST(huc6280_mprs_map_logical_to_physical)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    c.mpr1 = 0xF8;
    c.mpr2 = 0x10;
    c.mpr7 = 0x00;
    CHECK_EQ(rl_huc6280_phys(&c, 0x2005), 0x1F0005u);
    CHECK_EQ(rl_huc6280_phys(&c, 0x4000), 0x20000u);
    CHECK_EQ(rl_huc6280_phys(&c, 0x5FFF), 0x21FFFu);
    CHECK_EQ(rl_huc6280_phys(&c, 0xFFFE), 0x1FFEu);
    c.mpr7 = 0xFF;
    CHECK_EQ(rl_huc6280_phys(&c, 0xE003), 0x1FE003u);
}

TEST(huc6280_speed_scales_cycles_to_master_clocks)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_huc6280_clocks(&c, 7), 84u);
    c.spd = 1;
    CHECK_EQ(rl_huc6280_clocks(&c, 7), 21u);
}

static uint8_t huc_pend;

static uint8_t huc_pending(void *o)
{
    (void)o;
    return huc_pend;
}

static void huc_ack(void *o, uint32_t bit)
{
    (void)o;
    huc_pend = (uint8_t)(huc_pend & ~bit);
}

TEST(huc6280_takes_timer_then_irq1_then_irq2_and_returns_through_mpr1)
{
    static const rl_mos6502_ints hints = {.pending = huc_pending, .ack = huc_ack};
    CHECK(rl_core_init(&test_guest, rl_mos6502_cpu()) == 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(t && s && k);
    CHECK_EQ(rl_huc6280_attach(k, t, &hints), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    huc_pend = RL_MOS6502_PEND_IRQ2 | RL_MOS6502_PEND_IRQ | RL_MOS6502_PEND_TIMER;
    CHECK_EQ(rl_huc6280_irq_enter(c, ram, 0xE010), RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_TIMER);
    CHECK_EQ(c->ret, 0xE010);
    CHECK_EQ(rl_huc6280_irq_enter(c, ram, 0xE011), RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ);
    CHECK_EQ(rl_huc6280_irq_enter(c, ram, 0xE012), RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ2);
    CHECK_EQ(rl_huc6280_irq_enter(c, ram, 0xE013), RL_NO_IRQ);
    huc_pend = RL_MOS6502_PEND_IRQ2;
    c->fi = 1;
    CHECK_EQ(rl_huc6280_irq_enter(c, ram, 0xE014), RL_NO_IRQ);
    CHECK_EQ(huc_pend, RL_MOS6502_PEND_IRQ2);
    static uint8_t phys[0x200000];
    c->mpr1 = 0xF8;
    c->s = 0xFE;
    phys[0x1F01FD] = 0x34;
    phys[0x1F01FE] = 0x12;
    CHECK_EQ(rl_huc6280_irq_return(c, phys, 0), 0x1234u);
    rl_sched_destroy(s);
    rl_thread_free(t);
}
