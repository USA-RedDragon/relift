/**
 * @file test_sh4.c
 * @brief The SH-4 half of the SuperH CPU layer over the core and the device
 * scheduler with a synthetic interrupt controller that is no real machine:
 * the context's SH-4 slots, SR and FPSCR bank swaps, interrupt acceptance
 * against SR.BL and the mask through a controller that keeps its own
 * requests, INTEVT codes and their entry blocks, RTE through SPC, exceptions
 * the runtime raises (FPU disabled, VBR + 0x100) and the FPU guard exits,
 * PREF to the store queues, the cache operations, LDTLB and reset. The entry
 * blocks and handlers here are C functions that do what the lifted ones do
 * (cpus/sh/sail/sh4.sail execute_ENTRY and execute_RTE).
 */
#define RL_CODE_WINDOWS 1
#include "runner.h"
#include "sh.h"

#include <stdlib.h>
#include <unistd.h>

static const rl_guest_desc sh4_guest = {
    .name = "sh4-test",
    .page_size = 0x1000,
    .address_bits = 34,
    .tick_hz = 200000000,
};

#define S4_RAM 0x10000u
#define S4_VBR 0x8000u

static uint8_t *s4_ram;

static struct {
    uint32_t request;
    uint32_t code;
    uint32_t mask;
    int masks;
    uint32_t acked;
    int acks;
    uint32_t expevt;
    int exceptions;
    uint32_t sq[4];
    int sqs;
} ic;

static uint32_t ic_pending(void *o, uint32_t imask)
{
    (void)o;
    return ic.request > imask ? ic.request : 0;
}

static uint32_t ic_ack(void *o, uint32_t level)
{
    (void)o;
    ic.acked = level;
    ic.acks++;
    return level == 16u ? 0x1C0u : ic.code;
}

static void ic_set_mask(void *o, uint32_t mask)
{
    (void)o;
    ic.mask = mask;
    ic.masks++;
}

static void ic_exception(void *o, uint32_t expevt)
{
    (void)o;
    ic.expevt = expevt;
    ic.exceptions++;
}

static void ic_sq(void *o, uint32_t addr)
{
    (void)o;
    ic.sq[ic.sqs++ & 3] = addr;
}

static const rl_sh_ints ctl = {
    .line = 3,
    .pending = ic_pending,
    .ack = ic_ack,
    .set_mask = ic_set_mask,
    .exception = ic_exception,
    .sq_flush = ic_sq,
};

static const rl_sh_ints plain = {.line = 3};

static struct {
    int runs;
    uint32_t off;
    uint32_t ssr, spc, sgr, sr;
    uint32_t expevt, intevt;
    uint32_t r0;
    uint32_t new_spc;
} hd;

static uint64_t s4_entry(rl_ctx *c, uint8_t *mem, uint32_t kind, uint32_t v)
{
    uint32_t code = v << 5;
    if (kind == 1)
        c->intevt = code;
    else
        c->expevt = code;
    c->ssr = rl_sh4_sr(c);
    c->spc = c->ret;
    c->sgr = c->r15;
    rl_sh4_set_sr(c, rl_sh4_sr(c) | RL_SH4_SR_MD | RL_SH4_SR_RB | RL_SH4_SR_BL);
    uint32_t off = kind == 1 ? 0x600u : (code == 0x40u || code == 0x60u) ? 0x400u : 0x100u;
    c->time.budget -= 5;
    return rl_indirect(c, c->vbr + off)(c, mem);
}

static uint64_t s4_handler(rl_ctx *c, uint32_t off)
{
    hd.runs++;
    hd.off = off;
    hd.ssr = c->ssr;
    hd.spc = c->spc;
    hd.sgr = c->sgr;
    hd.sr = rl_sh4_sr(c);
    hd.expevt = c->expevt;
    hd.intevt = c->intevt;
    hd.r0 = c->r0;
    if (off == 0x600u && c->intevt != 0x1C0u) {
        ic.request = 0;
        rl_sh_irq(c, 0);
    }
    if (hd.new_spc)
        c->spc = hd.new_spc;
    rl_sh4_set_sr(c, c->ssr);
    return RL_OK;
}

static uint64_t h_general(rl_ctx *c, uint8_t *mem) { return (void)mem, s4_handler(c, 0x100u); }
static uint64_t h_tlb(rl_ctx *c, uint8_t *mem) { return (void)mem, s4_handler(c, 0x400u); }
static uint64_t h_irq(rl_ctx *c, uint8_t *mem) { return (void)mem, s4_handler(c, 0x600u); }
static uint64_t e_fpu(rl_ctx *c, uint8_t *mem) { return s4_entry(c, mem, 0, 0x40); }
static uint64_t e_slot_fpu(rl_ctx *c, uint8_t *mem) { return s4_entry(c, mem, 0, 0x41); }
static uint64_t e_tlb(rl_ctx *c, uint8_t *mem) { return s4_entry(c, mem, 0, 0x02); }
static uint64_t i_irl6(rl_ctx *c, uint8_t *mem) { return s4_entry(c, mem, 1, 0x2C0u >> 5); }
static uint64_t i_tuni0(rl_ctx *c, uint8_t *mem) { return s4_entry(c, mem, 1, 0x400u >> 5); }
static uint64_t i_nmi(rl_ctx *c, uint8_t *mem) { return s4_entry(c, mem, 1, 0x1C0u >> 5); }

static int s4_landed;
static uint32_t s4_landed_at;

static uint64_t s4_task(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    s4_landed++;
    s4_landed_at = (uint32_t)c->pc;
    return RL_OK;
}

static const rl_fn_entry s4_fns[] = {
    {0x3000, 2, 0, s4_task},
    {0x3100, 2, 0, s4_task},
    {S4_VBR + 0x100u, 2, 0, h_general},
    {S4_VBR + 0x400u, 2, 0, h_tlb},
    {S4_VBR + 0x600u, 2, 0, h_irq},
    {RL_SH_ENTRY_EXCEPTION(0x40), 1, 0, e_fpu},
    {RL_SH_ENTRY_EXCEPTION(0x41), 1, 0, e_slot_fpu},
    {RL_SH_ENTRY_EXCEPTION(0x02), 1, 0, e_tlb},
    {RL_SH_ENTRY_INTERRUPT(0x2C0u >> 5), 1, 0, i_irl6},
    {RL_SH_ENTRY_INTERRUPT(0x400u >> 5), 1, 0, i_tuni0},
    {RL_SH_ENTRY_INTERRUPT(0x1C0u >> 5), 1, 0, i_nmi},
};

static int s4_boot(const rl_sh_ints *machine, struct rl_thread **out, rl_sched **sout, rl_sched_cpu **kout)
{
    if (rl_core_init(&sh4_guest, rl_sh4_cpu()) != 0)
        return -1;
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof s4_fns / sizeof s4_fns[0]);
    u.fns = s4_fns;
    u.name = "sh4-test";
    const rl_unit *list[] = {&u};
    static const uint64_t ranges[] = {0, 0x10000, RL_SH_ENTRY, RL_SH_ENTRY + 0x200};
    if (rl_units_register_windows(ranges, 2, list, 1, NULL) != 0)
        return -1;
    memset(&ic, 0, sizeof ic);
    memset(&hd, 0, sizeof hd);
    s4_landed = 0;
    s4_landed_at = 0;
    if (!s4_ram)
        s4_ram = calloc(1, S4_RAM);
    else
        memset(s4_ram, 0, S4_RAM);
    struct rl_thread *t = rl_thread_alloc();
    rl_sched *s = rl_sched_create(NULL);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    if (!s4_ram || !t || !s || !k || rl_sh_attach(k, t, machine) != 0)
        return -1;
    rl_ctx *c = t->ctx;
    c->vbr = S4_VBR;
    c->r15 = 0x7000;
    rl_sh4_set_sr(c, RL_SH4_SR_MD | 0x00u);
    rl_sched_run(k);
    *out = t;
    *sout = s;
    *kout = k;
    return 0;
}

static int s4_capture_begin(int fds[2])
{
    fflush(stderr);
    if (pipe(fds) != 0)
        return -1;
    int saved = dup(2);
    dup2(fds[1], 2);
    return saved;
}

static void s4_capture_end(int fds[2], int saved, char *buf, size_t n)
{
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fds[1]);
    ssize_t got = read(fds[0], buf, n - 1);
    buf[got > 0 ? got : 0] = 0;
    close(fds[0]);
}

TEST(sh4_descriptor_starts_as_a_power_on_reset)
{
    const rl_cpu_desc *d = rl_sh4_cpu();
    CHECK_EQ(d->ctx_size, sizeof(rl_ctx));
    CHECK(!d->big_endian);
    CHECK(rl_sh_cpu()->big_endian);
    CHECK_EQ(d->common_offset, rl_sh_cpu()->common_offset);
    CHECK(rl_core_init(&sh4_guest, d) == 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK_EQ(c->variant, RL_SH_VARIANT_SH4);
    CHECK_EQ(rl_sh4_sr(c), 0x700000F0u);
    CHECK_EQ(c->fpscr, 0x00040001u);
    rl_thread_free(t);
    CHECK(rl_core_init(&sh4_guest, rl_sh_cpu()) == 0);
    t = rl_thread_alloc();
    CHECK(t != NULL);
    CHECK_EQ(t->ctx->variant, RL_SH_VARIANT_SH2);
    CHECK_EQ(t->ctx->fpscr, 0);
    rl_thread_free(t);
}

TEST(sh4_context_appends_the_sh4_slots_in_the_frontends_order)
{
    static const size_t offs[] = {
        offsetof(rl_ctx, ssr),     offsetof(rl_ctx, spc),     offsetof(rl_ctx, sgr),     offsetof(rl_ctx, dbr),
        offsetof(rl_ctx, tra),     offsetof(rl_ctx, expevt),  offsetof(rl_ctx, intevt),  offsetof(rl_ctx, r0_bank),
        offsetof(rl_ctx, r1_bank), offsetof(rl_ctx, r2_bank), offsetof(rl_ctx, r3_bank), offsetof(rl_ctx, r4_bank),
        offsetof(rl_ctx, r5_bank), offsetof(rl_ctx, r6_bank), offsetof(rl_ctx, r7_bank), offsetof(rl_ctx, fpscr),
        offsetof(rl_ctx, fpul),    offsetof(rl_ctx, fr0),     offsetof(rl_ctx, fr15),    offsetof(rl_ctx, xf0),
        offsetof(rl_ctx, xf15),
    };
    CHECK(offs[0] > offsetof(rl_ctx, ints));
    for (size_t i = 1; i < 17; i++)
        CHECK_EQ(offs[i], offs[i - 1] + 4u);
    CHECK_EQ(offs[18], offs[17] + 60u);
    CHECK_EQ(offs[19], offs[18] + 4u);
    CHECK_EQ(offs[20], offs[19] + 60u);
    CHECK_EQ(offsetof(rl_ctx, pend), RL_SH_COMMON_OFFSET);
    CHECK_EQ(offsetof(rl_ctx, time), RL_SH_TIME_OFFSET);
}

TEST(sh4_sr_writes_swap_the_banks_on_md_and_rb)
{
    rl_ctx c;
    memset(&c, 0, sizeof c);
    c.variant = RL_SH_VARIANT_SH4;
    c.r0 = 1;
    c.r7 = 7;
    c.r8 = 8;
    c.rbank[0] = 100;
    rl_sh4_set_sr(&c, RL_SH4_SR_MD | 0xF1u);
    CHECK_EQ(c.r0, 1);
    CHECK_EQ(c.imask, 15);
    CHECK_EQ(rl_sh4_sr(&c), 0x400000F1u);
    rl_sh4_set_sr(&c, RL_SH4_SR_MD | RL_SH4_SR_RB);
    CHECK_EQ(c.r0, 100);
    CHECK_EQ(c.rbank[0], 1);
    CHECK_EQ(c.rbank[7], 7);
    CHECK_EQ(c.r8, 8);
    rl_sh4_set_sr(&c, RL_SH4_SR_RB);
    CHECK_EQ(rl_sh4_sr(&c), 0);
    CHECK_EQ(c.r0, 1);
    rl_sh4_set_sr(&c, RL_SH4_SR_FD | RL_SH4_SR_BL | 0x301u);
    CHECK_EQ(rl_sh4_sr(&c), 0x10008301u);
    c.fr[3] = 33;
    c.xf[3] = 66;
    rl_sh4_set_fpscr(&c, RL_SH4_FPSCR_RESET);
    CHECK_EQ(c.fr[3], 33);
    rl_sh4_set_fpscr(&c, RL_SH4_FPSCR_RESET | RL_SH4_FPSCR_FR);
    CHECK_EQ(c.fr[3], 66);
    CHECK_EQ(c.xf[3], 33);
    CHECK_EQ(c.fpscr, 0x00240001u);
}

TEST(sh4_an_interrupt_enters_through_intevt_and_returns_through_spc)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&ctl, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 5;
    c->r15 = 0x6F00;
    ic.request = 9;
    ic.code = 0x2C0;
    CHECK_EQ(rl_sh_deliverable(c), 9u);
    CHECK_EQ(rl_sync(c, s4_ram, 0x3000), RL_OK);
    CHECK_EQ(hd.runs, 1);
    CHECK_EQ(hd.off, 0x600u);
    CHECK_EQ(hd.intevt, 0x2C0u);
    CHECK_EQ(hd.spc, 0x3000u);
    CHECK_EQ(hd.ssr, 0x40000050u);
    CHECK_EQ(hd.sgr, 0x6F00u);
    CHECK_EQ(hd.sr & 0x700000F0u, 0x70000050u);
    CHECK_EQ(ic.acks, 1);
    CHECK_EQ(ic.acked, 9);
    CHECK_EQ(rl_sh4_sr(c), 0x40000050u);
    CHECK_EQ(ic.mask, 5u);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_bl_and_the_mask_hold_requests_back)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&ctl, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    ic.request = 9;
    ic.code = 0x2C0;
    c->imask = 9;
    CHECK_EQ(rl_sync(c, s4_ram, 0x3000), RL_OK);
    CHECK_EQ(hd.runs, 0);
    CHECK_EQ(ic.mask, 9u);
    c->imask = 0;
    rl_sh4_set_sr(c, RL_SH4_SR_MD | RL_SH4_SR_BL);
    CHECK_EQ(rl_sh_deliverable(c), 0u);
    rl_sh_nmi(c);
    CHECK_EQ(rl_sync(c, s4_ram, 0x3000), RL_OK);
    CHECK_EQ(hd.runs, 0);
    CHECK_EQ(ic.mask, 16u);
    rl_sh4_set_sr(c, RL_SH4_SR_MD);
    CHECK_EQ(rl_sh_deliverable(c), 16u);
    CHECK_EQ(rl_sync(c, s4_ram, 0x3000), RL_OK);
    CHECK_EQ(hd.runs, 2);
    CHECK_EQ(ic.acks, 2);
    CHECK_EQ(ic.acked, 9);
    CHECK_EQ(hd.intevt, 0x2C0u);
    CHECK_EQ(c->nmi_edge, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_without_an_acknowledge_irl_levels_take_their_intevt_codes)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&plain, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    CHECK_EQ(RL_SH4_INTEVT_IRL(15), 0x200u);
    CHECK_EQ(RL_SH4_INTEVT_IRL(9), 0x2C0u);
    CHECK_EQ(RL_SH4_INTEVT_IRL(1), 0x3C0u);
    c->imask = 3;
    rl_sh_irq(c, 9);
    CHECK(rl_sched_pending(k) & (1ull << 3));
    CHECK_EQ(rl_sync(c, s4_ram, 0x3100), RL_OK);
    CHECK_EQ(hd.runs, 1);
    CHECK_EQ(hd.intevt, 0x2C0u);
    rl_sh_irq(c, 0);
    CHECK(!(rl_sched_pending(k) & (1ull << 3)));
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_a_handler_that_changes_spc_redirects)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&ctl, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->imask = 0;
    ic.request = 2;
    ic.code = 0x400;
    hd.new_spc = 0x3100;
    CHECK_EQ(rl_sync(c, s4_ram, 0x3000), RL_PENDING);
    CHECK_EQ(hd.intevt, 0x400u);
    rl_pending *p = &rl_common(c)->pend;
    CHECK_EQ(p->kind, RL_PEND_REDIRECT);
    CHECK_EQ(p->pc, 0x3100u);
    p->kind = RL_PEND_NONE;
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_fpu_disabled_guards_raise_0x800_and_0x820_and_resume_at_spc)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&ctl, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_sh4_set_sr(c, RL_SH4_SR_MD | RL_SH4_SR_FD | 0x20u);
    rl_fn f = rl_sh4_retake(c, 0x3000, RL_SH4_GUARD_FPU_DISABLED);
    CHECK(f == rl_sh4_take);
    CHECK_EQ(c->pc, RL_SH_ENTRY_EXCEPTION(0x40));
    CHECK_EQ(f(c, s4_ram), RL_OK);
    CHECK_EQ(hd.runs, 1);
    CHECK_EQ(hd.off, 0x100u);
    CHECK_EQ(hd.expevt, 0x800u);
    CHECK_EQ(hd.spc, 0x3000u);
    CHECK_EQ(hd.ssr, 0x40008020u);
    CHECK_EQ(ic.expevt, 0x800u);
    CHECK_EQ(s4_landed, 1);
    CHECK_EQ(s4_landed_at, 0x3000u);
    f = rl_sh4_retake(c, 0x3100, RL_SH4_GUARD_SLOT_FPU_DISABLED);
    CHECK_EQ(f(c, s4_ram), RL_OK);
    CHECK_EQ(hd.expevt, 0x820u);
    CHECK_EQ(hd.spc, 0x3100u);
    CHECK_EQ(ic.expevt, 0x820u);
    CHECK_EQ(s4_landed, 2);
    CHECK_EQ(rl_sh4_exception(c, s4_ram, 0x040, 0x3000), RL_OK);
    CHECK_EQ(hd.off, 0x400u);
    CHECK_EQ(hd.expevt, 0x040u);
    CHECK_EQ(ic.exceptions, 3);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_an_fpscr_mode_with_no_block_stops_naming_address_and_fpscr)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&ctl, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_sh4_set_fpscr(c, 0x00080000u);
    rl_fn f = rl_sh4_retake(c, 0x8C0105A2u, RL_SH4_GUARD_FPSCR_MODE);
    CHECK(f == rl_sh4_fpscr_mode_stop);
    int fds[2];
    char buf[8192];
    int saved = s4_capture_begin(fds);
    CHECK_EQ(f(c, s4_ram), RL_PENDING);
    s4_capture_end(fds, saved, buf, sizeof buf);
    CHECK(strstr(buf, "sh4-fpscr-mode") != NULL);
    CHECK(strstr(buf, "0x8c0105a2") != NULL);
    CHECK(strstr(buf, "FPSCR 0x00080000") != NULL);
    CHECK_EQ(hd.runs, 0);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_pref_flushes_store_queues_and_cache_ops_change_nothing)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&ctl, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    rl_sh4_pref(c, s4_ram, 0x8C001000u, 0);
    CHECK_EQ(ic.sqs, 0);
    rl_sh4_pref(c, s4_ram, 0xE0000020u, 1);
    CHECK_EQ(ic.sqs, 1);
    CHECK_EQ(ic.sq[0], 0xE0000020u);
    s4_ram[0x100] = 0x5A;
    for (uint32_t op = 0; op < 4; op++)
        rl_sh4_cache(c, s4_ram, op, 0x100);
    CHECK_EQ(s4_ram[0x100], 0x5A);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_ldtlb_and_a_flush_without_store_queues_stop_with_named_reports)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&plain, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    int fds[2];
    char buf[8192];
    int saved = s4_capture_begin(fds);
    rl_sh4_ldtlb(c, s4_ram);
    s4_capture_end(fds, saved, buf, sizeof buf);
    CHECK(strstr(buf, "sh4-ldtlb") != NULL);
    saved = s4_capture_begin(fds);
    rl_sh4_pref(c, s4_ram, 0xE3FFFFE0u, 1);
    s4_capture_end(fds, saved, buf, sizeof buf);
    CHECK(strstr(buf, "sh4-store-queue") != NULL);
    CHECK(strstr(buf, "0xe3ffffe0") != NULL);
    rl_sched_destroy(s);
    rl_thread_free(t);
}

TEST(sh4_reset_sets_the_manuals_state)
{
    struct rl_thread *t;
    rl_sched *s;
    rl_sched_cpu *k;
    CHECK_EQ(s4_boot(&ctl, &t, &s, &k), 0);
    rl_ctx *c = t->ctx;
    c->vbr = 0x1234;
    rl_sh4_set_sr(c, RL_SH4_SR_MD | RL_SH4_SR_FD);
    c->fpscr = 0x00100000u;
    CHECK_EQ(rl_sh4_reset(c, true), 0xA0000000u);
    CHECK_EQ(c->vbr, 0);
    CHECK_EQ(rl_sh4_sr(c), 0x700000F0u);
    CHECK_EQ(c->fpscr, 0x00040001u);
    CHECK_EQ(c->expevt, 0x020u);
    CHECK_EQ(ic.expevt, 0x020u);
    CHECK_EQ(ic.mask, 16u);
    CHECK_EQ(rl_sh4_reset(c, false), 0xA0000000u);
    CHECK_EQ(c->expevt, 0u);
    rl_sched_destroy(s);
    rl_thread_free(t);
}
