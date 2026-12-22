/* coverage: ps1/modes dma.stall */
/**
 * @file dma.c
 * @brief The DMA controller (ps1.h): seven channels with MADR, BCR and CHCR
 * at 0x1F801080 + 0x10 * n, DPCR and DICR. Channel 6 (OTC) clears an
 * ordering table in RAM; the other channels move words between RAM and the
 * device port a device layer installs (rl_ps1_set_dma_port). A transfer
 * moves its words when it starts and the CPU is stalled for its duration
 * (rl_sched_stall); the channel stays busy, and its DICR flag and interrupt
 * come, at the cycle the transfer ends (a scheduler event). The duration is
 * psx-spx's per-channel rate ("DMA Transfer Rates"): per 100h words, 110h
 * cycles for MDEC, GPU and OTC, 420h for the SPU, 1400h for PIO, and for the
 * CD-ROM 1800h or 2800h by the DEV5 delay register (inferred: see
 * ps1_dma_cycles). SyncMode 0 chopping delays completion by the CPU windows;
 * this does not interleave the moved words with CPU execution. CPU run-on
 * from cache or scratchpad during a DMA window is not modeled.
 *
 * Facts: psx-spx "DMA Channels" and the hardware log of ps1-tests dma/otc-test
 * and dma/dpcr (MIT): OTC's CHCR keeps only bits 24, 28 and 30 with bit 1
 * read as 1, ignores the direction, step and sync mode, needs both start
 * bits (24 and 28), and does nothing while DPCR's enable bit for the
 * channel is clear.
 */
#include "ps1_int.h"

#include <string.h>

enum {
    /**
     * @brief A SyncMode 1 transfer to the GPU: cycles per block and per 256
     * words.
     *
     * inferred: fitted to the ps1-tests dma/chopping hardware log (8192
     * bytes in blocks of 1 to 128 words): 9.89 cycles per block plus 1.131
     * per word (0x122 per 0x100), within 2% at every block size; psx-spx's
     * table gives 0x110 per 0x100 and no block cost. Other channels'
     * SyncMode 1 transfers are not measured there and keep psx-spx's rates.
     */
    GPU_BLOCK_CYCLES = 10,
    GPU_SLICE_PER256 = 0x122,
    /* coverage: ps1/modes dma.dir */
    CHCR_FROM_RAM = 1u << 0,
    /* coverage: ps1/modes dma.step */
    CHCR_BACKWARD = 1u << 1,
    CHCR_SYNC_SHIFT = 9,
    CHCR_START = 1u << 24,
    /* coverage: ps1/modes dma.trigger */
    CHCR_TRIGGER = 1u << 28,
    /* coverage: ps1/registers 0x1F801088 0x1F801098 0x1F8010A8 0x1F8010B8 0x1F8010C8 */
    CHCR_MASK = 0x71770703u,
    /* coverage: ps1/registers 0x1F8010E8 */
    CHCR_OTC_MASK = 0x51000000u,
    /* coverage: ps1/registers 0x1F8010F0 */
    DPCR_RESET = 0x07654321u,
    /* coverage: ps1/registers 0x1F8010F4 */
    DICR_FORCE = 1u << 15,
    /* coverage: ps1/modes dma.irq */
    DICR_MASTER = 1u << 23,
    DICR_FLAG = 1u << 31,
};

void ps1_dma_reset(rl_ps1 *m)
{
    memset(m->dma, 0, sizeof m->dma);
    memset(m->dma_slicing, 0, sizeof m->dma_slicing);
    memset(m->dma_in_slice, 0, sizeof m->dma_in_slice);
    m->dma[6].chcr = CHCR_BACKWARD;
    m->dpcr = DPCR_RESET;
    m->dicr = 0;
}

void rl_ps1_set_dma_port(rl_ps1 *m, uint32_t ch, const rl_ps1_dma_port *port)
{
    if (ch < 7)
        m->dma_port[ch] = port ? *port : (rl_ps1_dma_port){0};
}

/** @brief DICR with bit 31 computed: the force bit, or master enable with a flagged and enabled channel. */
static uint32_t dicr_read(const rl_ps1 *m)
{
    uint32_t d = m->dicr & ~(uint32_t)DICR_FLAG;
    bool on = (d & DICR_FORCE) || ((d & DICR_MASTER) && ((d >> 24) & (d >> 16) & 0x7Fu));
    return on ? d | DICR_FLAG : d;
}

/** @brief Raises the DMA interrupt when DICR bit 31 goes from 0 to 1. */
static void dicr_update(rl_ps1 *m, uint32_t before)
{
    if (!(before & DICR_FLAG) && (dicr_read(m) & DICR_FLAG))
        rl_ps1_irq_raise(m, RL_PS1_IRQ_DMA);
}

static uint32_t ram_word(rl_ps1 *m, uint32_t a)
{
    const uint8_t *p = m->ram + (a & (RL_PS1_RAM_SIZE - 4u));
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void ram_put(rl_ps1 *m, uint32_t a, uint32_t v)
{
    uint8_t *p = m->ram + (a & (RL_PS1_RAM_SIZE - 4u));
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/**
 * @brief The cycles a transfer of n words takes on channel ch (psx-spx "DMA
 * Transfer Rates").
 *
 * inferred: psx-spx gives the CD-ROM 1800h cycles per 100h words with the
 * BIOS's delay setting and 2800h with the one most games set; which DEV5
 * delay register (1F801018h) value means which is not stated, so bit 8
 * (set in 00020943h, which psx-spx shows the kernel writing before its
 * sector DMA, clear in the BIOS default 00020843h) picks 2800h here.
 */
uint64_t ps1_dma_cycles(const rl_ps1 *m, uint32_t ch, uint64_t n)
{
    static const uint32_t per256[7] = {0x110, 0x110, 0x110, 0x2800, 0x420, 0x1400, 0x110};
    uint64_t rate = per256[ch];
    if (ch == 3 && !(m->mc1[4] & 0x100u))
        rate = 0x1800;
    return (n * rate + 0xFFu) / 0x100u;
}

static void done(rl_ps1 *m, uint32_t ch);

static void finish(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_ps1 *m = e->opaque;
    done(m, (uint32_t)(e - m->dma_event));
}

/** @brief Cycles the CPU gets between consecutive SyncMode 0 DMA windows. */
static uint64_t chop_cpu_cycles(const rl_ps1 *m, uint32_t ch, uint64_t n)
{
    uint32_t c = m->dma[ch].chcr;
    if (ch == 6 || !n || (c & 0x700u) != 0x100u)
        return 0;
    uint64_t words = 1ull << ((c >> 16) & 7u);
    return ((n - 1u) / words) * (1ull << ((c >> 20) & 7u));
}

/** @brief n words of channel ch have moved: the CPU waits while the DMA holds the bus. */
static void hold_bus(rl_ps1 *m, uint32_t ch, uint64_t n)
{
    uint64_t c = ps1_dma_cycles(m, ch, n);
    m->stats.dma_cycles += c;
    if (m->k)
        rl_sched_stall(m->k, c);
}

/** @brief A transfer of n words on channel ch has moved its data: the CPU waits for its duration, and it completes at the cycle it ends. */
static void took(rl_ps1 *m, uint32_t ch, uint64_t n, uint64_t header_cycles)
{
    if (!m->k) {
        done(m, ch);
        return;
    }
    hold_bus(m, ch, n);
    rl_event *e = &m->dma_event[ch];
    if (rl_event_queued(e))
        rl_sched_cancel(m->s, e);
    e->fire = finish;
    e->opaque = m;
    rl_sched_post(m->s, e, rl_sched_now(m->k) + header_cycles + chop_cpu_cycles(m, ch, n));
}

/** @brief The end of a transfer: CHCR's start bits clear, DICR's flag for the channel when its enable is set. */
static void done(rl_ps1 *m, uint32_t ch)
{
    m->dma[ch].chcr &= ~(uint32_t)(CHCR_START | CHCR_TRIGGER);
    uint32_t before = dicr_read(m);
    if (m->dicr & (1u << (16 + ch)))
        m->dicr |= 1u << (24 + ch);
    dicr_update(m, before);
}

/* coverage: ps1/modes dma.otc */
static void run_otc(rl_ps1 *m)
{
    ps1_dma *d = &m->dma[6];
    /* coverage: ps1/registers 0x1F801084 0x1F801094 0x1F8010A4 0x1F8010B4 0x1F8010C4 0x1F8010D4 */
    /* coverage: ps1/registers 0x1F8010E4 */
    uint32_t n = d->bcr & 0xFFFFu;
    if (!n)
        n = 0x10000u;
    /* coverage: ps1/registers 0x1F801080 0x1F801090 0x1F8010A0 0x1F8010B0 0x1F8010C0 0x1F8010D0 */
    /* coverage: ps1/registers 0x1F8010E0 */
    uint32_t a = d->madr & 0xFFFFFCu;
    for (uint32_t i = 0; i < n; i++, a -= 4u)
        ram_put(m, a, i + 1u == n ? 0xFFFFFFu : (a - 4u) & 0xFFFFFFu);
    d->madr = a & 0xFFFFFFu;
    took(m, 6, n, 0);
}

/** @brief Reads a word from the port into RAM at a, moved by the port's offset when it has one. */
static void put_read(rl_ps1 *m, const rl_ps1_dma_port *p, uint32_t a)
{
    uint32_t w = p->read(p->user);
    int32_t off = p->offset ? p->offset(p->user) : 0;
    ram_put(m, a + 4u * (uint32_t)off, w);
}

/**
 * @brief SyncMode 1 with a device that requests blocks (its port's ready):
 * each block moves when the device asks for it, the CPU waits only while
 * the block holds the bus and runs between blocks (psx-spx "CPU Operation
 * during DMA"), and the transfer completes when the last block ends.
 * MADR and BA follow each block. A request the device raises while a
 * block is moving is taken by the loop, not by a nested call.
 */
static void slice(rl_ps1 *m, uint32_t ch)
{
    ps1_dma *d = &m->dma[ch];
    const rl_ps1_dma_port *p = &m->dma_port[ch];
    if (m->dma_in_slice[ch])
        return;
    m->dma_in_slice[ch] = true;
    while (m->dma_slicing[ch] && (d->chcr & CHCR_START) && p->ready(p->user)) {
        uint32_t bs = d->bcr & 0xFFFFu ? d->bcr & 0xFFFFu : 0x10000u;
        int32_t step = (d->chcr & CHCR_BACKWARD) ? -4 : 4;
        uint32_t a = d->madr & 0xFFFFFCu;
        for (uint32_t i = 0; i < bs; i++, a += (uint32_t)step) {
            if (d->chcr & CHCR_FROM_RAM)
                p->write(p->user, ram_word(m, a));
            else
                put_read(m, p, a);
        }
        d->madr = a & 0xFFFFFFu;
        uint32_t ba = ((d->bcr >> 16) - 1u) & 0xFFFFu;
        d->bcr = (d->bcr & 0xFFFFu) | ba << 16;
        if (ba == 0) {
            m->dma_slicing[ch] = false;
            took(m, ch, bs, 0);
            break;
        }
        hold_bus(m, ch, bs);
    }
    m->dma_in_slice[ch] = false;
}

/** @brief Device ch's request; a read of a slicing channel's registers also asks its device first, so they show the blocks moved by now. */
bool ps1_dma_waiting(const rl_ps1 *m, uint32_t ch)
{
    return ch < 7 && m->dma_slicing[ch];
}

void ps1_dma_request(rl_ps1 *m, uint32_t ch)
{
    if (ch < 7 && m->dma_slicing[ch])
        slice(m, ch);
}

/** @brief A block transfer (sync mode 0 or 1) through the channel's port. */
/* coverage: ps1/modes dma.sync0 */
static void run_block(rl_ps1 *m, uint32_t ch)
{
    ps1_dma *d = &m->dma[ch];
    const rl_ps1_dma_port *p = &m->dma_port[ch];
    uint32_t sync = (d->chcr >> CHCR_SYNC_SHIFT) & 3u;
    uint32_t n = sync == 0 ? (d->bcr & 0xFFFFu ? d->bcr & 0xFFFFu : 0x10000u)
                           : (d->bcr & 0xFFFFu) * (d->bcr >> 16);
    int32_t step = (d->chcr & CHCR_BACKWARD) ? -4 : 4;
    uint32_t a = d->madr & 0xFFFFFCu;
    for (uint32_t i = 0; i < n; i++, a += (uint32_t)step) {
        if (d->chcr & CHCR_FROM_RAM)
            p->write(p->user, ram_word(m, a));
        else
            put_read(m, p, a);
    }
    if (sync == 1) {
        d->madr = a & 0xFFFFFFu;
        d->bcr &= 0xFFFFu;
        if (ch == 2 && m->k) {
            uint32_t bs = d->bcr & 0xFFFFu ? d->bcr & 0xFFFFu : 0x10000u;
            uint32_t blocks = n / bs;
            uint64_t extra = (uint64_t)blocks * GPU_BLOCK_CYCLES + ((uint64_t)n * (GPU_SLICE_PER256 - 0x110u) + 0xFFu) / 0x100u;
            m->stats.dma_cycles += extra;
            rl_sched_stall(m->k, extra);
        }
    }
    took(m, ch, n, 0);
}

/** @brief A linked-list transfer (sync mode 2, the GPU's): each node's header gives the next node and the word count. */
/* coverage: ps1/modes dma.sync2 */
static void run_list(rl_ps1 *m, uint32_t ch)
{
    ps1_dma *d = &m->dma[ch];
    const rl_ps1_dma_port *p = &m->dma_port[ch];
    uint32_t a = d->madr & 0xFFFFFCu;
    uint64_t words = 0, headers = 0;
    for (uint32_t guard = 0; guard < 0x100000u; guard++) {
        uint32_t head = ram_word(m, a);
        for (uint32_t i = 1; i <= head >> 24; i++)
            p->write(p->user, ram_word(m, a + 4u * i));
        words += 1u + (head >> 24);
        headers += (head >> 24) ? 15u : 10u;
        if (head & 0x800000u)
            break;
        a = head & 0xFFFFFCu;
    }
    d->madr = 0xFFFFFFu;
    took(m, ch, words, headers);
}

/** @brief Starts channel ch when its CHCR asks for it and DPCR enables it. */
static void try_start(rl_ps1 *m, uint32_t ch)
{
    ps1_dma *d = &m->dma[ch];
    if (!(d->chcr & CHCR_START) || !(m->dpcr & (8u << (4 * ch))))
        return;
    uint32_t sync = (d->chcr >> CHCR_SYNC_SHIFT) & 3u;
    if (ch == 6) {
        if (d->chcr & CHCR_TRIGGER)
            run_otc(m);
        return;
    }
    if (sync == 0 && !(d->chcr & CHCR_TRIGGER))
        return;
    const rl_ps1_dma_port *p = &m->dma_port[ch];
    if (!p->read || !p->write) {
        /* coverage: ps1/registers 0x1F8010D8 */
        m->stats.dma_no_device++;
        return;
    }
    if (sync == 2)
        run_list(m, ch);
    else if (sync == 1 && p->ready) {
        /* coverage: ps1/modes dma.sync1 */
        m->dma_slicing[ch] = true;
        slice(m, ch);
    } else if (sync <= 1)
        run_block(m, ch);
}

bool ps1_dma_read(rl_ps1 *m, uint32_t paddr, uint32_t *value)
{
    uint32_t off = paddr - RL_PS1_DMA_BASE;
    if (off == 0x70) {
        *value = m->dpcr;
        return true;
    }
    if (off == 0x74) {
        *value = dicr_read(m);
        return true;
    }
    uint32_t ch = off >> 4;
    if (ch > 6)
        return false;
    if (m->dma_slicing[ch])
        slice(m, ch);
    ps1_dma *d = &m->dma[ch];
    switch (off & 0xCu) {
    case 0x0:
        *value = d->madr;
        break;
    case 0x4:
        *value = d->bcr;
        break;
    case 0x8:
        *value = d->chcr;
        break;
    default:
        *value = 0;
        break;
    }
    return true;
}

bool ps1_dma_write(rl_ps1 *m, uint32_t paddr, uint32_t value)
{
    uint32_t off = paddr - RL_PS1_DMA_BASE;
    if (off == 0x70) {
        m->dpcr = value;
        for (uint32_t ch = 0; ch < 7; ch++)
            try_start(m, ch);
        return true;
    }
    if (off == 0x74) {
        uint32_t before = dicr_read(m);
        uint32_t ack = value & 0x7F000000u;
        m->dicr = (value & 0x00FF803Fu) | ((m->dicr & 0x7F000000u) & ~ack);
        dicr_update(m, before);
        return true;
    }
    uint32_t ch = off >> 4;
    if (ch > 6)
        return false;
    ps1_dma *d = &m->dma[ch];
    switch (off & 0xCu) {
    case 0x0:
        d->madr = value & 0xFFFFFFu;
        break;
    case 0x4:
        d->bcr = value;
        break;
    case 0x8:
        d->chcr = ch == 6 ? (value & CHCR_OTC_MASK) | CHCR_BACKWARD : value & CHCR_MASK;
        try_start(m, ch);
        break;
    default:
        break;
    }
    return true;
}
