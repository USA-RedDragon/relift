/** @file dsp.c
 * @brief GBATEK DSi DSP I/O Ports, APBP, New Shared WRAM. Compiled Teak uploads.
 */
#include "nds_int.h"

#include <string.h>

typedef struct nds_dsp port;

static void transfer(rl_sched *sched, rl_event *event, uint64_t now);
static bool memory(void *, bool, bool, uint32_t, uint16_t *);
static bool external(void *, bool, uint32_t, unsigned, uint32_t *);

void nds_dsp_reset(rl_nds *m)
{
    port *p = &m->dd.dsp;
    if (p->posted)
        rl_sched_cancel(m->sched, &p->event);
    memset(p, 0, sizeof *p);
    p->event = (rl_event){.fire = transfer, .opaque = m};
    p->cpu.dma.opaque = m;
    p->cpu.dma.memory = memory;
    p->cpu.dma.bus = external;
    p->cfg = 1;
    p->flags = 0x1C00;
}

static bool clocked(const rl_nds *m) { return m->dsi.rst && (m->dsi.clk9 & 2); }

/**
 * coverage: nds/dsi dsp.reset
 */
void nds_dsp_clock(rl_nds *m, uint64_t now)
{
    port *p = &m->dd.dsp;
    if (!m->dsi.rst) {
        nds_dsp_reset(m);
        return;
    }
    if (!clocked(m) && p->posted) {
        rl_sched_cancel(m->sched, &p->event);
        p->posted = false;
    }
    if (clocked(m) && !p->posted && m->sched && !m->stop_why[0] &&
        (p->image || p->written || (p->left && p->filled < 16))) {
        p->posted = true;
        rl_sched_post(m->sched, &p->event, now + 2);
    }
}

/**
 * coverage: nds/dsi dsp.irq irq.ie.dsp
 */
static void irq(rl_nds *m, uint64_t now) { nds_irq_set(m, RL_NDS_ARM9, 1u << 24, now); }

static bool memory(void *opaque, bool program, bool write, uint32_t address, uint16_t *value)
{
    rl_nds *m = opaque;
    uint8_t *bytes = NULL;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned slot = m->dsi.slot[(program ? 4 : 12) + i];
        if ((slot & 0x82) != 0x82 || ((slot >> 2) & 7) != (address >> 14)) continue;
        if (bytes) return false;
        bytes = m->nwram + (program ? 0x40000 : 0x80000) + i * 0x8000 + (address & 0x3fff) * 2;
    }
    if (!bytes) return false;
    if (write) {
        nds_watch_store(m, bytes, 2);
        bytes[0] = (uint8_t)*value;
        bytes[1] = (uint8_t)(*value >> 8);
        if (program && m->dd.dsp.image) m->dd.dsp.cpu.stop = "teak.image.changed";
    } else *value = (uint16_t)(bytes[0] | bytes[1] << 8);
    return true;
}

static bool external(void *opaque, bool write, uint32_t address, unsigned width, uint32_t *value)
{
    rl_nds *m = opaque;
    uint32_t off = address - 0x02000000u;
    if (off >= sizeof m->main || width > sizeof m->main - off) return false;
    if (write) nds_watch_store(m, m->main + off, width);
    else *value = 0;
    for (unsigned i = 0; i < width; ++i) {
        if (write) m->main[off + i] = (uint8_t)(*value >> (8 * i));
        else *value |= (uint32_t)m->main[off + i] << (8 * i);
    }
    return true;
}

static bool bind_image(rl_nds *m)
{
    port *p = &m->dd.dsp;
    for (const rl_teak_upload *u = m->teak_images; u && u->image; ++u) {
        size_t i = 0;
        for (; i < u->count; ++i) {
            uint16_t word;
            if (!memory(m, true, false, u->code[i].address, &word) || word != u->code[i].word) break;
        }
        if (i != u->count || !i) continue;
        if (p->image) {
            p->image = NULL;
            nds_stop(m, "teak.image.ambiguous");
            return false;
        }
        p->image = u->image;
    }
    if (!p->image) {
        nds_stop(m, "DSi DSP: no ahead-of-time Teak image for reset release");
        return false;
    }
    memcpy(p->mapping, m->dsi.slot + 4, sizeof p->mapping);
    return true;
}

static void execute(rl_nds *m, uint64_t now)
{
    port *p = &m->dd.dsp;
    rl_teak_cpu *c = &p->cpu;
    if (memcmp(p->mapping, m->dsi.slot + 4, sizeof p->mapping)) {
        nds_stop(m, "teak.image.remapped");
        return;
    }
    rl_teak_mailbox *in = &c->apbp.to_dsp, *out = &c->apbp.to_host;
    in->mask = p->dsp_mask;
    in->full &= (uint8_t)(p->flags >> 13);
    out->full = (uint8_t)(~(p->flags >> 10) & 7);
    out->mask = p->mask;
    out->semaphore = p->incoming;
    memcpy(out->data, p->reply, sizeof p->reply);
    for (unsigned i = 0; i < 3; ++i) {
        if (!(p->flags & (0x2000u << i))) continue;
        if (in->full & (1u << i)) in->data[i] = p->cmd[i];
        else rl_teak_send(c, i, p->cmd[i]);
    }
    if (p->outgoing != in->semaphore) {
        in->semaphore = 0;
        rl_teak_signal(c, p->outgoing);
    }
    unsigned old = out->full;
    const char *why = rl_teak_step(c, p->image);
    if (why) {
        nds_stop(m, why);
        return;
    }
    if (((out->full & ~old) & (p->cfg >> 9)) || (out->semaphore & ~p->incoming & ~p->mask)) irq(m, now);
    p->flags = (uint16_t)((in->full << 13) | ((out->full ^ 7) << 10));
    p->dsp_mask = in->mask;
    p->outgoing = in->semaphore;
    p->incoming = out->semaphore;
    memcpy(p->reply, out->data, sizeof p->reply);
}

static uint16_t status(const port *p)
{
    return (uint16_t)(p->flags | (p->left ? 1 : 0) | (p->written ? 2 : 256) | (p->filled == 16 ? 32 : 0) |
                      (p->filled ? 64 : 0) | (p->written == 16 ? 128 : 0) | (p->incoming & ~p->mask ? 512 : 0));
}

/**
 * coverage: nds/dsi dsp.mmio.hpi dsp.rep dsp.sem
 */
static uint16_t apbp(rl_nds *m, unsigned a, bool write, uint16_t value, uint64_t now)
{
    port *p = &m->dd.dsp;
    if (a >= 0xC0 && a < 0xCC && !(a & 1)) {
        unsigned i = (a - 0xC0) / 4;
        if (a & 2) {
            if (!write)
                p->flags &= (uint16_t)~(0x2000u << i);
            return p->cmd[i];
        }
        if (write) {
            p->reply[i] = value;
            p->flags &= (uint16_t)~(0x400u << i);
            if (p->cfg & (0x200u << i))
                irq(m, now);
        }
        return p->reply[i];
    }
    switch (a) {
    case 0xCC:
        if (write) {
            p->incoming = value;
            if (value & ~p->mask)
                irq(m, now);
        }
        return p->incoming;
    case 0xCE:
        if (write)
            p->dsp_mask = value;
        return p->dsp_mask;
    case 0xD0:
        if (write)
            p->outgoing &= (uint16_t)~value;
        return 0;
    case 0xD2:
        return p->outgoing;
    default:
        if (!rl_teak_mmio(&p->cpu, (uint16_t)a, write, &value))
            nds_stop(m, "DSi DSP: unsupported MMIO transfer outside APBP");
        else if (p->cpu.stop)
            nds_stop(m, p->cpu.stop);
        return value;
    }
}

/**
 * coverage: nds/dsi dsp.memory.program dsp.memory.data
 */
static uint16_t word(rl_nds *m, unsigned space, unsigned a, bool write, uint16_t value, uint64_t now)
{
    if (space == 1)
        return apbp(m, a & 0x7FF, write, value, now);
    if (space != 0 && space != 5) {
        nds_stop(m, "DSi DSP: unsupported transfer space");
        return 0;
    }
    if (!memory(m, space == 5, write, a, &value)) nds_stop(m, "DSi DSP: transfer to unmapped WRAM");
    return value;
}

static void transfer(rl_sched *sched, rl_event *event, uint64_t now)
{
    (void)sched;
    rl_nds *m = event->opaque;
    port *p = &m->dd.dsp;
    p->posted = false;
    if (!clocked(m))
        return;
    if (p->written) {
        unsigned i = p->head;
        word(m, p->tx_space[i], p->tx_addr[i], true, p->tx[i], now);
        p->head = (i + 1) & 15;
        if (!--p->written && (p->cfg & 256))
            irq(m, now);
    } else if (p->left && p->filled < 16) {
        p->rx[(p->tail + p->filled) & 15] = word(m, p->cfg >> 12, p->addr, false, 0, now);
        if (p->cfg & 2)
            p->addr++;
        if (p->left != 17 && !--p->left)
            p->cfg &= (uint16_t)~16;
        p->filled++;
        if ((p->filled == 16 && (p->cfg & 32)) || (p->filled == 1 && (p->cfg & 64)))
            irq(m, now);
    }
    if (p->image && !m->stop_why[0]) execute(m, now);
    nds_dsp_clock(m, now);
}

/**
 * coverage: nds/dsi dsp.mirror dsp.psts dsp.psem dsp.pmask dsp.cmd
 * coverage: nds/registers arm9:0x0400430C arm9:0x04004310 arm9:0x04004314 arm9:0x0400431C arm9:0x04004320 arm9:0x04004324
 * coverage: nds/registers arm9:0x04004328 arm9:0x0400432C arm9:0x04004330 arm9:0x04004334
 */
uint32_t nds_dsp_read(rl_nds *m, uint32_t off, bool peek, uint64_t now)
{
    if (!clocked(m) || !(m->dsi.ext9 & (1u << 18)))
        return 0;
    port *p = &m->dd.dsp;
    unsigned r = off & 63;
    if (r >= 32 && r <= 52) {
        unsigned i = (r - 32) / 8;
        if (!(r & 4))
            return p->cmd[i];
        if (!peek)
            p->flags |= (uint16_t)(0x400u << i);
        return p->reply[i];
    }
    switch (r) {
    case 0: {
        if (!p->filled)
            return 0;
        uint16_t result = p->rx[p->tail];
        if (!peek) {
            p->tail = (p->tail + 1) & 15;
            p->filled--;
            nds_dsp_clock(m, now);
        }
        return result;
    }
    case 8:
        return p->cfg;
    case 12:
        return status(p);
    case 16:
        return p->outgoing;
    case 20:
        return p->mask;
    case 28:
        return p->incoming;
    default:
        return 0;
    }
}

/**
 * coverage: nds/dsi dsp.pdata dsp.padr dsp.pcfg dsp.pclear
 * coverage: nds/registers arm9:0x04004300 arm9:0x04004304 arm9:0x04004308 arm9:0x04004318
 */
void nds_dsp_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    if (!clocked(m) || !(m->dsi.ext9 & (1u << 18)) || !(mask & 0xFFFF))
        return;
    port *p = &m->dd.dsp;
    unsigned r = off & 63;
    uint16_t value = (uint16_t)((v & mask) | (nds_dsp_read(m, off, true, now) & ~mask));
    switch (r) {
    case 0: {
        if (p->written == 16)
            return;
        unsigned i = (p->head + p->written) & 15;
        p->tx[i] = (uint16_t)(v & mask);
        p->tx_addr[i] = p->addr;
        p->tx_space[i] = p->cfg >> 12;
        if (p->cfg & 2)
            p->addr++;
        if (++p->written == 16 && (p->cfg & 128))
            irq(m, now);
        break;
    }
    case 4:
        p->addr = (uint16_t)((p->addr & ~mask) | (v & mask));
        break;
    case 8: {
        static const unsigned length[] = {1, 8, 16, 17};
        if ((p->cfg & 1) && !(value & 1) && !bind_image(m)) return;
        if (!(p->cfg & 1) && (value & 1)) {
            p->image = NULL;
            p->cpu = (rl_teak_cpu){.dma = {.opaque = m, .memory = memory, .bus = external}};
        }
        p->cfg = value;
        p->left = value & 16 ? length[(value >> 2) & 3] : 0;
        break;
    }
    case 16:
        p->outgoing = value;
        break;
    case 20:
        if (p->incoming & p->mask & ~value)
            irq(m, now);
        p->mask = value;
        break;
    case 24:
        p->incoming &= (uint16_t)~value;
        break;
    case 32:
    case 40:
    case 48:
        p->cmd[(r - 32) / 8] = value;
        p->flags |= (uint16_t)(0x2000u << ((r - 32) / 8));
        break;
    default:
        return;
    }
    nds_dsp_clock(m, now);
}
