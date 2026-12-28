/**
 * @file gate.c
 * @brief The Sega CD gate array: both bus maps, the Word RAM handshake, the
 * sub interrupt controller, the timer, the stopwatch and the font expander.
 *
 * Ported from ares (md/mcd/io-external.cpp, io-internal.cpp, bus-external.cpp,
 * bus-internal.cpp, irq.cpp, timer.cpp). It carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "gate.h"

#include <string.h>

static uint16_t put(uint16_t d, unsigned lo, unsigned hi, unsigned v)
{
    unsigned mask = ((1u << (hi - lo + 1u)) - 1u) << lo;
    return (uint16_t)((d & ~mask) | ((v << lo) & mask));
}

static unsigned bits(unsigned d, unsigned lo, unsigned hi)
{
    return (d >> lo) & ((1u << (hi - lo + 1u)) - 1u);
}

static uint16_t merge(uint16_t old, bool upper, bool lower, uint16_t data)
{
    if (upper)
        old = (uint16_t)((old & 0x00FFu) | (data & 0xFF00u));
    if (lower)
        old = (uint16_t)((old & 0xFF00u) | (data & 0x00FFu));
    return old;
}

static void sync_ipl(segacd_gate *g)
{
    unsigned level = 0;
    for (unsigned i = 1; i <= 6; i++)
        if (g->irq_pending[i])
            level = i;
    if (level == g->ipl)
        return;
    g->ipl = level;
    if (g->ops.set_sub_ipl)
        g->ops.set_sub_ipl(g->ops.user, level);
}

/// coverage: segacd/modes irq.1 irq.2 irq.3 irq.4 irq.5 irq.6
bool segacd_gate_raise_sub_irq(segacd_gate *g, unsigned level)
{
    if (level < 1 || level > 6 || g->irq_pending[level])
        return false;
    g->irq_pending[level] = g->irq_enable[level];
    sync_ipl(g);
    return true;
}

bool segacd_gate_lower_sub_irq(segacd_gate *g, unsigned level)
{
    if (level < 1 || level > 6 || !g->irq_pending[level])
        return false;
    g->irq_pending[level] = false;
    sync_ipl(g);
    return true;
}

void segacd_gate_raise_main_irq2(segacd_gate *g)
{
    if (g->ops.main_irq2)
        g->ops.main_irq2(g->ops.user);
}

/// coverage: segacd/modes timer.int3 stopwatch
void segacd_gate_clock(segacd_gate *g)
{
    if (g->timer_frequency && g->timer_counter-- == 0) {
        g->timer_counter = g->timer_frequency;
        segacd_gate_raise_sub_irq(g, SEGACD_IRQ_TIMER);
    }
    g->stopwatch = (uint16_t)((g->stopwatch + 1u) & 0xFFFu);
}

void segacd_gate_clear_stopwatch(segacd_gate *g)
{
    g->stopwatch = 0;
}

bool segacd_gate_sub_halted(const segacd_gate *g)
{
    return g->halt;
}

void segacd_gate_init(segacd_gate *g, const segacd_gate_ops *ops)
{
    memset(g, 0, sizeof *g);
    if (ops)
        g->ops = *ops;
    g->vector_level4 = 0xFFFFFFFFu;
    g->halt = true;
}

void segacd_gate_set_bios(segacd_gate *g, const uint8_t *bios, size_t size)
{
    g->bios = bios;
    g->bios_size = size;
}

void segacd_gate_power(segacd_gate *g, bool reset)
{
    uint32_t vec4 = g->vector_level4;
    g->run = false;
    g->request = false;
    g->halt = true;
    g->word_latch = 0;
    g->word_mode = false;
    g->word_switch_request = false;
    g->word_switch = false;
    g->word_select = false;
    g->word_priority = 0;
    g->prg_bank = 0;
    g->prg_protect = 0;
    g->vector_level4 = reset ? vec4 : 0xFFFFFFFFu;
    g->led_red = false;
    g->led_green = false;
    g->cfm = 0;
    g->cfs = 0;
    memset(g->command, 0, sizeof g->command);
    memset(g->status, 0, sizeof g->status);
    memset(g->irq_enable, 0, sizeof g->irq_enable);
    memset(g->irq_pending, 0, sizeof g->irq_pending);
    g->timer_frequency = 0;
    g->timer_counter = 0;
    g->stopwatch = 0;
    g->font_background = 0;
    g->font_foreground = 0;
    g->font_data = 0;
    sync_ipl(g);
    if (g->ops.sub_reset)
        g->ops.sub_reset(g->ops.user);
}

static uint16_t bios_word(const segacd_gate *g, uint32_t address, uint16_t data)
{
    if (!g->bios || (size_t)address + 1u >= g->bios_size)
        return data;
    return (uint16_t)((g->bios[address] << 8) | g->bios[address + 1u]);
}

/// coverage: segacd/modes wram.2m.main wram.1m.main wram.1m.cellimage wram.dma-latch
static uint32_t main_word_index(const segacd_gate *g, uint32_t address)
{
    if (!g->word_mode) {
        if (g->word_switch)
            return UINT32_MAX;
        return (address & 0x3FFFFu) >> 1;
    }
    if (address >= 0x220000u) {
        if (address < 0x230000u)
            address = ((address & 0x0FC00u) >> 8) | ((address & 0x003FCu) << 6) | (address & 0x10002u);
        else if (address < 0x238000u)
            address = ((address & 0x07E00u) >> 7) | ((address & 0x001FCu) << 6) | (address & 0x18002u);
        else if (address < 0x23C000u)
            address = ((address & 0x03F00u) >> 6) | ((address & 0x000FCu) << 6) | (address & 0x1C002u);
        else
            address = ((address & 0x01F80u) >> 5) | ((address & 0x0007Cu) << 6) | (address & 0x1E002u);
    }
    return ((address & 0x1FFFFu) & ~1u) | (g->word_select ? 1u : 0u);
}

uint16_t segacd_gate_main_read(segacd_gate *g, uint32_t address, uint16_t data)
{
    address &= 0x3FFFFFu;
    address &= ~(7u << 18);
    address &= ~1u;

    /// coverage: segacd/modes boot.rom main.hint
    if (address <= 0x01FFFFu) {
        if (address == 0x70)
            return (uint16_t)(g->vector_level4 >> 16);
        if (address == 0x72)
            return (uint16_t)g->vector_level4;
        return bios_word(g, address, data);
    }
    /// coverage: segacd/modes prg.window
    if (address >= 0x020000u && address <= 0x03FFFFu) {
        if (!g->request)
            return data;
        return g->prg[(((uint32_t)g->prg_bank << 17) | (address & 0x1FFFFu)) >> 1];
    }
    if (address >= 0x200000u && address <= 0x23FFFFu) {
        uint32_t i = main_word_index(g, address);
        if (i == UINT32_MAX)
            return data;
        if (!g->vdp_dma_active)
            return g->word[i];
        data = g->word_latch;
        g->word_latch = g->word[i];
        return data;
    }
    return data;
}

void segacd_gate_main_write(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data)
{
    address &= 0x3FFFFFu;
    address &= ~(7u << 18);
    address &= ~1u;

    if (address >= 0x020000u && address <= 0x03FFFFu) {
        if (!g->request)
            return;
        uint32_t i = (((uint32_t)g->prg_bank << 17) | (address & 0x1FFFFu)) >> 1;
        g->prg[i] = merge(g->prg[i], upper, lower, data);
        if (g->ops.prg_written)
            g->ops.prg_written(g->ops.user, i * 2u, upper, lower, false);
        return;
    }
    if (address >= 0x200000u && address <= 0x23FFFFu) {
        uint32_t i = main_word_index(g, address);
        if (i == UINT32_MAX)
            return;
        g->word[i] = merge(g->word[i], upper, lower, data);
    }
}

static uint16_t forward_read(segacd_gate *g,
                             uint16_t (*fn)(void *, uint32_t, bool, bool, uint16_t),
                             uint32_t address, bool upper, bool lower, uint16_t data)
{
    return fn ? fn(g->ops.user, address, upper, lower, data) : data;
}

static void forward_write(segacd_gate *g,
                          void (*fn)(void *, uint32_t, bool, bool, uint16_t),
                          uint32_t address, bool upper, bool lower, uint16_t data)
{
    if (fn)
        fn(g->ops.user, address, upper, lower, data);
}

uint16_t segacd_gate_main_io_read(segacd_gate *g, uint32_t address, uint16_t data)
{
    address = 0xA12000u | (address & 0x3Eu);

    /// coverage: segacd/registers 0xa12000 0xa12002 0xa12004 0xa12006 0xa1200c 0xa1200e 0xa12010 0xa12012 0xa12014 0xa12016 0xa12018 0xa1201a 0xa1201c 0xa1201e 0xa12020 0xa12022 0xa12024 0xa12026 0xa12028 0xa1202a 0xa1202c 0xa1202e
    /// coverage: segacd/modes main.hint comm.flags comm.words wram.handshake.2m wram.handshake.1m prg.bank prg.protect prg.busreq irq.main2
    if (address == 0xA12000u) {
        data = put(data, 0, 0, g->run);
        data = put(data, 1, 1, g->request);
        data = put(data, 8, 8, g->irq_pending[SEGACD_IRQ_MAIN]);
        data = put(data, 15, 15, g->irq_enable[SEGACD_IRQ_MAIN]);
    } else if (address == 0xA12002u) {
        data = put(data, 0, 0, !g->word_mode ? !g->word_switch : g->word_select);
        data = put(data, 1, 1, !g->word_mode ? g->word_switch : g->word_switch_request);
        data = put(data, 2, 2, g->word_mode);
        data = put(data, 6, 7, g->prg_bank);
        data = put(data, 8, 15, g->prg_protect);
    } else if (address == 0xA12004u) {
        data = forward_read(g, g->ops.cdc_read, address, true, true, data);
    } else if (address == 0xA12006u) {
        data = (uint16_t)g->vector_level4;
    /// coverage: segacd/registers 0xa12008
    } else if (address == 0xA12008u) {
        data = forward_read(g, g->ops.cdc_read, address, true, true, data);
    } else if (address == 0xA1200Cu) {
        data = put(data, 0, 11, g->stopwatch);
    } else if (address == 0xA1200Eu) {
        data = put(data, 0, 7, g->cfs);
        data = put(data, 8, 15, g->cfm);
    } else if (address >= 0xA12010u && address <= 0xA1201Fu) {
        data = g->command[(address - 0xA12010u) >> 1];
    } else if (address >= 0xA12020u && address <= 0xA1202Fu) {
        data = g->status[(address - 0xA12020u) >> 1];
    }
    return data;
}

void segacd_gate_main_io_write(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data)
{
    address = 0xA12000u | (address & 0x3Eu);

    if (address == 0xA12000u) {
        if (lower) {
            bool d0 = bits(data, 0, 0), d1 = bits(data, 1, 1);
            bool forced = g->request && !g->run && !d0 && !d1 && g->prg_protect == 0xFF &&
                          g->prg_bank == 0 && g->word_switch_request;
            if (!forced) {
                if (g->run && !d0 && g->ops.sub_reset)
                    g->ops.sub_reset(g->ops.user);
                g->run = d0;
                g->request = g->run ? d1 : true;
                g->halt = g->request;
            }
        }
        if (upper && bits(data, 8, 8))
            segacd_gate_raise_sub_irq(g, SEGACD_IRQ_MAIN);
    } else if (address == 0xA12002u) {
        if (lower) {
            if (bits(data, 1, 1) == 0)
                g->word_switch_request = true;
            else
                g->word_switch = true;
            g->prg_bank = (uint8_t)bits(data, 6, 7);
        }
        if (upper)
            g->prg_protect = (uint8_t)bits(data, 8, 15);
    } else if (address == 0xA12006u) {
        uint16_t v = merge((uint16_t)g->vector_level4, upper, lower, data);
        g->vector_level4 = (g->vector_level4 & 0xFFFF0000u) | v;
    } else if (address == 0xA1200Eu) {
        if (upper)
            g->cfm = (uint8_t)bits(data, 8, 15);
    } else if (address >= 0xA12010u && address <= 0xA1201Fu) {
        unsigned i = (address - 0xA12010u) >> 1;
        g->command[i] = merge(g->command[i], upper, lower, data);
    }
}

static uint32_t sub_dot_index(const segacd_gate *g, uint32_t address)
{
    return ((address >> 1) & 0x1FFFFu & ~1u) | (g->word_select ? 0u : 1u);
}

static uint16_t sub_io_read(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data)
{
    uint16_t open = data;
    address = 0xFF8000u | (address & 0x1FEu);
    data = 0;

    /// coverage: segacd/registers 0xff8000 0xff8002 0xff800c 0xff800e 0xff8010 0xff8012 0xff8014 0xff8016 0xff8018 0xff801a 0xff801c 0xff801e 0xff8020 0xff8022 0xff8024 0xff8026 0xff8028 0xff802a 0xff802c 0xff802e 0xff8030 0xff8032 0xff804c 0xff804e 0xff8050 0xff8052 0xff8054 0xff8056
    /// coverage: segacd/modes led periph.reset irq.mask wram.2m wram.1m font.convert
    if (address == 0xFF8000u) {
        data = put(data, 0, 0, 1);
        data = put(data, 4, 7, 0);
        data = put(data, 8, 8, g->led_red);
        data = put(data, 9, 9, g->led_green);
    } else if (address == 0xFF8002u) {
        data = put(data, 0, 0, !g->word_mode ? !g->word_switch : g->word_select);
        data = put(data, 1, 1, !g->word_mode ? g->word_switch : g->word_switch_request);
        data = put(data, 2, 2, g->word_mode);
        data = put(data, 3, 4, g->word_priority);
        data = put(data, 8, 15, g->prg_protect);
    } else if (address >= 0xFF8004u && address <= 0xFF800Au) {
        data = forward_read(g, g->ops.cdc_read, address, upper, lower, open);
    } else if (address == 0xFF800Cu) {
        data = put(data, 0, 11, g->stopwatch);
    } else if (address == 0xFF800Eu) {
        data = put(data, 0, 7, g->cfs);
        data = put(data, 8, 15, g->cfm);
    } else if (address >= 0xFF8010u && address <= 0xFF801Fu) {
        data = g->command[(address - 0xFF8010u) >> 1];
    } else if (address >= 0xFF8020u && address <= 0xFF802Fu) {
        data = g->status[(address - 0xFF8020u) >> 1];
    } else if (address == 0xFF8030u) {
        data = put(data, 0, 7, g->timer_frequency);
    } else if (address == 0xFF8032u) {
        for (unsigned i = 1; i <= 6; i++)
            data = put(data, i, i, g->irq_enable[i]);
    } else if (address >= 0xFF8034u && address <= 0xFF804Bu) {
        data = forward_read(g, g->ops.cdd_read, address, upper, lower, open);
    } else if (address == 0xFF804Cu) {
        data = put(data, 0, 3, g->font_background);
        data = put(data, 4, 7, g->font_foreground);
    } else if (address == 0xFF804Eu) {
        data = g->font_data;
    } else if (address >= 0xFF8050u && address <= 0xFF8057u) {
        unsigned index = 12u - ((address - 0xFF8050u) << 1);
        for (unsigned k = 0; k < 4; k++)
            data = put(data, 4 * k, 4 * k + 3,
                       bits(g->font_data, index + k, index + k) ? g->font_foreground : g->font_background);
    } else if (address >= 0xFF8058u && address <= 0xFF8066u) {
        data = forward_read(g, g->ops.asic_read, address, upper, lower, open);
    } else if (address == 0xFF8068u || (address >= 0xFF8100u && address <= 0xFF81FFu)) {
        data = forward_read(g, g->ops.cdd_read, address, upper, lower, open);
    } else {
        data = open;
    }
    return data;
}

static void sub_io_write(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data)
{
    address = 0xFF8000u | (address & 0x1FEu);

    if (address == 0xFF8000u) {
        if (lower && bits(data, 0, 0) == 0 && g->ops.peripheral_reset)
            g->ops.peripheral_reset(g->ops.user);
        if (upper) {
            g->led_red = bits(data, 8, 8);
            g->led_green = bits(data, 9, 9);
        }
    } else if (address == 0xFF8002u) {
        bool sel = bits(data, 0, 0);
        if (g->word_select != sel)
            g->word_switch_request = false;
        g->word_select = sel;
        g->word_mode = bits(data, 2, 2);
        g->word_priority = (uint8_t)bits(data, 3, 4);
        if (g->word_select)
            g->word_switch = false;
    } else if (address >= 0xFF8004u && address <= 0xFF800Au) {
        forward_write(g, g->ops.cdc_write, address, upper, lower, data);
    } else if (address == 0xFF800Cu) {
        g->stopwatch = 0;
    } else if (address == 0xFF800Eu) {
        if (lower)
            g->cfs = (uint8_t)bits(data, 0, 7);
    } else if (address >= 0xFF8020u && address <= 0xFF802Fu) {
        unsigned i = (address - 0xFF8020u) >> 1;
        g->status[i] = merge(g->status[i], upper, lower, data);
    } else if (address == 0xFF8030u) {
        g->timer_frequency = (uint8_t)bits(data, 0, 7);
        g->timer_counter = g->timer_frequency;
    } else if (address == 0xFF8032u) {
        if (lower)
            for (unsigned i = 1; i <= 6; i++)
                g->irq_enable[i] = bits(data, i, i);
    } else if (address >= 0xFF8034u && address <= 0xFF804Bu) {
        forward_write(g, g->ops.cdd_write, address, upper, lower, data);
    } else if (address == 0xFF804Cu) {
        g->font_background = (uint8_t)bits(data, 0, 3);
        g->font_foreground = (uint8_t)bits(data, 4, 7);
    } else if (address == 0xFF804Eu) {
        g->font_data = merge(g->font_data, upper, lower, data);
    } else if (address >= 0xFF8058u && address <= 0xFF8066u) {
        forward_write(g, g->ops.asic_write, address, upper, lower, data);
    }
}

uint16_t segacd_gate_sub_read(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data)
{
    address &= 0xFFFFFEu;

    if (address <= 0x07FFFFu)
        return g->prg[address >> 1];

    /// coverage: segacd/modes wram.2m.sub wram.1m.dotimage
    if (address >= 0x080000u && address <= 0x0BFFFFu) {
        if (!g->word_mode) {
            if (!g->word_switch)
                return data;
            return g->word[(address & 0x3FFFFu) >> 1];
        }
        unsigned ofs = (address & 2u) ? 0u : 8u;
        uint16_t w = g->word[sub_dot_index(g, address)];
        return (uint16_t)((bits(w, 4 + ofs, 7 + ofs) << 8) | bits(w, ofs, 3 + ofs));
    }

    /// coverage: segacd/modes wram.1m.sub
    if (address >= 0x0C0000u && address <= 0x0DFFFFu) {
        if (g->word_mode)
            return g->word[(address & 0x1FFFFu & ~1u) | (g->word_select ? 0u : 1u)];
        return data;
    }

    /// coverage: segacd/modes backup.ram
    if (address >= 0xFE0000u && address <= 0xFEFFFFu) {
        if (!lower)
            return data;
        return g->backup[(address >> 1) & (SEGACD_BACKUP_BYTES - 1u)];
    }

    if (address >= 0xFF0000u && address <= 0xFF7FFFu) {
        if (!lower || !g->ops.pcm_read)
            return data;
        return g->ops.pcm_read(g->ops.user, address >> 1, data);
    }

    if (address >= 0xFF8000u)
        return sub_io_read(g, address, upper, lower, data);
    return data;
}

/// coverage: segacd/modes wram.1m.priority
static uint16_t nibble_write(uint16_t w, unsigned lo, unsigned value, unsigned priority)
{
    unsigned cur = bits(w, lo, lo + 3);
    switch (priority) {
    case 0:
        return put(w, lo, lo + 3, value);
    case 1:
        return cur ? w : put(w, lo, lo + 3, value);
    case 2:
        return value ? put(w, lo, lo + 3, value) : w;
    default:
        return w;
    }
}

bool segacd_gate_sub_write(segacd_gate *g, uint32_t address, bool upper, bool lower, uint16_t data)
{
    address &= 0xFFFFFEu;

    /// coverage: segacd/modes prg.sub prg.protect
    if (address <= 0x07FFFFu) {
        if (address >= ((uint32_t)g->prg_protect << 9)) {
            g->prg[address >> 1] = merge(g->prg[address >> 1], upper, lower, data);
            if (g->ops.prg_written)
                g->ops.prg_written(g->ops.user, address, upper, lower, true);
        }
        return true;
    }

    if (address >= 0x080000u && address <= 0x0BFFFFu) {
        if (!g->word_mode) {
            if (!g->word_switch)
                return false;
            uint32_t i = (address & 0x3FFFFu) >> 1;
            g->word[i] = merge(g->word[i], upper, lower, data);
            return true;
        }
        unsigned ofs = (address & 2u) ? 0u : 8u;
        uint32_t i = sub_dot_index(g, address);
        uint16_t w = g->word[i];
        if (upper)
            w = nibble_write(w, 4 + ofs, bits(data, 8, 11), g->word_priority);
        if (lower)
            w = nibble_write(w, ofs, bits(data, 0, 3), g->word_priority);
        g->word[i] = w;
        return true;
    }

    if (address >= 0x0C0000u && address <= 0x0DFFFFu) {
        if (g->word_mode) {
            uint32_t i = (address & 0x1FFFFu & ~1u) | (g->word_select ? 0u : 1u);
            g->word[i] = merge(g->word[i], upper, lower, data);
        }
        return true;
    }

    if (address >= 0xFE0000u && address <= 0xFEFFFFu) {
        if (lower)
            g->backup[(address >> 1) & (SEGACD_BACKUP_BYTES - 1u)] = (uint8_t)data;
        return true;
    }

    if (address >= 0xFF0000u && address <= 0xFF7FFFu) {
        if (lower && g->ops.pcm_write)
            g->ops.pcm_write(g->ops.user, address >> 1, (uint8_t)data);
        return true;
    }

    if (address >= 0xFF8000u)
        sub_io_write(g, address, upper, lower, data);
    return true;
}
