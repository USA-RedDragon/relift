/**
 * @file vce.c
 * @brief The HuC6260 VCE. Ported from ares pce/vdp/vce.cpp and color.cpp
 * (ISC, see NOTICE); the gray conversion is relift's integer form.
 *
 * Copyright (c) 2004-2025 ares team, Near et al. ISC license: see NOTICE.
 */
#include "vce.h"

#include <string.h>

void pce_vce_reset(pce_vce *v)
{
    memset(v, 0, sizeof *v);
    v->clock = 4;
}

uint8_t pce_vce_read(pce_vce *v, uint8_t a)
{
    a &= 7;
    if (a == 4)
        return (uint8_t)v->cram[v->address];
    if (a == 5) {
        uint8_t d = (uint8_t)(0xfeu | (v->cram[v->address] >> 8 & 1u));
        v->address = (v->address + 1) & 0x1ffu;
        return d;
    }
    return 0xff;
}

void pce_vce_write(pce_vce *v, uint8_t a, uint8_t d)
{
    switch (a & 7) {
    case 0:
        v->clock = (uint8_t)((d & 3) == 0 ? 4 : (d & 3) == 1 ? 3 : 2);
        v->extra_line = (d >> 2) & 1;
        v->grayscale = (d >> 7) & 1;
        return;
    case 2:
        v->address = (uint16_t)((v->address & 0x100u) | d);
        return;
    case 3:
        v->address = (uint16_t)((v->address & 0xffu) | (d & 1u) << 8);
        return;
    case 4:
        v->cram[v->address] = (uint16_t)((v->cram[v->address] & 0x100u) | d);
        return;
    case 5:
        v->cram[v->address] = (uint16_t)((v->cram[v->address] & 0xffu) | (d & 1u) << 8);
        v->address = (v->address + 1) & 0x1ffu;
        return;
    default:
        return;
    }
}

uint32_t pce_vce_rgb(uint16_t grb, int grayscale)
{
    uint32_t b = (grb & 7u) * 255u / 7u;
    uint32_t r = (grb >> 3 & 7u) * 255u / 7u;
    uint32_t g = (grb >> 6 & 7u) * 255u / 7u;
    if (grayscale) {
        uint32_t l = (r * 2126u + g * 7152u + b * 722u) / 10000u;
        return l << 16 | l << 8 | l;
    }
    return r << 16 | g << 8 | b;
}

uint32_t pce_vce_color(const pce_vce *v, uint16_t output) { return pce_vce_rgb(v->cram[output & 0x1ffu], v->grayscale); }
