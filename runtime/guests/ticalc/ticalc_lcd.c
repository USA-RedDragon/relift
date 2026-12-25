/**
 * @file ticalc_lcd.c
 * @brief The T6A04 LCD driver; see ticalc_lcd.h.
 *
 * Portions follow z80e (libz80e/src/ti/hardware/t6a04.c), MIT license,
 * Copyright (c) 2014-2020 The KnightOS Group; the notice is in NOTICE.
 */
#include "ticalc_lcd.h"

#include <string.h>

void ticalc_lcd_init(ticalc_lcd *l)
{
    memset(l, 0, sizeof *l);
    l->s.word8 = true;
    l->s.up = true;
}

/// coverage: ticalc/ports 0x10 0x12
uint8_t ticalc_lcd_read_status(const ticalc_lcd *l)
{
    const ticalc_lcd_state *s = &l->s;
    return (uint8_t)((s->word8 ? 0x40 : 0) | (s->display_on ? 0x20 : 0) | (s->count_y ? 0x02 : 0) | (s->up ? 0x01 : 0));
}

void ticalc_lcd_write_command(ticalc_lcd *l, uint8_t v)
{
    ticalc_lcd_state *s = &l->s;
    if (v >= 0xC0) {
        s->contrast = v & 0x3F;
    } else if (v >= 0x80) {
        s->x = v & 0x3F;
    } else if (v >= 0x40) {
        s->z = v & 0x3F;
    } else if (v >= 0x20) {
        s->y = v & 0x1F;
    } else if (v >= 0x1C || v == 0x18) {
        return;
    } else if (v >= 0x10) {
        if (v < 0x14)
            s->supply1 = v & 3;
    } else if (v >= 0x0C) {
        s->mirror = v & 3;
    } else if (v >= 0x08) {
        s->supply2 = v & 3;
    } else if (v >= 0x04) {
        s->count_y = (v & 2) != 0;
        s->up = (v & 1) != 0;
    } else if (v >= 0x02) {
        s->display_on = (v & 1) != 0;
    } else {
        s->word8 = (v & 1) != 0;
    }
    s->revision++;
}

static void advance(ticalc_lcd_state *s)
{
    int columns = s->word8 ? 15 : 20;
    if (s->count_y) {
        if (!s->up) {
            s->y--;
            if (s->y < 0)
                s->y = columns - 1;
        } else {
            s->y++;
            if (s->y == columns)
                s->y = 0;
            s->y %= 32;
        }
    } else if (!s->up) {
        s->x--;
        if (s->x < 0)
            s->x = 63;
    } else {
        s->x = (s->x + 1) % 64;
    }
}

/// coverage: ticalc/ports 0x11 0x13
uint8_t ticalc_lcd_read_data(ticalc_lcd *l)
{
    ticalc_lcd_state *s = &l->s;
    uint8_t result = s->out_reg;
    int width = s->word8 ? 8 : 6;
    int base = s->y * width;
    uint8_t next = 0;
    for (int i = 0; i < width; i++) {
        int px = base + i;
        next = (uint8_t)((next << 1) | (px < 120 ? s->ram[s->x][px] : 0));
    }
    s->out_reg = next;
    advance(s);
    return result;
}

void ticalc_lcd_write_data(ticalc_lcd *l, uint8_t value)
{
    ticalc_lcd_state *s = &l->s;
    int width = s->word8 ? 8 : 6;
    int base = s->y * width;
    for (int i = 0; i < width; i++) {
        int px = base + i;
        if (px < 120)
            s->ram[s->x][px] = (value >> (width - 1 - i)) & 1;
    }
    advance(s);
    s->revision++;
}

void ticalc_lcd_frame(const ticalc_lcd *l, uint8_t out[TICALC_LCD_H * TICALC_LCD_STRIDE])
{
    const ticalc_lcd_state *s = &l->s;
    memset(out, 0, TICALC_LCD_H * TICALC_LCD_STRIDE);
    if (!s->display_on)
        return;
    for (int row = 0; row < TICALC_LCD_H; row++) {
        int src_row = (row + s->z) & 63;
        int dst_row = (s->mirror & 2) ? TICALC_LCD_H - 1 - row : row;
        for (int col = 0; col < TICALC_LCD_W; col++) {
            int src_col = (s->mirror & 1) ? TICALC_LCD_W - 1 - col : col;
            if (s->ram[src_row][src_col])
                out[dst_row * TICALC_LCD_STRIDE + col / 8] |= (uint8_t)(0x80 >> (col % 8));
        }
    }
}
