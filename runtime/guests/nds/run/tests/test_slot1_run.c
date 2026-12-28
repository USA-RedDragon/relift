/**
 * @file test_slot1_run.c
 * @brief Slot-1 completion through the scheduler and BIOS IRQ trampoline.
 * Both CPUs run hand-written lifted functions. Only the owner touches the
 * cartridge; the peer halts. No direct event dispatch or IRQ injection.
 */
#include "cpu.h"
#include "nds_int.h"
#include "runner.h"

#include <string.h>

#define MAIN_BASE 0x02000000u
#define DMA_DST 0x02200000u
#define CARD_DATA 0x04100010u
#define ROMCTRL 0x040001A4u
#define BUSY 0x80000000u
#define DRQ 0x00800000u
#define IF_REG 0x04000214u
#define BLOCK_WORDS 128u

static const rl_guest_desc guest = {
    .name = "nds-slot1-run-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = RL_NDS_TICK_HZ,
};
static const uint32_t entry[] = {[RL_NDS_ARM9] = MAIN_BASE, [RL_NDS_ARM7] = 0x02380000u};
static uint8_t image[0x10000];
static rl_nds_run run;
static rl_event_fire *cart_fire;

enum transfer { COMMAND, PIO, DMA };
static struct {
    unsigned owner, words;
    enum transfer path;
    bool masked;
    uint32_t source;

    unsigned events, calls, reads;
    bool bad_production, premature, complete_at_handler;
    uint32_t pending, seen, acked, handler_mode, resumed;
    uint64_t start, scheduled, fired[BLOCK_WORDS], line, service, end;
    uint32_t early, idle, status[BLOCK_WORDS], data[BLOCK_WORDS];
    uint64_t read_at[BLOCK_WORDS];
} t;

static uint8_t *destination(void) { return run.m->main + (DMA_DST - MAIN_BASE); }
static uint32_t pattern(unsigned i) { return 0x13572468u + i * 0x10203u; }

/* Snapshot the zero-byte callback or last PIO read before another sync can take the IRQ. */
static void completion(void)
{
    t.pending = run.m->irq[t.owner].iflag;
    t.line = rl_nds_irq_at(run.m, t.owner);
    t.premature |= t.calls != 0;
}

static void observe_cart(rl_sched *s, rl_event *e, uint64_t when)
{
    if (t.events < BLOCK_WORDS)
        t.fired[t.events] = when;
    t.events++;
    t.premature |= run.m->irq[t.owner].iflag != 0 || t.calls != 0;
    cart_fire(s, e, when);
    if (t.path == COMMAND) {
        completion();
        return;
    }
    /* Producing even the last word must not raise completion until it is consumed. */
    t.premature |= run.m->irq[t.owner].iflag != 0 || t.calls != 0;
    t.bad_production |= !run.m->cart.busy || run.m->cart.produced != t.events;
    if (t.path == PIO)
        t.bad_production |= run.m->cart.consumed != t.reads;
}

static uint64_t handler(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *arm = c->machine;
    t.calls++;
    t.handler_mode = c->m;
    t.service = rl_sched_now(arm->k);
    if (t.path == DMA) {
        t.line = rl_nds_irq_at(run.m, t.owner);
        t.complete_at_handler = !run.m->cart.busy && run.m->cart.consumed == t.words &&
                                !memcmp(destination(), image + 0x9000, 4 * t.words);
    }
    t.seen = rl_nds_cpu_read(c, mem, IF_REG, 4);
    rl_nds_cpu_write(c, mem, IF_REG, 4, t.source);
    t.acked = rl_nds_cpu_read(c, mem, IF_REG, 4);
    return rl_indirect(c, c->r[14])(c, mem);
}

static int spin(rl_ctx *c, uint8_t *mem, unsigned steps)
{
    for (unsigned i = 0; i < steps; i++) {
        c->time.budget -= 2;
        if (c->time.budget <= 0 && rl_sync(c, mem, entry[t.owner] + 4) != RL_OK)
            return RL_PENDING;
    }
    return RL_OK;
}

static int read_port(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *arm = c->machine;
    t.early = rl_nds_cpu_read(c, mem, ROMCTRL, 4);
    for (unsigned i = 0; i < t.words; i++) {
        /* Fill both slots initially, then allow one refill per read. Check
         * the event count before polling so the poll cannot hide a missed event. */
        if (spin(c, mem, i ? 48 : 160) != RL_OK)
            return RL_PENDING;
        t.bad_production |= t.events != (i + 2 < t.words ? i + 2 : t.words);
        t.status[i] = rl_nds_cpu_read(c, mem, ROMCTRL, 4);
        t.premature |= run.m->irq[t.owner].iflag != 0 || t.calls != 0;
        t.read_at[i] = rl_sched_now(arm->k);
        t.data[i] = rl_nds_cpu_read(c, mem, CARD_DATA, 4);
        t.reads++;
        if (t.reads < t.words)
            t.premature |= run.m->irq[t.owner].iflag != 0 || t.calls != 0;
    }
    completion();
    t.idle = rl_nds_cpu_read(c, mem, ROMCTRL, 4);
    return RL_OK;
}

static void start_transfer(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *arm = c->machine;
    bool nine = arm->id == RL_NDS_ARM9;
    if (nine) {
        /* DTCM backs the IRQ stack and vector. Boot gives Slot-1 to ARM7. */
        rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 9, 1, 0), 0x0300000Au, 1);
        rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 1, 0, 0), rl_nds_cp15(run.m)->control | RL_CP15_DTCM_ON, 1);
        uint32_t exmem = rl_nds_cpu_read(c, mem, 0x04000204u, 2);
        rl_nds_cpu_write(c, mem, 0x04000204u, 2, exmem & ~0x800u);
    }
    rl_nds_cpu_write(c, mem, nine ? 0x03003FFCu : 0x0380FFFCu, 4, entry[t.owner] + 8);
    rl_nds_cpu_write(c, mem, 0x04000210u, 4, t.masked ? 0 : t.source);
    rl_nds_cpu_write(c, mem, 0x04000208u, 4, 1);
    if (t.path == DMA) {
        /* Fixed source, incrementing destination, one word per request.
         * One-shot raises DMA0; repeat leaves only the card IRQ enabled. */
        uint32_t timing = nine ? (5u << 27) : (2u << 28);
        uint32_t flags = t.words == 1 ? 0x40000000u : 0x02000000u;
        rl_nds_cpu_write(c, mem, 0x040000B0u, 4, CARD_DATA);
        rl_nds_cpu_write(c, mem, 0x040000B4u, 4, DMA_DST);
        rl_nds_cpu_write(c, mem, 0x040000B8u, 4, 0x85000001u | timing | flags);
    }
    rl_nds_cpu_write(c, mem, 0x040001A0u, 2, t.source == RL_NDS_IRQ_DMA0 ? 0x8000 : 0xC000);
    if (t.words) {
        /* B7 00 00 90 00 00 00 00: read the pattern at image offset 0x9000. */
        rl_nds_cpu_write(c, mem, 0x040001A8u, 4, 0x900000B7u);
        rl_nds_cpu_write(c, mem, 0x040001ACu, 4, 0);
    }
    unsigned size = t.words == 1 ? 7 : t.words ? 1 : 0;
    t.start = rl_sched_now(arm->k);
    rl_nds_cpu_write(c, mem, ROMCTRL, 4, BUSY | (size << 24));
    t.scheduled = run.m->cart.ev.when; /* Before any status read can advance the cart. */
}

static uint64_t cpu_main(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *arm = c->machine;
    if (rl_nds_cpu_enter(c, arm->id, 0))
        return rl_nds_cpu_variant(c, entry[arm->id], 0)(c, mem);
    if (arm->id == t.owner) {
        start_transfer(c, mem);
        if (t.path == PIO && read_port(c, mem) != RL_OK)
            return RL_PENDING;
        if (spin(c, mem, 16384) != RL_OK)
            return RL_PENDING;
        t.end = rl_sched_now(arm->k);
        t.resumed = c->m;
    }
    if (arm->id == RL_NDS_ARM9)
        rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 7, 0, 4), 0, 1);
    else
        rl_nds_cpu_write(c, mem, 0x04000301u, 1, 0x80);
    return RL_OK;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void make_program(rl_nds_program *program)
{
    static rl_unit units[2];
    static rl_nds_unit nds[2];
    static rl_nds_fn fns[2][2];
    for (unsigned i = 0; i < 2; i++) {
        unsigned offset = 0x200 + i * 0x100;
        uint8_t *header = image + 0x20 + i * 16;
        put32(header, offset);
        put32(header + 4, entry[i]);
        put32(header + 8, entry[i]);
        put32(header + 12, 12);
        memset(image + offset, 0x90 + i, 12);
        units[i] = (rl_unit){.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx)};
        fns[i][0] = (rl_nds_fn){entry[i], 0, 8, cpu_main};
        fns[i][1] = (rl_nds_fn){entry[i] + 8, 8, 4, handler};
        nds[i] = (rl_nds_unit){i, &units[i], image + offset, fns[i], 2, "slot1", NULL, NULL, 0};
    }
    for (unsigned i = 0; i < BLOCK_WORDS; i++)
        put32(image + 0x9000 + 4 * i, pattern(i));
    *program = (rl_nds_program){image, sizeof image, nds, 2, "slot1", NULL, 0, NULL, NULL, NULL, NULL};
}

static void check_pio(void)
{
    CHECK_EQ(t.reads, t.words);
    CHECK_EQ(t.early & (BUSY | DRQ), BUSY);
    CHECK_EQ(t.idle & (BUSY | DRQ), 0);
    for (unsigned i = 0; i < t.words; i++) {
        /* A full two-word buffer stalls production until a read frees a slot. */
        if (i)
            CHECK_EQ(t.fired[i], (i == 1 ? t.fired[0] : t.read_at[i - 2]) + 40);
        CHECK(t.read_at[i] > t.fired[i]);
        CHECK_EQ(t.status[i] & (BUSY | DRQ), BUSY | DRQ);
        CHECK_EQ(t.data[i], pattern(i));
    }
}

static void check_dma(void)
{
    const nds_dma_ch *ch = &run.m->dma[t.owner].ch[0];
    CHECK_EQ(ch->src, CARD_DATA);
    CHECK_EQ(ch->dst, DMA_DST + 4 * t.words);
    CHECK(!ch->active);
    CHECK_EQ(ch->cnt >> 31, t.words > 1);
    CHECK_EQ(memcmp(destination(), image + 0x9000, 4 * t.words), 0);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(destination()[i - 4], 0xA5);
        CHECK_EQ(destination()[4 * t.words + i], 0xA5);
    }
    if (!t.masked)
        CHECK(t.complete_at_handler);
}

static void exercise(unsigned owner, enum transfer path, unsigned words, bool masked)
{
    memset(&t, 0, sizeof t);
    t.owner = owner;
    t.path = path;
    t.words = words;
    t.masked = masked;
    t.source = path == DMA && words == 1 ? RL_NDS_IRQ_DMA0 : RL_NDS_IRQ_CARD_DONE;
    CHECK_EQ(rl_core_init(&guest, rl_arm32_cpu()), 0);
    rl_nds_program program;
    make_program(&program);
    CHECK_EQ(rl_nds_run_init(&run, &program), 0);
    if (path == DMA)
        memset(destination() - 4, 0xA5, 4 * words + 8);
    cart_fire = run.m->cart.ev.fire;
    run.m->cart.ev.fire = observe_cart;
    CHECK_EQ(rl_nds_run_start(&run), 0);

    CHECK_EQ(t.events, words ? words : 1);
    CHECK_EQ(t.scheduled, t.start + 28 + 8 * 10 + (words ? 40 : 0));
    CHECK_EQ(t.fired[0], t.scheduled);
    CHECK(!t.bad_production);
    CHECK(!t.premature);
    CHECK_EQ(run.m->cart.produced, words);
    CHECK_EQ(run.m->cart.consumed, words);
    CHECK(!run.m->cart.busy);
    CHECK(!rl_event_queued(&run.m->cart.ev));
    if (path == PIO)
        check_pio();
    if (path == DMA)
        check_dma();
    else
        CHECK_EQ(t.pending, t.source);

    CHECK_EQ(t.calls, !masked);
    CHECK_EQ(run.cpu[owner].stats.irqs, !masked);
    CHECK_EQ(run.cpu[owner ^ 1].stats.irqs, 0);
    CHECK_EQ(run.m->irq[owner ^ 1].iflag, 0);
    CHECK_EQ(run.m->irq[owner].iflag, masked ? t.source : 0);
    CHECK_EQ(t.resumed, RL_ARM32_SYS);
    uint64_t last = path == PIO ? t.read_at[words - 1] : t.fired[t.events - 1];
    CHECK(t.end > last);
    if (masked) {
        CHECK_EQ(rl_nds_irq_at(run.m, owner), UINT64_MAX);
        if (path != DMA)
            CHECK_EQ(t.line, UINT64_MAX);
    } else {
        if (path == DMA)
            CHECK(t.line >= last + NDS_IRQ_DELAY);
        else
            CHECK_EQ(t.line, last + NDS_IRQ_DELAY);
        CHECK(t.service >= t.line);
        CHECK(t.end > t.service);
        CHECK_EQ(t.handler_mode, RL_ARM32_IRQ);
        CHECK_EQ(t.seen, t.source);
        CHECK_EQ(t.acked, 0);
    }
    rl_nds_run_free(&run);
}

#define SLOT1_CASES(name, path, words)                                                       \
    TEST(slot1_##name##_arm9) { exercise(RL_NDS_ARM9, path, words, false); }                  \
    TEST(slot1_##name##_arm9_masked) { exercise(RL_NDS_ARM9, path, words, true); }            \
    TEST(slot1_##name##_arm7) { exercise(RL_NDS_ARM7, path, words, false); }                  \
    TEST(slot1_##name##_arm7_masked) { exercise(RL_NDS_ARM7, path, words, true); }

SLOT1_CASES(command, COMMAND, 0)
SLOT1_CASES(pio_word, PIO, 1)
SLOT1_CASES(pio_block, PIO, BLOCK_WORDS)
SLOT1_CASES(dma_word, DMA, 1)
SLOT1_CASES(dma_block, DMA, BLOCK_WORDS)
