/** @file dsp.c
 * @brief GBATEK DSi DSP I/O Ports, APBP, New Shared WRAM. Compiled Teak uploads.
 */
#include "nds_int.h"

#include <stdio.h>
#include <string.h>

typedef struct nds_dsp port;

static void transfer(rl_sched *sched, rl_event *event, uint64_t now);
static uint16_t host_status(void *opaque);
static bool memory(void *, bool, bool, uint32_t, uint16_t *);
static const char *preflight(void *, bool, uint32_t, unsigned, unsigned);
static bool external(void *, bool, uint32_t, unsigned, uint32_t *);

void nds_dsp_reset(rl_nds *m)
{
    port *p = &m->dd.dsp;
    if (p->posted)
        rl_sched_cancel(m->sched, &p->event);
    memset(p, 0, sizeof *p);
    p->event = (rl_event){.fire = transfer, .opaque = m};
    rl_teak_icu_reset_sampled(&p->cpu.icu);
    rl_teak_timers_divided(p->cpu.timers);
    rl_teak_miu_reset(&p->cpu);
    p->cpu.host_status = host_status;
    p->cpu.apbp.to_host.replace_semaphore = true;
    p->cpu.apbp.to_dsp.replace_semaphore = true;
    rl_teak_btdmp_external(p->cpu.btdmp, p->cpu.receive);
    p->cpu.dma.channel_status = true;
    p->cpu.dma.enable = 1;
    p->cpu.dma.opaque = m;
    p->cpu.dma.memory = memory;
    p->cpu.dma.bus = external;
    p->cpu.dma.preflight = preflight;
    p->cfg = 1;
}

static bool clocked(const rl_nds *m) { return m->dsi.rst && (m->dsi.clk9 & 2); }

/**
 * coverage: nds/dsi dsp.audio dsp.mmio.btdmp
 */
void nds_dsp_sample(rl_nds *m, int16_t pair[2])
{
    rl_teak_cpu *cpu = &m->dd.dsp.cpu;
    rl_teak_btdmp *tx = &cpu->btdmp[0];
    if (!m->dd.dsp.image || !clocked(m) || !(m->dd.mic.sndex & 0x8000) || !tx->enable) return;
    if (!tx->clock_config && !tx->count && tx->first_clock) return;
    if (tx->clock_config != 0x1004) {
        nds_stop(m, "DSi DSP: unsupported BTDMP0 clock");
        return;
    }
    if (tx->first_clock) {
        tx->first_clock = false;
        if (!tx->count && (tx->control & 0xf00)) rl_teak_icu_trigger(&cpu->icu, 0x0800);
    }
    rl_teak_audio(cpu, 0, pair);
}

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

void nds_dsp_store(rl_nds *m, unsigned offset, unsigned size)
{
    struct nds_teak_writes *w = &m->dd.teak_writes;
    if (w->bound) memset(w, 0, sizeof *w);
    for (unsigned i = 0; i < size && offset < 0x40000; ++i, ++offset) {
        uint32_t bit = 1u << (offset % 32);
        unsigned word = offset / 2;
        uint32_t mark = 1u << (word % 32);
        if (m->dsi.slot[4 + offset / 0x8000] & 2) w->fifo[word / 32] |= mark;
        else w->fifo[word / 32] &= ~mark;
        w->seen[offset / 32] |= bit;
    }
}

static bool mapped(rl_nds *m, bool program, uint32_t address, uint8_t **bytes)
{
    if (address >= 0x20000) return false;
    *bytes = NULL;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned slot = m->dsi.slot[(program ? 4 : 12) + i];
        if ((slot & 0x82) != 0x82 || ((slot >> 2) & 7) != (address >> 14)) continue;
        if (*bytes) return false;
        *bytes = m->nwram + (program ? 0x40000 : 0x80000) + i * 0x8000 + (address & 0x3fff) * 2;
    }
    return true;
}

static bool memory(void *opaque, bool program, bool write, uint32_t address, uint16_t *value)
{
    rl_nds *m = opaque;
    uint8_t *bytes;
    if (!mapped(m, program, address, &bytes)) return false;
    if (!bytes) {
        if (!write) *value = 0;
        return true;
    }
    if (write) {
        nds_watch_store(m, bytes, 2);
        bytes[0] = (uint8_t)*value;
        bytes[1] = (uint8_t)(*value >> 8);
        if (program && m->dd.dsp.image) m->dd.dsp.cpu.stop = "teak.image.changed";
    } else *value = (uint16_t)(bytes[0] | bytes[1] << 8);
    return true;
}

static bool accessible(rl_nds *m, bool write, uint32_t address, unsigned width)
{
    uint8_t *p;
    if ((width != 1 && width != 2 && width != 4) || (address & (width - 1))) return false;
    switch (address >> 24) {
    case 2: break;
    case 3:
        if (nds_nwram_at(m, RL_NDS_ARM9, address, &p) || m->wramcnt == 3) return false;
        break;
    case 4:
        if ((address & ~3u) != 0x04000210) return false;
        break;
    case 5:
    case 6:
    case 7: {
        if (width == 1) return false;
        nds_where target = nds_decode_bus(m, RL_NDS_ARM9, address, write);
        return target.kind == NDS_K_MEM || target.kind == NDS_K_VRAM;
    }
    case 8:
    case 9:
    case 10:
        return !write;
    default:
        return !write && address >= 0xffff8000u;
    }
    return true;
}

static const char *preflight(void *opaque, bool write, uint32_t address, unsigned width, unsigned burst)
{
    uint32_t first = address & ~(width - 1u);
    uint32_t span = burst * width - 1;
    if (first > UINT32_MAX - span) return "teak.dma.overflow";
    uint32_t last = first + span;
    if ((first >> 24) != (last >> 24) && !((first >> 24) == 8 && (last >> 24) == 9))
        return "teak.dma.region";
    if ((first >> 24) == 6 && nds_vram_cpu_view(RL_NDS_ARM9, first) != nds_vram_cpu_view(RL_NDS_ARM9, last))
        return "teak.dma.region";
    for (unsigned i = 0; i < burst; ++i) {
        uint32_t at = (write ? address : first) + i * width;
        if ((first >> 24) == 6 && (first >> 10) != (last >> 10) &&
            nds_decode_bus(opaque, RL_NDS_ARM9, at, write).kind == NDS_K_VRAM)
            return "teak.dma.vram-boundary";
        unsigned remaining = width - (at & (width - 1));
        while (remaining) {
            unsigned n = remaining & (0u - remaining);
            if (!accessible(opaque, write, at, n)) return "teak.dma.external";
            remaining -= n;
            if (remaining) at += n;
        }
    }
    return NULL;
}

static bool external(void *opaque, bool write, uint32_t address, unsigned width, uint32_t *value)
{
    rl_nds *m = opaque;
    bool main;
    uint64_t now = m->dd.dsp.event.when;
    if (!accessible(m, write, address, width)) return false;
    if (address >= 0x08000000u) {
        *value = address >= 0xffff8000u ? 0 : UINT32_MAX >> (32 - width * 8);
        return true;
    }
    if (address >> 24 == 6 && nds_decode_bus(m, RL_NDS_ARM9, address, write).kind == NDS_K_VRAM) {
        unsigned view = nds_vram_cpu_view(RL_NDS_ARM9, address);
        if (write) {
            nds_disp_catch_up(m, now);
            nds_vram_write_slow(m, view, address, width, *value);
        } else *value = nds_vram_read_slow(m, view, address, width);
        return true;
    }
    if (write) nds_bus_store(m, RL_NDS_ARM9, address, width, *value, now, &main);
    else *value = nds_bus_load(m, RL_NDS_ARM9, address, width, now, &main);
    return true;
}

static bool required_word(const rl_nds *m, unsigned offset)
{
    if (!(m->dd.teak_writes.seen[offset / 32] & (3u << (offset % 32)))) return false;
    unsigned word = offset / 2;
    const uint8_t *bytes = m->nwram + 0x40000 + offset;
    return bytes[0] || bytes[1] || (m->dd.teak_writes.fifo[word / 32] & (1u << (word % 32)));
}

static bool matches(rl_nds *m, const rl_teak_upload *u, unsigned count)
{
    if (!count || count > u->count) return false;
    unsigned explained = 0;
    for (size_t i = 0; i < u->count; ++i) {
        uint8_t *bytes;
        if (!mapped(m, true, u->code[i].address, &bytes)) return false;
        if (!bytes || (bytes[0] | bytes[1] << 8) != u->code[i].word) return false;
        unsigned offset = (unsigned)(bytes - (m->nwram + 0x40000));
        uint32_t mask = 3u << (offset % 32);
        if ((m->dd.teak_writes.seen[offset / 32] & mask) != mask) return false;
        if (required_word(m, offset)) ++explained;
    }
    return explained == count;
}

static unsigned code_slot(unsigned slot, unsigned pages)
{
    unsigned page = (slot >> 2) & 7;
    return (slot & 0x82) == 0x82 && (pages & (1u << page)) ? page + 1 : 0;
}

static bool bind_image(rl_nds *m)
{
    port *p = &m->dd.dsp;
    unsigned count = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if ((m->dsi.slot[4 + i] & 0x82) != 0x82) continue;
        for (unsigned j = 0; j < 0x8000; j += 2)
            if (required_word(m, i * 0x8000 + j)) ++count;
    }
    const rl_teak_upload *best = NULL;
    for (const rl_teak_upload *u = m->teak_images; u && u->code; ++u) {
        if (!matches(m, u, count)) continue;
        if (best) {
            char why[256];
            snprintf(why, sizeof why, "teak.image.ambiguous: %.64s (words=%zu) vs %.64s (words=%zu)",
                     best->origin ? best->origin : "unknown", best->count, u->origin ? u->origin : "unknown", u->count);
            nds_stop(m, why);
            return false;
        }
        best = u;
    }
    if (!best) {
        nds_stop(m, "DSi DSP: no ahead-of-time Teak image for reset release");
        return false;
    }
    if (best->stop) {
        nds_stop(m, best->stop);
        return false;
    }
    m->dd.teak_writes.bound = true;
    p->image = best->image;
    p->pages = 0;
    for (size_t i = 0; i < best->count; ++i) p->pages |= 1u << (best->code[i].address >> 14);
    for (unsigned i = 0; i < 8; ++i) p->mapping[i] = (uint8_t)code_slot(m->dsi.slot[4 + i], p->pages);
    return true;
}

static void execute(rl_nds *m, uint64_t now)
{
    port *p = &m->dd.dsp;
    rl_teak_cpu *c = &p->cpu;
    for (unsigned i = 0; i < 8; ++i) {
        if (p->mapping[i] != code_slot(m->dsi.slot[4 + i], p->pages)) {
            nds_stop(m, "teak.image.remapped");
            return;
        }
    }
    const rl_teak_mailbox *out = &c->apbp.to_host;
    unsigned old = out->full, sem = out->semaphore;
    const char *why = rl_teak_step(c, p->image);
    if (why) {
        nds_stop(m, why);
        return;
    }
    if (((out->full & ~old) & (p->cfg >> 9)) || (out->semaphore & ~sem & ~out->mask)) irq(m, now);
}

static uint16_t host_status(void *opaque)
{
    const rl_nds *m = opaque;
    const port *p = &m->dd.dsp;
    const rl_teak_apbp *bus = &p->cpu.apbp;
    unsigned flags = (bus->to_dsp.full << 13) | (bus->to_host.full << 10);
    return (uint16_t)(flags | (p->left ? 1 : 0) | (p->written ? 2 : 256) | (p->filled == 16 ? 32 : 0) |
                      (p->filled ? 64 : 0) | (p->written == 16 ? 128 : 0) | (bus->to_host.semaphore & ~bus->to_host.mask ? 512 : 0));
}

/**
 * coverage: nds/dsi dsp.mmio.hpi dsp.mmio.timer dsp.mmio.jam dsp.mmio.pmu dsp.mmio.ocem dsp.mmio.sio dsp.mmio.cru dsp.mmio.miu dsp.mmio.ahbm dsp.mmio.dma dsp.mmio.icu dsp.rep dsp.sem
 */
static uint16_t apbp(rl_nds *m, unsigned a, bool write, uint16_t value, uint64_t now)
{
    port *p = &m->dd.dsp;
    if (!rl_teak_mmio(&p->cpu, (uint16_t)a, write, &value)) {
        nds_stop(m, "DSi DSP: unsupported MMIO transfer");
    } else if (p->cpu.stop) {
        nds_stop(m, p->cpu.stop);
    } else if (write && a >= 0xc0 && a < 0xcc && !(a & 3)) {
        if (p->cfg & (0x200u << ((a - 0xc0) / 4))) irq(m, now);
    } else if (write && a == 0xcc && (value & ~p->cpu.apbp.to_host.mask)) {
        irq(m, now);
    }
    return value;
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
    a |= (uint32_t)m->dd.dsp.cpu.dma.regs[0][write ? 3 : 1] << 16;
    if (!memory(m, space == 5, write, a, &value)) nds_stop(m, "DSi DSP: invalid or ambiguous WRAM slot");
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
    if (m->snd.out_next <= now || m->snd.dsp_next <= now) nds_snd_run(m, now);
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
 * coverage: nds/registers arm9:0x04004328 arm9:0x0400432C arm9:0x04004330 arm9:0x04004334 arm9:0x04004340
 */
uint32_t nds_dsp_read(rl_nds *m, uint32_t off, bool peek, uint64_t now)
{
    if (!clocked(m) || !(m->dsi.ext9 & (1u << 18)))
        return 0;
    port *p = &m->dd.dsp;
    rl_teak_mailbox *in = &p->cpu.apbp.to_dsp, *out = &p->cpu.apbp.to_host;
    unsigned r = off & 63;
    if (r >= 32 && r <= 52) {
        unsigned i = (r - 32) / 8;
        if (!(r & 4))
            return in->data[i];
        if (!peek)
            out->full &= (uint8_t)~(1u << i);
        return out->data[i];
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
        return host_status(m);
    case 16:
        return in->semaphore;
    case 20:
        return out->mask;
    case 28:
        return out->semaphore;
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
    rl_teak_mailbox *in = &p->cpu.apbp.to_dsp, *out = &p->cpu.apbp.to_host;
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
            p->cpu = (rl_teak_cpu){.apbp = p->cpu.apbp, .host_status = host_status,
                                   .dma = {.opaque = m, .memory = memory, .bus = external, .preflight = preflight}};
            rl_teak_miu_reset(&p->cpu);
            rl_teak_timers_divided(p->cpu.timers);
            p->cpu.dma.channel_status = true;
            p->cpu.dma.enable = 1;
            rl_teak_icu_reset_sampled(&p->cpu.icu);
            rl_teak_btdmp_external(p->cpu.btdmp, p->cpu.receive);
            if ((in->full & ~in->irq_disable) || in->signaled) rl_teak_icu_trigger(&p->cpu.icu, 0x4000);
        }
        p->cfg = value;
        p->left = value & 16 ? length[(value >> 2) & 3] : 0;
        break;
    }
    case 16:
        rl_teak_signal(&p->cpu, value);
        break;
    case 20:
        if (out->semaphore & out->mask & ~value)
            irq(m, now);
        out->mask = value;
        rl_teak_mailbox_clear(out, 0);
        break;
    case 24:
        rl_teak_mailbox_clear(out, value);
        break;
    case 32:
    case 40:
    case 48: {
        unsigned slot = (r - 32) / 8;
        if (!rl_teak_send(&p->cpu, slot, value)) in->data[slot] = value;
        break;
    }
    default:
        return;
    }
    nds_dsp_clock(m, now);
}
