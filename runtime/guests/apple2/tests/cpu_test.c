/**
 * @file cpu_test.c
 * @brief The machine bound to the 6502 layer and the scheduler, run with
 * hand-written blocks shaped as lifted code is: soft switch stores and loads
 * through rl_io_write and rl_io_read at their own cycles, RAM seen by direct
 * loads and stores, a card's IRQ entered at the first boundary, the RESET
 * line and dispatch that follows the memory map.
 */
#include "cpu.h"
#include "runner.h"

#include <string.h>

static a2_machine m;
static a2_cpu h;
static uint8_t win[0x10000];
static uint8_t rom[0x4000];

static struct {
    uint64_t entry_at[4];
    uint32_t entry_kind[4];
    int entries;
    uint8_t seen[4];
    uint64_t speaker_at;
    int ran_main, ran_aux;
    bool irq_on;
    uint64_t irq_when;
} g;

static int sync_at(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    if (c->time.budget <= 0)
        return rl_sync(c, mem, next);
    return RL_OK;
}

static uint64_t entry(rl_ctx *c, uint8_t *mem, uint32_t kind)
{
    if (g.entries < 4) {
        g.entry_at[g.entries] = a2_cpu_now(&h);
        g.entry_kind[g.entries] = kind;
    }
    g.entries++;
    g.irq_on = false;
    mem[0x100u | c->s] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem[0x100u | c->s] = (uint8_t)c->ret;
    c->s--;
    mem[0x100u | c->s] = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    c->s--;
    c->fi = 1;
    c->time.budget -= 7;
    c->s++;
    rl_mos6502_set_p(c, mem[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    return RL_OK;
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem) { return entry(c, mem, RL_MOS6502_ENTRY_IRQ); }
static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g.entry_kind[0] = RL_MOS6502_ENTRY_RESET;
    g.entries++;
    c->time.budget -= 7;
    return RL_OK;
}

static uint64_t prog(rl_ctx *c, uint8_t *mem)
{
    c->time.budget -= 3;
    rl_io_write(c, mem, 0xC030, 1, 0);
    g.speaker_at = a2_cpu_now(&h);
    c->time.budget -= 1;
    rl_io_write(c, mem, 0xC005, 1, 0);
    c->time.budget -= 3;
    rl_io_write(c, mem, 0x2000, 1, 0xAB);
    g.seen[1] = (uint8_t)rl_io_read(c, mem, 0xC014, 1);
    rl_io_write(c, mem, 0xC004, 1, 0);
    c->time.budget -= 1;
    g.seen[0] = mem[0x2000];
    rl_io_write(c, mem, 0xC003, 1, 0);
    g.seen[2] = (uint8_t)rl_io_read(c, mem, 0xC013, 1);
    g.seen[3] = (uint8_t)rl_io_read(c, mem, 0x2000, 1);
    return RL_OK;
}

static uint64_t spin(rl_ctx *c, uint8_t *mem)
{
    for (int i = 0; i < 100000 && g.entries == 0; i++) {
        c->time.budget -= 2;
        int r = sync_at(c, mem, 0x0300);
        if (r != RL_OK)
            return (uint64_t)r;
    }
    return RL_OK;
}

static uint64_t code_main(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    g.ran_main++;
    return RL_OK;
}

static uint64_t code_aux(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    g.ran_aux++;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {0x0200, 1, 0, prog},
    {0x0300, 1, 0, spin},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET, 1, 0, entry_reset},
};

static rl_unit unit;

static bool card_irq(void *user)
{
    (void)user;
    return g.irq_on;
}

static uint64_t card_next(void *user, uint64_t now)
{
    (void)user;
    return g.irq_on || now >= g.irq_when ? UINT64_MAX : g.irq_when;
}

static void card_catch(void *user, uint64_t now)
{
    (void)user;
    if (g.irq_when && now >= g.irq_when && g.entries == 0)
        g.irq_on = true;
}

static void boot(void)
{
    memset(&g, 0, sizeof g);
    memset(rom, 0xEA, sizeof rom);
    memset(&m, 0, sizeof m);
    a2_config cfg = {.model = A2_IIE_ENH, .aux = true, .rom = rom, .rom_len = sizeof rom, .audio_rate = 44100};
    CHECK_EQ(a2_init(&m, &cfg, win), 0);
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "a2-cpu-test";
    const rl_unit *list[] = {&unit};
    static const a2_code code[] = {{A2_SRC_MAIN, 0x0100, code_main}, {A2_SRC_AUX, 0x0100, code_aux}};
    CHECK_EQ(a2_cpu_init(&h, &m, list, 1, code, 2), 0);
    h.ctx->s = 0xFF;
}

TEST(a2_cpu_soft_switches_and_ram_through_lifted_blocks)
{
    boot();
    CHECK_EQ(a2_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.speaker_at, 3u);
    CHECK_EQ(g.seen[0], 0);
    CHECK_EQ(g.seen[1] & 0x80, 0x80);
    CHECK_EQ(g.seen[2] & 0x80, 0x80);
    CHECK_EQ(g.seen[3], 0xAB);
    CHECK_EQ(m.s.spk_count, 1u);
    CHECK_EQ(m.s.spk[0], 3u);
    a2_cpu_free(&h);
}

TEST(a2_cpu_card_irq_entered_at_the_boundary)
{
    boot();
    a2_card c = {.irq = card_irq, .next_event = card_next, .catch_up = card_catch};
    CHECK_EQ(a2_set_card(&m, 4, &c), 0);
    g.irq_when = 5000;
    h.ctx->fi = 0;
    a2_cpu_changed(&h);
    CHECK_EQ(a2_cpu_run(&h, 0x0300), RL_OK);
    CHECK_EQ(g.entries, 1);
    CHECK_EQ(g.entry_kind[0], RL_MOS6502_ENTRY_IRQ);
    CHECK(g.entry_at[0] >= 5000u && g.entry_at[0] < 5000u + 4u + 7u);
    a2_cpu_free(&h);
}

TEST(a2_cpu_irq_masked_by_i)
{
    boot();
    a2_card c = {.irq = card_irq, .next_event = card_next, .catch_up = card_catch};
    CHECK_EQ(a2_set_card(&m, 4, &c), 0);
    g.irq_when = 100;
    h.ctx->fi = 1;
    a2_cpu_changed(&h);
    CHECK_EQ(a2_cpu_run(&h, 0x0200), RL_OK);
    CHECK_EQ(g.entries, 0);
    a2_cpu_free(&h);
}

TEST(a2_cpu_reset_line_enters_the_reset_block)
{
    boot();
    rl_ctx *c = h.ctx;
    rl_thread_bind(h.thread);
    rl_sched_run(h.cpu);
    a2_cpu_reset(&h);
    c->time.budget = 0;
    CHECK_EQ(rl_sync(c, win, 0x2345), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(c->pend.pc, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    c->pend.kind = RL_PEND_NONE;
    a2_cpu_free(&h);
}

TEST(a2_cpu_dispatch_follows_the_memory_map)
{
    boot();
    CHECK(a2_cpu_find(&h, 0x0100) == code_main);
    a2_write(&m, 0xC009, 0, 1);
    CHECK(a2_cpu_find(&h, 0x0100) == code_aux);
    CHECK(a2_cpu_find(&h, 0x0400) == NULL);
    a2_cpu_free(&h);
}
