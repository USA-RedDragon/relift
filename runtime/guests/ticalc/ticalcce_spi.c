/**
 * @file ticalcce_spi.c
 * @brief The TI-84 Plus CE SPI controller and LCD panel; see ticalcce_spi.h.
 */
#include "ticalcce_spi.h"

#include "ticalcce_reg.h"

#include <string.h>

enum { BASE_HZ = 24000000 };

static void panel_reset(ticalcce_panel *p)
{
    p->sleeping = true;
    p->display_on = false;
    p->inverted = false;
    p->column[0] = 0;
    p->column[1] = 0x13F;
    p->row[0] = 0;
    p->row[1] = 0xEF;
}

void ticalcce_spi_init(ticalcce_spi *s)
{
    memset(s, 0, sizeof *s);
    s->cr0 = 0x182B;
    s->cr1 = 0x0002000B;
    s->cr2 = 0x10C;
    s->ictl = 0x21;
    panel_reset(&s->panel);
}

void ticalcce_panel_frame(ticalcce_panel *p, unsigned frame)
{
    uint8_t byte = (uint8_t)frame;
    if (!(frame & 0x100)) {
        ticalcce_spi_cmd *c = &p->log[p->log_head % TICALCCE_SPI_LOG];
        p->log_head = (p->log_head + 1) % TICALCCE_SPI_LOG;
        memset(c, 0, sizeof *c);
        c->command = byte;
        p->commands++;
        switch (byte) {
        case 0x01:
            panel_reset(p);
            break;
        case 0x10:
            p->sleeping = true;
            break;
        case 0x11:
            p->sleeping = false;
            break;
        case 0x20:
            p->inverted = false;
            break;
        case 0x21:
            p->inverted = true;
            break;
        case 0x28:
            p->display_on = false;
            break;
        case 0x29:
            p->display_on = true;
            break;
        default:
            break;
        }
        return;
    }
    ticalcce_spi_cmd *c = &p->log[(p->log_head + TICALCCE_SPI_LOG - 1) % TICALCCE_SPI_LOG];
    unsigned n = c->count;
    if (n < TICALCCE_SPI_PARAMS)
        c->param[n] = byte;
    c->count = (uint8_t)(n + 1 > 255 ? 255 : n + 1);
    switch (c->command) {
    case 0x2A:
    case 0x2B: {
        uint16_t *w = c->command == 0x2A ? p->column : p->row;
        unsigned which = n >> 1;
        if (which < 2)
            w[which] = (uint16_t)((n & 1) ? ((w[which] & 0xFF00) | byte) : ((w[which] & 0xFF) | (unsigned)(byte & 1) << 8));
        break;
    }
    case 0x36:
        if (n == 0)
            p->madctl = byte;
        break;
    case 0x3A:
        if (n == 0)
            p->pixel_format = byte;
        break;
    default:
        break;
    }
}

static unsigned entry_bits(const ticalcce_spi *s)
{
    return ((s->cr1 >> 16) & 0x7F) + 1u;
}

static void send_entry(ticalcce_spi *s, uint32_t entry)
{
    unsigned n = entry_bits(s);
    for (unsigned i = n; i-- > 0;) {
        s->shifter = (uint16_t)((s->shifter << 1) | ((entry >> i) & 1u));
        if (++s->shift_bits == 9) {
            ticalcce_panel_frame(&s->panel, s->shifter & 0x1FF);
            s->shift_bits = 0;
            s->shifter = 0;
        }
    }
}

static bool sending(const ticalcce_spi *s)
{
    return (s->cr2 & 0x101) == 0x101 && s->count > 0;
}

static void note_thresholds(ticalcce_spi *s)
{
    unsigned st = (s->ictl >> 12) & 0x1F;
    if (st && s->count <= st)
        s->istat |= 8;
    else
        s->istat &= ~8u;
}

void ticalcce_spi_advance(ticalcce_spi *s, uint64_t cycles, uint32_t cpu_hz)
{
    if (!sending(s)) {
        s->acc = 0;
        return;
    }
    s->acc += cycles * BASE_HZ;
    uint64_t divider = (s->cr1 & 0xFFFF) + 1u;
    uint64_t per_entry = (uint64_t)entry_bits(s) * divider * cpu_hz;
    while (sending(s) && s->acc >= per_entry) {
        s->acc -= per_entry;
        uint32_t e = s->fifo[s->head];
        s->head = (s->head + 1) % TICALCCE_SPI_FIFO;
        s->count--;
        send_entry(s, e);
    }
    note_thresholds(s);
}

/// coverage: ticalc/ce-registers 0xD000
uint8_t ticalcce_spi_read(ticalcce_spi *s, unsigned offset)
{
    offset &= 0x7F;
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x00:
        return ticalcce_get8(s->cr0, b);
    case 0x04:
        return ticalcce_get8(s->cr1, b);
    case 0x08:
        return ticalcce_get8(s->cr2, b);
    case 0x0C: {
        uint32_t st = (s->count < TICALCCE_SPI_FIFO ? 2u : 0u) | (sending(s) ? 4u : 0u) | (uint32_t)s->count << 12;
        return ticalcce_get8(st, b);
    }
    case 0x10:
        return ticalcce_get8(s->ictl, b);
    case 0x14: {
        uint32_t v = s->istat;
        if (b == 3)
            s->istat &= ~3u;
        return ticalcce_get8(v, b);
    }
    case 0x18:
        return 0;
    case 0x1C:
    case 0x64:
        return ticalcce_get8(0x0E0F0F1Fu, b);
    case 0x60:
        return ticalcce_get8(0x00012100u, b);
    default:
        return 0;
    }
}

void ticalcce_spi_write(ticalcce_spi *s, unsigned offset, uint8_t value)
{
    offset &= 0x7F;
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x00:
        s->cr0 = ticalcce_put8(s->cr0, b, value) & 0xFFFF;
        break;
    case 0x04:
        s->cr1 = ticalcce_put8(s->cr1, b, value) & 0x7FFFFF;
        break;
    case 0x08: {
        uint32_t old = s->cr2;
        s->cr2 = ticalcce_put8(s->cr2, b, value) & 0xFCF;
        if (b == 0) {
            if (value & 8) {
                s->count = 0;
                s->head = 0;
            }
            if (value & 0x40) {
                s->count = 0;
                s->head = 0;
                s->shift_bits = 0;
                s->shifter = 0;
            }
            s->cr2 &= ~0x4Cu;
        }
        if ((old & 1) && !(s->cr2 & 1)) {
            s->shift_bits = 0;
            s->shifter = 0;
        }
        break;
    }
    case 0x10:
        s->ictl = ticalcce_put8(s->ictl, b, value) & 0x1FFBF;
        break;
    case 0x18:
        s->staging = ticalcce_put8(s->staging, b, value);
        if (b == 0 && s->count < TICALCCE_SPI_FIFO) {
            s->fifo[(s->head + s->count) % TICALCCE_SPI_FIFO] = s->staging & ((entry_bits(s) >= 32) ? 0xFFFFFFFFu : ((1u << entry_bits(s)) - 1u));
            s->count++;
        }
        break;
    default:
        break;
    }
}

bool ticalcce_spi_line(const ticalcce_spi *s)
{
    return (s->istat & s->ictl & 0xF) != 0;
}
