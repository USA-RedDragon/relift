/**
 * @file vidula.c
 * @brief The video ULA, ported from MAME src/mame/acorn/bbc_v.cpp: the
 * control and palette registers, the screen address wiring, and the line
 * serialisers for the bitmap modes and for teletext. It carries this notice:
 *
 * Copyright (c) Gordon Jefferyes, Nigel Barnes
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from this
 *    software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#include "vidula.h"

#include <string.h>

static const uint8_t pixels_per_byte_set[8] = { 2, 4, 8, 16, 1, 2, 4, 8 };
static const uint8_t width_of_cursor_set[8] = { 0, 0, 1, 2, 1, 0, 2, 4 };

void vidula_reset(vidula *u)
{
    memset(u, 0, sizeof *u);
    saa5050_reset(&u->teletext);
    vidula_write_control(u, 0);
    for (unsigned i = 0; i < 16; i++)
        u->lookup[i] = 7;
}

static void relookup(vidula *u)
{
    for (unsigned i = 0; i < 16; i++) {
        if ((u->control & 1) && (u->palette[i] & 8))
            u->lookup[i] = u->palette[i];
        else
            u->lookup[i] = u->palette[i] ^ 7;
    }
}

void vidula_write_control(vidula *u, uint8_t data)
{
    bool flash_changed = ((u->control ^ data) & 1) != 0;
    u->control = data;
    if (flash_changed)
        relookup(u);
    u->cursor_size = width_of_cursor_set[(data >> 5) & 7];
    if (data & 2) {
        u->pixels_per_byte = 12;
        u->pixel_width = 1;
    } else {
        u->pixels_per_byte = pixels_per_byte_set[(data >> 2) & 7];
        u->pixel_width = (uint8_t)(1u << (~(data >> 2) & 3));
    }
}

void vidula_write_palette(vidula *u, uint8_t data)
{
    u->palette[data >> 4] = data & 0x0f;
    if ((data & 8) && (u->control & 1))
        u->lookup[data >> 4] = data & 0x0f;
    else
        u->lookup[data >> 4] = (data & 0x0f) ^ 7;
}

unsigned vidula_char_div(const vidula *u) { return ((u->control & 0x10) || (u->control & 2)) ? 1 : 2; }

unsigned vidula_char_pixels(const vidula *u) { return (unsigned)u->pixels_per_byte * u->pixel_width; }

bool vidula_teletext(const vidula *u) { return (u->control & 2) != 0; }

uint16_t vidula_screen_addr(uint16_t ma, uint8_t ra, bool c0, bool c1, bool ram_16k)
{
    int ma12 = (ma >> 12) & 1;
    int b1 = (~((int)c1 & (int)c0 & ma12)) & 1;
    int b3 = (~((int)c0 & ma12)) & 1;
    int b2 = (~((int)c1 & b3 & ma12)) & 1;
    int b4 = (~(b3 & ma12)) & 1;
    int b = (b1 << 0) | (b2 << 1) | (b3 << 2) | (b4 << 3);
    int a = (ma >> 8) & 0xf;
    int s = (a + b + 1) & 0xf;
    uint16_t addr;
    if ((ma >> 13) & 1)
        addr = (uint16_t)(((ma & 0x3ff) | 0x3c00) | ((s & 0x8) << 11));
    else
        addr = (uint16_t)(((ma & 0xff) << 3) | (s << 11) | (ra & 7));
    if (ram_16k)
        addr &= 0x3fff;
    return addr;
}

unsigned vidula_draw_line(const vidula *u, const uint8_t *ram, uint16_t ma, uint8_t ra, unsigned chars, int cursor_x, bool de, bool c0, bool c1, bool ram_16k, uint8_t *out)
{
    unsigned n = 0;
    for (unsigned x = 0; x < chars; x++) {
        uint8_t data = ram[vidula_screen_addr((uint16_t)(ma + x), ra, c0, c1, ram_16k)];
        for (unsigned px = 0; px < u->pixels_per_byte; px++) {
            unsigned idx = ((data >> 4) & 8u) | ((data >> 3) & 4u) | ((data >> 2) & 2u) | ((data >> 1) & 1u);
            unsigned col = !(ra & 8) ? u->lookup[idx] : 0u;
            if (cursor_x != -1 && (int)x >= cursor_x && (int)x < cursor_x + u->cursor_size)
                col ^= 7;
            uint8_t rgb = de ? (uint8_t)(col & 7) : 0;
            for (unsigned i = 0; i < u->pixel_width; i++)
                out[n++] = rgb;
            data = (uint8_t)((data << 1) | 1);
        }
    }
    return n;
}

unsigned vidula_draw_teletext(vidula *u, const uint8_t *ram, uint16_t ma, uint8_t ra, unsigned chars, int cursor_x, bool de, bool c0, bool c1, bool ram_16k, bool interlaced, uint8_t *out)
{
    (void)ra;
    saa5050_lose(&u->teletext);
    if (!interlaced)
        saa5050_lose(&u->teletext);
    unsigned n = 0;
    for (unsigned x = 0; x < chars; x++) {
        uint8_t code = 0;
        if ((ma >> 13) & 1)
            code = ram[vidula_screen_addr((uint16_t)(ma + x), 0, c0, c1, ram_16k)] & 0x7f;
        uint8_t pix[SAA5050_PIXELS];
        saa5050_char(&u->teletext, code | (de ? 0 : 0x40), pix);
        for (unsigned i = 0; i < SAA5050_PIXELS; i++) {
            uint8_t col = pix[i] ^ ((int)x == cursor_x ? 7 : 0);
            out[n++] = de ? (uint8_t)(col & 7) : 0;
        }
    }
    return n;
}

void vidula_vsync(vidula *u) { saa5050_dew(&u->teletext); }
