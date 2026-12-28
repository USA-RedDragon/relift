/**
 * @file ndma.c
 * @brief The DSi's new DMA controller on both CPUs: NDMAGCNT (fixed priority
 * or round robin with a cycle selection) and four channels with SAD, DAD,
 * TCNT (total length), WCNT (logical block), BCNT (interval timer and
 * prescaler), FDATA and CNT. The registers exist in DSi mode when the CPU's
 * SCFG_EXT bit 16 is set; while a channel is enabled only its enable bit
 * writes. A start source (immediate, a timer, the DS cartridge slot,
 * VBlank, HBlank, the geometry FIFO) runs one logical block of a hardware
 * channel; the transfer ends at TCNT words (or never, in the infinite
 * repeat mode, which raises its IRQ after each logical block). A logical
 * block moves in physical blocks of 1 to 32768 words that are not split up;
 * BCNT's interval passes between them. Sources of devices the machine does
 * not have yet are accepted in the registers and never fire.
 *
 * Fresh C from GBATEK ("DSi New DMA (NDMA)"). Words cost what an old DMA
 * transfer's units cost (nds_dma_access). The CPUs are not stalled by a
 * running block, and the round robin cycle selection is taken as a pause of
 * 1 shl (n-1) bus cycles after each block that the CPUs may use (GBATEK
 * only says the cycles are for the CPUs).
 */
#include "nds_int.h"

enum {
    /** @brief Ticks from the enabling write of an immediate transfer to its first access. */
    START_DELAY = 2,
    /** @brief Ticks in one bus cycle. */
    BUS_TICKS = 2,
};

static const uint32_t gcnt_mask = 0x800F0000u;
static const uint32_t cnt_mask = 0xFF0FFC00u;
static const uint32_t cnt_enable = 0x80000000u;

static bool open_for(const rl_nds *m, unsigned cpu)
{
    return m->dsi.on && ((cpu == RL_NDS_ARM9 ? m->dsi.ext9 : m->dsi.ext7) & NDS_EXT_NDMA) != 0;
}

static unsigned mode_of(const nds_ndma_ch *c) { return (c->cnt >> 24) & 0x1Fu; }

static bool immediate(const nds_ndma_ch *c) { return mode_of(c) >= 0x10; }

static uint32_t logical(const nds_ndma_ch *c) { return c->wcnt ? c->wcnt : 0x1000000u; }

static uint32_t total_of(const nds_ndma_ch *c) { return c->tcnt ? c->tcnt : 0x10000000u; }

void nds_ndma_reset(rl_nds *m)
{
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        nds_ndma *d = &m->ndma[cpu];
        *d = (nds_ndma){.m = m, .cpu = (uint8_t)cpu};
    }
}

static void fire(rl_sched *s, rl_event *e, uint64_t when);

void nds_ndma_attach(rl_nds *m)
{
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        nds_ndma *d = &m->ndma[cpu];
        d->ev = (rl_event){.fire = fire, .opaque = d};
        d->at = nds_now(m, cpu);
    }
}

/** @brief Queues the engine at the earliest tick a running channel may move a block, or cancels it. */
static void repost(rl_nds *m, nds_ndma *d)
{
    if (!m->sched)
        return;
    uint64_t next = NDS_NEVER;
    for (unsigned i = 0; i < 4; i++) {
        const nds_ndma_ch *c = &d->ch[i];
        if (!c->active)
            continue;
        uint64_t at = c->ready > d->at ? c->ready : d->at;
        next = at < next ? at : next;
    }
    if (next == NDS_NEVER)
        rl_sched_cancel(m->sched, &d->ev);
    else if (!rl_event_queued(&d->ev) || d->ev.when != next)
        rl_sched_post(m->sched, &d->ev, next);
}

/** @brief The channel to serve at tick t: the lowest number, or the next after the last served in round robin; -1 when none. */
static int pick(const nds_ndma *d, uint64_t t)
{
    bool rr = (d->gcnt & 0x80000000u) != 0;
    for (unsigned k = 0; k < 4; k++) {
        unsigned i = rr ? (d->last + 1u + k) & 3u : k;
        if (d->ch[i].active && d->ch[i].ready <= t)
            return (int)i;
    }
    return -1;
}

static void finish(rl_nds *m, nds_ndma *d, unsigned i, uint64_t t)
{
    nds_ndma_ch *c = &d->ch[i];
    c->active = c->armed = false;
    c->cnt &= ~cnt_enable;
    if (c->cnt & 0x40000000u)
        nds_irq_set(m, d->cpu, 1u << (28 + i), t);
}

/** @brief Tells the device of a hardware start mode that a logical block ended: it starts the next one when ready. */
static void poke(rl_nds *m, const nds_ndma *d, const nds_ndma_ch *c, uint64_t t)
{
    unsigned mode = mode_of(c);
    if (mode == NDS_NDMA_CARD)
        nds_cart_poke(m, t);
    else if (d->cpu == RL_NDS_ARM7 && mode == NDS_NDMA_SDMMC)
        nds_sdmmc_poke(m, t);
    else if (d->cpu == RL_NDS_ARM7 && mode == 9)
        nds_sdio_poke(m, t);
    else if (d->cpu == RL_NDS_ARM7 && (mode == NDS_NDMA_AES_IN || mode == NDS_NDMA_AES_OUT))
        nds_aes_poke(m, t);
}

/** @brief The end of a logical block of channel i at tick t: reloads, the IRQ of the infinite mode, the end of the transfer. */
static void block_done(rl_nds *m, nds_ndma *d, unsigned i, uint64_t t)
{
    nds_ndma_ch *c = &d->ch[i];
    if (c->cnt & 0x1000u)
        c->dst = c->dad;
    if (c->cnt & 0x8000u)
        c->src = c->sad;
    if (immediate(c)) {
        finish(m, d, i, t);
        return;
    }
    if (c->cnt & 0x20000000u) {
        c->active = false;
        c->armed = true;
        if (c->cnt & 0x40000000u)
            nds_irq_set(m, d->cpu, 1u << (28 + i), t);
        poke(m, d, c, t);
        return;
    }
    uint32_t done = c->total < logical(c) ? c->total : logical(c);
    c->total -= done;
    if (c->total == 0) {
        finish(m, d, i, t);
        return;
    }
    c->active = false;
    c->armed = true;
    poke(m, d, c, t);
}

/** @brief Ticks of BCNT's interval timer: the count at the prescaler's rate (33 MHz shr 2n), in ticks. */
static uint64_t interval_ticks(const nds_ndma_ch *c)
{
    uint32_t count = c->bcnt & 0xFFFFu;
    return (uint64_t)count * ((uint64_t)1 << (2 * ((c->bcnt >> 16) & 3u))) * BUS_TICKS;
}

/** @brief Moves one physical block of channel i from tick t; returns the tick it ends. */
static uint64_t move_block(rl_nds *m, nds_ndma *d, unsigned i, uint64_t t)
{
    nds_ndma_ch *c = &d->ch[i];
    unsigned cpu = d->cpu;
    uint32_t words = 1u << ((c->cnt >> 16) & 15u);
    if (words > c->block)
        words = c->block;
    unsigned sm = (c->cnt >> 13) & 3u, dm = (c->cnt >> 10) & 3u;
    for (uint32_t w = 0; w < words; w++) {
        bool seq = w != 0, got = false, smain = false;
        uint32_t v = c->fdata;
        m->dd.sd.fifo_word = false;
        if (sm != 3) {
            smain = nds_decode_bus(m, cpu, c->src, false).main;
            v = nds_bus_load(m, cpu, c->src, 4, t, &got);
            t = nds_dma_access(m, cpu, c->src, 4, seq, smain, t, 0);
        }
        bool dmain = nds_decode_bus(m, cpu, c->dst, true).main;
        m->dd.sd.forwarding = cpu == RL_NDS_ARM7 && sm != 3 && c->src == 0x0400490Cu &&
                              c->dst == 0x04004408u && m->dd.sd.fifo_word;
        nds_bus_store(m, cpu, c->dst, 4, v, t, &got);
        m->dd.sd.forwarding = false;
        t = nds_dma_access(m, cpu, c->dst, 4, seq, dmain, t, 0);
        if (sm == 0)
            c->src += 4;
        else if (sm == 1)
            c->src -= 4;
        if (dm == 0 || dm == 3)
            c->dst += 4;
        else if (dm == 1)
            c->dst -= 4;
    }
    c->block -= words;
    return t;
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    nds_ndma *d = e->opaque;
    rl_nds *m = d->m;
    uint64_t t = when > d->at ? when : d->at;
    int i = pick(d, t);
    if (i >= 0) {
        nds_ndma_ch *c = &d->ch[i];
        d->last = (uint8_t)i;
        t = move_block(m, d, (unsigned)i, t);
        d->at = t;
        if (c->block == 0) {
            block_done(m, d, (unsigned)i, t);
        } else {
            c->ready = t + interval_ticks(c);
        }
        uint32_t cyc = (d->gcnt >> 16) & 15u;
        if ((d->gcnt & 0x80000000u) && cyc) {
            d->at = t + ((uint64_t)BUS_TICKS << (cyc - 1));
        }
    } else {
        d->at = t;
    }
    repost(m, d);
}

/** @brief Starts a logical block of channel i, ready at tick ready. */
static void begin(rl_nds *m, nds_ndma *d, unsigned i, uint64_t ready)
{
    nds_ndma_ch *c = &d->ch[i];
    uint32_t block = logical(c);
    if (!immediate(c) && !(c->cnt & 0x20000000u) && c->total < block)
        block = c->total;
    c->block = block;
    c->armed = false;
    c->active = true;
    c->ready = ready;
    repost(m, d);
}

/**
 * coverage: nds/dsi ndma.channels ndma.start.timer ndma.start.card ndma.start.vblank ndma.start.arm9.hblank
 * coverage: nds/dsi ndma.start.arm9.geometry ndma.mode.repeat.total ndma.mode.repeat.infinite
 * coverage: nds/dsi ndma.start.arm7.sdmmc ndma.start.arm7.mic irq.ie.ndma0 irq.ie.ndma1 irq.ie.ndma2 irq.ie.ndma3
 */
void nds_ndma_start(rl_nds *m, unsigned cpu, unsigned mode, uint64_t tick)
{
    nds_ndma *d = &m->ndma[cpu];
    for (unsigned i = 0; i < 4; i++) {
        nds_ndma_ch *c = &d->ch[i];
        if (c->armed && !c->active && mode_of(c) == mode)
            begin(m, d, i, tick);
    }
}

/**
 * @brief Ends the channels of a start mode, as display sync does after the last visible line.
 * coverage: nds/dsi ndma.start.arm9.dispsync
 */
void nds_ndma_stop(rl_nds *m, unsigned cpu, unsigned mode)
{
    nds_ndma *d = &m->ndma[cpu];
    for (unsigned i = 0; i < 4; i++) {
        nds_ndma_ch *c = &d->ch[i];
        if ((c->cnt & cnt_enable) && mode_of(c) == mode) {
            c->cnt &= ~cnt_enable;
            c->armed = c->active = false;
        }
    }
    repost(m, d);
}

bool nds_ndma_waits(const rl_nds *m, unsigned cpu, unsigned mode)
{
    const nds_ndma *d = &m->ndma[cpu];
    for (unsigned i = 0; i < 4; i++)
        if ((d->ch[i].cnt & cnt_enable) && mode_of(&d->ch[i]) == mode)
            return true;
    return false;
}

void nds_ndma_abort_sdmmc(rl_nds *m)
{
    nds_ndma *d = &m->ndma[RL_NDS_ARM7];
    for (unsigned i = 0; i < 4; i++) {
        nds_ndma_ch *c = &d->ch[i];
        if (!c->active || mode_of(c) != NDS_NDMA_SDMMC)
            continue;
        c->active = c->armed = false;
        c->cnt &= ~cnt_enable;
    }
    repost(m, d);
}

static uint32_t merge(uint32_t old, uint32_t v, uint32_t mask) { return (old & ~mask) | (v & mask); }

/**
 * coverage: nds/dsi ndma.gcnt.arbitration ndma.gcnt.cycles ndma.sad ndma.dad ndma.tcnt ndma.wcnt ndma.bcnt.interval
 * coverage: nds/dsi ndma.bcnt.prescaler ndma.fdata ndma.cnt.dest ndma.cnt.destreload ndma.cnt.src ndma.cnt.srcreload
 * coverage: nds/dsi ndma.cnt.physblock ndma.cnt.irq ndma.cnt.enable ndma.irq ndma.writeprotect
 * coverage: nds/dsi ndma.mode.immediate ndma.mode.fill ndma.block.timing
 * coverage: nds/registers arm9:0x04004100 arm9:0x04004104 arm9:0x04004108 arm9:0x0400410C arm9:0x04004110
 * coverage: nds/registers arm9:0x04004114 arm9:0x04004118 arm9:0x0400411C arm9:0x04004120 arm9:0x04004124
 * coverage: nds/registers arm9:0x04004128 arm9:0x0400412C arm9:0x04004130 arm9:0x04004134 arm9:0x04004138
 * coverage: nds/registers arm9:0x0400413C arm9:0x04004140 arm9:0x04004144 arm9:0x04004148 arm9:0x0400414C
 * coverage: nds/registers arm9:0x04004150 arm9:0x04004154 arm9:0x04004158 arm9:0x0400415C arm9:0x04004160
 * coverage: nds/registers arm9:0x04004164 arm9:0x04004168 arm9:0x0400416C arm9:0x04004170
 * coverage: nds/registers arm7:0x04004100 arm7:0x04004104 arm7:0x04004108 arm7:0x0400410C arm7:0x04004110
 * coverage: nds/registers arm7:0x04004114 arm7:0x04004118 arm7:0x0400411C arm7:0x04004120 arm7:0x04004124
 * coverage: nds/registers arm7:0x04004128 arm7:0x0400412C arm7:0x04004130 arm7:0x04004134 arm7:0x04004138
 * coverage: nds/registers arm7:0x0400413C arm7:0x04004140 arm7:0x04004144 arm7:0x04004148 arm7:0x0400414C
 * coverage: nds/registers arm7:0x04004150 arm7:0x04004154 arm7:0x04004158 arm7:0x0400415C arm7:0x04004160
 * coverage: nds/registers arm7:0x04004164 arm7:0x04004168 arm7:0x0400416C arm7:0x04004170
 */
uint32_t nds_ndma_read(rl_nds *m, unsigned cpu, uint32_t off)
{
    if (!open_for(m, cpu))
        return 0;
    const nds_ndma *d = &m->ndma[cpu];
    if (off == 0x4100u)
        return d->gcnt;
    const nds_ndma_ch *c = &d->ch[(off - 0x4104u) / 0x1Cu];
    switch (((off - 0x4104u) % 0x1Cu) / 4u) {
    case 0:
        return c->sad;
    case 1:
        return c->dad;
    case 2:
        return c->tcnt;
    case 3:
        return c->wcnt;
    case 4:
        return c->bcnt;
    case 5:
        return c->fdata;
    default:
        return c->cnt;
    }
}

void nds_ndma_write(rl_nds *m, unsigned cpu, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    if (!open_for(m, cpu))
        return;
    nds_ndma *d = &m->ndma[cpu];
    if (off == 0x4100u) {
        d->gcnt = merge(d->gcnt, v & gcnt_mask, mask);
        return;
    }
    unsigned i = (off - 0x4104u) / 0x1Cu;
    nds_ndma_ch *c = &d->ch[i];
    unsigned reg = ((off - 0x4104u) % 0x1Cu) / 4u;
    bool on = (c->cnt & cnt_enable) != 0;
    if (on && reg != 6)
        return;
    switch (reg) {
    case 0:
        c->sad = merge(c->sad, v & ~3u, mask);
        return;
    case 1:
        c->dad = merge(c->dad, v & ~3u, mask);
        return;
    case 2:
        c->tcnt = merge(c->tcnt, v & 0x0FFFFFFFu, mask);
        return;
    case 3:
        c->wcnt = merge(c->wcnt, v & 0x00FFFFFFu, mask);
        return;
    case 4:
        c->bcnt = merge(c->bcnt, v & 0x0003FFFFu, mask);
        return;
    case 5:
        c->fdata = merge(c->fdata, v, mask);
        return;
    default:
        break;
    }
    if (on) {
        if ((mask & cnt_enable) && !(v & cnt_enable)) {
            c->cnt &= ~cnt_enable;
            c->armed = c->active = false;
            repost(m, d);
            nds_lcd_dma_changed(m, now);
        }
        return;
    }
    c->cnt = merge(c->cnt, v & cnt_mask, mask);
    if (!(c->cnt & cnt_enable))
        return;
    c->src = c->sad;
    c->dst = c->dad;
    c->total = total_of(c);
    if (immediate(c)) {
        begin(m, d, i, now + START_DELAY);
        return;
    }
    c->armed = true;
    nds_lcd_dma_changed(m, now);
    if (cpu == RL_NDS_ARM9 && mode_of(c) == NDS_NDMA_GXFIFO)
        nds_gx_dma_check(m, now);
}
