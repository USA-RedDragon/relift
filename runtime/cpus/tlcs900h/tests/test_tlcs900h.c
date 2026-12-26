/**
 * @file test_tlcs900h.c
 * @brief The TLCS-900/H CPU layer over the core and the device scheduler with
 * a synthetic machine (a list of interrupt sources, a timer, a bus) that is no
 * real computer: context layout, SR and the banks, request resolution with the
 * IFF mask and the micro-DMA override, interrupt entry with IFF set after the
 * entry's push, nesting, the return redirect, every micro-DMA mode with its
 * clocks, HALT and the stop reports. This binary links the core and the
 * TLCS-900/H layer only.
 */
#include "runner.h"
#include "tlcs900h.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "tlcs900h-test",
    .page_size = 0x1000,
    .address_bits = 26,
    .tick_hz = 6144000,
};

#define SRC_MAX 8

/** @brief The synthetic machine: sources in precedence order, what was acknowledged and the bus log. */
static struct {
    rl_tlcs900h_source src[SRC_MAX];
    uint8_t on[SRC_MAX];
    int nsrc;
    uint8_t acks[16];
    int ack_count;
    int dma_ends[4];
    int raise_on_ack;
    uint8_t raise_vector;
    uint8_t raise_level;
    int end_raises;
    rl_sched *sched;
    rl_sched_cpu *k;
    rl_ctx *c;
    int bus;
    uint64_t read_at;
    uint64_t write_at;
    uint32_t read_addr;
    uint32_t write_addr;
    unsigned read_size;
} mc;

static uint8_t *ram;

static int add_source(uint8_t vector, uint8_t level, uint8_t flags)
{
    int i = mc.nsrc++;
    mc.src[i] = (rl_tlcs900h_source){vector, level, flags};
    mc.on[i] = 0;
    return i;
}

static void set_on(int i, int on)
{
    mc.on[i] = (uint8_t)on;
    if (mc.c)
        rl_tlcs900h_update(mc.c);
}

static int find(uint8_t vector)
{
    for (int i = 0; i < mc.nsrc; i++)
        if (mc.src[i].vector == vector)
            return i;
    return -1;
}

static unsigned mc_pending(void *o, rl_tlcs900h_source *out, unsigned max)
{
    (void)o;
    unsigned n = 0;
    for (int i = 0; i < mc.nsrc && n < max; i++)
        if (mc.on[i])
            out[n++] = mc.src[i];
    return n;
}

static void mc_ack(void *o, uint8_t vector)
{
    (void)o;
    mc.acks[mc.ack_count++ & 15] = vector;
    int i = find(vector);
    if (i >= 0)
        mc.on[i] = 0;
    if (mc.raise_on_ack) {
        mc.raise_on_ack = 0;
        int j = find(mc.raise_vector);
        if (j < 0)
            j = add_source(mc.raise_vector, mc.raise_level, 0);
        mc.on[j] = 1;
    }
}

static void mc_dma_end(void *o, unsigned ch)
{
    (void)o;
    mc.dma_ends[ch & 3]++;
    if (mc.end_raises) {
        int j = find((uint8_t)(0x74 + 4 * ch));
        if (j < 0)
            j = add_source((uint8_t)(0x74 + 4 * ch), 3, 0);
        mc.on[j] = 1;
    }
}

static uint32_t mc_read(void *o, uint32_t addr, unsigned size)
{
    (void)o;
    mc.read_at = rl_sched_cycles(mc.k);
    mc.read_addr = addr;
    mc.read_size = size;
    uint32_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v |= (uint32_t)ram[(addr + i) & 0xFFFFFF] << (8 * i);
    return v;
}

static void mc_write(void *o, uint32_t addr, unsigned size, uint32_t value)
{
    (void)o;
    mc.write_at = rl_sched_cycles(mc.k);
    mc.write_addr = addr;
    for (unsigned i = 0; i < size; i++)
        ram[(addr + i) & 0xFFFFFF] = (uint8_t)(value >> (8 * i));
}

static const rl_tlcs900h_ints ints = {.pending = mc_pending, .ack = mc_ack, .dma_end = mc_dma_end};
static const rl_tlcs900h_ints bus_ints = {
    .pending = mc_pending, .ack = mc_ack, .dma_end = mc_dma_end, .read = mc_read, .write = mc_write};

/** @brief What the entry blocks saw. */
static struct {
    int runs;
    uint32_t n[8];
    uint32_t ret[8];
    uint8_t iff_in[8];
    uint8_t iff_after[8];
    uint16_t sr_pushed[8];
    uint32_t xsp_in[8];
    int reti;
    uint32_t rewrite_to;
    int depth;
    int max_depth;
} hs;

#define HANDLER 0x00A000u

static uint32_t rd32(uint32_t a) { return (uint32_t)ram[a] | (uint32_t)ram[a + 1] << 8 | (uint32_t)ram[a + 2] << 16 | (uint32_t)ram[a + 3] << 24; }

/** @brief An entry block as the lifted one behaves, with its sync point, followed by a handler that returns with RETI. */
static int entry(rl_ctx *c, uint8_t *mem, uint32_t n)
{
    int i = hs.runs++ & 7;
    hs.n[i] = n;
    hs.ret[i] = c->ret;
    hs.iff_in[i] = c->iff;
    hs.xsp_in[i] = c->xsp;
    hs.depth++;
    if (hs.depth > hs.max_depth)
        hs.max_depth = hs.depth;
    uint16_t sr = rl_tlcs900h_sr(c);
    hs.sr_pushed[i] = sr;
    c->time.budget -= 34;
    c->xsp -= 4;
    rl_tlcs900h_write(c, mem, c->xsp, 4, c->ret);
    c->xsp -= 2;
    rl_tlcs900h_write(c, mem, c->xsp, 2, sr);
    c->intnest++;
    if (c->time.budget <= 0) {
        int r = rl_sync(c, mem, HANDLER);
        if (r != RL_OK) {
            hs.depth--;
            return r;
        }
    }
    hs.iff_after[i] = c->iff;
    if (hs.rewrite_to)
        rl_tlcs900h_write(c, mem, c->xsp + 2, 4, hs.rewrite_to);
    if (hs.reti) {
        uint16_t back = (uint16_t)rl_tlcs900h_read(c, mem, c->xsp, 2);
        c->xsp += 6;
        c->intnest--;
        c->f = (uint8_t)back;
        rl_tlcs900h_iff(c, (uint8_t)((back >> 12) & 7u));
    }
    hs.depth--;
    return RL_OK;
}

static uint64_t entry_2(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, 2); }
static uint64_t entry_10(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, 10); }
static uint64_t entry_11(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, 11); }
static uint64_t entry_16(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, 16); }
static uint64_t entry_29(rl_ctx *c, uint8_t *mem) { return (uint64_t)entry(c, mem, 29); }

static int landed;

static uint64_t task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    landed++;
    c->xwa = 77;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x3000, 4, 0, task},
    {RL_TLCS900H_ENTRY + 2, 4, 0, entry_2},
    {RL_TLCS900H_ENTRY + 10, 4, 0, entry_10},
    {RL_TLCS900H_ENTRY + 11, 4, 0, entry_11},
    {RL_TLCS900H_ENTRY + 16, 4, 0, entry_16},
    {RL_TLCS900H_ENTRY + 29, 4, 0, entry_29},
};

typedef struct boot {
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    rl_ctx *c;
} boot_t;

static int boot_with(const rl_tlcs900h_ints *machine, boot_t *b)
{
    if (!ram)
        ram = calloc(1, 0x1000000);
    if (!ram || rl_core_init(&test_guest, rl_tlcs900h_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "tlcs900h-test";
    const rl_unit *list[] = {&u};
    if (rl_units_register(list, 1) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(&hs, 0, sizeof hs);
    hs.reti = 1;
    memset(ram, 0, 0x1000000);
    landed = 0;
    b->t = rl_thread_alloc();
    b->s = rl_sched_create(NULL);
    b->k = b->s ? rl_sched_add_cpu(b->s, 1) : NULL;
    if (!b->t || !b->s || !b->k || rl_tlcs900h_attach(b->k, b->t, machine) != 0)
        return -1;
    b->c = b->t->ctx;
    mc.sched = b->s;
    mc.k = b->k;
    mc.c = b->c;
    b->c->xsp = 0x6000;
    rl_sched_run(b->k);
    return 0;
}

static int boot(boot_t *b) { return boot_with(&ints, b); }

static void done(boot_t *b)
{
    mc.c = NULL;
    rl_sched_destroy(b->s);
    rl_thread_free(b->t);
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

static void source_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    set_on((int)(intptr_t)e->opaque, 1);
}

TEST(tlcs900h_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_tlcs900h_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_size, 256);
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
    CHECK_EQ(c->xsp, 0x100);
    CHECK_EQ(c->iff, 7);
    CHECK_EQ(c->rfp, 0);
    CHECK_EQ(rl_tlcs900h_sr(c), 0xF800);
    rl_thread_free(t);
}

TEST(tlcs900h_sr_and_the_register_banks)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->f = 0xFF;
    c->iff = 3;
    c->rfp = 2;
    CHECK_EQ(rl_tlcs900h_sr(c), 0xBAD7);
    c->rfp = 0;
    c->xwa = 0x11111111;
    c->xhl = 0x44444444;
    c->b1xwa = 0x55555555;
    c->b1xhl = 0x88888888;
    CHECK_EQ(rl_tlcs900h_bank(c, 0, 0), 0x11111111u);
    CHECK_EQ(rl_tlcs900h_bank(c, 1, 3), 0x88888888u);
    rl_tlcs900h_set_rfp(c, 1);
    CHECK_EQ(c->rfp, 1);
    CHECK_EQ(c->xwa, 0x55555555u);
    CHECK_EQ(c->xhl, 0x88888888u);
    CHECK_EQ(c->b0xwa, 0x11111111u);
    CHECK_EQ(c->b0xhl, 0x44444444u);
    CHECK_EQ(rl_tlcs900h_bank(c, 0, 3), 0x44444444u);
    CHECK_EQ(rl_tlcs900h_bank(c, 1, 0), 0x55555555u);
    rl_tlcs900h_set_bank(c, 1, 2, 0x12345678);
    CHECK_EQ(c->xde, 0x12345678u);
    rl_tlcs900h_set_bank(c, 3, 1, 0x9ABCDEF0);
    CHECK_EQ(c->b3xbc, 0x9ABCDEF0u);
    rl_tlcs900h_set_rfp(c, 3);
    CHECK_EQ(c->xbc, 0x9ABCDEF0u);
    CHECK_EQ(c->b1xde, 0x12345678u);
    done(&b);
}

TEST(tlcs900h_requests_resolve_by_level_order_and_iff)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    uint8_t v;
    int a = add_source(0x28, 3, 0);
    int d = add_source(0x2C, 5, 0);
    int e = add_source(0x30, 5, 0);
    int z = add_source(0x34, 0, 0);
    int s7 = add_source(0x38, 7, 0);
    c->iff = 0;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 0);
    mc.on[a] = mc.on[z] = mc.on[s7] = 1;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 3);
    CHECK_EQ(v, 0x28);
    mc.on[d] = 1;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 5);
    CHECK_EQ(v, 0x2C);
    mc.on[e] = 1;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 5);
    CHECK_EQ(v, 0x30);
    c->iff = 5;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 5);
    c->iff = 6;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 0);
    CHECK_EQ(v, 0);
    mc.on[d] = mc.on[e] = 0;
    c->iff = 4;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 0);
    int nmi = add_source(0x08, 0, RL_TLCS900H_SRC_NMI);
    mc.on[nmi] = 1;
    c->iff = 7;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 7);
    CHECK_EQ(v, 0x08);
    done(&b);
}

TEST(tlcs900h_a_dma_start_vector_has_priority_6_while_iff_is_6_or_less)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    uint8_t v;
    int a = add_source(0x28, 1, 0);
    int d = add_source(0x2C, 5, 0);
    rl_tlcs900h_set_dmav(c, 1, 0x28);
    mc.on[a] = mc.on[d] = 1;
    c->iff = 3;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 6);
    CHECK_EQ(v, 0x28);
    c->iff = 6;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 6);
    c->iff = 7;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 0);
    c->iff = 3;
    mc.src[d].level = 6;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 6);
    CHECK_EQ(v, 0x2C);
    mc.on[d] = 0;
    mc.src[a].flags = RL_TLCS900H_SRC_NO_DMA;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 0);
    c->iff = 1;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 1);
    rl_tlcs900h_set_dmav(c, 1, 0);
    mc.src[a].flags = 0;
    c->iff = 3;
    CHECK_EQ(rl_tlcs900h_request(c, &v), 0);
    done(&b);
}

TEST(tlcs900h_an_interrupt_runs_its_entry_and_iff_changes_after_the_push)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    hs.reti = 1;
    rl_tlcs900h_iff(c, 2);
    int a = add_source(0x28, 4, 0);
    set_on(a, 1);
    CHECK(rl_sched_clock(b.k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x123456), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.n[0], 10);
    CHECK_EQ(hs.ret[0], 0x123456u);
    CHECK_EQ(hs.iff_in[0], 2);
    CHECK_EQ((hs.sr_pushed[0] >> 12) & 7, 2);
    CHECK_EQ(hs.iff_after[0], 5);
    CHECK_EQ(rd32(0x6000 - 4), 0x123456u);
    CHECK_EQ(c->iff, 2);
    CHECK_EQ(c->xsp, 0x6000);
    CHECK_EQ(c->intnest, 0);
    CHECK_EQ(c->iff_due, 0);
    CHECK_EQ(mc.ack_count, 1);
    CHECK_EQ(mc.acks[0], 0x28);
    CHECK_EQ(rl_sched_cycles(b.k), 34);
    CHECK_EQ(rl_sched_get_stats(b.s)->irqs, 1);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 0);
    done(&b);
}

TEST(tlcs900h_nmi_and_level_6_leave_iff_at_7)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    int n = add_source(0x08, 0, RL_TLCS900H_SRC_NMI);
    set_on(n, 1);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.n[0], 2);
    CHECK_EQ(hs.iff_in[0], 7);
    CHECK_EQ(hs.iff_after[0], 7);
    rl_tlcs900h_iff(c, 0);
    int a = add_source(0x40, 6, 0);
    set_on(a, 1);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 2);
    CHECK_EQ(hs.n[1], 16);
    CHECK_EQ(hs.iff_after[1], 7);
    done(&b);
}

TEST(tlcs900h_a_request_held_by_iff_is_taken_when_iff_drops)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_tlcs900h_iff(c, 5);
    int a = add_source(0x28, 3, 0);
    set_on(a, 1);
    CHECK(rl_sched_clock(b.k)->budget > 0);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 0);
    rl_tlcs900h_iff(c, 3);
    CHECK(rl_sched_clock(b.k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.iff_after[0], 4);
    done(&b);
}

TEST(tlcs900h_an_interrupt_between_repeat_rounds_returns_to_the_repeat)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_tlcs900h_iff(c, 2);
    int a = add_source(0x28, 4, 0);
    set_on(a, 1);
    c->rep = 1;
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret[0], 0x2000u);
    CHECK_EQ(c->rep, 0);
    done(&b);
}

TEST(tlcs900h_a_higher_request_nests_at_the_entry_sync_point)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    hs.reti = 1;
    rl_tlcs900h_iff(c, 0);
    int a = add_source(0x28, 4, 0);
    mc.raise_on_ack = 1;
    mc.raise_vector = 0x2C;
    mc.raise_level = 5;
    set_on(a, 1);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 2);
    CHECK_EQ(hs.max_depth, 2);
    CHECK_EQ(hs.n[0], 10);
    CHECK_EQ(hs.n[1], 11);
    CHECK_EQ(hs.iff_in[1], 5);
    CHECK_EQ(hs.iff_after[1], 6);
    CHECK_EQ(hs.ret[1], HANDLER);
    CHECK_EQ(hs.xsp_in[1], 0x6000 - 6);
    CHECK_EQ(c->iff, 0);
    CHECK_EQ(c->xsp, 0x6000);
    done(&b);
}

TEST(tlcs900h_an_equal_request_waits_for_the_handler)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    hs.reti = 1;
    rl_tlcs900h_iff(c, 0);
    int a = add_source(0x28, 4, 0);
    mc.raise_on_ack = 1;
    mc.raise_vector = 0x2C;
    mc.raise_level = 4;
    set_on(a, 1);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.max_depth, 1);
    CHECK_EQ(hs.runs, 2);
    CHECK_EQ(hs.n[1], 11);
    CHECK_EQ(hs.ret[1], 0x2000u);
    done(&b);
}

TEST(tlcs900h_a_rewritten_return_address_redirects)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    hs.reti = 1;
    hs.rewrite_to = 0x3000;
    rl_tlcs900h_iff(c, 0);
    int a = add_source(0x28, 2, 0);
    set_on(a, 1);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x3000);
    CHECK_EQ(rl_sched_get_stats(b.s)->redirects, 1);
    c->pend.kind = RL_PEND_NONE;
    CHECK_EQ(rl_tlcs900h_run(c, ram, 0x3000), RL_OK);
    CHECK_EQ(landed, 1);
    CHECK_EQ(c->xwa, 77u);
    done(&b);
}

struct dma_case {
    unsigned mode;
    unsigned size_code;
    uint32_t dmas;
    uint32_t dmad;
    int copies;
    unsigned clocks;
};

TEST(tlcs900h_every_dma_mode_against_hand_computed_results)
{
    static const struct dma_case cases[] = {
        {0, 0, 0x1000, 0x2001, 1, 12}, {0, 1, 0x1000, 0x2002, 1, 12}, {0, 2, 0x1000, 0x2004, 1, 12},
        {0, 3, 0x1000, 0x2004, 1, 12}, {1, 0, 0x1000, 0x1FFF, 1, 12}, {1, 1, 0x1000, 0x1FFE, 1, 12},
        {1, 2, 0x1000, 0x1FFC, 1, 12}, {2, 0, 0x1001, 0x2000, 1, 12}, {2, 1, 0x1002, 0x2000, 1, 12},
        {2, 2, 0x1004, 0x2000, 1, 12}, {3, 0, 0x0FFF, 0x2000, 1, 12}, {3, 1, 0x0FFE, 0x2000, 1, 12},
        {3, 2, 0x0FFC, 0x2000, 1, 12}, {4, 0, 0x1000, 0x2000, 1, 12}, {4, 1, 0x1000, 0x2000, 1, 12},
        {4, 2, 0x1000, 0x2000, 1, 12}, {5, 0, 0x1001, 0x2000, 0, 10}, {5, 1, 0x1002, 0x2000, 0, 10},
        {5, 2, 0x1004, 0x2000, 0, 10}, {6, 0, 0x1000, 0x2000, 0, 10}, {7, 2, 0x1000, 0x2000, 0, 10},
    };
    static const unsigned sizes[4] = {1, 2, 4, 4};
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    for (unsigned ch = 0; ch < 4; ch++) {
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            const struct dma_case *k = &cases[i];
            memset(ram + 0x1F00, 0, 0x200);
            memcpy(ram + 0x1000, "\x11\x22\x33\x44", 4);
            uint32_t *s = ch == 0 ? &c->dmas0 : ch == 1 ? &c->dmas1 : ch == 2 ? &c->dmas2 : &c->dmas3;
            uint32_t *d = ch == 0 ? &c->dmad0 : ch == 1 ? &c->dmad1 : ch == 2 ? &c->dmad2 : &c->dmad3;
            uint32_t *m = ch == 0 ? &c->dmam0 : ch == 1 ? &c->dmam1 : ch == 2 ? &c->dmam2 : &c->dmam3;
            *s = 0x1000;
            *d = 0x2000;
            *m = (k->mode << 2 | k->size_code) << 16 | 3u | 0xA5000000u;
            uint64_t before = rl_sched_cycles(b.k);
            CHECK_EQ(rl_tlcs900h_dma(c, ram, ch, 0), 0);
            CHECK_EQ(rl_sched_cycles(b.k) - before, k->clocks);
            CHECK_EQ(*s, k->dmas);
            CHECK_EQ(*d, k->dmad);
            CHECK_EQ(*m, (k->mode << 2 | k->size_code) << 16 | 2u | 0xA5000000u);
            unsigned n = sizes[k->size_code];
            for (unsigned j = 0; j < 4; j++)
                CHECK_EQ(ram[0x2000 + j], k->copies && j < n ? (uint8_t)(0x11 * (j + 1)) : 0);
        }
    }
    done(&b);
}

TEST(tlcs900h_dma_counts_down_to_the_end_and_0_is_65536)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    memcpy(ram + 0x1000, "\xAA\xBB\xCC", 3);
    c->dmas2 = 0x1000;
    c->dmad2 = 0x2000;
    c->dmam2 = (2u << 2) << 16 | 3u;
    CHECK_EQ(rl_tlcs900h_dma(c, ram, 2, 0), 0);
    c->dmad2 = 0x2001;
    CHECK_EQ(rl_tlcs900h_dma(c, ram, 2, 0), 0);
    c->dmad2 = 0x2002;
    CHECK_EQ(rl_tlcs900h_dma(c, ram, 2, 0), 1);
    CHECK_EQ(memcmp(ram + 0x2000, "\xAA\xBB\xCC", 3), 0);
    CHECK_EQ(c->dmas2, 0x1003u);
    CHECK_EQ(c->dmam2 & 0xFFFF, 0);
    c->dmam2 = 0;
    CHECK_EQ(rl_tlcs900h_dma(c, ram, 2, 0), 0);
    CHECK_EQ(c->dmam2 & 0xFFFF, 0xFFFF);
    c->dmas3 = 0x1000;
    c->dmad3 = 0xFFFFFF;
    c->dmam3 = 1u << 16 | 1u;
    CHECK_EQ(rl_tlcs900h_dma(c, ram, 3, 0), 1);
    CHECK_EQ(ram[0xFFFFFF], 0xAA);
    CHECK_EQ(ram[0], 0xBB);
    CHECK_EQ(c->dmad3, 0x1000001u);
    done(&b);
}

TEST(tlcs900h_dma_reads_at_clock_8_and_writes_at_12_through_the_bus)
{
    boot_t b;
    CHECK_EQ(boot_with(&bus_ints, &b), 0);
    rl_ctx *c = b.c;
    c->dmas0 = 0x01004000;
    c->dmad0 = 0x0080;
    c->dmam0 = (4u << 2 | 1u) << 16 | 1u;
    ram[0x4000] = 0x34;
    ram[0x4001] = 0x12;
    uint64_t before = rl_sched_cycles(b.k);
    CHECK_EQ(rl_tlcs900h_dma(c, ram, 0, 0), 1);
    CHECK_EQ(mc.read_at - before, 8);
    CHECK_EQ(mc.write_at - before, 12);
    CHECK_EQ(mc.read_addr, 0x4000u);
    CHECK_EQ(mc.read_size, 2);
    CHECK_EQ(mc.write_addr, 0x80u);
    CHECK_EQ(ram[0x80], 0x34);
    CHECK_EQ(ram[0x81], 0x12);
    done(&b);
}

TEST(tlcs900h_a_dma_request_transfers_in_place_and_ends_with_its_interrupt)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    mc.end_raises = 1;
    rl_tlcs900h_iff(c, 0);
    c->dmas0 = 0x1000;
    c->dmad0 = 0x2000;
    c->dmam0 = 0u << 16 | 2u;
    ram[0x1000] = 0xAB;
    rl_tlcs900h_set_dmav(c, 0, 0x40);
    int a = add_source(0x40, 2, 0);
    set_on(a, 1);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(ram[0x2000], 0xAB);
    CHECK_EQ(c->dmad0, 0x2001u);
    CHECK_EQ(c->dmam0, 1u);
    CHECK_EQ(c->dmav[0], 0x40);
    CHECK_EQ(mc.ack_count, 1);
    CHECK_EQ(rl_sched_cycles(b.k), 12);
    CHECK_EQ(c->iff, 0);
    ram[0x1000] = 0xCD;
    set_on(a, 1);
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(ram[0x2001], 0xCD);
    CHECK_EQ(c->dmav[0], 0);
    CHECK_EQ(mc.dma_ends[0], 1);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.n[0], 29);
    CHECK_EQ(hs.iff_after[0], 4);
    CHECK_EQ(rl_sched_cycles(b.k), 12 + 12 + 34);
    set_on(a, 1);
    c->iff = 0;
    hs.runs = 0;
    CHECK_EQ(rl_sync(c, ram, 0x2000), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.n[0], 16);
    CHECK_EQ(mc.dma_ends[0], 1);
    done(&b);
}

TEST(tlcs900h_halt_waits_for_a_request_in_steps_of_16)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_tlcs900h_iff(c, 0);
    int a = add_source(0x28, 3, 0);
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(b.s, &dev);
    rl_event ev = {.fire = source_fire, .dev = &dev, .opaque = (void *)(intptr_t)a};
    rl_sched_post(b.s, &ev, 5002);
    uint64_t before = rl_sched_cycles(b.k);
    rl_tlcs900h_wait(c, ram);
    uint64_t spent = rl_sched_cycles(b.k) - before;
    CHECK(spent >= 5002 && spent < 5002 + 16);
    CHECK_EQ(spent % 16, 0);
    CHECK_EQ(c->halted, 0);
    CHECK(rl_sched_clock(b.k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret[0], 0x0150u);
    done(&b);
}

TEST(tlcs900h_halt_ignores_a_masked_request)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_tlcs900h_iff(c, 4);
    int a = add_source(0x28, 3, 0);
    int d = add_source(0x2C, 5, 0);
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(b.s, &dev);
    rl_event e1 = {.fire = source_fire, .dev = &dev, .opaque = (void *)(intptr_t)a};
    rl_event e2 = {.fire = source_fire, .dev = &dev, .opaque = (void *)(intptr_t)d};
    rl_sched_post(b.s, &e1, 3000);
    rl_sched_post(b.s, &e2, 9000);
    rl_tlcs900h_wait(c, ram);
    CHECK(rl_sched_now(b.k) >= 9000);
    CHECK_EQ(mc.on[a], 1);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.n[0], 11);
    done(&b);
}

TEST(tlcs900h_halt_returns_at_once_when_a_request_can_be_taken)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_tlcs900h_iff(c, 0);
    int a = add_source(0x28, 1, 0);
    set_on(a, 1);
    uint64_t now = rl_sched_now(b.k);
    rl_tlcs900h_wait(c, ram);
    CHECK_EQ(rl_sched_now(b.k), now);
    CHECK(rl_sched_clock(b.k)->budget <= 0);
    done(&b);
}

TEST(tlcs900h_a_dma_request_ends_halt)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_tlcs900h_iff(c, 6);
    c->dmas1 = 0x1000;
    c->dmad1 = 0x2000;
    c->dmam1 = 5u;
    ram[0x1000] = 0x5A;
    rl_tlcs900h_set_dmav(c, 1, 0x28);
    int a = add_source(0x28, 1, 0);
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(b.s, &dev);
    rl_event ev = {.fire = source_fire, .dev = &dev, .opaque = (void *)(intptr_t)a};
    rl_sched_post(b.s, &ev, 4000);
    rl_tlcs900h_wait(c, ram);
    CHECK(rl_sched_now(b.k) >= 4000);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 0);
    CHECK_EQ(ram[0x2000], 0x5A);
    CHECK_EQ(c->dmam1, 4u);
    done(&b);
}

TEST(tlcs900h_halt_with_nothing_to_end_it_stops_the_guest)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    c->pc = 0x0150;
    int fds[2];
    char out[1024];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_tlcs900h_wait(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "HALT with no interrupt or micro-DMA request that can end it") != NULL);
    CHECK_EQ(c->halted, 0);
    c->pend.kind = RL_PEND_NONE;
    done(&b);
}

static void set_regs(rl_ctx *c)
{
    c->xwa = 0x12345678;
    c->xbc = 0x9ABCDEF0;
    c->xde = 0x0000FFFF;
    c->xhl = 0x00ABCDEF;
    c->xix = 1;
    c->xiy = 2;
    c->xiz = 3;
    c->xsp = 0x6000;
    c->pc = 0x200040;
    c->f = 0xC1;
    c->iff = 4;
    c->rfp = 1;
    c->intnest = 2;
}

TEST(tlcs900h_undefined_report_names_the_registers)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    set_regs(c);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = rl_undefined(c, ram, 0x200040, 0xC8FF0000u);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "kind: undefined instruction\nsummary: undefined instruction 0xc8ff0000 at guest pc 0x200040\n") != NULL);
    CHECK(strstr(out, "\nregisters:\n  xwa 12345678 xbc 9abcdef0 xde 0000ffff xhl 00abcdef, xix 00000001 xiy 00000002 "
                      "xiz 00000003 xsp 00006000, pc 200040, sr c9c1 f SZ-----C, rfp 1 iff 4 intnest 2\n") != NULL);
    c->pend.kind = RL_PEND_NONE;
    done(&b);
}

TEST(tlcs900h_trap_report_and_halted_marker)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    set_regs(c);
    c->halted = 1;
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = rl_trap(c, ram, 0x10);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK(strstr(out, "kind: trap\nsummary: trap 0x10\n") != NULL);
    CHECK(strstr(out, "intnest 2, halted\n") != NULL);
    c->pend.kind = RL_PEND_NONE;
    done(&b);
}

TEST(tlcs900h_a_miss_gives_the_shared_stop_report)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    set_regs(c);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int rc = (int)rl_indirect(c, 0x654321)(c, ram);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(rc, RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK(strstr(out, "0x654321") != NULL);
    c->pend.kind = RL_PEND_NONE;
    done(&b);
}

static uint64_t custom_miss(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->xbc = 9;
    return RL_OK;
}

TEST(tlcs900h_a_guest_layer_can_take_over_the_miss_path)
{
    boot_t b;
    CHECK_EQ(boot(&b), 0);
    rl_ctx *c = b.c;
    rl_tlcs900h_set_miss(custom_miss);
    CHECK_EQ(rl_indirect(c, 0x4321)(c, ram), RL_OK);
    CHECK_EQ(c->xbc, 9u);
    rl_tlcs900h_set_miss(NULL);
    done(&b);
}
