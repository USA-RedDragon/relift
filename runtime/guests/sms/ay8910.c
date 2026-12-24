/**
 * @file ay8910.c
 * @brief The AY-3-8910 with catch-up timing around emu2149.
 */
#include "ay8910.h"

#include <string.h>

#define AY_RATE 223721u
#define AY_CLOCK (AY_RATE * 8u)
#define AY_AY3_8910 2

static void core_reset(sms_ay_state *s)
{
    memset(&s->psg, 0, sizeof s->psg);
    PSG_setVolumeMode(&s->psg, AY_AY3_8910);
    PSG_setRate(&s->psg, AY_RATE);
    PSG_setClock(&s->psg, AY_CLOCK);
    PSG_reset(&s->psg);
}

static void make_sample(sms_ay *a)
{
    sms_ay_state *s = &a->s;
    sms_ay_sample out;
    PSG_calc(&s->psg);
    for (unsigned i = 0; i < 3; i++)
        out.ch[i] = (uint16_t)s->psg.ch_out[i];
    out.mix = (uint16_t)(out.ch[0] + out.ch[1] + out.ch[2]);
    s->samples++;
    if (a->count == SMS_AY_BUF) {
        a->head = (a->head + 1) % SMS_AY_BUF;
        a->count--;
        a->dropped++;
    }
    a->buf[(a->head + a->count) % SMS_AY_BUF] = out;
    a->count++;
}

void sms_ay_reset(sms_ay *a)
{
    memset(&a->s, 0, sizeof a->s);
    core_reset(&a->s);
    a->head = 0;
    a->count = 0;
    a->dropped = 0;
}

void sms_ay_set_ports(sms_ay *a, uint8_t (*read_port)(void *, unsigned), void (*write_port)(void *, unsigned, uint8_t), void *user)
{
    a->read_port = read_port;
    a->write_port = write_port;
    a->user = user;
}

void sms_ay_catch_up(sms_ay *a, uint64_t until)
{
    while ((a->s.samples + 1) * SMS_AY_DIV <= until)
        make_sample(a);
}

void sms_ay_write_addr(sms_ay *a, uint64_t time, uint8_t data)
{
    sms_ay_catch_up(a, time);
    a->s.reg = data & 15u;
}

void sms_ay_write_data(sms_ay *a, uint64_t time, uint8_t data)
{
    sms_ay_state *s = &a->s;
    sms_ay_catch_up(a, time);
    if (s->reg == 7)
        s->mixer = data;
    if (s->reg >= 14) {
        s->port[s->reg - 14u] = data;
        if (a->write_port)
            a->write_port(a->user, s->reg - 14u, data);
        return;
    }
    PSG_writeReg(&s->psg, s->reg, data);
}

uint8_t sms_ay_read(sms_ay *a, uint64_t time)
{
    const sms_ay_state *s = &a->s;
    sms_ay_catch_up(a, time);
    if (s->reg == 7)
        return s->mixer;
    if (s->reg == 14)
        return a->read_port ? a->read_port(a->user, 0) : 0xFFu;
    if (s->reg == 15)
        return s->port[1];
    return PSG_readReg((PSG *)&s->psg, s->reg);
}

uint64_t sms_ay_next(const sms_ay *a)
{
    return (a->s.samples + 1) * SMS_AY_DIV;
}

size_t sms_ay_drain(sms_ay *a, sms_ay_sample *out, size_t max)
{
    size_t n = a->count < max ? a->count : max;
    for (size_t i = 0; i < n; i++)
        out[i] = a->buf[(a->head + i) % SMS_AY_BUF];
    a->head = (a->head + n) % SMS_AY_BUF;
    a->count -= n;
    return n;
}

void sms_ay_save(const sms_ay *a, sms_ay_state *out)
{
    *out = a->s;
    out->psg.voltbl = NULL;
}

void sms_ay_restore(sms_ay *a, const sms_ay_state *in)
{
    a->s = *in;
    PSG_setVolumeMode(&a->s.psg, AY_AY3_8910);
    a->head = 0;
    a->count = 0;
}
