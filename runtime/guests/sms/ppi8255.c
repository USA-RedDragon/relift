/**
 * @file ppi8255.c
 * @brief The MSX's 8255 and keyboard matrix.
 */
#include "ppi8255.h"

#include <string.h>

enum { PORT_A, PORT_B, PORT_C, CONTROL };

static bool input_a(const sms_ppi *p)
{
    return (p->control & 0x10u) != 0;
}

static bool input_b(const sms_ppi *p)
{
    return (p->control & 0x02u) != 0;
}

static uint8_t input_mask_c(const sms_ppi *p)
{
    return (uint8_t)(((p->control & 0x08u) ? 0xF0u : 0u) | ((p->control & 0x01u) ? 0x0Fu : 0u));
}

static void set_c(sms_ppi *p, uint8_t value)
{
    bool before = (p->latch[PORT_C] & 0x80u) != 0;
    p->latch[PORT_C] = value;
    bool after = (value & 0x80u) != 0;
    if (before != after && p->click)
        p->click(p->user, after);
}

void sms_ppi_reset(sms_ppi *p)
{
    memset(p->latch, 0, sizeof p->latch);
    memset(p->pressed, 0, sizeof p->pressed);
    p->control = 0x9Bu;
}

void sms_ppi_set_click(sms_ppi *p, void (*click)(void *, bool), void *user)
{
    p->click = click;
    p->user = user;
}

void sms_ppi_write(sms_ppi *p, unsigned port, uint8_t data)
{
    switch (port & 3u) {
    case PORT_A:
        p->latch[PORT_A] = data;
        break;
    case PORT_B:
        p->latch[PORT_B] = data;
        break;
    case PORT_C:
        set_c(p, data);
        break;
    default:
        if (data & 0x80u) {
            p->control = data;
            p->latch[PORT_A] = 0;
            p->latch[PORT_B] = 0;
            set_c(p, 0);
        } else {
            unsigned bit = (data >> 1) & 7u;
            uint8_t c = p->latch[PORT_C];
            c = (data & 1u) ? (uint8_t)(c | (1u << bit)) : (uint8_t)(c & ~(1u << bit));
            set_c(p, c);
        }
        break;
    }
}

uint8_t sms_ppi_read(const sms_ppi *p, unsigned port)
{
    switch (port & 3u) {
    case PORT_A:
        return input_a(p) ? 0xFFu : p->latch[PORT_A];
    case PORT_B: {
        if (!input_b(p))
            return p->latch[PORT_B];
        unsigned row = p->latch[PORT_C] & 15u;
        return row < SMS_PPI_ROWS ? (uint8_t)~p->pressed[row] : 0xFFu;
    }
    case PORT_C: {
        uint8_t in = input_mask_c(p);
        return (uint8_t)((p->latch[PORT_C] & ~in) | in);
    }
    default:
        return 0xFFu;
    }
}

void sms_ppi_key(sms_ppi *p, unsigned row, unsigned column, bool down)
{
    if (row >= SMS_PPI_ROWS || column >= 8)
        return;
    if (down)
        p->pressed[row] = (uint8_t)(p->pressed[row] | (1u << column));
    else
        p->pressed[row] = (uint8_t)(p->pressed[row] & ~(1u << column));
}

uint8_t sms_ppi_slot_select(const sms_ppi *p)
{
    return p->latch[PORT_A];
}

bool sms_ppi_motor(const sms_ppi *p)
{
    return (p->latch[PORT_C] & 0x10u) == 0;
}

bool sms_ppi_cassette_out(const sms_ppi *p)
{
    return (p->latch[PORT_C] & 0x20u) != 0;
}

bool sms_ppi_caps_led(const sms_ppi *p)
{
    return (p->latch[PORT_C] & 0x40u) == 0;
}

bool sms_ppi_click_level(const sms_ppi *p)
{
    return (p->latch[PORT_C] & 0x80u) != 0;
}
