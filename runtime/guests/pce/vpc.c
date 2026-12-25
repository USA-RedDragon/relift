/**
 * @file vpc.c
 * @brief The HuC6202 VPC. Registers, port routing and mixing are ported
 * from ares pce/vdp/vpc.cpp and vpc.hpp (ISC, see NOTICE).
 *
 * Copyright (c) 2004-2025 ares team, Near et al. ISC license: see NOTICE.
 */
#include "vpc.h"

#include <stddef.h>

void pce_vpc_reset(pce_vpc *p, pce_vdc *vdc0, pce_vdc *vdc1)
{
    for (unsigned i = 0; i < 4; i++)
        p->settings[i] = (pce_vpc_setting){ .enable0 = 1, .enable1 = 0, .priority = 0 };
    p->window[0] = 0;
    p->window[1] = 0;
    p->select = 0;
    p->vdc[0] = vdc0;
    p->vdc[1] = vdc1;
}

pce_vdc *pce_vpc_target(const pce_vpc *p, uint32_t a)
{
    switch (a & 0x18u) {
    case 0x00:
        return p->vdc[0];
    case 0x10:
        return p->vdc[1];
    default:
        return NULL;
    }
}

static uint8_t pack(const pce_vpc_setting *s)
{
    return (uint8_t)((s->enable0 & 1) | (s->enable1 & 1) << 1 | (s->priority & 3) << 2);
}

static void unpack(pce_vpc_setting *s, uint8_t d)
{
    s->enable0 = d & 1;
    s->enable1 = (d >> 1) & 1;
    s->priority = (d >> 2) & 3;
}

uint8_t pce_vpc_read(pce_vpc *p, uint32_t a)
{
    a &= 0x1fu;
    if (a >= 0x18)
        return 0xff;
    pce_vdc *v = pce_vpc_target(p, a);
    if (v)
        return pce_vdc_read(v, (uint8_t)a);
    switch (a) {
    case 0x08:
        return (uint8_t)(pack(&p->settings[0]) | pack(&p->settings[1]) << 4);
    case 0x09:
        return (uint8_t)(pack(&p->settings[2]) | pack(&p->settings[3]) << 4);
    case 0x0a:
        return (uint8_t)p->window[0];
    case 0x0b:
        return (uint8_t)((p->window[0] >> 8) & 3);
    case 0x0c:
        return (uint8_t)p->window[1];
    case 0x0d:
        return (uint8_t)((p->window[1] >> 8) & 3);
    default:
        return 0;
    }
}

void pce_vpc_write(pce_vpc *p, uint32_t a, uint8_t d)
{
    a &= 0x1fu;
    if (a >= 0x18)
        return;
    pce_vdc *v = pce_vpc_target(p, a);
    if (v) {
        pce_vdc_write(v, (uint8_t)a, d);
        return;
    }
    switch (a) {
    case 0x08:
        unpack(&p->settings[0], d);
        unpack(&p->settings[1], (uint8_t)(d >> 4));
        return;
    case 0x09:
        unpack(&p->settings[2], d);
        unpack(&p->settings[3], (uint8_t)(d >> 4));
        return;
    case 0x0a:
        p->window[0] = (uint16_t)((p->window[0] & 0x300u) | d);
        return;
    case 0x0b:
        p->window[0] = (uint16_t)((p->window[0] & 0xffu) | (uint16_t)(d & 3) << 8);
        return;
    case 0x0c:
        p->window[1] = (uint16_t)((p->window[1] & 0x300u) | d);
        return;
    case 0x0d:
        p->window[1] = (uint16_t)((p->window[1] & 0xffu) | (uint16_t)(d & 3) << 8);
        return;
    case 0x0e:
        p->select = d & 1;
        return;
    default:
        return;
    }
}

void pce_vpc_store(pce_vpc *p, uint8_t port, uint8_t d) { pce_vdc_write(p->vdc[p->select & 1], port, d); }

static int covers(uint16_t window, uint32_t dot) { return window >= 64 && (uint32_t)(window - 64u) >= dot / 2u; }

uint16_t pce_vpc_mix(void *vpc, uint32_t dot, uint16_t out0, uint16_t out1)
{
    const pce_vpc *p = vpc;
    unsigned mode = (unsigned)!covers(p->window[0], dot) | (unsigned)!covers(p->window[1], dot) << 1;
    const pce_vpc_setting *s = &p->settings[mode];
    int on0 = s->enable0 && (out0 & 0x0fu);
    int on1 = s->enable1 && (out1 & 0x0fu);
    int sp0 = on0 && (out0 & PCE_VDC_OUT_SPRITE);
    int bg0 = on0 && !(out0 & PCE_VDC_OUT_SPRITE);
    int sp1 = on1 && (out1 & PCE_VDC_OUT_SPRITE);
    int bg1 = on1 && !(out1 & PCE_VDC_OUT_SPRITE);
    switch (s->priority) {
    case 1:
        if (sp0)
            return out0;
        if (sp1)
            return out1;
        if (bg0)
            return out0;
        if (bg1)
            return out1;
        return 0;
    case 2:
        if (bg0)
            return out0;
        if (sp1)
            return out1;
        if (bg1)
            return out1;
        if (sp0)
            return out0;
        return 0;
    default:
        if (on0)
            return out0;
        if (on1)
            return out1;
        return 0;
    }
}
