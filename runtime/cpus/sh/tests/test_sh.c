/**
 * @file test_sh.c
 * @brief The SuperH CPU layer over the core and the device scheduler with a
 * synthetic machine (an interrupt level, a vector answer, a timer) that is no
 * real computer: context layout and the frontend's homes, SR helpers,
 * interrupt acceptance against the mask, the acknowledge and auto-vectors,
 * NMI through mask 15, the redirect path, exceptions the machine raises,
 * resets, SLEEP and the stop reports. This binary links the core and the SH
 * layer only.
 */
#define RL_CODE_WINDOWS 1
#include "runner.h"
#include "sh.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc test_guest = {
    .name = "sh-test",
    .page_size = 0x1000,
    .address_bits = 34,
    .tick_hz = 28636360,
};

#define RAM_SIZE 0x100000u

static uint8_t *ram;

static struct {
    uint32_t answer;
    uint32_t acked[8];
    int acks;
    int reads;
} mc;

static uint32_t mc_ack(void *o, uint32_t level)
{
    (void)o;
    mc.acked[mc.acks++ & 7] = level;
    return mc.answer ? mc.answer : 64u + level / 2u;
}

static uint32_t get32(uint32_t a)
{
    a &= RAM_SIZE - 1u;
    return (uint32_t)ram[a] << 24 | (uint32_t)ram[a + 1] << 16 | (uint32_t)ram[a + 2] << 8 | ram[a + 3];
}

static void put32(uint32_t a, uint32_t v)
{
    a &= RAM_SIZE - 1u;
    for (int i = 0; i < 4; i++)
        ram[a + (uint32_t)i] = (uint8_t)(v >> (24 - 8 * i));
}

static uint32_t mc_read32(void *o, uint32_t a)
{
    (void)o;
    mc.reads++;
    return get32(a);
}

static const rl_sh_ints ints = {.line = 5, .ack = mc_ack, .read32 = mc_read32};
static const rl_sh_ints bare = {.line = 0};

static struct {
    int runs;
    uint32_t vector;
    uint32_t ret;
    uint8_t level;
    uint8_t mask_seen;
    uint32_t stacked_sr;
    uint32_t rewrite_to;
} hs;

/**
 * @brief An entry block as lifted code behaves, then the handler: stacks SR and ret, sets the mask, charges 13
 * clocks, clears the request at its source (an interrupt's), and RTE pops PC and SR.
 */
static uint64_t entry(rl_ctx *c, uint32_t vector, int interrupt)
{
    hs.runs++;
    hs.vector = vector;
    hs.ret = c->ret;
    hs.level = c->level;
    hs.mask_seen = c->imask;
    c->r15 -= 4u;
    put32(c->r15, rl_sh_sr(c));
    c->r15 -= 4u;
    put32(c->r15, hs.rewrite_to ? hs.rewrite_to : c->ret);
    hs.stacked_sr = get32(c->r15 + 4u);
    if (interrupt)
        c->imask = c->level;
    c->time.budget -= 13;
    if (interrupt)
        rl_sh_irq(c, 0);
    c->r15 += 4u;
    c->r15 += 4u;
    rl_sh_set_sr(c, hs.stacked_sr);
    return RL_OK;
}

static uint64_t irq_v64(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 64, 1); }
static uint64_t irq_v66(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 66, 1); }
static uint64_t irq_v67(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 67, 1); }
static uint64_t irq_v68(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 68, 1); }
static uint64_t irq_v71(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 71, 1); }
static uint64_t irq_v100(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 100, 1); }
static uint64_t irq_nmi(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 11, 1); }
static uint64_t exc_v9(rl_ctx *c, uint8_t *mem) { return (void)mem, entry(c, 9, 0); }

static int landed;

static uint64_t task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    landed++;
    c->r1 = 77;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x3000, 2, 0, task},
    {RL_SH_ENTRY_EXCEPTION(9), 1, 0, exc_v9},
    {RL_SH_ENTRY_INTERRUPT(11), 1, 0, irq_nmi},
    {RL_SH_ENTRY_INTERRUPT(64), 1, 0, irq_v64},
    {RL_SH_ENTRY_INTERRUPT(66), 1, 0, irq_v66},
    {RL_SH_ENTRY_INTERRUPT(67), 1, 0, irq_v67},
    {RL_SH_ENTRY_INTERRUPT(68), 1, 0, irq_v68},
    {RL_SH_ENTRY_INTERRUPT(71), 1, 0, irq_v71},
    {RL_SH_ENTRY_INTERRUPT(100), 1, 0, irq_v100},
};

static int boot_with(const rl_sh_ints *machine, struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    if (rl_core_init(&test_guest, rl_sh_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "sh-test";
    const rl_unit *list[] = {&u};
    static const uint64_t ranges[] = {0, 0x10000, RL_SH_ENTRY, RL_SH_ENTRY + 0x200};
    if (rl_units_register_windows(ranges, 2, list, 1, NULL) != 0)
        return -1;
    memset(&mc, 0, sizeof mc);
    memset(&hs, 0, sizeof hs);
    landed = 0;
    if (!ram)
        ram = calloc(1, RAM_SIZE);
    else
        memset(ram, 0, RAM_SIZE);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    if (!ram || !t || !s || !k || rl_sh_attach(k, t, machine) != 0)
        return -1;
    t->ctx->r15 = 0x8000;
    rl_sched_run(k);
    *out = t;
    *sout = s;
    *kout = k;
    return 0;
}

static int boot(struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout) { return boot_with(&ints, out, sout, kout); }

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

static rl_ctx *g_timer_ctx;

static void timer_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_sh_irq(g_timer_ctx, (uint32_t)(uintptr_t)e->opaque);
}

TEST(sh_descriptor_matches_the_context)
{
    const rl_cpu_desc *d = rl_sh_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK_EQ(d->ctx_size, 192);
    CHECK_EQ(d->ctx_align, 8);
    CHECK_EQ(d->common_offset, offsetof(rl_ctx, pend));
    CHECK_EQ(d->time_offset, offsetof(rl_ctx, time));
    CHECK_EQ(d->code_shift, 0);
    CHECK(d->big_endian);
    CHECK(rl_core_init(&test_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->imask, 15);
    CHECK_EQ(c->sr, 0);
    rl_thread_free(t);
}

TEST(sh_context_holds_every_home_of_the_frontend_in_slot_order)
{
    static const size_t offs[] = {
        offsetof(rl_ctx, r0),  offsetof(rl_ctx, r1),  offsetof(rl_ctx, r2),   offsetof(rl_ctx, r3),
        offsetof(rl_ctx, r4),  offsetof(rl_ctx, r5),  offsetof(rl_ctx, r6),   offsetof(rl_ctx, r7),
        offsetof(rl_ctx, r8),  offsetof(rl_ctx, r9),  offsetof(rl_ctx, r10),  offsetof(rl_ctx, r11),
        offsetof(rl_ctx, r12), offsetof(rl_ctx, r13), offsetof(rl_ctx, r14),  offsetof(rl_ctx, r15),
        offsetof(rl_ctx, sr),  offsetof(rl_ctx, imask), offsetof(rl_ctx, gbr), offsetof(rl_ctx, vbr),
        offsetof(rl_ctx, mach), offsetof(rl_ctx, macl), offsetof(rl_ctx, pr), offsetof(rl_ctx, ret),
        offsetof(rl_ctx, level),
    };
    for (size_t i = 1; i < sizeof offs / sizeof offs[0]; i++)
        CHECK(offs[i] > offs[i - 1]);
    rl_ctx c;
    memset(&c, 0, sizeof c);
    CHECK_EQ(sizeof c.r0, 4);
    CHECK_EQ(sizeof c.sr, 4);
    CHECK_EQ(sizeof c.imask, 1);
    CHECK_EQ(sizeof c.level, 1);
    CHECK_EQ(sizeof c.time, 16);
}

TEST(sh_sr_is_the_flags_and_the_mask)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_sh_set_sr(&c, 0x000003F3u);
    CHECK_EQ(c.sr, 0x303u);
    CHECK_EQ(c.imask, 15);
    CHECK_EQ(rl_sh_sr(&c), 0x3F3u);
    rl_sh_set_sr(&c, 0xFFFFFC0Cu);
    CHECK_EQ(c.sr, 0);
    CHECK_EQ(c.imask, 0);
    char buf[5];
    CHECK(strcmp(rl_sh_flags_str(0x201u, buf), "M--T") == 0);
}

TEST(sh_a_level_above_the_mask_is_taken_with_the_return_address_and_level)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 6;
    rl_sh_irq(c, 7);
    CHECK_EQ(rl_sh_deliverable(c), 7u);
    CHECK(rl_sched_pending(k) & (1ull << 5));
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.vector, 67);
    CHECK_EQ(hs.ret, 0x0150);
    CHECK_EQ(hs.level, 7);
    CHECK_EQ(hs.mask_seen, 6);
    CHECK_EQ(hs.stacked_sr >> 4 & 15u, 6u);
    CHECK_EQ(mc.acks, 1);
    CHECK_EQ(mc.acked[0], 7);
    CHECK_EQ(c->imask, 6);
    rl_sh_irq(c, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0152), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK(!(rl_sched_pending(k) & (1ull << 5)));
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_the_mask_holds_back_a_level_at_or_below_it)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 9;
    rl_sh_irq(c, 9);
    CHECK_EQ(rl_sh_deliverable(c), 0u);
    CHECK(!(rl_sched_pending(k) & (1ull << 5)));
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 0);
    c->imask = 8;
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.level, 9);
    rl_sh_irq(c, 0);
    c->imask = 0;
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_the_vector_comes_from_the_ack_or_the_auto_vector)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 0;
    mc.answer = 100;
    rl_sh_irq(c, 3);
    CHECK_EQ(rl_sync(c, ram, 0x0200), RL_OK);
    CHECK_EQ(hs.vector, 100);
    rl_sh_irq(c, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
    CHECK_EQ(boot_with(&bare, &t, &s, &k), 0);
    c = t->ctx;
    c->imask = 0;
    rl_sh_irq(c, 15);
    CHECK(rl_sched_pending(k) & 1u);
    CHECK_EQ(rl_sync(c, ram, 0x0200), RL_OK);
    CHECK_EQ(hs.vector, 71);
    rl_sh_irq(c, 1);
    CHECK_EQ(rl_sync(c, ram, 0x0200), RL_OK);
    CHECK_EQ(hs.vector, 64);
    CHECK_EQ(hs.level, 1);
    rl_sh_irq(c, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_nmi_is_taken_once_per_edge_through_mask_15)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_with(&bare, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 15;
    rl_sh_irq(c, 15);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 0);
    rl_sh_nmi(c);
    CHECK_EQ(rl_sh_deliverable(c), 16u);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.vector, 11);
    CHECK_EQ(hs.level, 15);
    CHECK_EQ(c->nmi_edge, 0);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_OK);
    CHECK_EQ(hs.runs, 1);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_a_handler_that_returns_elsewhere_redirects)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 0;
    hs.rewrite_to = 0x3000;
    rl_sh_irq(c, 4);
    CHECK_EQ(rl_sync(c, ram, 0x0150), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, 0x3000);
    CHECK(mc.reads >= 1);
    rl_sh_irq(c, 0);
    CHECK_EQ(rl_sh_run(c, ram, 0x3000), RL_OK);
    CHECK_EQ(landed, 1);
    CHECK_EQ(c->r1, 77);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_an_exception_the_machine_raises_keeps_the_mask)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_with(&bare, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 3;
    CHECK_EQ(rl_sh_exception(c, ram, RL_SH_VEC_CPU_ADDRESS_ERROR, 0x1234), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.vector, 9);
    CHECK_EQ(hs.ret, 0x1234);
    CHECK_EQ(c->imask, 3);
    CHECK_EQ(get32(0x8000 - 8), 0x1234);
    CHECK_EQ(get32(0x8000 - 4) >> 4 & 15u, 3u);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_resets_load_pc_and_sp_from_the_vectors)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot_with(&bare, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    put32(0, 0x00000400);
    put32(4, 0x0000F000);
    put32(8, 0x00000600);
    put32(12, 0x0000E000);
    c->vbr = 0x06000000;
    c->imask = 2;
    c->sr = RL_SH_SR_T;
    CHECK_EQ(rl_sh_reset(c, ram, false), 0x400u);
    CHECK_EQ(c->r15, 0xF000u);
    CHECK_EQ(c->vbr, 0);
    CHECK_EQ(c->imask, 15);
    CHECK_EQ(c->sr, 0);
    CHECK_EQ(rl_sh_reset(c, ram, true), 0x600u);
    CHECK_EQ(c->r15, 0xE000u);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_sleep_waits_for_a_level_above_the_mask)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    g_timer_ctx = c;
    rl_device dev = {.name = "timer", .line = RL_LINE_NONE};
    rl_sched_add_device(s, &dev);
    rl_event low = {.fire = timer_fire, .dev = &dev, .opaque = (void *)(uintptr_t)5};
    c->imask = 5;
    rl_sched_post(s, &low, 3000);
    rl_event ev = {.fire = timer_fire, .dev = &dev, .opaque = (void *)(uintptr_t)6};
    rl_sched_post(s, &ev, 5000);
    uint64_t before = rl_sched_cycles(k);
    rl_sh_sleep(c, ram);
    CHECK(rl_sched_cycles(k) - before >= 5000);
    CHECK(rl_sched_cycles(k) - before < 5100);
    CHECK_EQ(c->pstate, 0);
    CHECK(rl_sched_clock(k)->budget <= 0);
    CHECK_EQ(rl_sync(c, ram, 0x0404), RL_OK);
    CHECK_EQ(hs.runs, 1);
    CHECK_EQ(hs.ret, 0x0404);
    CHECK_EQ(hs.level, 6);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_sleep_with_nothing_to_end_it_stops_the_guest)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 15;
    int fds[2];
    char buf[4096];
    int saved = capture_begin(fds);
    rl_sh_sleep(c, ram);
    capture_end(fds, saved, buf, sizeof buf);
    CHECK(strstr(buf, "SLEEP with no interrupt") != NULL);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh_undefined_report_names_the_registers)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(boot(&t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->r7 = 0xCAFEF00Du;
    int fds[2];
    char buf[8192];
    int saved = capture_begin(fds);
    CHECK_EQ(rl_undefined(c, ram, 0x06004000, 0xFFFD), RL_PENDING);
    capture_end(fds, saved, buf, sizeof buf);
    CHECK(strstr(buf, "undefined instruction 0xfffd") != NULL);
    CHECK(strstr(buf, "cafef00d") != NULL);
    rl_sched_destroy(s);
    rl_thread_free(t);
}
