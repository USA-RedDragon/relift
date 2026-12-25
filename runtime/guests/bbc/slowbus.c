/**
 * @file slowbus.c
 * @brief The IC32 latch, the sound chip write and the keyboard read.
 */
#include "slowbus.h"

#include <string.h>

static void update_ca2(bbc_slowbus *b, uint64_t time)
{
    bool level = (b->latch & 8) && bbc_kbd_any(&b->kbd);
    if (level != b->ca2) {
        b->ca2 = level;
        if (b->out_ca2)
            b->out_ca2(b->ctx, time, level);
    }
}

void bbc_slowbus_reset(bbc_slowbus *b)
{
    void *ctx = b->ctx;
    void (*ca2)(void *, uint64_t, bool) = b->out_ca2;
    void (*lat)(void *, uint64_t, uint8_t) = b->out_latch;
    memset(b, 0, sizeof *b);
    b->ctx = ctx;
    b->out_ca2 = ca2;
    b->out_latch = lat;
    bbc_kbd_reset(&b->kbd);
    sms_psg_reset_variant(&b->psg, false, SMS_PSG_TI);
}

void bbc_slowbus_write_pb(bbc_slowbus *b, uint64_t time, uint8_t pb)
{
    unsigned bit = pb & 7;
    uint8_t old = b->latch;
    if (pb & 8)
        b->latch |= (uint8_t)(1u << bit);
    else
        b->latch &= (uint8_t)~(1u << bit);
    if ((old & 1) && !(b->latch & 1))
        sms_psg_write(&b->psg, time * 2, b->pa);
    if (old != b->latch && b->out_latch)
        b->out_latch(b->ctx, time, b->latch);
    update_ca2(b, time);
}

void bbc_slowbus_write_pa(bbc_slowbus *b, uint64_t time, uint8_t pa)
{
    (void)time;
    b->pa = pa;
}

uint8_t bbc_slowbus_read_pa(const bbc_slowbus *b, uint8_t pa)
{
    uint8_t v = 0x7f;
    if (!(b->latch & 8)) {
        if (bbc_kbd_read(&b->kbd, pa & 15u, (pa >> 4) & 7u))
            v |= 0x80;
    }
    return v;
}

void bbc_slowbus_key(bbc_slowbus *b, uint64_t time, unsigned col, unsigned row, bool down)
{
    bbc_kbd_set(&b->kbd, col, row, down);
    update_ca2(b, time);
}

unsigned bbc_slowbus_screen_bits(const bbc_slowbus *b) { return (b->latch >> 4) & 3u; }

bool bbc_slowbus_caps_led(const bbc_slowbus *b) { return !(b->latch & 0x40); }

bool bbc_slowbus_shift_led(const bbc_slowbus *b) { return !(b->latch & 0x80); }
