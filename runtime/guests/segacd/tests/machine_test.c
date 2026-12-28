/**
 * @file machine_test.c
 * @brief The Mega-CD machine on the multi-CPU core: a synthetic sub-CPU
 * program (hand-assembled 68000 words in PRG-RAM, loaded by the main side
 * through the PRG-RAM window) runs as lifted functions written as the 68000
 * lifter emits them, the way runtime/tests/multicpu/side_m68k.c does, on its
 * own dispatch table next to a main CPU that drives the expansion hooks from
 * its own fiber. No BIOS.
 *
 * The program (PRG-RAM, sub CPU addresses):
 *
 *     000000  00008000 00000200        SSP, PC
 *     000064  00000400                 level 1 autovector
 *     000068  00000300                 level 2 autovector
 *     000074  00000500                 level 5 autovector
 *     000200  31F8 8012 8032           move.w ($FF8012).w,($FF8032).w
 *     000206  46FC 2000                move.w #$2000,sr
 *     00020A  11FC 0001 800F           move.b #$01,($FF800F).w
 *     000210  1238 800E        loop:   move.b ($FF800E).w,d1
 *     000214  0C01 00FF                cmpi.b #$FF,d1
 *     000218  670C                     beq.s  end
 *     00021A  0C01 0002                cmpi.b #$02,d1
 *     00021E  66F0                     bne.s  loop
 *     000220  4EB8 0600                jsr    ($0600).w
 *     000224  60EA                     bra.s  loop
 *     000226  4E72 2700        end:    stop   #$2700
 *     000300  3038 8010                move.w ($FF8010).w,d0
 *     000304  5240                     addq.w #1,d0
 *     000306  31C0 8020                move.w d0,($FF8020).w
 *     00030A  4E73                     rte
 *     000400  11FC 0011 800F           move.b #$11,($FF800F).w
 *     000406  4E73                     rte
 *     000500  11FC 0055 800F           move.b #$55,($FF800F).w
 *     000506  31F8 1000 8022           move.w ($1000).w,($FF8022).w
 *     00050C  4E73                     rte
 *     000600  3439 0008 0000           move.w ($080000).l,d2
 *     000606  0642 0100                addi.w #$0100,d2
 *     00060A  33C2 0008 0002           move.w d2,($080002).l
 *     000610  31FC 0001 8002           move.w #$0001,($FF8002).w
 *     000616  11FC 0002 800F           move.b #$02,($FF800F).w
 *     00061C  0C38 0002 800E   wait:   cmpi.b #$02,($FF800E).w
 *     000622  67F8                     beq.s  wait
 *     000624  4E75                     rts
 *
 * The thread ends at `end` for these fixtures. Command 3 instead runs STOP
 * with interrupt level 2 unmasked and publishes a marker after it resumes.
 */
#include "machine.h"

#include "bus.h"
#include "runner.h"
#include "sub_bus.h"

#include <stdlib.h>
#include <string.h>

static const rl_guest_desc guest = {
    .name = "segacd-machine-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = SEGACD_MASTER_NTSC,
};

static const uint16_t program[][2] = {
    {0x000, 0x0000}, {0x002, 0x8000}, {0x004, 0x0000}, {0x006, 0x0200}, {0x064, 0x0000}, {0x066, 0x0400},
    {0x068, 0x0000}, {0x06A, 0x0300}, {0x074, 0x0000}, {0x076, 0x0500}, {0x200, 0x31F8}, {0x202, 0x8012},
    {0x204, 0x8032}, {0x206, 0x46FC}, {0x208, 0x2000}, {0x20A, 0x11FC}, {0x20C, 0x0001}, {0x20E, 0x800F},
    {0x210, 0x1238}, {0x212, 0x800E}, {0x214, 0x0C01}, {0x216, 0x00FF}, {0x218, 0x670C}, {0x21A, 0x0C01},
    {0x21C, 0x0002}, {0x21E, 0x66F0}, {0x220, 0x4EB8}, {0x222, 0x0600}, {0x224, 0x60EA}, {0x226, 0x4E72},
    {0x228, 0x2700}, {0x300, 0x3038}, {0x302, 0x8010}, {0x304, 0x5240}, {0x306, 0x31C0}, {0x308, 0x8020},
    {0x30A, 0x4E73}, {0x400, 0x11FC}, {0x402, 0x0011}, {0x404, 0x800F}, {0x406, 0x4E73}, {0x500, 0x11FC},
    {0x502, 0x0055}, {0x504, 0x800F}, {0x506, 0x31F8}, {0x508, 0x1000}, {0x50A, 0x8022}, {0x50C, 0x4E73},
    {0x600, 0x3439}, {0x602, 0x0008}, {0x604, 0x0000}, {0x606, 0x0642}, {0x608, 0x0100}, {0x60A, 0x33C2},
    {0x60C, 0x0008}, {0x60E, 0x0002}, {0x610, 0x31FC}, {0x612, 0x0001}, {0x614, 0x8002}, {0x616, 0x11FC},
    {0x618, 0x0002}, {0x61A, 0x800F}, {0x61C, 0x0C38}, {0x61E, 0x0002}, {0x620, 0x800E}, {0x622, 0x67F8},
    {0x624, 0x4E75},
};

static uint16_t rd16(rl_ctx *c, uint8_t *mem, uint32_t a)
{
    uint64_t v = segacd_sub_read(c, mem, a, 2);
    return (uint16_t)((v & 0xFFu) << 8 | (v >> 8 & 0xFFu));
}

static uint32_t rd32(rl_ctx *c, uint8_t *mem, uint32_t a)
{
    return (uint32_t)rd16(c, mem, a) << 16 | rd16(c, mem, a + 2u);
}

static uint8_t rd8(rl_ctx *c, uint8_t *mem, uint32_t a) { return (uint8_t)segacd_sub_read(c, mem, a, 1); }

static void wr16(rl_ctx *c, uint8_t *mem, uint32_t a, uint16_t w)
{
    segacd_sub_write(c, mem, a, 2, (uint64_t)(w >> 8) | (uint64_t)(w & 0xFFu) << 8);
}

static void wr8(rl_ctx *c, uint8_t *mem, uint32_t a, uint8_t b) { segacd_sub_write(c, mem, a, 1, b); }

static uint32_t take(rl_ctx *c, uint8_t *mem, uint32_t vector)
{
    uint16_t sr = rl_m68k_sr(c);
    c->time.budget -= 44;
    c->isp -= 6u;
    wr16(c, mem, c->isp, sr);
    wr16(c, mem, c->isp + 2u, (uint16_t)(c->ret >> 16));
    wr16(c, mem, c->isp + 4u, (uint16_t)c->ret);
    c->sr = (uint16_t)((c->sr | RL_M68K_SR_S) & ~RL_M68K_SR_T);
    c->ipl = c->level;
    return rd32(c, mem, vector * 4u) & 0xFFFFFFu;
}

static uint64_t rte(rl_ctx *c, uint8_t *mem)
{
    c->time.budget -= 20;
    uint16_t sr = rd16(c, mem, c->isp);
    c->isp += 6u;
    rl_m68k_set_sr(c, sr);
    return RL_OK;
}

static RL_LIFTED(entry_reset)
{
    c->time.budget -= 40;
    rl_m68k_set_sr(c, 0x2700);
    c->isp = rd32(c, mem, 0);
    uint32_t pc = rd32(c, mem, 4) & 0xFFFFFFu;
    RL_JUMP(pc, RL_M68K_ENTRY);
}

static RL_LIFTED(entry_level1)
{
    uint32_t pc = take(c, mem, RL_M68K_AUTOVECTOR_BASE + 1u);
    RL_JUMP(pc, RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 1u);
}

static RL_LIFTED(entry_level2)
{
    uint32_t pc = take(c, mem, RL_M68K_AUTOVECTOR_BASE + 2u);
    RL_JUMP(pc, RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 2u);
}

static RL_LIFTED(entry_level5)
{
    uint32_t pc = take(c, mem, RL_M68K_AUTOVECTOR_BASE + 5u);
    RL_JUMP(pc, RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 5u);
}

static RL_LIFTED(wram_job);

static RL_LIFTED(main_loop)
{
    for (;;) {
        c->time.budget -= 12;
        c->d1 = (c->d1 & 0xFFFFFF00u) | rd8(c, mem, 0xFF800Eu);
        c->time.budget -= 18;
        if ((c->d1 & 0xFFu) == 0xFFu)
            return RL_OK;
        if ((c->d1 & 0xFFu) == 0x03u) {
            wr8(c, mem, 0xFF800Fu, 0x04);
            c->time.budget -= 4;
            rl_m68k_set_sr(c, 0x2000);
            rl_m68k_stop(c, mem, 0);
            int r = rl_sync(c, mem, 0x704);
            if (r != RL_OK)
                return (uint64_t)r;
            wr8(c, mem, 0xFF800Fu, 0x03);
            return RL_OK;
        }
        if ((c->d1 & 0xFFu) == 0x02u) {
            c->time.budget -= 18;
            c->isp -= 4u;
            wr16(c, mem, c->isp, 0x0000);
            wr16(c, mem, c->isp + 2u, 0x0224);
            uint64_t r = wram_job(c, mem);
            if (r != RL_OK)
                return r;
            c->time.budget -= 10;
        }
        if (c->time.budget <= 0) {
            int r = rl_sync(c, mem, 0x210);
            if (r != RL_OK)
                return (uint64_t)r;
        }
    }
}

static RL_LIFTED(init)
{
    c->time.budget -= 24;
    wr16(c, mem, 0xFF8032u, rd16(c, mem, 0xFF8012u));
    c->time.budget -= 12;
    rl_m68k_set_sr(c, 0x2000);
    c->time.budget -= 16;
    wr8(c, mem, 0xFF800Fu, 0x01);
    if (c->time.budget <= 0) {
        int r = rl_sync(c, mem, 0x210);
        if (r != RL_OK)
            return (uint64_t)r;
    }
    RL_JUMP(0x210, 0x20A);
}

static RL_LIFTED(irq2_handler)
{
    c->time.budget -= 12;
    c->d0 = (c->d0 & 0xFFFF0000u) | rd16(c, mem, 0xFF8010u);
    c->time.budget -= 4;
    c->d0 = (c->d0 & 0xFFFF0000u) | ((c->d0 + 1u) & 0xFFFFu);
    c->time.budget -= 12;
    wr16(c, mem, 0xFF8020u, (uint16_t)c->d0);
    return rte(c, mem);
}

static RL_LIFTED(irq1_handler)
{
    c->time.budget -= 16;
    wr8(c, mem, 0xFF800Fu, 0x11);
    return rte(c, mem);
}

static RL_LIFTED(irq5_handler)
{
    c->time.budget -= 16;
    wr8(c, mem, 0xFF800Fu, 0x55);
    c->time.budget -= 20;
    wr16(c, mem, 0xFF8022u, rd16(c, mem, 0x1000u));
    return rte(c, mem);
}

static RL_LIFTED(wram_job)
{
    c->time.budget -= 16;
    c->d2 = (c->d2 & 0xFFFF0000u) | rd16(c, mem, 0x080000u);
    c->time.budget -= 8;
    c->d2 = (c->d2 & 0xFFFF0000u) | ((c->d2 + 0x100u) & 0xFFFFu);
    c->time.budget -= 16;
    wr16(c, mem, 0x080002u, (uint16_t)c->d2);
    c->time.budget -= 16;
    wr16(c, mem, 0xFF8002u, 0x0001);
    c->time.budget -= 16;
    wr8(c, mem, 0xFF800Fu, 0x02);
    for (;;) {
        c->time.budget -= 26;
        if (rd8(c, mem, 0xFF800Eu) != 0x02)
            break;
        if (c->time.budget <= 0) {
            int r = rl_sync(c, mem, 0x61C);
            if (r != RL_OK)
                return (uint64_t)r;
        }
    }
    c->time.budget -= 16;
    c->isp += 4u;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x200, 0x10, 0, init},
    {0x210, 0x18, 0, main_loop},
    {0x300, 0x0C, 0, irq2_handler},
    {0x400, 0x08, 0, irq1_handler},
    {0x500, 0x0E, 0, irq5_handler},
    {0x600, 0x26, 0, wram_job},
    {RL_M68K_ENTRY, 1, 0, entry_reset},
    {RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 1u, 1, 0, entry_level1},
    {RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 2u, 1, 0, entry_level2},
    {RL_M68K_ENTRY + RL_M68K_AUTOVECTOR_BASE + 5u, 1, 0, entry_level5},
};

static const rl_unit *sub_unit(void)
{
    static rl_unit u;
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    u.fns = fns;
    u.name = "segacd-machine-sub";
    return &u;
}

/** @brief The machine under test, its scheduler, the main CPU and the expansion hooks it calls. */
typedef struct harness {
    segacd_machine *m;
    rl_sched *s;
    rl_sched_cpu *k;
    rl_md_expansion exp;
    void (*body)(struct harness *h);
    bool ok;
    unsigned irq2_main;
} harness;

static void count_irq2(void *user) { ((harness *)user)->irq2_main++; }

static int boot(harness *h)
{
    memset(h, 0, sizeof *h);
    if (rl_core_init(&guest, rl_m68k_cpu()) != 0)
        return -1;
    int id = segacd_machine_add_sub();
    if (id <= 0)
        return -1;
    h->m = calloc(1, sizeof *h->m);
    segacd_machine_config cfg = {.user = h, .main_irq2 = count_irq2};
    if (!h->m || segacd_machine_init(h->m, &cfg) != 0)
        return -1;
    rl_sched_config sc;
    segacd_machine_sched_config(h->m, &sc);
    sc.stack = 1u << 20;
    h->s = rl_sched_create(&sc);
    if (!h->s)
        return -1;
    h->k = rl_sched_add_cpu(h->s, h->m->main_ratio);
    const rl_unit *units[] = {sub_unit()};
    if (!h->k || segacd_machine_attach(h->m, h->s, h->k, (uint32_t)id, units, 1) != 0)
        return -1;
    segacd_machine_expansion(h->m, &h->exp, NULL);
    return 0;
}

static void finish(harness *h)
{
    rl_sched_destroy(h->s);
    segacd_machine_free(h->m);
    free(h->m);
}

static uint64_t now(harness *h) { return rl_sched_now(h->k) / h->m->ticks_per_master; }

static void wait_cycles(harness *h, uint64_t n)
{
    rl_sched_stall(h->k, n);
    if (rl_sched_clock(h->k)->budget <= 0)
        rl_sched_run(h->k);
}

static void wio(harness *h, uint32_t addr, bool upper, bool lower, uint16_t v)
{
    h->exp.write_io(h->m, now(h), addr, upper, lower, v);
    wait_cycles(h, 8);
}

static uint16_t rio(harness *h, uint32_t addr)
{
    uint16_t v = h->exp.read_io(h->m, now(h), addr, true, true, 0);
    wait_cycles(h, 8);
    return v;
}

static void wmem(harness *h, uint32_t addr, uint16_t v)
{
    h->exp.write(h->m, now(h), addr, true, true, v);
    wait_cycles(h, 8);
}

static uint16_t rmem(harness *h, uint32_t addr)
{
    uint16_t v = h->exp.read(h->m, now(h), addr, true, true, 0);
    wait_cycles(h, 8);
    return v;
}

static void settle(harness *h)
{
    rl_sched_order(h->k);
    rl_sched_sync(h->s, rl_device_bit(&h->m->dev), rl_sched_now(h->k));
}

static void poke(harness *h, uint32_t addr, bool upper, bool lower, uint16_t v)
{
    settle(h);
    (void)segacd_machine_sub_write(h->m, addr, upper, lower, v);
    wait_cycles(h, 8);
}

static bool until_cfs(harness *h, uint8_t want, uint64_t max)
{
    for (uint64_t t = 0; t < max; t += 64) {
        if ((rio(h, 0xA1200Eu) & 0xFFu) == want)
            return true;
        wait_cycles(h, 64);
    }
    return false;
}

static void load_and_release(harness *h, uint16_t irq_mask)
{
    wio(h, 0xA12000u, false, true, 0x0002);
    for (size_t i = 0; i < sizeof program / sizeof program[0]; i++)
        wmem(h, 0x020000u + program[i][0], program[i][1]);
    wio(h, 0xA12012u, true, true, irq_mask);
    wio(h, 0xA12000u, false, true, 0x0001);
}

static void main_body(rl_sched_cpu *k, void *arg)
{
    harness *h = arg;
    rl_sched_run(k);
    h->body(h);
    wio(h, 0xA1200Eu, true, false, 0xFF00);
}

static void run(harness *h, void (*body)(harness *))
{
    h->body = body;
    CHECK_EQ(rl_sched_spawn(h->k, main_body, h), 0);
    CHECK_EQ(segacd_machine_spawn(h->m), 0);
    CHECK_EQ(rl_sched_main(h->s), 0);
}

static bool stop_resumed;

static void stop_body(harness *h)
{
    load_and_release(h, 1u << 2);
    CHECK(until_cfs(h, 0x01, 200000));
    wio(h, 0xA1200Eu, true, false, 0x0300);
    CHECK(until_cfs(h, 0x04, 200000));
    rl_ctx *sub = h->m->sub_thread->ctx;
    settle(h);
    CHECK_EQ(sub->pstate, 1u);
    wio(h, 0xA12010u, true, true, 0x1234);
    wio(h, 0xA12000u, true, true, 0x0101);
    stop_resumed = until_cfs(h, 0x03, 4096);
    if (!stop_resumed)
        rl_sched_set_mask(h->m->sub_cpu, 1ull << SEGACD_SUB_LINE(2));
    CHECK(stop_resumed);
    CHECK_EQ(rio(h, 0xA12020u), 0x1235u);
    CHECK_EQ(sub->pstate, 0u);
}

TEST(machine_ifl2_wakes_a_stopped_sub_cpu_and_runs_its_autovector)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    stop_resumed = false;
    run(&h, stop_body);
    CHECK(stop_resumed);
    CHECK(h.m->sub_done);
    finish(&h);
}

static uint16_t ifl2_status;
static bool ifl2_cleared;

static void ifl2_body(harness *h)
{
    load_and_release(h, 0x0004);
    if (!until_cfs(h, 0x01, 200000))
        return;
    wio(h, 0xA12010u, true, true, 0x1234);
    wio(h, 0xA12000u, true, true, 0x0101);
    for (int i = 0; i < 4000 && ifl2_status != 0x1235; i++)
        ifl2_status = rio(h, 0xA12020u);
    ifl2_cleared = !(rio(h, 0xA12000u) & 0x0100u);
    h->ok = true;
}

TEST(machine_main_comm_word_and_ifl2_reach_the_sub_irq2_handler)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    ifl2_status = 0;
    run(&h, ifl2_body);
    CHECK(h.ok);
    CHECK_EQ(ifl2_status, 0x1235);
    CHECK(ifl2_cleared);
    CHECK(h.m->sub_done);
    CHECK_EQ(h.m->sub_rc, RL_OK);
    rl_ctx *c = h.m->sub_thread->ctx;
    CHECK_EQ(c->isp, 0x8000u);
    CHECK_EQ(c->ipl, 0u);
    CHECK_EQ(c->d0 & 0xFFFFu, 0x1235u);
    CHECK_EQ(h.m->gate.status[0], 0x1235);
    CHECK_EQ(h.m->gate.cfs, 0x01);
    CHECK(rl_sched_get_stats(h.s)->irqs >= 1u);
    CHECK(rl_sched_get_stats(h.s)->order_waits >= 1u);
    CHECK(rl_sched_cycles(h.m->sub_cpu) > 0u);
    finish(&h);
}

static uint16_t wram_before, wram_after, wram_result;

static void wram_body(harness *h)
{
    load_and_release(h, 0x0000);
    if (!until_cfs(h, 0x01, 200000))
        return;
    wmem(h, 0x200000u, 0x0042);
    wram_before = rio(h, 0xA12002u);
    wio(h, 0xA12002u, false, true, 0x0002);
    wio(h, 0xA1200Eu, true, false, 0x0200);
    if (!until_cfs(h, 0x02, 400000))
        return;
    wram_after = rio(h, 0xA12002u);
    wram_result = rmem(h, 0x200002u);
    h->ok = true;
}

TEST(machine_word_ram_2m_handoff_by_dmna_and_ret)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    run(&h, wram_body);
    CHECK(h.ok);
    CHECK_EQ(wram_before & 3u, 1u);
    CHECK_EQ(wram_after & 1u, 1u);
    CHECK_EQ(wram_after & 2u, 0u);
    CHECK_EQ(wram_result, 0x0142);
    CHECK_EQ(h.m->gate.word[1], 0x0142);
    CHECK(h.m->sub_done);
    CHECK_EQ(h.m->sub_rc, RL_OK);
    CHECK_EQ(h.m->sub_thread->ctx->isp, 0x8000u);
    finish(&h);
}

TEST(machine_sub_write_waits_while_main_owns_word_ram)
{
    segacd_machine *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    CHECK_EQ(segacd_machine_init(m, NULL), 0);
    CHECK(!segacd_machine_sub_write(m, 0x080000u, true, true, 0x1111));
    CHECK_EQ(m->gate.word[0], 0);
    segacd_gate_main_io_write(&m->gate, 0xA12002u, false, true, 0x0002);
    CHECK(segacd_machine_sub_write(m, 0x080000u, true, true, 0x1111));
    CHECK_EQ(m->gate.word[0], 0x1111);
    CHECK_EQ(segacd_machine_sub_read(m, 0x080000u, true, true), 0x1111);
    CHECK(segacd_machine_sub_write(m, 0x001234u, true, true, 0xBEEF));
    CHECK_EQ(m->sub_mem[0x1234], 0xBE);
    CHECK_EQ(m->sub_mem[0x1235], 0xEF);
    segacd_machine_free(m);
    free(m);
}

static uint8_t bcd(int v) { return (uint8_t)((v / 10) << 4 | (v % 10)); }

static bool disc_toc(void *user, segacd_toc *t)
{
    (void)user;
    memset(t, 0, sizeof *t);
    t->count = 2;
    t->track[0].lba = 0;
    t->track[0].type = SEGACD_TRACK_DATA;
    t->track[1].lba = 300;
    t->track[1].type = SEGACD_TRACK_AUDIO;
    t->lead_out = 450;
    return true;
}

static bool disc_read(void *user, int32_t lba, uint8_t *out, bool *edc_verified)
{
    (void)edc_verified;
    (void)user;
    if (lba < 0 || lba >= 450)
        return false;
    if (lba >= 300) {
        for (uint32_t i = 0; i < SEGACD_SECTOR; i += 4) {
            int16_t l = (int16_t)(lba * 16 + (int32_t)(i / 4));
            int16_t r = (int16_t)-l;
            out[i] = (uint8_t)l;
            out[i + 1] = (uint8_t)((uint16_t)l >> 8);
            out[i + 2] = (uint8_t)r;
            out[i + 3] = (uint8_t)((uint16_t)r >> 8);
        }
        return true;
    }
    memset(out, 0xFF, 12);
    out[0] = out[11] = 0;
    int32_t f = lba + 150;
    out[12] = bcd(f / 4500);
    out[13] = bcd(f / 75 % 60);
    out[14] = bcd(f % 75);
    out[15] = 1;
    for (uint32_t i = 16; i < SEGACD_SECTOR; i++)
        out[i] = (uint8_t)(lba + (int32_t)i);
    return true;
}

static const segacd_disc_ops disc = {.toc = disc_toc, .read_raw = disc_read};

static void drive_ready(segacd_machine *m)
{
    segacd_machine_insert_disc(m, &disc);
    m->cdd.status_code = SEGACD_CDD_PAUSED;
    m->cdd.toc_read = true;
    m->cdd.sector = 0;
    m->cdd.track = 1;
}

static void cdd_command(harness *h, segacd_machine *m, const uint8_t n[9])
{
    uint8_t cmd[10];
    memcpy(cmd, n, 9);
    segacd_cdd_checksum(cmd);
    for (uint32_t i = 0; i < 10; i += 2) {
        uint16_t w = (uint16_t)(cmd[i] << 8 | cmd[i + 1]);
        if (h)
            poke(h, 0xFF8042u + i, true, true, w);
        else
            (void)segacd_machine_sub_write(m, 0xFF8042u + i, true, true, w);
    }
}

TEST(machine_subcode_position_buffer_mirror_and_irq)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    drive_ready(h.m);
    CHECK(segacd_machine_sub_write(h.m, 0xFF8036u, false, true, 0x0004));
    const uint8_t play[9] = {SEGACD_CDD_CMD_PLAY};
    cdd_command(NULL, h.m, play);
    uint64_t period = (uint64_t)SEGACD_CDD_TICK * h.m->sub_ratio;
    segacd_machine_catch_up(h.m, period - 1u);
    CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8068u, true, true) & 0xFEu, 0);
    segacd_machine_catch_up(h.m, period);
    CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8068u, true, true) & 0xFEu, 98);
    CHECK(!h.m->gate.irq_pending[SEGACD_IRQ_SUBCODE]);

    const uint8_t q[] = {0x41, 1, 1, 0, 0, 0, 0, 0, 2, 0, 0x28, 0x32};
    for (unsigned i = 0; i < 48; i++) {
        unsigned offset = (98u + 2u * i) & 127u;
        uint16_t w = segacd_machine_sub_read(h.m, 0xFF8100u + offset, true, true);
        unsigned bits = (q[i / 4] >> (6u - 2u * (i % 4))) & 3u;
        CHECK_EQ(w, ((bits & 2u) << 13) | ((bits & 1u) << 6));
        CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8180u + offset, true, true), w);
    }
    CHECK(segacd_machine_sub_write(h.m, 0xFF8032u, false, true, 0x0040));
    CHECK(!h.m->gate.irq_pending[SEGACD_IRQ_SUBCODE]);
    segacd_machine_catch_up(h.m, 2u * period);
    CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8068u, true, true) & 0xFEu, 68);
    CHECK(h.m->gate.irq_pending[SEGACD_IRQ_SUBCODE]);
    CHECK_EQ(h.m->sub_thread->ctx->irq_level, 6);
    finish(&h);
}

static bool disc_subcode(void *user, int32_t lba, uint8_t *out)
{
    (void)user;
    if (lba != 300)
        return false;
    memset(out, 0, 96);
    out[0] = 0x09;
    out[1] = 0x01;
    out[47] = 0x3F;
    out[95] = 0x27;
    return true;
}

TEST(machine_reads_raw_graphics_channels_from_the_disc)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    const segacd_disc_ops image = {.toc = disc_toc, .read_raw = disc_read, .read_subcode = disc_subcode};
    segacd_machine_insert_disc(h.m, &image);
    h.m->cdd.status_code = SEGACD_CDD_PAUSED;
    h.m->cdd.toc_read = true;
    h.m->cdd.sector = 300;
    h.m->cdd.track = 2;
    CHECK(segacd_machine_sub_write(h.m, 0xFF8036u, false, true, 4));
    const uint8_t play[9] = {SEGACD_CDD_CMD_PLAY};
    cdd_command(NULL, h.m, play);
    segacd_machine_catch_up(h.m, (uint64_t)SEGACD_CDD_TICK * h.m->sub_ratio);
    CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8162u, true, true), 0x0901);
    CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8110u, true, true), 0x003F);
    CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8140u, true, true), 0x0027);
    (void)segacd_machine_sub_write(h.m, 0xFF8162u, true, true, 0xFFFF);
    CHECK_EQ(segacd_machine_sub_read(h.m, 0xFF8162u, true, true), 0x0901);
    finish(&h);
}

static uint8_t dma_expect[64];
static uint16_t dma_source;

static void cdc_body(harness *h)
{
    load_and_release(h, 0x0020);
    if (!until_cfs(h, 0x01, 200000))
        return;
    poke(h, 0xFF8036u, false, true, 0x0004);
    poke(h, 0xFF8004u, false, true, 0x000A);
    poke(h, 0xFF8006u, false, true, 0x0084);
    poke(h, 0xFF8006u, false, true, 0x0000);
    uint8_t seek[9] = {SEGACD_CDD_CMD_SEEK_PLAY, 0, 0, 0, 0, 2, 1, 3, 0};
    cdd_command(h, h->m, seek);
    for (int i = 0; i < 4000 && h->m->cdc.decoded == 0; i++) {
        wait_cycles(h, 1000);
        settle(h);
    }
    if (!h->m->cdc.decoded)
        return;
    dma_source = h->m->cdc.transfer.pointer;
    for (uint32_t i = 0; i < 64; i++)
        dma_expect[i] = h->m->cdc.ram[(dma_source + i) & (SEGACD_CDC_RAM - 1u)];
    poke(h, 0xFF8004u, true, true, 0x0501);
    poke(h, 0xFF800Au, true, true, 0x1000u >> 3);
    poke(h, 0xFF8006u, false, true, 0x0042);
    poke(h, 0xFF8006u, false, true, 0x003F);
    poke(h, 0xFF8006u, false, true, 0x0000);
    poke(h, 0xFF8006u, false, true, dma_source & 0xFFu);
    poke(h, 0xFF8006u, false, true, dma_source >> 8);
    poke(h, 0xFF8006u, false, true, 0x0000);
    if (!until_cfs(h, 0x55, 400000))
        return;
    h->ok = true;
}

TEST(machine_cdc_dma_of_a_disc_sector_into_prg_ram_raises_irq5)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    drive_ready(h.m);
    run(&h, cdc_body);
    CHECK(h.ok);
    CHECK(h.m->cdc.decoded >= 1u);
    CHECK(h.m->cdc.transfer.completed);
    for (uint32_t i = 0; i < 64; i += 2) {
        uint16_t w = (uint16_t)(dma_expect[i] << 8 | dma_expect[i + 1]);
        CHECK_EQ(h.m->gate.prg[(0x1000u + i) >> 1], w);
        CHECK_EQ(h.m->sub_mem[0x1000u + i], dma_expect[i]);
        CHECK_EQ(h.m->sub_mem[0x1001u + i], dma_expect[i + 1]);
    }
    CHECK_EQ(h.m->gate.status[1], (uint16_t)(dma_expect[0] << 8 | dma_expect[1]));
    CHECK_EQ(h.m->cdc.transfer.address, 0x1040u);
    CHECK_EQ(h.m->gate.cfs, 0x55);
    CHECK(h.m->sub_done);
    CHECK_EQ(h.m->sub_rc, RL_OK);
    finish(&h);
}

TEST(machine_main_cdc_host_port_transfers_words_and_completes)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    h.m->cdc.ram[0x100] = 0x12;
    h.m->cdc.ram[0x101] = 0x34;
    h.m->cdc.ram[0x102] = 0x56;
    h.m->cdc.ram[0x103] = 0x78;
    CHECK(segacd_machine_sub_write(h.m, 0xFF8004u, true, true, 0x0201));
    const uint8_t regs[] = {0x02, 3, 0, 0, 1, 0};
    for (uint32_t i = 0; i < sizeof(regs); i++)
        CHECK(segacd_machine_sub_write(h.m, 0xFF8006u, false, true, regs[i]));
    CHECK_EQ(h.exp.read_io(h.m, 0, 0xA12004u, true, true, 0), 0x4200);
    (void)segacd_machine_sub_read(h.m, 0xFF8008u, true, true);
    CHECK_EQ(h.exp.read_io(h.m, 0, 0xA12008u, true, true, 0), 0x1234);
    CHECK_EQ(h.exp.read_io(h.m, 0, 0xA12008u, true, true, 0), 0x5678);
    CHECK_EQ(h.exp.read_io(h.m, 0, 0xA12004u, true, true, 0), 0x8200);
    finish(&h);
}

static uint64_t asic_start, asic_seen;

static void put_byte(segacd_machine *m, uint32_t b, uint8_t v)
{
    uint16_t *w = &m->gate.word[b >> 1];
    *w = (b & 1u) ? (uint16_t)((*w & 0xFF00u) | v) : (uint16_t)((*w & 0x00FFu) | v << 8);
}

static void put_word(segacd_machine *m, uint32_t b, uint16_t v) { m->gate.word[b >> 1] = v; }

static void asic_body(harness *h)
{
    load_and_release(h, 0x0002);
    if (!until_cfs(h, 0x01, 200000))
        return;
    poke(h, 0xFF8058u, true, true, 0x0000);
    poke(h, 0xFF805Au, true, true, 0x8000u >> 2);
    poke(h, 0xFF805Cu, true, true, 0x0000);
    poke(h, 0xFF805Eu, true, true, 0xA000u >> 2);
    poke(h, 0xFF8060u, true, true, 0x0000);
    poke(h, 0xFF8062u, true, true, 8);
    poke(h, 0xFF8064u, true, true, 4);
    settle(h);
    asic_start = h->m->clock;
    (void)segacd_machine_sub_write(h->m, 0xFF8066u, true, true, 0x9000u >> 2);
    if (!until_cfs(h, 0x11, 200000))
        return;
    asic_seen = h->m->clock;
    h->ok = true;
}

TEST(machine_asic_operation_finishes_and_raises_irq1)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    for (uint32_t i = 0x80; i < 0x100; i++)
        put_byte(h.m, i, 0x11);
    put_word(h.m, 0x8000u, 0x0001);
    for (uint32_t line = 0; line < 4; line++) {
        uint32_t v = 0x9000u + line * 8u;
        put_word(h.m, v, 0);
        put_word(h.m, v + 2u, (uint16_t)(line << 3));
        put_word(h.m, v + 4u, 0x0800);
        put_word(h.m, v + 6u, 0);
    }
    run(&h, asic_body);
    CHECK(h.ok);
    CHECK(!h.m->asic.active);
    CHECK(asic_seen - asic_start >= 4u * 5u * 8u);
    for (uint32_t i = 0; i < 16; i += 2)
        CHECK_EQ(h.m->gate.word[(0xA000u + i) >> 1], 0x1111);
    CHECK_EQ(h.m->gate.word[(0xA010u) >> 1], 0x0000);
    CHECK_EQ(h.m->gate.cfs, 0x11);
    CHECK(h.m->sub_done);
    finish(&h);
}

static void audio_setup(segacd_machine *m)
{
    segacd_machine_init(m, NULL);
    drive_ready(m);
    m->cdd.sector = 300;
    m->cdd.track = 2;
    uint8_t play[9] = {SEGACD_CDD_CMD_PLAY};
    cdd_command(NULL, m, play);
    (void)segacd_machine_sub_write(m, 0xFF0000u + 2u * 7u, false, true, 0x80);
    for (uint32_t i = 0; i < 256; i++)
        (void)segacd_machine_sub_write(m, 0xFF2000u + 2u * i, false, true, 0x90);
    (void)segacd_machine_sub_write(m, 0xFF0000u + 2u * 7u, false, true, 0xC0);
    const uint8_t regs[7] = {0xFF, 0xFF, 0x00, 0x08, 0x00, 0x00, 0x00};
    for (uint32_t r = 0; r < 7; r++)
        (void)segacd_machine_sub_write(m, 0xFF0000u + 2u * r, false, true, regs[r]);
    (void)segacd_machine_sub_write(m, 0xFF0000u + 2u * 8u, false, true, 0xFE);
    segacd_machine_catch_up(m, segacd_machine_tick_of_master(m, SEGACD_MASTER_NTSC / 100u + 1u));
}

static int16_t sat(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

TEST(machine_audio_drain_mixes_pcm_with_cdda)
{
    segacd_machine *a = calloc(1, sizeof *a), *b = calloc(1, sizeof *b);
    CHECK(a && b);
    audio_setup(a);
    audio_setup(b);
    CHECK_EQ(a->cdd.status_code, SEGACD_CDD_PLAYING);
    CHECK_EQ(a->cdda.count, 441u);
    CHECK(a->pcm.count >= 325u);
    static int16_t mix[2 * 600], cd[2 * 600];
    static segacd_pcm_sample pcm[600];
    size_t n = segacd_machine_audio_drain(a, mix, 600);
    CHECK_EQ(n, 441u);
    CHECK_EQ(segacd_cdda_drain(&b->cdda, cd, 600), 441u);
    size_t np = segacd_pcm_drain(&b->pcm, pcm, 600);
    CHECK(np >= 325u);
    bool pcm_heard = false, cd_heard = false;
    for (size_t i = 0; i < n; i++) {
        uint64_t want = (uint64_t)i * SEGACD_SUB_HZ / ((uint64_t)SEGACD_MIX_RATE * SEGACD_PCM_DIV);
        segacd_pcm_sample p = pcm[want < np ? want : np - 1];
        int32_t pl = (int32_t)(p.left * 32768.0), pr = (int32_t)(p.right * 32768.0);
        CHECK_EQ(mix[2 * i], sat(cd[2 * i] + pl));
        CHECK_EQ(mix[2 * i + 1], sat(cd[2 * i + 1] + pr));
        pcm_heard |= pl != 0;
        cd_heard |= cd[2 * i] != 0;
    }
    CHECK(pcm_heard);
    CHECK(cd_heard);
    CHECK_EQ(segacd_machine_audio_drain(a, mix, 600), 0u);
    segacd_machine_free(a);
    segacd_machine_free(b);
    free(a);
    free(b);
}

TEST(machine_device_clock_follows_the_master_clock_exactly)
{
    segacd_machine *m = calloc(1, sizeof *m);
    CHECK(m != NULL);
    CHECK_EQ(segacd_machine_init(m, NULL), 0);
    CHECK_EQ(m->ticks_per_master, 500000u);
    CHECK_EQ(m->sub_ratio, 2147727u);
    CHECK_EQ(m->main_ratio, 3500000u);
    CHECK_EQ(segacd_machine_clock_of(m, segacd_machine_tick_of_master(m, SEGACD_MASTER_NTSC)), SEGACD_SUB_HZ);
    CHECK_EQ(segacd_machine_clock_of(m, segacd_machine_tick_of_master(m, 4)), 0u);
    CHECK_EQ(segacd_machine_clock_of(m, segacd_machine_tick_of_master(m, 5)), 1u);
    uint64_t tenth = segacd_machine_tick_of_master(m, SEGACD_MASTER_NTSC / 10u);
    segacd_machine_catch_up(m, tenth);
    CHECK_EQ(m->clock, segacd_machine_clock_of(m, tenth));
    CHECK_EQ(m->pcm.s.samples, m->clock / SEGACD_PCM_DIV);
    uint32_t sw = m->gate.stopwatch;
    CHECK_EQ(sw, (uint32_t)((m->clock / 384u) & 0xFFFu));
    segacd_machine_free(m);
    free(m);
}

static const uint8_t fake_bios[] = {0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x02, 0x00, 0x12, 0x34, 0x56, 0x78};

TEST(machine_expansion_boots_through_the_genesis_bus)
{
    segacd_machine *m = calloc(1, sizeof *m);
    static md_bus bus;
    CHECK(m != NULL);
    CHECK_EQ(segacd_machine_init(m, NULL), 0);
    segacd_machine_set_bios(m, fake_bios, sizeof fake_bios);
    rl_md_expansion exp;
    md_cart none = {0};
    segacd_machine_expansion(m, &exp, NULL);
    CHECK(exp.boot);
    segacd_machine_expansion(m, &exp, &none);
    CHECK(exp.boot);
    CHECK(exp.opaque == m);
    md_bus_reset(&bus, &none, false);
    md_bus_set_expansion(&bus, &exp);
    CHECK_EQ(md_bus_page_kind(&bus, 0), MD_PAGE_EXP);
    CHECK_EQ(md_bus_read16(&bus, 0, 0x000008u), 0x1234);
    CHECK_EQ(md_bus_read16(&bus, 0, 0x000002u), 0xFF00);
    md_bus_write16(&bus, 7, 0xA12010u, 0xCAFE);
    CHECK_EQ(m->gate.command[0], 0xCAFE);
    CHECK_EQ(md_bus_read16(&bus, 14, 0xA12010u), 0xCAFE);
    md_bus_write16(&bus, 21, 0xA12000u, 0x0002);
    CHECK(m->gate.request);
    md_bus_write16(&bus, 28, 0x020010u, 0x4E71);
    CHECK_EQ(m->gate.prg[8], 0x4E71);
    CHECK_EQ(m->sub_mem[0x10], 0x4E);
    CHECK_EQ(md_bus_read16(&bus, 35, 0x020010u), 0x4E71);
    md_bus_write16(&bus, 42, 0x200000u, 0x5A5A);
    CHECK_EQ(m->gate.word[0], 0x5A5A);
    segacd_machine_free(m);
    free(m);
}

TEST(machine_cartridge_mode_maps_cart_and_relates_every_cd_window)
{
    segacd_machine *m = calloc(1, sizeof *m);
    static md_bus bus;
    static const uint8_t rom[] = {0x00, 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x01, 0x00, 0xAB, 0xCD};
    md_cart cart = {.rom = rom, .rom_size = sizeof rom};
    rl_md_expansion exp;
    CHECK(m != NULL);
    CHECK_EQ(segacd_machine_init(m, NULL), 0);
    segacd_machine_set_bios(m, fake_bios, sizeof fake_bios);
    const md_cart *inserted = &cart;
    segacd_machine_expansion(m, &exp, inserted);
    md_bus_reset(&bus, inserted, false);
    md_bus_set_expansion(&bus, &exp);

    CHECK_EQ(md_bus_read16(&bus, 0, 0x000008u), 0xABCD);
    CHECK_EQ(md_bus_read16(&bus, 0, 0x400008u), 0x1234);
    md_bus_write16(&bus, 7, 0xA12000u, 0x0002);
    md_bus_write16(&bus, 14, 0x420010u, 0x4E71);
    CHECK_EQ(md_bus_read16(&bus, 21, 0x420010u), 0x4E71);
    CHECK_EQ(segacd_machine_sub_read(m, 0x10, true, true), 0x4E71);
    md_bus_write16(&bus, 28, 0x600000u, 0x5A5A);
    CHECK_EQ(md_bus_read16(&bus, 35, 0x600000u), 0x5A5A);
    CHECK_EQ(m->gate.word[0], 0x5A5A);
    md_bus_write16(&bus, 42, 0x200000u, 0xBEEF);
    CHECK_EQ(m->gate.word[0], 0x5A5A);
    segacd_machine_free(m);
    free(m);
}

static uint64_t sub_clocks_at(uint64_t master)
{
    uint64_t q = master / 53693175u, r = master % 53693175u;
    return q * 12500000u + r * 12500000u / 53693175u;
}

#define CLOCK_POINTS 48u

static uint64_t point_master(uint32_t i) { return 7u * ((uint64_t)i * 1700003u + (uint64_t)i * i * 97u); }

static struct {
    harness *h;
    uint64_t main_tick[CLOCK_POINTS];
    uint64_t device[CLOCK_POINTS];
    uint64_t sub[CLOCK_POINTS];
    uint64_t sub_tick[CLOCK_POINTS];
} cp;

static void clock_main(rl_sched_cpu *k, void *arg)
{
    (void)arg;
    harness *h = cp.h;
    rl_sched_run(k);
    for (uint32_t i = 0; i < CLOCK_POINTS; i++) {
        uint64_t want = point_master(i) / 7u;
        rl_sched_stall(k, want - rl_sched_cycles(k));
        cp.main_tick[i] = rl_sched_now(k);
        rl_sched_sync(h->s, rl_device_bit(&h->m->dev), cp.main_tick[i]);
        cp.device[i] = h->m->clock;
        rl_sched_order(k);
    }
}

static void clock_sub(rl_sched_cpu *k, void *arg)
{
    (void)arg;
    harness *h = cp.h;
    rl_sched_run(k);
    for (uint32_t i = 0; i < CLOCK_POINTS; i++) {
        uint64_t tick = segacd_machine_tick_of_master(h->m, point_master(i));
        uint64_t n = rl_sched_cycles_to_inline(k, tick + 1u);
        rl_sched_stall(k, n - 1u);
        cp.sub[i] = rl_sched_cycles(k);
        cp.sub_tick[i] = rl_sched_now(k);
        rl_sched_order(k);
    }
}

TEST(machine_sub_clock_stays_exact_over_ten_seconds_of_master_time)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    cp.h = &h;
    CHECK(point_master(CLOCK_POINTS - 1u) >= 10ull * SEGACD_MASTER_NTSC);
    CHECK_EQ(rl_sched_spawn(h.k, clock_main, NULL), 0);
    CHECK_EQ(rl_sched_spawn(h.m->sub_cpu, clock_sub, NULL), 0);
    CHECK_EQ(rl_sched_main(h.s), 0);
    for (uint32_t i = 0; i < CLOCK_POINTS; i++) {
        uint64_t master = point_master(i);
        uint64_t want = sub_clocks_at(master);
        CHECK_EQ(cp.main_tick[i] % 500000u, 0u);
        CHECK_EQ(cp.main_tick[i] / 500000u, master);
        CHECK_EQ(cp.sub[i], want);
        CHECK_EQ(cp.device[i], want);
        CHECK(cp.sub_tick[i] <= cp.main_tick[i]);
        CHECK(cp.main_tick[i] - cp.sub_tick[i] < 2147727u);
    }
    finish(&h);
}

#define LIVE_HDOTS 64u
#define LIVE_LINES 8u
#define LIVE_PERIOD (5u * LIVE_HDOTS)

static struct {
    harness *h;
    uint64_t start, written, done;
    uint16_t busy_after;
} lv;

static void sub_word(segacd_machine *m, uint32_t addr, uint16_t w)
{
    segacd_sub_write(m->sub_thread->ctx, m->sub_mem, addr, 2, (uint64_t)(w >> 8) | (uint64_t)(w & 0xFFu) << 8);
}

static uint16_t sub_word_read(segacd_machine *m, uint32_t addr)
{
    uint64_t v = segacd_sub_read(m->sub_thread->ctx, m->sub_mem, addr, 2);
    return (uint16_t)((v & 0xFFu) << 8 | (v >> 8 & 0xFFu));
}

static uint8_t live_old(uint32_t xp) { return (uint8_t)(1u + (xp & 3u)); }

static uint8_t live_new(uint32_t xp) { return (uint8_t)(9u + (xp & 3u)); }

static void live_quit(rl_sched_cpu *k, void *arg)
{
    (void)arg;
    rl_sched_run(k);
}

static void live_sub(rl_sched_cpu *k, void *arg)
{
    (void)arg;
    segacd_machine *m = lv.h->m;
    rl_sched_run(k);
    sub_word(m, 0xFF8058u, 0x0000);
    sub_word(m, 0xFF805Au, 0x8000u >> 2);
    sub_word(m, 0xFF805Cu, 0x0000);
    sub_word(m, 0xFF805Eu, 0xA000u >> 2);
    sub_word(m, 0xFF8060u, 0x0000);
    sub_word(m, 0xFF8062u, LIVE_HDOTS);
    sub_word(m, 0xFF8064u, LIVE_LINES);
    sub_word(m, 0xFF8066u, 0x9000u >> 2);
    lv.start = m->clock;
    rl_sched_stall(k, 3u * LIVE_PERIOD + LIVE_PERIOD / 2u);
    uint16_t w = (uint16_t)(live_new(0) << 12 | live_new(1) << 8 | live_new(2) << 4 | live_new(3));
    sub_word(m, 0x080000u + 0x80u, w);
    lv.written = m->clock;
    for (uint32_t i = 0; i < 64 && (sub_word_read(m, 0xFF8058u) & 0x8000u); i++)
        rl_sched_stall(k, LIVE_PERIOD);
    lv.busy_after = sub_word_read(m, 0xFF8058u);
    lv.done = m->clock;
}

static uint8_t image_pixel(const segacd_machine *m, uint32_t x, uint32_t y)
{
    uint32_t n = 0xA000u * 2u + (x / 8u) * 64u + y * 8u + (x % 8u);
    uint16_t w = m->gate.word[n >> 2];
    return (uint8_t)((w >> (12u - (n & 3u) * 4u)) & 0xFu);
}

TEST(machine_asic_reads_live_word_ram_dot_by_dot)
{
    harness h;
    CHECK_EQ(boot(&h), 0);
    segacd_machine *m = h.m;
    segacd_gate_main_io_write(&m->gate, 0xA12002u, false, true, 0x0002);
    for (uint32_t s = 0; s < 4; s++)
        put_word(m, 0x8000u + 2u * s, 0x0001);
    for (uint32_t xp = 0; xp < 16; xp++)
        for (uint32_t yp = 0; yp < 16; yp++) {
            uint32_t n = 256u + (xp / 8u) * 128u + yp * 8u + (xp % 8u);
            uint16_t *wd = &m->gate.word[n >> 2];
            uint32_t sh = 12u - (n & 3u) * 4u;
            *wd = (uint16_t)((*wd & ~(0xFu << sh)) | (uint32_t)live_old(xp) << sh);
        }
    for (uint32_t line = 0; line < LIVE_LINES; line++) {
        uint32_t v = 0x9000u + line * 8u;
        put_word(m, v, 0);
        put_word(m, v + 2u, 0);
        put_word(m, v + 4u, 0x0800);
        put_word(m, v + 6u, 0);
    }
    lv.h = &h;
    CHECK_EQ(rl_sched_spawn(h.k, live_quit, NULL), 0);
    CHECK_EQ(rl_sched_spawn(m->sub_cpu, live_sub, NULL), 0);
    CHECK_EQ(rl_sched_main(h.s), 0);
    CHECK_EQ(lv.busy_after & 0x8000u, 0u);
    CHECK(lv.written > lv.start);
    uint64_t drawn = (lv.written - lv.start) / LIVE_PERIOD;
    CHECK_EQ(drawn, 3u);
    uint64_t dots = ((lv.written - lv.start) % LIVE_PERIOD) / 5u;
    CHECK(dots > 0u && dots < LIVE_HDOTS);
    CHECK(lv.done - lv.start >= LIVE_LINES * LIVE_PERIOD);
    for (uint32_t y = 0; y < LIVE_LINES; y++)
        for (uint32_t x = 0; x < LIVE_HDOTS; x++) {
            uint32_t xp = x % 16u;
            bool late = y > drawn || (y == drawn && x >= dots);
            uint8_t want = (late && xp < 4u) ? live_new(xp) : live_old(xp);
            CHECK_EQ(image_pixel(m, x, y), want);
        }
    finish(&h);
}
