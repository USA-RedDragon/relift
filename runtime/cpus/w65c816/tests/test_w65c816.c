/**
 * @file test_w65c816.c
 * @brief The 65C816 CPU layer over the core and the device scheduler with a
 * synthetic machine (an IRQ level, an NMI edge latch, an ABORT input, a RESET
 * input, a timer) that is no real computer: context layout, block addresses
 * with their mode field over code windows, the interrupt entry through the
 * entry block of the mode the interrupted code runs in, I masking, the
 * priorities, the return hook in native and emulation mode and its redirect
 * when RTI goes elsewhere or to another mode, WAI, STP, miss reports naming
 * the address, E, M and X, the bus observers and crash report text. This
 * binary links the core and the 65C816 layer only.
 */
#include "w65c816.h"
#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "w65c816-test",
    .page_size = 0x1000,
    .address_bits = 29,
    .tick_hz = 3579545,
};

/** @brief The synthetic machine: the IRQ level, the NMI latch, ABORT, the RESET input and what the CPU acknowledged. */
static struct {
    uint8_t level;
    uint8_t nmi;
    uint8_t abort;
    uint8_t reset;
    uint32_t acks[8];
    int ack_count;
    rl_sched *sched;
    int release_on_ack;
} mc;

static uint8_t mc_pending(void *o)
{
    (void)o;
    return (uint8_t)((mc.level ? RL_W65C816_PEND_IRQ : 0u) | (mc.nmi ? RL_W65C816_PEND_NMI : 0u) |
                     (mc.abort ? RL_W65C816_PEND_ABORT : 0u) | (mc.reset ? RL_W65C816_PEND_RESET : 0u));
}

static void mc_ack(void *o, uint32_t bit)
{
    (void)o;
    mc.acks[mc.ack_count++ & 7] = bit;
    if (bit == RL_W65C816_PEND_NMI) {
        mc.nmi = 0;
        rl_sched_lower(mc.sched, RL_W65C816_LINE_NMI);
    } else if (bit == RL_W65C816_PEND_ABORT) {
        mc.abort = 0;
        rl_sched_lower(mc.sched, RL_W65C816_LINE_ABORT);
    } else if (bit == RL_W65C816_PEND_RESET) {
        mc.reset = 0;
        rl_sched_lower(mc.sched, RL_W65C816_LINE_RESET);
    } else if (mc.release_on_ack) {
        mc.level = 0;
        rl_sched_lower(mc.sched, RL_W65C816_LINE_IRQ);
    }
}

static const rl_w65c816_ints ints = {.pending = mc_pending, .ack = mc_ack};

static uint8_t ram[0x1000000];

static void raise_irq(void)
{
    mc.level = 1;
    rl_sched_raise(mc.sched, RL_W65C816_LINE_IRQ);
}

static void raise_nmi(void)
{
    mc.nmi = 1;
    rl_sched_raise(mc.sched, RL_W65C816_LINE_NMI);
}

static void raise_abort(void)
{
    mc.abort = 1;
    rl_sched_raise(mc.sched, RL_W65C816_LINE_ABORT);
}

static void raise_reset(void)
{
    mc.reset = 1;
    rl_sched_raise(mc.sched, RL_W65C816_LINE_RESET);
}

/** @brief Native mode with 16-bit A and 8-bit X and Y: E 0, M 0, X 1. */
#define N01 1u
/** @brief Native mode with 16-bit A, X and Y. */
#define N00 0u
#define EMU RL_W65C816_EMULATION

/** @brief What the entry blocks saw. */
static struct {
    int runs;
    uint32_t kind;
    uint32_t mode;
    uint32_t ret;
    uint16_t s_in;
    uint8_t fi_in;
    uint8_t pushed_p;
    uint32_t rewrite_to;
    int rewrite_p;
    uint8_t new_p;
    int landed;
    int landed_n00;
    int resets;
} hs;

static void push(rl_ctx *c, uint8_t *mem, uint8_t v)
{
    if (c->fe) {
        mem[0x100u | (uint8_t)c->s] = v;
        c->s = (uint16_t)(0x100u | (uint8_t)(c->s - 1u));
    } else {
        mem[c->s] = v;
        c->s--;
    }
}

static uint8_t pull(rl_ctx *c, uint8_t *mem)
{
    if (c->fe) {
        c->s = (uint16_t)(0x100u | (uint8_t)(c->s + 1u));
        return mem[0x100u | (uint8_t)c->s];
    }
    c->s++;
    return mem[c->s];
}

/**
 * @brief An entry block as lifted code behaves (the generated template):
 * pushes K (native), PC and P (B clear in emulation mode), sets I, clears D,
 * charges 7 or 8 cycles, and "runs" the handler, whose RTI pulls P, PC and
 * K (native).
 */
static int entry(rl_ctx *c, uint8_t *mem, uint32_t kind, uint32_t mode)
{
    hs.kind = kind;
    hs.mode = mode;
    hs.ret = c->ret;
    hs.s_in = c->s;
    hs.fi_in = c->fi;
    hs.runs++;
    uint8_t p = c->fe ? (uint8_t)(rl_w65c816_p(c) & ~0x10u) : rl_w65c816_p(c);
    hs.pushed_p = p;
    if (!c->fe)
        push(c, mem, (uint8_t)(c->ret >> 16));
    push(c, mem, (uint8_t)(c->ret >> 8));
    push(c, mem, (uint8_t)c->ret);
    push(c, mem, p);
    c->fi = 1;
    c->fd = 0;
    c->time.budget -= c->fe ? 7 : 8;
    if (hs.rewrite_p) {
        uint16_t at = c->fe ? (uint16_t)(0x100u | (uint8_t)(c->s + 1u)) : (uint16_t)(c->s + 1u);
        mem[at] = hs.new_p;
    }
    if (hs.rewrite_to) {
        uint16_t lo = c->fe ? (uint16_t)(0x100u | (uint8_t)(c->s + 2u)) : (uint16_t)(c->s + 2u);
        uint16_t hi = c->fe ? (uint16_t)(0x100u | (uint8_t)(c->s + 3u)) : (uint16_t)(c->s + 3u);
        mem[lo] = (uint8_t)hs.rewrite_to;
        mem[hi] = (uint8_t)(hs.rewrite_to >> 8);
        if (!c->fe)
            mem[(uint16_t)(c->s + 4u)] = (uint8_t)(hs.rewrite_to >> 16);
    }
    rl_w65c816_set_p(c, pull(c, mem));
    (void)pull(c, mem);
    (void)pull(c, mem);
    if (!c->fe)
        (void)pull(c, mem);
    return RL_OK;
}

static uint64_t entry_irq_e(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_W65C816_ENTRY_IRQ, EMU); }
static uint64_t entry_nmi_e(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_W65C816_ENTRY_NMI, EMU); }
static uint64_t entry_abort_e(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_W65C816_ENTRY_ABORT, EMU); }
static uint64_t entry_irq_n(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_W65C816_ENTRY_IRQ, N01); }
static uint64_t entry_nmi_n(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_W65C816_ENTRY_NMI, N01); }
static uint64_t entry_abort_n(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_W65C816_ENTRY_ABORT, N01); }

static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.resets++;
    hs.ret = c->ret;
    c->s = (uint16_t)(0x100u | (uint8_t)(c->s - 3u));
    c->fe = 1;
    c->fm = 1;
    c->fx = 1;
    c->fi = 1;
    c->d = 0;
    c->db = 0;
    return RL_OK;
}

static uint64_t task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    hs.landed++;
    c->a = 0x7777;
    return RL_OK;
}

static uint64_t task_n00(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    hs.landed_n00++;
    return RL_OK;
}

#define TASK 0x7E3000u
#define BLK(a, m) (RL_W65C816_MODE_SET | (uint64_t)(m) << RL_W65C816_MODE_SHIFT | (a))
#define ENT(k, m) (RL_W65C816_ENTRY | BLK(k, m))

static const rl_fn_entry fns[] = {
    {BLK(TASK, N01), 4, 0, task},
    {BLK(TASK, N00), 4, 0, task_n00},
    {BLK(0x003000u, EMU), 4, 0, task},
    {ENT(RL_W65C816_ENTRY_IRQ, EMU), 1, 0, entry_irq_e},
    {ENT(RL_W65C816_ENTRY_NMI, EMU), 1, 0, entry_nmi_e},
    {ENT(RL_W65C816_ENTRY_ABORT, EMU), 1, 0, entry_abort_e},
    {ENT(RL_W65C816_ENTRY_RESET, EMU), 1, 0, entry_reset},
    {ENT(RL_W65C816_ENTRY_IRQ, N01), 1, 0, entry_irq_n},
    {ENT(RL_W65C816_ENTRY_NMI, N01), 1, 0, entry_nmi_n},
    {ENT(RL_W65C816_ENTRY_ABORT, N01), 1, 0, entry_abort_n},
    {ENT(RL_W65C816_ENTRY_RESET, N01), 1, 0, entry_reset},
};

/** @brief The code windows: the task in two native sets, the emulation-mode task and the entries of two sets. */
static const uint64_t windows[] = {
    BLK(TASK, N00), BLK(TASK, N00) + 0x10, BLK(TASK, N01), BLK(TASK, N01) + 0x10, BLK(0x3000u, EMU),
    BLK(0x3000u, EMU) + 0x10, ENT(0, N01), ENT(0, N01) + 0x10, ENT(0, EMU), ENT(0, EMU) + 0x10,
};

static int boot(struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    if (rl_core_init(&test_guest, rl_w65c816_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "w65c816-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register_windows(windows, 5, list, 1, NULL) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(&hs, 0, sizeof hs);
    memset(ram, 0, 0x20000);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    if (!t || !s || !k || rl_w65c816_attach(k, t, &ints) != 0)
        return -1;
    mc.sched = s;
    rl_sched_run(k);
    *out = t;
    *sout = s;
    *kout = k;
    return 0;
}

/** @brief Puts c in native mode with 16-bit A and 8-bit X and Y, S at 0x1FF0. */
static void native(rl_ctx *c)
{
    c->fe = 0;
    c->fm = 0;
    c->fx = 1;
    c->s = 0x1FF0;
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

TEST(w65c816_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_w65c816_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_size, 128);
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
    CHECK_EQ(c->fe, 1);
    CHECK_EQ(c->fm, 1);
    CHECK_EQ(c->fx, 1);
    CHECK_EQ(c->fi, 1);
    CHECK_EQ(c->s, 0x01FF);
    CHECK_EQ(c->state, RL_W65C816_RUN);
    CHECK_EQ(rl_w65c816_mode(c), RL_W65C816_EMULATION);
    rl_thread_free(t);
}

/** @brief The register slots of cpus/w65c816/src/regs.rs, in order: name, offset and size in the context. */
TEST(w65c816_context_holds_the_slots_in_the_model_order)
{
    static const struct {
        const char *slot;
        size_t off, size;
    } slots[] = {
        {"a", offsetof(rl_ctx, a), sizeof(((rl_ctx *)0)->a)},
        {"x", offsetof(rl_ctx, x), sizeof(((rl_ctx *)0)->x)},
        {"y", offsetof(rl_ctx, y), sizeof(((rl_ctx *)0)->y)},
        {"s", offsetof(rl_ctx, s), sizeof(((rl_ctx *)0)->s)},
        {"d", offsetof(rl_ctx, d), sizeof(((rl_ctx *)0)->d)},
        {"db", offsetof(rl_ctx, db), sizeof(((rl_ctx *)0)->db)},
        {"fn", offsetof(rl_ctx, fn), sizeof(((rl_ctx *)0)->fn)},
        {"fv", offsetof(rl_ctx, fv), sizeof(((rl_ctx *)0)->fv)},
        {"fd", offsetof(rl_ctx, fd), sizeof(((rl_ctx *)0)->fd)},
        {"fi", offsetof(rl_ctx, fi), sizeof(((rl_ctx *)0)->fi)},
        {"fz", offsetof(rl_ctx, fz), sizeof(((rl_ctx *)0)->fz)},
        {"fc", offsetof(rl_ctx, fc), sizeof(((rl_ctx *)0)->fc)},
        {"fm", offsetof(rl_ctx, fm), sizeof(((rl_ctx *)0)->fm)},
        {"fx", offsetof(rl_ctx, fx), sizeof(((rl_ctx *)0)->fx)},
        {"fe", offsetof(rl_ctx, fe), sizeof(((rl_ctx *)0)->fe)},
        {"pc", offsetof(rl_ctx, ret), sizeof(((rl_ctx *)0)->ret)},
    };
    size_t at = 0;
    for (size_t i = 0; i < sizeof slots / sizeof slots[0]; i++) {
        CHECK(slots[i].off >= at);
        CHECK_EQ(slots[i].off % slots[i].size, 0);
        at = slots[i].off + slots[i].size;
    }
    CHECK_EQ(sizeof slots / sizeof slots[0], 16);
    CHECK(at <= offsetof(rl_ctx, state));
}

TEST(w65c816_p_packs_the_flags_in_both_modes)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(rl_w65c816_p(&c), 0x00);
    c.fe = 1;
    CHECK_EQ(rl_w65c816_p(&c), 0x30);
    rl_w65c816_set_p(&c, 0xCF);
    CHECK_EQ(c.fn, 1);
    CHECK_EQ(c.fv, 1);
    CHECK_EQ(c.fd, 1);
    CHECK_EQ(c.fi, 1);
    CHECK_EQ(c.fz, 1);
    CHECK_EQ(c.fc, 1);
    CHECK_EQ(c.fm, 0);
    CHECK_EQ(rl_w65c816_p(&c), 0xFF);
    c.fe = 0;
    c.x = 0x1234;
    c.y = 0xABCD;
    rl_w65c816_set_p(&c, 0x20);
    CHECK_EQ(c.fm, 1);
    CHECK_EQ(c.fx, 0);
    CHECK_EQ(c.x, 0x1234);
    rl_w65c816_set_p(&c, 0x10);
    CHECK_EQ(c.fm, 0);
    CHECK_EQ(c.fx, 1);
    CHECK_EQ(c.x, 0x34);
    CHECK_EQ(c.y, 0xCD);
    CHECK_EQ(rl_w65c816_p(&c), 0x10);
    char buf[9];
    CHECK(!strcmp(rl_w65c816_flags_str(0xFF, 0, buf), "NVMXDIZC"));
    CHECK(!strcmp(rl_w65c816_flags_str(0x34, 1, buf), "--1B-I--"));
}

TEST(w65c816_block_addresses_carry_the_mode)
{
    CHECK_EQ(rl_w65c816_block(0x808000u, EMU), 0x0F808000ull);
    CHECK_EQ(rl_w65c816_block(0x1808000u, N00), 0x08808000ull);
    CHECK_EQ(rl_w65c816_entry(RL_W65C816_ENTRY_NMI, N01), 0x19000001ull);
    CHECK_EQ(rl_w65c816_entry(RL_W65C816_ENTRY_RESET, EMU), 0x1F000003ull);
    char buf[48];
    CHECK(!strcmp(rl_w65c816_block_str(0x0F808000ull, buf, sizeof buf), "80:8000 E1 M1 X1"));
    CHECK(!strcmp(rl_w65c816_block_str(0x0A7E3000ull, buf, sizeof buf), "7e:3000 E0 M1 X0"));
    CHECK(!strcmp(rl_w65c816_block_str(0x19000001ull, buf, sizeof buf), "entry NMI E0 M0 X1"));
    CHECK(!strcmp(rl_w65c816_block_str(0x8000ull, buf, sizeof buf), "0x8000 (no mode field)"));
}

TEST(w65c816_dispatch_finds_blocks_through_code_windows)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK(rl_code_win != NULL);
    CHECK(rl_find(c, BLK(TASK, N01)) == task);
    CHECK(rl_find(c, BLK(TASK, N00)) == task_n00);
    CHECK(rl_find(c, BLK(TASK, EMU)) == NULL);
    CHECK(rl_find(c, BLK(TASK + 1u, N01)) == NULL);
    CHECK(rl_find(c, ENT(RL_W65C816_ENTRY_IRQ, N01)) == entry_irq_n);
    CHECK(rl_find(c, ENT(RL_W65C816_ENTRY_IRQ, N00)) == NULL);
    CHECK(rl_find(c, TASK) == NULL);
    CHECK(rl_lookup(c, 0x30000000ull) == rl_dispatch_miss);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_native_irq_runs_the_native_entry_with_the_24_bit_return_address)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    c->fi = 0;
    c->fd = 1;
    mc.release_on_ack = 1;
    raise_irq();
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, BLK(0x7E1234u, N01)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_W65C816_ENTRY_IRQ);
    CHECK_EQ(hs.mode, N01);
    CHECK_EQ(hs.ret, 0x7E1234);
    CHECK_EQ(hs.s_in, 0x1FF0);
    CHECK_EQ(hs.fi_in, 0);
    CHECK_EQ(hs.pushed_p, 0x18);
    CHECK_EQ(ram[0x1FF0], 0x7E);
    CHECK_EQ(ram[0x1FEF], 0x12);
    CHECK_EQ(ram[0x1FEE], 0x34);
    CHECK_EQ(c->s, 0x1FF0);
    CHECK_EQ(c->fi, 0);
    CHECK_EQ(c->fd, 1);
    CHECK_EQ(rl_sched_cycles(k), 8);
    CHECK_EQ(rl_sched_get_stats(s)->irqs, 1);
    CHECK_EQ(rl_sched_get_stats(s)->redirects, 0);
    CHECK_EQ(mc.ack_count, 1);
    CHECK_EQ(mc.acks[0], RL_W65C816_PEND_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_emulation_irq_runs_the_emulation_entry_and_returns_to_bank_0)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->fi = 0;
    c->s = 0x01FD;
    mc.release_on_ack = 1;
    raise_irq();
    CHECK_EQ(rl_sync(c, ram, BLK(0x000456u, EMU)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.mode, EMU);
    CHECK_EQ(hs.ret, 0x000456);
    CHECK_EQ(hs.pushed_p & 0x30, 0x20);
    CHECK_EQ(ram[0x1FD], 0x04);
    CHECK_EQ(ram[0x1FC], 0x56);
    CHECK_EQ(c->s, 0x01FD);
    CHECK_EQ(rl_sched_cycles(k), 7);
    CHECK_EQ(rl_sync(c, ram, BLK(0x000457u, EMU)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    raise_irq();
    CHECK_EQ(rl_sync(c, ram, BLK(0x020456u, EMU)), RL_PENDING);
    CHECK_EQ(hs.runs, 2);
    CHECK_EQ(hs.ret, 0x020456);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, BLK(0x000456u, EMU));
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_next_without_a_mode_field_takes_the_context_mode)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, 0x7E2000u), RL_PENDING);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.mode, N01);
    CHECK_EQ(hs.ret, 0x7E2000);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, BLK(0x7E2000u, N01));
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_irq_is_masked_by_i_and_taken_once_i_clears)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    CHECK_EQ(c->fi, 1);
    mc.release_on_ack = 1;
    raise_irq();
    CHECK_EQ(rl_sync(c, ram, BLK(0x8000u, N01)), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(mc.ack_count, 0);
    CHECK(rl_sched_clock(k)->budget <= 0);
    c->fi = 0;
    CHECK_EQ(rl_sync(c, ram, BLK(0x8001u, N01)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret, 0x8001);
    CHECK_EQ(mc.level, 0);
    CHECK_EQ(rl_sync(c, ram, BLK(0x8002u, N01)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_nmi_is_one_edge_taken_with_i_set)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, BLK(0x8400u, N01)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_W65C816_ENTRY_NMI);
    CHECK_EQ(hs.ret, 0x8400);
    CHECK_EQ(hs.fi_in, 1);
    CHECK_EQ(mc.nmi, 0);
    CHECK_EQ(mc.acks[0], RL_W65C816_PEND_NMI);
    CHECK_EQ(rl_sync(c, ram, BLK(0x8401u, N01)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_abort_comes_before_nmi_and_nmi_before_irq)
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
    raise_abort();
    CHECK_EQ(rl_sync(c, ram, BLK(0x0500u, EMU)), RL_OK);
    CHECK_EQ(hs.runs, 3);
    CHECK_EQ(mc.acks[0], RL_W65C816_PEND_ABORT);
    CHECK_EQ(mc.acks[1], RL_W65C816_PEND_NMI);
    CHECK_EQ(mc.acks[2], RL_W65C816_PEND_IRQ);
    CHECK_EQ(hs.kind, RL_W65C816_ENTRY_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_a_handler_that_returns_elsewhere_redirects_with_k)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    hs.rewrite_to = TASK;
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, BLK(0x018600u, N01)), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, BLK(TASK, N01));
    CHECK_EQ(rl_sched_get_stats(s)->redirects, 1);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_w65c816_run(c, ram, c->pend.pc), RL_OK);
    CHECK_EQ(hs.landed, 1);
    CHECK_EQ(c->a, 0x7777);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_rti_that_restores_other_widths_goes_to_the_block_of_that_mode)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    c->x = 0x1234;
    hs.rewrite_p = 1;
    hs.new_p = 0x04;
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, BLK(TASK, N01)), RL_PENDING);
    CHECK_EQ(c->fx, 0);
    CHECK_EQ(c->fm, 0);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, BLK(TASK, N00));
    uint64_t to = c->pend.pc;
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_w65c816_run(c, ram, to), RL_OK);
    CHECK_EQ(hs.landed_n00, 1);
    CHECK_EQ(hs.landed, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_reset_redirects_to_the_reset_entry_of_the_current_mode)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    raise_reset();
    raise_nmi();
    CHECK_EQ(rl_sync(c, ram, BLK(0x808700u, N01)), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, ENT(RL_W65C816_ENTRY_RESET, N01));
    CHECK_EQ(c->ret, 0x808700);
    CHECK_EQ(mc.reset, 0);
    CHECK_EQ(mc.nmi, 1);
    uint64_t to = c->pend.pc;
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_w65c816_run(c, ram, to), RL_OK);
    CHECK_EQ(hs.resets, 1);
    CHECK_EQ(hs.ret, 0x808700);
    CHECK_EQ(c->fe, 1);
    CHECK_EQ(c->s, 0x01ED);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_wai_wakes_on_a_masked_irq_without_taking_it)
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
    rl_w65c816_wai(c, ram);
    CHECK(rl_sched_cycles(k) - before >= 4000);
    CHECK_EQ(c->state, RL_W65C816_RUN);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, BLK(0x0900u, EMU)), RL_OK);
    CHECK_EQ(hs.runs, 0);
    c->fi = 0;
    CHECK_EQ(rl_sync(c, ram, BLK(0x0901u, EMU)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_W65C816_ENTRY_IRQ);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_wai_wakes_on_nmi_and_takes_it)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event ev = {.fire = nmi_fire, .dev = &dev};
    rl_sched_post(s, &ev, 2500);
    rl_w65c816_wai(c, ram);
    CHECK(rl_sched_now(k) >= 2500);
    CHECK_EQ(rl_sync(c, ram, BLK(0x0A00u, N01)), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.kind, RL_W65C816_ENTRY_NMI);
    CHECK_EQ(hs.mode, N01);
    CHECK_EQ(hs.ret, 0x0A00);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_wai_with_nothing_to_wake_it_stops_the_guest)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_w65c816_wai(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "WAI with no interrupt that can wake the CPU") != NULL);
    CHECK_EQ(rl_sync(c, ram, BLK(0x0B00u, EMU)), RL_PENDING);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_stp_ignores_irq_and_nmi_until_reset)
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
    rl_w65c816_stp(c, ram);
    CHECK(rl_sched_now(k) >= 6000);
    CHECK_EQ(c->state, RL_W65C816_STOP);
    CHECK_EQ(rl_sync(c, ram, BLK(0x0C00u, EMU)), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, ENT(RL_W65C816_ENTRY_RESET, EMU));
    CHECK_EQ(c->state, RL_W65C816_RUN);
    CHECK_EQ(hs.runs, 0);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_stp_with_no_reset_stops_the_guest)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_w65c816_stp(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "STP with no RESET that can restart the CPU") != NULL);
    CHECK(strstr(out, "stopped (STP)") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_a_miss_names_the_address_and_the_mode)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int r = (int)rl_indirect(c, BLK(0x7E4567u, N00))(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "no lifted block for 7e:4567 E0 M0 X0") != NULL);
    c->pend.kind = RL_PEND_NONE;
    saved = capture_begin(fds);
    CHECK(saved >= 0);
    r = rl_w65c816_run(c, ram, ENT(RL_W65C816_ENTRY_IRQ, N00));
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(r, RL_PENDING);
    CHECK(strstr(out, "no lifted block for entry IRQ E0 M0 X0") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_an_interrupt_into_a_mode_without_its_entry_block_is_a_miss)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    c->fx = 0;
    int fds[2];
    char out[4096];
    raise_nmi();
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int r = rl_sync(c, ram, BLK(0x8000u, N00));
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(r, RL_PENDING);
    CHECK_EQ(hs.runs, 0);
    CHECK(strstr(out, "no lifted block for entry NMI E0 M0 X0") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

static struct {
    uint32_t idles, cycles, last_addr, last_kind, off;
} bus_seen;

static void bus_idle(void *o, uint32_t on, uint32_t addr, uint32_t kind)
{
    (void)o;
    bus_seen.idles++;
    bus_seen.last_addr = addr;
    bus_seen.off += !on;
    (void)kind;
}

static void bus_cycle(void *o, uint32_t kind)
{
    (void)o;
    bus_seen.cycles++;
    bus_seen.last_kind = kind;
}

TEST(w65c816_trace_intrinsics_reach_the_bus_observers)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_w65c816_idle(c, ram, 1, 0x123456, 0);
    rl_w65c816_cycle(c, ram, RL_W65C816_CYCLE_VECTOR);
    CHECK_EQ(bus_seen.idles, 0);
    static const rl_w65c816_bus bus = {.idle = bus_idle, .cycle = bus_cycle};
    rl_w65c816_set_bus(c, &bus);
    rl_w65c816_idle(c, ram, 0, 0xFF123456u, 2);
    rl_w65c816_cycle(c, ram, RL_W65C816_CYCLE_VECTOR);
    CHECK_EQ(bus_seen.idles, 1);
    CHECK_EQ(bus_seen.off, 1);
    CHECK_EQ(bus_seen.last_addr, 0x123456);
    CHECK_EQ(bus_seen.cycles, 1);
    CHECK_EQ(bus_seen.last_kind, RL_W65C816_CYCLE_VECTOR);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(w65c816_crash_summary_lists_the_registers_and_the_mode)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    native(c);
    c->a = 0xBEEF;
    c->x = 0x12;
    c->d = 0x0100;
    c->db = 0x7E;
    c->ret = 0x808123;
    c->pc = BLK(0x808123u, N01);
    int fds[2];
    char out[4096];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    (void)rl_undefined(c, ram, BLK(0x808123u, N01), 0x42);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "undefined instruction 0x000042 at 80:8123 E0 M0 X1") != NULL);
    CHECK(strstr(out, "a beef, x 0012") != NULL);
    CHECK(strstr(out, "d 0100, db 7e") != NULL);
    CHECK(strstr(out, "p 14 ---X-I--, e 0, ret 808123, pc 80:8123 E0 M0 X1") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}
