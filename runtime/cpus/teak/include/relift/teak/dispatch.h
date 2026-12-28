#ifndef RELIFT_TEAK_DISPATCH_H
#define RELIFT_TEAK_DISPATCH_H

#include <stddef.h>
#include <relift/teak/apbp.h>
#include <relift/teak/btdmp.h>
#include <relift/teak/icu.h>
#include <relift/teak/dma.h>
#include <relift/teak/timer.h>

typedef struct rl_teak_cpu rl_teak_cpu;
typedef uint64_t (*rl_teak_fn)(rl_teak_cpu *, uint8_t *);

typedef struct {
    uint32_t address;
    uint16_t words[2];
    uint8_t length;
    rl_teak_fn run;
} rl_teak_entry;

typedef struct {
    uint32_t address;
    uint16_t words[2];
    uint8_t length;
    const char *reason;
} rl_teak_rejection;

typedef struct {
    const rl_teak_entry *entries;
    size_t count;
    rl_teak_fn interrupt;
    const rl_teak_rejection *rejections;
    size_t rejection_count;
} rl_teak_image;

typedef struct {
    uint32_t address;
    uint16_t word;
} rl_teak_word;

typedef struct rl_teak_upload {
    const rl_teak_image *image;
    const rl_teak_word *code;
    size_t count;
    const char *stop;
    const char *origin;
} rl_teak_upload;

struct rl_teak_cpu {
    uint64_t regs[RL_TEAK_SLOTS];
    uint32_t pc, irq_return, irq_vector;
    uint16_t *program, *data;
    size_t program_words, data_words;
    uint16_t (*host_status)(void *);
    rl_teak_icu icu;
    rl_teak_dma dma;
    rl_teak_timer timers[2];
    rl_teak_apbp apbp;
    rl_teak_btdmp btdmp[2], receive[2];
    uint16_t page[3], config[3], mode, mmio;
    uint16_t waits[6], download, observe, pins;
    bool extended_miu;
    uint16_t cru[32], cru_match;
    uint16_t ocem[12], pmu[24];
    uint16_t jam, glue[2], parity;
    bool ocem_pending;
    uint16_t sio_control, sio_divider, sio_enable, sio_status;
    unsigned sio_ticks, sio_guard;
    bool sio_unread;
    bool configured, relocated, immutable_program;
    const char *stop;
};

static inline void rl_teak_miu_reset(rl_teak_cpu *c)
{
    c->configured = c->extended_miu = true;
    c->config[0] = c->config[1] = c->config[2] = 0x1e20;
    c->waits[0] = 0xffff;
    c->waits[1] = 0xfff;
    c->mode = 0x14;
    c->download = 4;
    c->sio_control = 0x7000;
    c->jam = c->glue[0] = c->glue[1] = c->parity = 0;
    c->pmu[0] = 0xc00e;
    c->pmu[1] = 1;
    c->pmu[2] = 0x8000;
    for (unsigned i = 3; i < 24; ++i) c->pmu[i] = 0;
    for (unsigned i = 0; i < 3; ++i) {
        c->ocem[2 * i] = 0xffff;
        c->ocem[2 * i + 1] = 0xf03;
        c->ocem[6 + i] = 255;
    }
    c->ocem[9] = c->ocem[10] = 0xffff;
    c->ocem[11] = 0;
    c->ocem_pending = false;
}

static inline void rl_teak_sio_tick(rl_teak_cpu *c)
{
    if (c->sio_ticks) {
        if (--c->sio_ticks) return;
        c->sio_status = c->sio_unread ? 3 : 1;
        c->sio_unread = true;
        rl_teak_icu_trigger(&c->icu, 0x2000);
    } else if (c->sio_guard) --c->sio_guard;
}

static inline bool rl_teak_sio_mmio(rl_teak_cpu *c, uint16_t offset, bool write, uint16_t *word)
{
    if (offset == 0x58) {
        if (write) return false;
        *word = c->sio_status;
        c->sio_status = 0;
        return true;
    }
    if (write && c->sio_ticks) return false;
    if (offset == 0x54) {
        unsigned bits = c->sio_control >> 12;
        if (!write || c->sio_guard || !bits || !c->sio_enable || (c->sio_control & 0x26) != 2) return false;
        unsigned a = c->sio_divider & 127, b = c->sio_divider >> 8;
        unsigned divisor = (a ? a : 1) * (b ? b : 1);
        c->sio_ticks = (bits + 3) * divisor;
        c->sio_guard = (divisor + 1) / 2;
        return true;
    }
    uint16_t *reg = offset == 0x50 ? &c->sio_control : offset == 0x52 ? &c->sio_divider : &c->sio_enable;
    if (write) *reg = *word & (offset == 0x50 ? 0xf03f : offset == 0x52 ? 0x7f7f : 1);
    else *word = *reg;
    return true;
}

static inline bool rl_teak_glue_mmio(rl_teak_cpu *c, unsigned offset, bool write, uint16_t *word)
{
    if (offset == 6) return false;
    if (offset < 0x10 && offset != 4) return !write && rl_teak_apbp_mmio(&c->apbp, 0x16, false, word);
    if (offset == 4) {
        if (write) c->jam = *word & 0x87ff;
        else *word = c->jam;
    } else if (offset == 0x12 || offset == 0x14) {
        uint16_t *reg = &c->glue[(offset - 0x12) / 2];
        if (write) *reg = offset == 0x12 ? *word & 3 : *word;
        else *word = *reg;
    } else if (offset == 0x18) {
        if (write) {
            unsigned v = *word & 0xbdef;
            unsigned parity = v ^ (v << 1);
            parity ^= parity << 2;
            c->parity = (uint16_t)(v | ((parity << 1) & 0x4210));
        } else *word = c->parity;
    } else if (write) return offset == 0x10 && !(*word & 3);
    else *word = offset == 0x1a ? 0xc902 : 0;
    return true;
}

static inline bool rl_teak_pmu_recoverable(const rl_teak_cpu *c)
{
    unsigned asleep = c->pmu[3];
    unsigned busy = c->sio_ticks || c->sio_guard ? 4 : 0;
    unsigned wake = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const rl_teak_timer *t = &c->timers[i];
        unsigned bit = 0x100u << i;
        unsigned mode = rl_teak_timer_mode(t);
        bool scheduled = t->count || mode == 2 || (mode == 1 && (t->start[0] || t->start[1]));
        if (scheduled) busy |= bit;
        if (!(asleep & bit) && scheduled && !((t->config | t->forced) & 0x1100) && mode != 3) wake |= c->pmu[8 + i];
    }
    return !(asleep & busy & ~wake);
}

static inline bool rl_teak_pmu_mmio(rl_teak_cpu *c, unsigned offset, bool write, uint16_t *word)
{
    static const uint16_t masks[] = {
        0xffff, 1, 0x807f, 0x7bf, 0x7bf, 0x7bf, 0x7bf, 0x7bf,
        0x6bf, 0x5bf, 0x7bf, 2, 0x302, 3, 3, 3,
        3, 3, 3, 3, 3, 0xffff, 0xffff, 0xffff,
    };
    unsigned i = (offset - 0x80) / 2;
    if (!write) {
        *word = c->pmu[i < 24 ? i : 0];
        return true;
    }
    if (i >= 24) return false;
    uint16_t bits = *word & masks[i];
    if ((i == 2 && bits != 0x8000 && bits != 0x8001) || (i == 3 && (bits & ~0x304u)) || (i == 13 && bits)) return false;
    uint16_t old = c->pmu[i];
    c->pmu[i] = bits;
    if (c->pmu[3] && !rl_teak_pmu_recoverable(c)) {
        c->pmu[i] = old;
        return false;
    }
    return true;
}

static inline bool rl_teak_ocem_break(rl_teak_cpu *c, uint32_t address)
{
    unsigned high = (address >> 18) << 8 | ((address >> 16) & 3);
    bool stop = false;
    for (unsigned i = 0; i < 3; ++i) {
        if (!(c->ocem[11] & (0x80u << i))) continue;
        uint16_t *count = &c->ocem[6 + i];
        if (*count && c->ocem[i * 2] == (uint16_t)address && c->ocem[i * 2 + 1] == high) --*count;
        if (!*count) stop = true;
    }
    return stop;
}

static inline bool rl_teak_cru_fetch(rl_teak_cpu *c, uint32_t address)
{
    if (!(c->cru[31] & 0x4000)) return true;
    unsigned found = 16;
    for (unsigned i = 0; i < 16; ++i) {
        uint16_t high = c->cru[2 * i + 1];
        if (!(high & 0x8000) || c->cru[2 * i] != (uint16_t)address || (high & 63u) != address >> 16) continue;
        if (found != 16) return false;
        found = i;
    }
    if (found != 16) c->cru_match = (uint16_t)(0x2000 | found << 9);
    return true;
}

static inline bool rl_teak_send(rl_teak_cpu *c, unsigned slot, uint16_t value)
{
    if (!rl_teak_mailbox_send(&c->apbp.to_dsp, slot, value)) return false;
    if (!(c->apbp.to_dsp.irq_disable & (1u << slot))) rl_teak_icu_trigger(&c->icu, 0x4000);
    return true;
}

static inline void rl_teak_signal(rl_teak_cpu *c, uint16_t bits)
{
    if (rl_teak_mailbox_signal(&c->apbp.to_dsp, bits)) rl_teak_icu_trigger(&c->icu, 0x4000);
}

static inline bool rl_teak_audio(rl_teak_cpu *c, unsigned channel, int16_t stereo[2])
{
    if (channel >= 2 || !rl_teak_btdmp_pop(&c->btdmp[channel], stereo)) return false;
    const rl_teak_btdmp *tx = &c->btdmp[channel];
    if (!tx->count && (!tx->external || (tx->control & 0xf00))) rl_teak_icu_trigger(&c->icu, 0x0800);
    return true;
}

static inline bool rl_teak_mmio(rl_teak_cpu *c, uint16_t offset, bool write, uint16_t *value)
{
    if (c->extended_miu && offset >= 0x62 && offset <= 0x6d) {
        unsigned index = offset - 0x62;
        if (write && index == 11 && (*value & ~0x380u)) return false;
        unsigned mask = index < 6 && (index & 1) ? 0xf03 : index >= 6 && index < 9 ? 255 : 0xffff;
        if (write) {
            c->ocem[index] = *value & mask;
            for (unsigned i = 0; i < 3; ++i) {
                if ((c->ocem[11] & (0x80u << i)) && !c->ocem[6 + i]) c->ocem_pending = true;
            }
        } else *value = c->ocem[index];
        return true;
    }
    if (offset & 1) return false;
    if (c->extended_miu && offset < 0x20) return rl_teak_glue_mmio(c, offset, write, value);
    if (c->extended_miu && offset >= 0x80 && offset < 0xc0) return rl_teak_pmu_mmio(c, offset, write, value);
    if (c->extended_miu && write && c->pmu[3]) {
        if (offset == 0x54 && (c->pmu[3] & 4)) return false;
        if (offset >= 0x20 && offset < 0x40) {
            unsigned i = (offset >> 4) & 1;
            if (c->pmu[3] & (0x100u << i)) return false;
            rl_teak_timer timer = c->timers[i], peer = c->timers[i ^ 1];
            rl_teak_icu icu = c->icu;
            if (rl_teak_timer_mmio(c->timers, &c->icu, offset, true, value) && rl_teak_pmu_recoverable(c)) return true;
            c->timers[i] = timer;
            c->timers[i ^ 1] = peer;
            c->icu = icu;
            return false;
        }
    }
    if (offset >= 0x20 && offset < 0x40) return rl_teak_timer_mmio(c->timers, &c->icu, offset, write, value);
    if (c->extended_miu && offset >= 0x50 && offset <= 0x5e) {
        if (offset <= 0x58) return rl_teak_sio_mmio(c, offset, write, value);
        if (write) return false;
        *value = c->sio_control;
        return true;
    }
    if (offset == 0xd8 && !write && c->host_status) {
        *value = c->host_status(c->dma.opaque);
        return true;
    }
    if (offset >= 0xc0 && offset < 0xe0) return rl_teak_apbp_mmio(&c->apbp, offset - 0xc0, write, value);
    if (offset >= 0xe0 && offset <= 0xfe) return rl_teak_ahbm_mmio(&c->dma, offset, write, value);
    if (c->dma.channel_status && !write && rl_teak_dma_status(&c->dma, offset, value)) return true;
    if (c->dma.channel_status && offset == 0x186) {
        if (!write) *value = c->dma.pause;
        else {
            unsigned ready = c->dma.queued & ~*value;
            if (ready & (ready - 1)) {
                c->stop = "teak.dma.arbitration";
                return true;
            }
            c->dma.pause = *value & 255;
            if (ready) {
                uint16_t selected = c->dma.active;
                c->dma.active = 0;
                while (!(ready & (1u << c->dma.active))) ++c->dma.active;
                c->stop = rl_teak_dma_start(&c->dma, c->data, c->data_words, &c->icu);
                c->dma.active = selected;
            }
        }
        return true;
    }
    if (offset == 0x184 || offset == 0x1be) {
        uint16_t *reg = offset == 0x184 ? &c->dma.enable : &c->dma.active;
        if (write && offset == 0x1be && *value >= 8) return false;
        if (c->dma.channel_status && write && offset == 0x184) {
            *reg = *value & 255;
            c->dma.queued &= *reg;
        } else if (write) *reg = *value;
        else *value = *reg;
        return true;
    }
    if (offset >= 0x1c0 && offset <= 0x1de) {
        uint16_t *reg = &c->dma.regs[c->dma.active][(offset - 0x1c0) / 2];
        if (!c->dma.channel_status) {
            if (write && offset == 0x1da && (*value & ~0x4ffu)) return false;
            if (write) *reg = *value;
            else *value = *reg;
            if (write && offset == 0x1de && *value == 0x40c0)
                c->stop = rl_teak_dma_run(&c->dma, c->data, c->data_words, &c->icu);
            return true;
        }
        if (write && offset == 0x1da && (*value & ~0x6ffu)) return false;
        if (write && offset == 0x1de) {
            uint16_t bit = (uint16_t)(1u << c->dma.active);
            if (*value & 0x4000) {
                if ((*value & 0x38) || (c->dma.regs[c->dma.active][13] & 0x100)) {
                    c->stop = "teak.dma.repeat";
                    return true;
                }
                if ((*value & 0xc0) && (*value & 0xc0) != 0xc0) {
                    c->stop = "teak.dma.control";
                    return true;
                }
                *reg = *value & 255;
                c->stop = rl_teak_dma_start(&c->dma, c->data, c->data_words, &c->icu);
                return true;
            } else if (*value & 0x8000) {
                c->dma.queued &= (uint16_t)~bit;
                c->dma.enable &= (uint16_t)~bit;
            }
            *reg = *value & 255;
        } else if (write) *reg = !*value && offset >= 0x1c8 && offset <= 0x1cc ? 1 : *value;
        else *value = *reg;
        return true;
    }
    if (offset >= 0x200 && offset < 0x280) return rl_teak_icu_mmio(&c->icu, offset, write, value);
    if (offset >= 0x280 && offset < 0x380) {
        unsigned i = (offset - 0x280) >> 7;
        return rl_teak_btdmp_port(&c->btdmp[i], &c->receive[i], offset & 127, write, value);
    }
    if (c->extended_miu && offset >= 0x140 && offset <= 0x17e) {
        unsigned index = (offset - 0x140) / 2;
        if (write) c->cru[index] = *value & (index == 31 ? 0xc03f : index & 1 ? 0x803f : 0xffff);
        else {
            *value = c->cru[index];
            if (index == 31) {
                *value |= c->cru_match;
                c->cru_match &= 0x1e00;
            }
        }
        return true;
    }
    if (c->extended_miu && offset >= 0x100 && offset <= 0x10a) {
        uint16_t *reg = &c->waits[(offset - 0x100) / 2];
        if (write) *reg = offset == 0x102 ? *value & 0xfff : *value;
        else *value = *reg;
        return true;
    }
    if (c->extended_miu && (offset == 0x10c || (offset >= 0x124 && offset <= 0x13e))) {
        if (write) return false;
        *value = c->mode;
        return true;
    }
    if (c->extended_miu && (offset == 0x120 || offset == 0x122 || offset == 0x11c)) {
        uint16_t *reg = offset == 0x120 ? &c->observe : offset == 0x122 ? &c->pins : &c->download;
        if (write && offset == 0x11c && (*value & 0x41)) return false;
        if (write) *reg = *value & (offset == 0x120 ? 15 : offset == 0x122 ? 127 : 0x3c);
        else *value = *reg;
        return true;
    }
    if (offset >= 0x10e && offset <= 0x112) {
        uint16_t *p = &c->page[(offset - 0x10e) >> 1];
        if (write) *p = c->extended_miu && offset == 0x110 ? *value & 255 : *value;
        else *value = *p;
        return true;
    }
    if (offset == 0x114 || offset == 0x116 || (c->extended_miu && offset == 0x118)) {
        if (!c->configured) {
            c->config[0] = c->config[1] = 0x1e20;
            c->configured = true;
        }
        uint16_t *p = &c->config[(offset - 0x114) >> 1];
        if (write && c->extended_miu) {
            unsigned y = (*value >> 8) & 127;
            *p = (uint16_t)((*value & 63) | ((y == 0 ? 1 : y > 64 ? 64 : y) << 8));
        } else if (write) *p = *value & 0x3f3f;
        else *value = *p;
        return true;
    }
    if (offset == 0x11a) {
        if (write && c->extended_miu) {
            if (*value & 1) return false;
            c->mode = (*value & 0x78) | 4;
        } else if (write && (*value & ~0x40u)) return false;
        else if (write) c->mode = *value;
        else *value = c->mode;
        return true;
    }
    if (offset == 0x11e) {
        if (write) {
            c->mmio = c->extended_miu ? *value & 0xfc00 : *value;
            c->relocated = true;
        } else *value = c->relocated ? c->mmio : 0x8000;
        return true;
    }
    return false;
}

static inline uint16_t rl_teak_data_access(rl_teak_cpu *c, uint16_t address, bool write, uint16_t value)
{
    if (c->stop) return 0;
    unsigned offset = (unsigned)address - (c->relocated ? c->mmio : 0x8000u);
    if (offset < 0x800) {
        if (!rl_teak_mmio(c, (uint16_t)offset, write, &value)) c->stop = "teak.mmio.unsupported";
        return value;
    }
    unsigned split = (c->configured ? c->config[0] & 63u : 32u) * 0x400;
    unsigned page = c->page[(c->mode & 0x40) ? address > split : 2];
    size_t index = (size_t)page * 0x10000 + address;
    if (page < 2 && c->dma.memory) {
        if (!c->dma.memory(c->dma.opaque, false, write, (uint32_t)index, &value)) c->stop = "teak.data.range";
        return value;
    }
    if (page >= 2 || !c->data || index >= c->data_words) {
        c->stop = "teak.data.range";
        return 0;
    }
    if (write) c->data[index] = value;
    return c->data[index];
}

static inline uint16_t rl_teak_data_read(rl_teak_cpu *c, uint16_t address)
{
    return rl_teak_data_access(c, address, false, 0);
}

static inline void rl_teak_data_write(rl_teak_cpu *c, uint16_t address, uint16_t value)
{
    rl_teak_data_access(c, address, true, value);
}

static inline uint16_t rl_teak_program_read(rl_teak_cpu *c, uint32_t address)
{
    if (c->stop) return 0;
    if (c->dma.memory) {
        uint16_t value = 0;
        if (!c->dma.memory(c->dma.opaque, true, false, address, &value)) c->stop = "teak.program.range";
        return value;
    }
    if (!c->program || address >= c->program_words) {
        c->stop = "teak.program.range";
        return 0;
    }
    return c->program[address];
}

static inline void rl_teak_program_write(rl_teak_cpu *c, uint32_t address, uint16_t value)
{
    if (c->stop) return;
    if (c->immutable_program) {
        c->stop = "teak.program.immutable";
        return;
    }
    if (c->dma.memory) {
        if (!c->dma.memory(c->dma.opaque, true, true, address, &value)) c->stop = "teak.program.range";
        return;
    }
    if (!c->program || address >= c->program_words) c->stop = "teak.program.range";
    else c->program[address] = value;
}

static inline const char *rl_teak_rejected(rl_teak_cpu *c, const rl_teak_image *image, uint32_t address)
{
    size_t lo = 0, hi = image->rejection_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (image->rejections[mid].address < address) lo = mid + 1;
        else hi = mid;
    }
    if (lo == image->rejection_count || image->rejections[lo].address != address)
        return "teak.image.missing";
    const rl_teak_rejection *entry = &image->rejections[lo];
    for (unsigned i = 0; i < entry->length; ++i) {
        uint16_t actual = rl_teak_program_read(c, address + i);
        if (c->stop) return c->stop;
        if (entry->words[i] != actual) return "teak.image.changed";
    }
    return entry->reason;
}

static inline const char *rl_teak_step(rl_teak_cpu *c, const rl_teak_image *image)
{
    if (c->stop) return c->stop;
    if (c->extended_miu && c->ocem_pending) return c->stop = "teak.ocem.program-break";
    uint32_t address = 0;
    c->stop = rl_teak_fetch(c->regs, c->pc, 0, &address);
    if (c->stop) return c->stop;
    if (!image || !image->entries) return c->stop = "teak.image.missing";
    size_t lo = 0, hi = image->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (image->entries[mid].address < address) lo = mid + 1;
        else hi = mid;
    }
    if (lo == image->count || image->entries[lo].address != address)
        return c->stop = rl_teak_rejected(c, image, address);
    const rl_teak_entry *entry = &image->entries[lo];
    if (!entry->run || entry->length < 1 || entry->length > 2) return c->stop = "teak.image.unsupported";
    if (c->pc + entry->length > 0x40000) return c->stop = "teak.fetch.pc-range";
    for (unsigned i = 0; i < entry->length; ++i) {
        uint16_t actual = rl_teak_program_read(c, address + i);
        if (c->stop) return c->stop;
        if (entry->words[i] != actual) return c->stop = "teak.image.changed";
    }
    if (c->extended_miu && !rl_teak_cru_fetch(c, address)) return c->stop = "teak.cru.multiple-matches";
    if (c->extended_miu && c->ocem[11] && rl_teak_ocem_break(c, address)) return c->stop = "teak.ocem.program-break";
    rl_teak_icu_latch(&c->icu, c->regs);
    if (entry->run(c, (uint8_t *)c->data) && !c->stop) c->stop = "teak.step.failed";
    if (c->stop) return c->stop;
    if (c->regs[RL_TEAK_STT2] & 15) {
        if (!image->interrupt) return c->stop = "teak.interrupt.pending";
        c->irq_return = c->pc;
        c->irq_vector = c->icu.vector;
        if (image->interrupt(c, (uint8_t *)c->data) && !c->stop) c->stop = "teak.interrupt.failed";
    }
    if (!c->stop) {
        rl_teak_icu_tick(&c->icu);
        unsigned asleep = c->extended_miu ? c->pmu[3] : 0;
        if (!(asleep & 4) && (c->sio_ticks || c->sio_guard)) rl_teak_sio_tick(c);
        for (unsigned i = 0; i < 2; ++i) {
            if (asleep & (0x100u << i)) continue;
            uint32_t before = c->timers[i].count;
            rl_teak_timer_tick(&c->timers[i], &c->icu, i, false);
            if (asleep && before && !c->timers[i].count) c->pmu[3] &= (uint16_t)~c->pmu[8 + i];
        }
    }
    return c->stop;
}

#endif
