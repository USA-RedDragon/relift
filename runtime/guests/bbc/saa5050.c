/**
 * @file saa5050.c
 * @brief DESC
 *
 * The chip's line pins become calls (dew, lose, one call per character); it
 * carries this notice:
 *
 * Copyright (c) Curt Coder, Nigel Barnes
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
#include "saa5050.h"

#include "saa5050_font.h"

#include <string.h>

enum { ALPHANUMERIC = 0, CONTIGUOUS = 1, SEPARATED = 2 };

enum {
    ALPHA_RED = 0x01, ALPHA_WHITE = 0x07, FLASH = 0x08, STEADY = 0x09, END_BOX = 0x0a, START_BOX = 0x0b,
    NORMAL_HEIGHT = 0x0c, DOUBLE_HEIGHT = 0x0d, GRAPHICS_RED = 0x11, GRAPHICS_WHITE = 0x17,
    CONCEAL_DISPLAY = 0x18, CONTIGUOUS_GFX = 0x19, SEPARATED_GFX = 0x1a, BLACK_BACKGROUND = 0x1c,
    NEW_BACKGROUND = 0x1d, HOLD_GRAPHICS = 0x1e, RELEASE_GRAPHICS = 0x1f
};

static unsigned rom_expand(uint8_t c)
{
    return ((c & 0x01u) * 0x03u) + ((c & 0x02u) * 0x06u) + ((c & 0x04u) * 0x0cu) + ((c & 0x08u) * 0x18u) + ((c & 0x10u) * 0x30u);
}

static unsigned get_rom_data(const saa5050 *t, unsigned data, int row)
{
    if (row < 0 || row >= 20)
        return 0;
    return rom_expand(t->rom[data * 10 + (unsigned)(row >> 1)]);
}

static unsigned character_rounding(unsigned a, unsigned b) { return a | ((a >> 1) & b & ~(b >> 1)) | ((a << 1) & b & ~(b << 1)); }

static void build_rounded(saa5050 *t)
{
    for (unsigned data = 0; data < 128; data++)
        for (unsigned ra = 0; ra < 20; ra++)
            t->rounded[data * 20 + ra] = (uint16_t)(character_rounding(get_rom_data(t, data, (int)ra), get_rom_data(t, data, (int)ra + ((ra & 1) ? 1 : -1))) & 0xfff);
}

void saa5050_set_rom(saa5050 *t, const uint8_t *rom)
{
    memset(t->rom, 0, sizeof t->rom);
    if (rom) {
        memcpy(t->rom, rom, SAA5050_ROM_SIZE);
    } else {
        for (unsigned code = 0x20; code < 0x7f; code++)
            for (unsigned r = 0; r < SAA5050_GLYPH_ROWS; r++)
                t->rom[code * 10 + 1 + r] = saa5050_font[code - 0x20][r];
    }
    build_rounded(t);
}

void saa5050_reset(saa5050 *t)
{
    memset(t, 0, sizeof *t);
    saa5050_set_rom(t, NULL);
    t->held_char = 0x20;
}

static void set_next_chartype(saa5050 *t)
{
    t->next_chartype = t->graphics ? (t->separated ? SEPARATED : CONTIGUOUS) : ALPHANUMERIC;
}

static void process_control_character(saa5050 *t, uint8_t data)
{
    if ((data >= ALPHA_RED && data <= ALPHA_WHITE) || (data >= GRAPHICS_RED && data <= GRAPHICS_WHITE)) {
        t->graphics = data >= GRAPHICS_RED;
        t->fg = data & 7;
        set_next_chartype(t);
        return;
    }
    switch (data) {
    case FLASH: t->flash = true; break;
    case STEADY: t->flash = false; break;
    case NORMAL_HEIGHT:
    case DOUBLE_HEIGHT:
        t->dbl_height = (data & 1) != 0;
        if (t->dbl_height)
            t->dbl_height_prev_row = true;
        break;
    case CONCEAL_DISPLAY: t->fg = t->prev_col = t->bg; break;
    case CONTIGUOUS_GFX:
        t->separated = false;
        set_next_chartype(t);
        break;
    case SEPARATED_GFX:
        t->separated = true;
        set_next_chartype(t);
        break;
    case BLACK_BACKGROUND: t->bg = 0; break;
    case NEW_BACKGROUND: t->bg = t->fg; break;
    case HOLD_GRAPHICS: t->hold_char = true; break;
    case RELEASE_GRAPHICS: t->hold_char = false; break;
    default: break;
    }
}

static unsigned get_gfx_data(uint8_t data, unsigned row, bool separated)
{
    unsigned c = 0;
    switch (row >> 1) {
    case 0:
    case 1:
        c += (data & 0x01) ? 0xfc0u : 0;
        c += (data & 0x02) ? 0x03fu : 0;
        if (separated)
            c &= 0x3cf;
        break;
    case 2:
        if (separated)
            break;
        c += (data & 0x01) ? 0xfc0u : 0;
        c += (data & 0x02) ? 0x03fu : 0;
        break;
    case 3:
    case 4:
    case 5:
        c += (data & 0x04) ? 0xfc0u : 0;
        c += (data & 0x08) ? 0x03fu : 0;
        if (separated)
            c &= 0x3cf;
        break;
    case 6:
        if (separated)
            break;
        c += (data & 0x04) ? 0xfc0u : 0;
        c += (data & 0x08) ? 0x03fu : 0;
        break;
    case 7:
    case 8:
        c += (data & 0x10) ? 0xfc0u : 0;
        c += (data & 0x40) ? 0x03fu : 0;
        if (separated)
            c &= 0x3cf;
        break;
    case 9:
        if (separated)
            break;
        c += (data & 0x10) ? 0xfc0u : 0;
        c += (data & 0x40) ? 0x03fu : 0;
        break;
    default: break;
    }
    return c;
}

static void get_character_data(saa5050 *t, uint8_t data)
{
    bool dbl_height_prev = t->dbl_height;
    bool flash_prev = t->flash;
    bool graphics_prev = t->graphics;
    bool hold_char_prev = t->hold_char;

    t->prev_col = t->fg;
    t->curr_chartype = t->next_chartype;

    if (data < 0x20) {
        process_control_character(t, data);
        if (graphics_prev && (hold_char_prev || t->hold_char) && t->dbl_height == dbl_height_prev) {
            data = t->held_char;
            if (data >= 0x40 && data < 0x60)
                data = 0x20;
            t->curr_chartype = t->held_chartype;
        } else {
            t->held_char = 0x20;
            data = 0x20;
        }
    } else if (t->graphics) {
        if (data & 0x20) {
            t->held_char = data;
            t->held_chartype = t->curr_chartype;
        }
    } else {
        t->held_char = 0x20;
    }

    unsigned ra = t->ra;
    if (dbl_height_prev) {
        ra >>= 1;
        if (t->dbl_height_bottom_row)
            ra += 10;
    }

    if (flash_prev && !(t->frame_count & 0x30))
        data = 0x20;
    if (t->dbl_height_bottom_row && !t->dbl_height)
        data = 0x20;

    if (t->curr_chartype == ALPHANUMERIC || !((data >> 5) & 1))
        t->char_data = t->rounded[data * 20 + ra];
    else
        t->char_data = (uint16_t)get_gfx_data(data, ra, t->curr_chartype == SEPARATED);
}

void saa5050_dew(saa5050 *t)
{
    t->ra = 19;
    t->frame_count = (t->frame_count + 1) & 0x3f;
}

void saa5050_lose(saa5050 *t)
{
    t->ra = (t->ra + 1) % 20;
    if (!t->ra) {
        if (t->dbl_height_bottom_row)
            t->dbl_height_bottom_row = false;
        else
            t->dbl_height_bottom_row = t->dbl_height_prev_row;
    }
    t->fg = 7;
    t->bg = 0;
    t->graphics = false;
    t->separated = false;
    t->flash = false;
    t->hold_char = false;
    t->held_char = 0x20;
    t->next_chartype = ALPHANUMERIC;
    t->held_chartype = ALPHANUMERIC;
    t->dbl_height = false;
    t->dbl_height_prev_row = false;
}

bool saa5050_tlc(const saa5050 *t) { return !t->dbl_height_bottom_row; }

void saa5050_char(saa5050 *t, uint8_t code, uint8_t out[SAA5050_PIXELS])
{
    get_character_data(t, code & 0x7f);
    for (unsigned px = 0; px < SAA5050_PIXELS; px++)
        out[px] = ((t->char_data >> (11 - px)) & 1) ? t->prev_col : t->bg;
}
