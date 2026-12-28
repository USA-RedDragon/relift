/**
 * @file cdc.c
 * @brief The LC8951 CD controller: registers, the decoder, host reads and DMA.
 *
 * Ported from ares (md/mcd/cdc.cpp, cdc-transfer.cpp, io-internal.cpp). It
 * carries this notice:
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
#include "cdc.h"

#include <string.h>

static uint16_t ram_word(const segacd_cdc *c, uint32_t byte_addr)
{
    uint32_t i = (byte_addr >> 1) & 0x1FFFu;
    return (uint16_t)(c->ram[i * 2] << 8 | c->ram[i * 2 + 1]);
}

static void ram_put(segacd_cdc *c, uint32_t byte_addr, uint8_t hi, uint8_t lo)
{
    uint32_t i = (byte_addr >> 1) & 0x1FFFu;
    c->ram[i * 2] = hi;
    c->ram[i * 2 + 1] = lo;
}

static void line_raise(segacd_irq_line *l)
{
    if (!l->pending)
        l->pending = l->enable;
}

void segacd_cdc_poll(segacd_cdc *c)
{
    bool p = (c->decoder_irq.enable && c->decoder_irq.pending) ||
             (c->transfer_irq.enable && c->transfer_irq.pending) ||
             (c->command_irq.enable && c->command_irq.pending);
    if (p)
        line_raise(&c->irq);
    else
        c->irq.pending = false;
}

static void transfer_stop(segacd_cdc *c)
{
    c->transfer.active = false;
    c->transfer.busy = false;
    c->transfer.ready = false;
}

static void transfer_start(segacd_cdc *c)
{
    if (!c->transfer.enable)
        return;
    c->transfer.active = true;
    c->transfer.busy = true;
    c->transfer.ready = c->transfer.destination == SEGACD_CDC_DEST_MAIN ||
                        c->transfer.destination == SEGACD_CDC_DEST_SUB;
    c->transfer.completed = false;
    c->transfer_irq.pending = false;
    segacd_cdc_poll(c);
}

static void transfer_complete(segacd_cdc *c)
{
    c->transfer.active = false;
    c->transfer.busy = false;
    c->transfer.ready = false;
    c->transfer.completed = true;
    c->transfer_irq.pending = true;
    segacd_cdc_poll(c);
}

static void count_byte(segacd_cdc *c)
{
    uint16_t was = c->transfer.length;
    c->transfer.length = (uint16_t)((was - 1u) & 0xFFFu);
    if (was == 0)
        transfer_complete(c);
}

void segacd_cdc_reset(segacd_cdc *c)
{
    segacd_cdc_bus bus = c->bus;
    bool wram_1m = c->wram_1m;
    memset(c, 0, sizeof *c);
    c->bus = bus;
    c->wram_1m = wram_1m;
    c->command.empty = true;
    c->status.empty = true;
}

static uint8_t bcd(int v)
{
    return (uint8_t)((v / 10) << 4 | (v % 10));
}

static bool crc_matches(const uint8_t *raw, unsigned begin, unsigned end)
{
    uint32_t crc = 0;
    for (unsigned i = begin; i < end; i++) {
        crc ^= raw[i];
        for (unsigned bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xd8018001) : 0);
    }
    for (unsigned i = 0; i < 4; i++, crc >>= 8)
        if ((uint8_t)crc != raw[end + i])
            return false;
    return true;
}

static bool data_crc_ok(const segacd_cdc *c, const uint8_t *raw)
{
    if (!c->control.write_request && !c->control.p_correction && !c->control.q_correction)
        return false;
    if (c->control.mode_byte_check && raw[15] != (c->control.mode ? 2 : 1))
        return false;
    if (raw[15] == 1)
        return crc_matches(raw, 0, 2064);
    if (raw[15] != 2 || memcmp(raw + 16, raw + 20, 4))
        return false;
    return crc_matches(raw, 16, (raw[18] & 0x20u) ? 2348 : 2072);
}

void segacd_cdc_preview(segacd_cdc *c, const uint8_t *raw)
{
    c->decoder.next_header = 0;
    if (raw && c->decoder.enable) {
        unsigned mode = raw[15];
        unsigned form = mode == 2 && (raw[18] & 0x20u);
        c->decoder.next_header = (uint8_t)(((mode & 7u) << 4) | ((mode & 0xf8u) ? 0x80u : 0u) | form);
    }
}

/// coverage: segacd/modes cdc.decode cdc.write-request cdc.subheader
void segacd_cdc_decode_source(segacd_cdc *c, int32_t lba, const uint8_t *raw, bool edc_verified)
{
    if (!c->decoder.enable || !raw)
        return;
    int32_t frames = lba + 150;
    if (frames < 0)
        frames += 100 * 60 * 75;
    c->header[0] = bcd(frames / (75 * 60) % 100);
    c->header[1] = bcd(frames / 75 % 60);
    c->header[2] = bcd(frames % 75);
    c->header[3] = raw[15];
    memcpy(c->subheader, raw + 16, 4);
    c->decoder.crc_ok = !edc_verified || data_crc_ok(c, raw);
    c->decoder.valid = true;
    c->decoder_irq.pending = true;
    c->decoded++;
    segacd_cdc_poll(c);

    if (c->control.write_request) {
        c->transfer.pointer = (uint16_t)(c->transfer.pointer + SEGACD_SECTOR);
        c->transfer.target = (uint16_t)(c->transfer.target + SEGACD_SECTOR);
        uint32_t p = c->transfer.pointer;
        for (uint32_t i = 0; i < 12; i += 2)
            ram_put(c, (p + i + 2340u) & 0xFFFFu, raw[i], raw[i + 1]);
        for (uint32_t i = 0; i < 2340; i += 2)
            ram_put(c, (p + i) & 0xFFFFu, raw[12 + i], raw[13 + i]);
    }
}

uint8_t segacd_cdc_reg_read(segacd_cdc *c)
{
    /// coverage:region segacd/registers kind=cases prefix=cdc:
    uint8_t d = 0;
    switch (c->address) {
    case 0x0:
        if (c->command.empty) {
            d = 0xFF;
            break;
        }
        d = c->command.fifo[c->command.read];
        c->command.read = (c->command.read + 1) & 7;
        if (c->command.read == c->command.write) {
            c->command.empty = true;
            c->command_irq.pending = false;
            segacd_cdc_poll(c);
        }
        break;
    case 0x1:
        d = (uint8_t)(!c->status.active << 0 | !c->transfer.active << 1 | !c->status.busy << 2 |
                      !c->transfer.busy << 3 | 1u << 4 | !c->decoder_irq.pending << 5 |
                      !c->transfer_irq.pending << 6 | !c->command_irq.pending << 7);
        break;
    case 0x2:
        d = (uint8_t)c->transfer.length;
        break;
    case 0x3:
        d = (uint8_t)(c->transfer.length >> 8 & 0xF);
        break;
    case 0x4:
    case 0x5:
    case 0x6:
    case 0x7:
        d = c->control.head ? c->subheader[c->address - 4] : c->header[c->address - 4];
        break;
    case 0x8:
        d = (uint8_t)c->transfer.pointer;
        break;
    case 0x9:
        d = (uint8_t)(c->transfer.pointer >> 8);
        break;
    case 0xA:
        d = (uint8_t)c->transfer.target;
        break;
    case 0xB:
        d = (uint8_t)(c->transfer.target >> 8);
        break;
    case 0xC:
        d = (uint8_t)((c->decoder.enable && c->decoder.crc_ok) << 7);
        break;
    case 0xD:
        d = 0;
        break;
    case 0xE:
        d = (uint8_t)(c->decoder.next_header | c->decoder.form << 2 | c->decoder.mode << 3);
        break;
    case 0xF:
        d = (uint8_t)(!c->decoder.valid << 7);
        c->decoder.valid = false;
        c->decoder_irq.pending = false;
        segacd_cdc_poll(c);
        break;
    }
    /// coverage:end
    if (c->address)
        c->address = (c->address + 1) & 0xF;
    return d;
}

static void decoder_mode(segacd_cdc *c)
{
    c->decoder.mode = c->control.mode;
    c->decoder.form = c->control.form && c->control.auto_correction;
}

static void soft_reset(segacd_cdc *c)
{
    c->status.active = c->transfer.active = c->status.busy = c->transfer.busy = false;
    c->decoder_irq.pending = c->transfer_irq.pending = c->command_irq.pending = false;
    c->status.enable = c->transfer.enable = false;
    c->status.wait = c->transfer.wait = true;
    c->control.command_break = true;
    c->decoder_irq.enable = c->transfer_irq.enable = c->command_irq.enable = false;
    bool brk = c->control.command_break;
    memset(&c->control, 0, sizeof c->control);
    c->control.command_break = brk;
    c->decoder.enable = c->decoder.form = c->decoder.mode = c->decoder.crc_ok = false;
    c->decoder.next_header = 0;
    memset(c->header, 0, sizeof c->header);
    memset(c->subheader, 0, sizeof c->subheader);
    transfer_stop(c);
    segacd_cdc_poll(c);
}

/// coverage:region segacd/registers kind=cases prefix=cdc:
void segacd_cdc_reg_write(segacd_cdc *c, uint8_t v)
{
    switch (c->address) {
    case 0x0:
        if (c->status.wait && c->transfer.busy)
            break;
        if (c->status.read == c->status.write && !c->status.empty)
            c->status.read = (c->status.read + 1) & 7;
        c->status.fifo[c->status.write] = v;
        c->status.write = (c->status.write + 1) & 7;
        c->status.empty = false;
        c->status.active = true;
        c->status.busy = true;
        break;
    case 0x1:
        c->status.enable = v & 1;
        c->transfer.enable = v >> 1 & 1;
        c->status.wait = !(v >> 2 & 1);
        c->transfer.wait = !(v >> 3 & 1);
        c->control.command_break = !(v >> 4 & 1);
        c->decoder_irq.enable = v >> 5 & 1;
        c->transfer_irq.enable = v >> 6 & 1;
        c->command_irq.enable = v >> 7 & 1;
        segacd_cdc_poll(c);
        if (!c->transfer.enable)
            transfer_stop(c);
        break;
    case 0x2:
        c->transfer.length = (uint16_t)((c->transfer.length & 0xF00u) | v);
        break;
    case 0x3:
        c->transfer.length = (uint16_t)((c->transfer.length & 0xFFu) | (v & 0xFu) << 8);
        break;
    case 0x4:
        c->transfer.source = (uint16_t)((c->transfer.source & 0xFF00u) | v);
        break;
    case 0x5:
        c->transfer.source = (uint16_t)((c->transfer.source & 0xFFu) | v << 8);
        break;
    case 0x6:
        transfer_start(c);
        break;
    case 0x7:
        c->transfer_irq.pending = false;
        segacd_cdc_poll(c);
        break;
    case 0x8:
        c->transfer.target = (uint16_t)((c->transfer.target & 0xFF00u) | v);
        break;
    case 0x9:
        c->transfer.target = (uint16_t)((c->transfer.target & 0xFFu) | v << 8);
        break;
    case 0xA:
        c->control.p_correction = v & 1;
        c->control.q_correction = v >> 1 & 1;
        c->control.write_request = v >> 2 & 1;
        c->control.erasure_request = v >> 3 & 1;
        c->control.auto_correction = v >> 4 & 1;
        c->control.error_correction = v >> 5 & 1;
        c->control.edc_correction = v >> 6 & 1;
        c->decoder.enable = v >> 7 & 1;
        decoder_mode(c);
        break;
    case 0xB:
        c->control.head = v & 1;
        c->control.mode_byte_check = v >> 1 & 1;
        c->control.form = v >> 2 & 1;
        c->control.mode = v >> 3 & 1;
        c->control.correction_write = v >> 4 & 1;
        c->control.descramble = v >> 5 & 1;
        c->control.sync_detection = v >> 6 & 1;
        c->control.sync_interrupt = v >> 7 & 1;
        decoder_mode(c);
        break;
    case 0xC:
        c->transfer.pointer = (uint16_t)((c->transfer.pointer & 0xFF00u) | v);
        break;
    case 0xD:
        c->transfer.pointer = (uint16_t)((c->transfer.pointer & 0xFFu) | v << 8);
        break;
    case 0xE:
        c->control.status_trigger = v & 1;
        c->control.status_control = v >> 1 & 1;
        c->control.erasure_correction = v >> 2 & 1;
        break;
    case 0xF:
        soft_reset(c);
        break;
    }
    /// coverage:end
    if (c->address)
        c->address = (c->address + 1) & 0xF;
}

/// coverage: segacd/modes cdc.dest.2 cdc.dest.3
uint16_t segacd_cdc_host_read(segacd_cdc *c)
{
    if (!c->transfer.ready)
        return 0xFFFF;
    uint16_t d = ram_word(c, c->transfer.source);
    c->transfer.source = (uint16_t)(c->transfer.source + 2);
    count_byte(c);
    count_byte(c);
    return d;
}

/// coverage: segacd/modes pcm.dma
void segacd_cdc_dma(segacd_cdc *c)
{
    if (!c->transfer.active)
        return;
    uint8_t dst = c->transfer.destination;
    if (dst != SEGACD_CDC_DEST_PCM && dst != SEGACD_CDC_DEST_PRG && dst != SEGACD_CDC_DEST_WORD)
        return;
    uint16_t d = ram_word(c, c->transfer.source);
    uint32_t a = c->transfer.address;
    /// coverage:region segacd/modes kind=cases prefix=cdc.dest.
    switch (dst) {
    case SEGACD_CDC_DEST_PCM:
        if (c->bus.pcm_write) {
            uint16_t base = (uint16_t)(0x1000u | ((a >> 1) & 0xFFFu));
            c->bus.pcm_write(c->bus.user, (uint16_t)(base | 1), (uint8_t)(d >> 8));
            c->bus.pcm_write(c->bus.user, (uint16_t)(base | 0), (uint8_t)d);
        }
        a += 2;
        break;
    case SEGACD_CDC_DEST_PRG:
        if (c->bus.prg_write)
            c->bus.prg_write(c->bus.user, (a & 0x7FFFFu) & ~1u, d);
        break;
    case SEGACD_CDC_DEST_WORD:
        if (c->bus.wram_write) {
            uint32_t o = c->wram_1m ? (0x0C0000u | (a & 0x1FFFFu)) : (0x080000u | (a & 0x3FFFFu));
            c->bus.wram_write(c->bus.user, o & ~1u, d);
        }
        break;
    }
    /// coverage:end
    c->transfer.address = (a + 2) & 0x7FFFFu;
    c->transfer.source = (uint16_t)(c->transfer.source + 2);
    count_byte(c);
    count_byte(c);
}

/// coverage: segacd/modes cdc.transfer cdc.status-fifo
void segacd_cdc_step(segacd_cdc *c, uint32_t clocks)
{
    c->divider += clocks;
    while (c->divider >= 384) {
        c->divider -= 384;
        c->stopwatch = (c->stopwatch + 1) & 0xFFF;
    }
    c->dma_clocks += clocks;
    while (c->dma_clocks >= 6) {
        c->dma_clocks -= 6;
        segacd_cdc_dma(c);
    }
}

uint16_t segacd_cdc_main_ctrl(const segacd_cdc *c)
{
    return (uint16_t)((c->transfer.destination & 7u) << 8 | c->transfer.ready << 14 | c->transfer.completed << 15);
}

/// coverage: segacd/registers 0xff8004 0xff8006 0xff8008 0xff800a
/// coverage: segacd/modes cdc.host
uint16_t segacd_cdc_io_read(segacd_cdc *c, uint32_t addr)
{
    switch (addr & 0x1FEu) {
    case 0x004:
        return (uint16_t)((c->address & 0x1Fu) | segacd_cdc_main_ctrl(c));
    case 0x006:
        return segacd_cdc_reg_read(c);
    case 0x008:
        return segacd_cdc_host_read(c);
    case 0x00A:
        return (uint16_t)(c->transfer.address >> 3);
    case 0x00C:
        return c->stopwatch & 0xFFFu;
    }
    return 0;
}

void segacd_cdc_io_write(segacd_cdc *c, uint32_t addr, uint16_t v, bool upper, bool lower)
{
    switch (addr & 0x1FEu) {
    case 0x004:
        if (lower)
            c->address = v & 0xFu;
        if (upper)
            c->transfer.destination = v >> 8 & 7u;
        break;
    case 0x006:
        if (lower)
            segacd_cdc_reg_write(c, (uint8_t)v);
        break;
    case 0x00A:
        c->transfer.address = ((uint32_t)v << 3) & 0x7FFF8u;
        break;
    case 0x00C:
        c->stopwatch = 0;
        break;
    }
}
