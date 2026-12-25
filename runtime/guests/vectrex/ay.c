/**
 * @file ay.c
 * @brief The Vectrex's AY-3-8912 with catch-up timing around emu2149.
 */
#include "ay.h"

#include <string.h>

#define AY_RATE 187500u
#define AY_CLOCK (AY_RATE * 8u)
#define AY_AY3_8910 2

static void make_sample(vectrex_ay *a)
{
    vectrex_ay_state *s = &a->s;
    vectrex_ay_sample out;
    PSG_calc(&s->psg);
    for (unsigned i = 0; i < 3; i++)
        out.ch[i] = (uint16_t)s->psg.ch_out[i];
    out.mix = (uint16_t)(out.ch[0] + out.ch[1] + out.ch[2]);
    s->samples++;
    if (a->count == VECTREX_AY_BUF) {
        a->head = (a->head + 1) % VECTREX_AY_BUF;
        a->count--;
        a->dropped++;
    }
    a->buf[(a->head + a->count) % VECTREX_AY_BUF] = out;
    a->count++;
}

void vectrex_ay_reset(vectrex_ay *a)
{
    memset(&a->s, 0, sizeof a->s);
    PSG_setVolumeMode(&a->s.psg, AY_AY3_8910);
    PSG_setRate(&a->s.psg, AY_RATE);
    PSG_setClock(&a->s.psg, AY_CLOCK);
    PSG_reset(&a->s.psg);
    a->head = 0;
    a->count = 0;
    a->dropped = 0;
}

void vectrex_ay_set_port(vectrex_ay *a, uint8_t (*read_port)(void *), void *user)
{
    a->read_port = read_port;
    a->user = user;
}

void vectrex_ay_catch_up(vectrex_ay *a, uint64_t until)
{
    while ((a->s.samples + 1) * VECTREX_AY_DIV <= until)
        make_sample(a);
}

void vectrex_ay_latch(vectrex_ay *a, uint64_t time, uint8_t data)
{
    vectrex_ay_catch_up(a, time);
    a->s.reg = data & 15u;
}

void vectrex_ay_write(vectrex_ay *a, uint64_t time, uint8_t data)
{
    vectrex_ay_state *s = &a->s;
    vectrex_ay_catch_up(a, time);
    if (s->reg == 7)
        s->mixer = data;
    if (s->reg == 15) {
        s->port_b = data;
        return;
    }
    if (s->reg == 14)
        return;
    PSG_writeReg(&s->psg, s->reg, data);
}

uint8_t vectrex_ay_read(vectrex_ay *a, uint64_t time)
{
    const vectrex_ay_state *s = &a->s;
    vectrex_ay_catch_up(a, time);
    if (s->reg == 7)
        return s->mixer;
    if (s->reg == 14)
        return a->read_port ? a->read_port(a->user) : 0xFFu;
    if (s->reg == 15)
        return s->port_b;
    return PSG_readReg((PSG *)&s->psg, s->reg);
}

uint64_t vectrex_ay_next(const vectrex_ay *a)
{
    return (a->s.samples + 1) * VECTREX_AY_DIV;
}

size_t vectrex_ay_drain(vectrex_ay *a, vectrex_ay_sample *out, size_t max)
{
    size_t n = a->count < max ? a->count : max;
    for (size_t i = 0; i < n; i++)
        out[i] = a->buf[(a->head + i) % VECTREX_AY_BUF];
    a->head = (a->head + n) % VECTREX_AY_BUF;
    a->count -= n;
    return n;
}
