/**
 * @file video.c
 * @brief The line and frame loop of the PC Engine video, in catch-up form.
 * The loop follows ares pce/vdp/vdp.cpp (ISC, see NOTICE).
 *
 * Copyright (c) 2004-2025 ares team, Near et al. ISC license: see NOTICE.
 */
#include "video.h"

#include <string.h>

static void start_line(pce_video *v)
{
    for (unsigned i = 0; i < v->vdc_count; i++) {
        pce_vdc_hsync(v->vdc[i]);
        if (v->vcounter == 0)
            pce_vdc_vsync(v->vdc[i]);
    }
    v->x = 0;
}

void pce_video_reset(pce_video *v, pce_vdc *vdc0)
{
    memset(v, 0, sizeof *v);
    pce_vce_reset(&v->vce);
    pce_vdc_reset(vdc0);
    v->vdc[0] = vdc0;
    v->vdc_count = 1;
    start_line(v);
}

void pce_video_attach_second(pce_video *v, pce_vdc *vdc1, pce_video_mixer *mix, void *opaque)
{
    pce_vdc_reset(vdc1);
    v->vdc[1] = vdc1;
    v->mix = mix;
    v->mix_opaque = opaque;
    v->vdc_count = vdc1 && mix ? 2 : 1;
    if (v->vdc_count == 2 && v->hcounter == 0) {
        pce_vdc_hsync(vdc1);
        if (v->vcounter == 0)
            pce_vdc_vsync(vdc1);
    }
}

static void dot(pce_video *v, uint32_t clk)
{
    pce_vdc *d0 = v->vdc[0];
    int shown = d0->vstate == PCE_VDC_VDW && d0->hstate == PCE_VDC_HDW;
    uint16_t out = pce_vdc_hclock(d0);
    if (v->vdc_count == 2)
        out = v->mix(v->mix_opaque, v->hcounter, out, pce_vdc_hclock(v->vdc[1]));
    if (shown && v->x < PCE_FB_WIDTH) {
        v->line[v->x] = out;
        if (v->y < PCE_FB_LINES)
            v->fb[v->y][v->x] = pce_vce_color(&v->vce, out);
        v->x++;
    }
    for (unsigned i = 0; i < v->vdc_count; i++)
        pce_vdc_dma_step(v->vdc[i], clk);
}

static void end_line(pce_video *v, uint32_t clk)
{
    for (unsigned i = 0; i < v->vdc_count; i++) {
        pce_vdc_dma_step(v->vdc[i], clk);
        pce_vdc_vclock(v->vdc[i]);
    }
    if (v->x) {
        v->width = v->x;
        v->y++;
    }
    v->hcounter = 0;
    if (++v->vcounter >= PCE_FRAME_LINES + v->vce.extra_line) {
        v->vcounter = 0;
        v->height = v->y < PCE_FB_LINES ? v->y : PCE_FB_LINES;
        v->y = 0;
        v->frames++;
    }
    start_line(v);
}

void pce_video_run(pce_video *v, uint64_t now)
{
    for (;;) {
        if (v->hcounter <= PCE_LINE_LAST_DOT) {
            uint32_t clk = v->vce.clock;
            if (v->time + clk > now)
                return;
            dot(v, clk);
            v->hcounter += clk;
            v->time += clk;
        } else {
            uint32_t clk = PCE_LINE_CLOCKS - v->hcounter;
            if (v->time + clk > now)
                return;
            end_line(v, clk);
            v->time += clk;
        }
    }
}

int pce_video_irq(const pce_video *v)
{
    int line = 0;
    for (unsigned i = 0; i < v->vdc_count; i++)
        line |= pce_vdc_irq(v->vdc[i]);
    return line;
}

static uint64_t vdc_event(const pce_video *v, const pce_vdc *d)
{
    uint32_t clk = v->vce.clock;
    uint64_t line_start = v->time - v->hcounter;
    uint64_t best = line_start + PCE_LINE_CLOCKS;
    if (pce_vdc_dma_busy(d) || (d->sp_enable && (d->irq_enable & PCE_VDC_SR_CR)))
        return v->time + (v->hcounter <= PCE_LINE_LAST_DOT ? clk : PCE_LINE_CLOCKS - v->hcounter);
    uint32_t hds = d->l_hds > 2 ? d->l_hds : 2;
    uint32_t dots[2] = { hds, hds + d->l_hdw - 4u };
    uint8_t needs[2] = { PCE_VDC_SR_OR, PCE_VDC_SR_RR };
    for (unsigned i = 0; i < 2; i++) {
        if (!(d->irq_enable & needs[i]) || (i == 0 && !d->sp_enable))
            continue;
        uint64_t t = line_start + (uint64_t)dots[i] * clk;
        if (t > v->time && dots[i] * clk <= PCE_LINE_LAST_DOT + clk && t < best)
            best = t;
    }
    return best;
}

uint64_t pce_video_next_event(const pce_video *v)
{
    uint64_t best = UINT64_MAX;
    for (unsigned i = 0; i < v->vdc_count; i++) {
        uint64_t t = vdc_event(v, v->vdc[i]);
        if (t < best)
            best = t;
    }
    return best;
}
