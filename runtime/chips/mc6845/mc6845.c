/**
 * @file mc6845.c
 * @brief The MC6845 CRTC (HD6845S variant), ported from MAME src/devices/video/mc6845.cpp.
 *
 * MAME's timers become expiry times in the state, fired in time order by the
 * catch-up loop; the HD6845S variant's parameters are fixed (display start
 * readable, vertical sync width, raster adjust 1 and 2, a cursor that does
 * not wrap). It carries this notice:
 *
 * Copyright (c) Wilbert Pol, Nigel Barnes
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
#include "mc6845.h"

#include <string.h>

#define NEVER RL_MC6845_NEVER
#define SYNC_AND_VIDEO(s) (((s)->mode & 0x03) == 3)
#define INTERLACE_ADJUST 2
#define NONINTERLACE_ADJUST 1

static unsigned raster_adjust(const rl_mc6845_state *s) { return SYNC_AND_VIDEO(s) ? INTERLACE_ADJUST : NONINTERLACE_ADJUST; }

static unsigned de_skew(const rl_mc6845_state *s)
{
    unsigned k = (s->mode >> 4) & 3;
    return k == 3 ? 0 : k;
}

static int cursor_skew(const rl_mc6845_state *s)
{
    unsigned k = (s->mode >> 6) & 3;
    return k == 3 ? -1 : (int)k;
}

static bool parameters_valid(const rl_mc6845_state *s)
{
    unsigned char_height = s->max_ras + NONINTERLACE_ADJUST;
    if (SYNC_AND_VIDEO(s))
        char_height = s->max_ras + INTERLACE_ADJUST;
    unsigned vert_total = (s->vtotal + 1u) * char_height + s->vadj;
    unsigned horiz_total = s->htotal + 1u;
    if (s->hdisp == 0 || s->vdisp == 0)
        return false;
    if (s->hdisp > horiz_total || s->hsync_pos > horiz_total)
        return false;
    return s->vdisp * char_height <= vert_total;
}

static void set_de(rl_mc6845 *c, uint64_t time, bool level)
{
    if (c->s.de != level) {
        c->s.de = level;
        if (c->out_de)
            c->out_de(c->ctx, time, level);
    }
}

static void set_hsync(rl_mc6845 *c, uint64_t time, bool level)
{
    if (c->s.hsync != level) {
        c->s.hsync = level;
        if (c->out_hsync)
            c->out_hsync(c->ctx, time, level);
    }
}

static void set_vsync(rl_mc6845 *c, uint64_t time, bool level)
{
    if (c->s.vsync != level) {
        c->s.vsync = level;
        if (c->out_vsync)
            c->out_vsync(c->ctx, time, level);
    }
}

static void set_cur(rl_mc6845 *c, uint64_t time, bool level)
{
    if (c->s.cur != level) {
        c->s.cur = level;
        if (c->out_cursor)
            c->out_cursor(c->ctx, time, level);
    }
}

static bool match_line(rl_mc6845_state *s)
{
    if (s->line_counter == s->vdisp)
        s->line_enable_ff = false;
    if (s->line_counter == s->vsync_pos) {
        s->vsync_width_counter = 0;
        s->vsync_ff = true;
        return true;
    }
    return false;
}

static bool check_cursor_visible(const rl_mc6845_state *s, uint16_t ra, uint16_t line_addr)
{
    if (!s->cursor_state)
        return false;
    if (s->cursor_addr < line_addr || s->cursor_addr >= line_addr + s->hdisp)
        return false;
    uint16_t cursor_start = s->cur_start & 0x1f;
    uint16_t max_ras = (uint16_t)(s->max_ras + raster_adjust(s) - 1);
    if (cursor_start > max_ras || cursor_start > s->cur_end)
        return false;
    return ra >= cursor_start && ra <= s->cur_end;
}

static bool cpc_type(const rl_mc6845_state *s, unsigned lo, unsigned hi)
{
    return s->cpc && s->type >= lo && s->type <= hi;
}

static bool is_row_end(const rl_mc6845_state *s)
{
    if (cpc_type(s, 3, 4)) {
        if (s->adjust_active)
            return false;
        if (!(s->interlace_fields && SYNC_AND_VIDEO(s)))
            return s->raster >= s->max_ras;
    }
    if (s->interlace_fields && SYNC_AND_VIDEO(s))
        return s->raster >= s->max_ras;
    return s->raster == s->max_ras + raster_adjust(s) - 1;
}

static void update_cursor_state(rl_mc6845_state *s)
{
    uint8_t last = s->cursor_blink;
    s->cursor_blink = (uint8_t)(s->cursor_blink + 1);
    switch (s->cur_start & 0x60) {
    case 0x00: s->cursor_state = true; break;
    case 0x40:
        if ((last & 0x10) != (s->cursor_blink & 0x10))
            s->cursor_state = !s->cursor_state;
        break;
    case 0x60:
        if ((last & 0x20) != (s->cursor_blink & 0x20))
            s->cursor_state = !s->cursor_state;
        break;
    default: s->cursor_state = false; break;
    }
}

static void line_tick(rl_mc6845 *c)
{
    rl_mc6845_state *s = &c->s;
    uint64_t t = s->now;
    uint64_t div = s->div;
    bool new_vsync = s->vsync;
    bool frame_start = false;

    s->line_start = t;
    s->cursor_x = -1;

    if (s->vsync_ff) {
        uint8_t vsync_width = cpc_type(s, 1, 2) ? 0 : (s->sync_width >> 4) & 0x0f;
        s->vsync_width_counter = (s->vsync_width_counter + 1) & 0x0f;
        if (s->vsync_width_counter == vsync_width) {
            s->vsync_ff = false;
            new_vsync = false;
        }
    }

    bool field_raster = s->interlace_fields && SYNC_AND_VIDEO(s);

    if (is_row_end(s)) {
        if (s->line_counter == s->vtotal) {
            s->adjust_counter = 0;
            s->adjust_active = true;
        }
        bool held = cpc_type(s, 3, 4) && s->adjust_active &&
                    s->vadj + (field_raster && s->field ? 1u : 0u) > 0;
        s->raster = field_raster ? s->field : 0;
        s->line_address = (uint16_t)((s->line_address + s->hdisp) & 0x3fff);
        if (!held) {
            s->line_counter = (s->line_counter + 1) & 0x7f;
            if (match_line(s))
                new_vsync = true;
        }
    } else {
        s->raster = (s->raster + (field_raster ? 2 : 1)) & 0x1f;
    }

    if (s->adjust_active) {
        unsigned adjust_limit = s->vadj + (field_raster && s->field ? 1u : 0u);
        bool adjust_done = cpc_type(s, 3, 4) ? s->adjust_counter >= adjust_limit : s->adjust_counter == adjust_limit;
        if (adjust_done) {
            s->adjust_active = false;
            s->field = field_raster ? (s->field ^ 1) : 0;
            s->raster = s->field;
            s->line_counter = 0;
            s->line_address = s->disp_start;
            s->line_enable_ff = true;
            if (match_line(s))
                new_vsync = true;
            update_cursor_state(s);
            frame_start = true;
        } else {
            s->adjust_counter = (s->adjust_counter + 1) & 0x1f;
        }
    }

    if (cpc_type(s, 1, 1) && s->line_counter == 0 && !s->adjust_active)
        s->line_address = s->disp_start;
    if (cpc_type(s, 0, 2) && s->line_counter == s->vdisp)
        s->line_enable_ff = false;

    unsigned skew = de_skew(s);
    if (s->line_enable_ff) {
        s->de_off_expire = t + (uint64_t)(s->hdisp + skew) * div;
        if (skew)
            s->de_on_expire = t + (uint64_t)skew * div;
        if (check_cursor_visible(s, s->raster, s->line_address)) {
            int cskew = cursor_skew(s);
            s->cursor_x = (int16_t)(s->cursor_addr - s->line_address);
            if (cskew >= 0)
                s->cur_on_expire = t + (uint64_t)(s->cursor_x + cskew) * div;
        }
    }

    s->row_end = is_row_end(s);
    s->hsync_on_expire = t + (uint64_t)(s->hsync_pos + (cpc_type(s, 3, 4) ? 1u : 0u)) * div;
    s->line_expire = t + (uint64_t)(s->htotal + 1u) * div;

    set_vsync(c, t, new_vsync);
    if (s->line_enable_ff) {
        if (!skew)
            set_de(c, t, true);
    } else {
        set_de(c, t, false);
    }

    if (c->on_line) {
        rl_mc6845_line line = {
            .time = t,
            .ma = s->line_address,
            .ra = s->raster,
            .display = s->line_enable_ff,
            .chars = s->hdisp,
            .cursor_x = s->cursor_x,
            .frame_start = frame_start,
            .vsync = s->vsync,
        };
        c->on_line(c->ctx, &line);
    }
}

static void maybe_start(rl_mc6845 *c)
{
    rl_mc6845_state *s = &c->s;
    if (!s->started && (s->cpc || parameters_valid(s))) {
        s->started = true;
        s->line_start = s->now;
        s->line_expire = s->now + (uint64_t)(s->htotal + 1u) * s->div;
    }
}

void rl_mc6845_reset(rl_mc6845 *c)
{
    rl_mc6845_state *s = &c->s;
    memset(s, 0, sizeof *s);
    s->div = 1;
    s->htotal = 0xff;
    s->max_ras = 0x1f;
    s->vtotal = 0x7f;
    s->hsync_pos = 1;
    s->vsync_pos = 0;
    s->sync_width = 1;
    s->cursor_x = -1;
    s->interlace_fields = true;
    s->line_expire = s->de_on_expire = s->de_off_expire = NEVER;
    s->cur_on_expire = s->cur_off_expire = NEVER;
    s->hsync_on_expire = s->hsync_off_expire = s->lp_expire = NEVER;
}

uint64_t rl_mc6845_next_event(const rl_mc6845 *c)
{
    const rl_mc6845_state *s = &c->s;
    uint64_t m = s->line_expire;
    const uint64_t e[] = { s->de_on_expire, s->de_off_expire, s->cur_on_expire, s->cur_off_expire,
                           s->hsync_on_expire, s->hsync_off_expire, s->lp_expire };
    for (unsigned i = 0; i < sizeof e / sizeof e[0]; i++)
        if (e[i] < m)
            m = e[i];
    return m;
}

void rl_mc6845_catch_up(rl_mc6845 *c, uint64_t until)
{
    rl_mc6845_state *s = &c->s;
    if (until < s->now)
        return;
    for (;;) {
        uint64_t *slots[8] = { &s->line_expire, &s->de_on_expire, &s->de_off_expire, &s->cur_on_expire,
                               &s->cur_off_expire, &s->hsync_on_expire, &s->hsync_off_expire, &s->lp_expire };
        int which = 0;
        uint64_t m = *slots[0];
        for (int i = 1; i < 8; i++) {
            if (*slots[i] < m) {
                m = *slots[i];
                which = i;
            }
        }
        if (m == NEVER || m > until)
            break;
        if (m > s->now)
            s->now = m;
        *slots[which] = NEVER;
        switch (which) {
        case 0: line_tick(c); break;
        case 1: set_de(c, m, true); break;
        case 2: set_de(c, m, false); break;
        case 3:
            set_cur(c, m, true);
            s->cur_off_expire = m + s->div;
            break;
        case 4: set_cur(c, m, false); break;
        case 5: {
            uint8_t width = (s->sync_width & 0x0f) ? (s->sync_width & 0x0f) : 0x10;
            if (!(s->sync_width & 0x0f) && cpc_type(s, 0, 1))
                break;
            set_hsync(c, m, true);
            s->hsync_off_expire = m + (uint64_t)width * s->div;
            break;
        }
        case 6: set_hsync(c, m, false); break;
        default: {
            uint64_t chars = (m - s->line_start) / s->div;
            s->lp_addr = (uint16_t)((s->line_address + chars) & 0x3fff);
            s->lp_latched = true;
            break;
        }
        }
    }
    s->now = until;
}

void rl_mc6845_set_type(rl_mc6845 *c, uint64_t time, uint8_t type)
{
    rl_mc6845_catch_up(c, time);
    c->s.cpc = true;
    c->s.type = type > RL_MC6845_TYPE_4 ? RL_MC6845_TYPE_4 : type;
    maybe_start(c);
}

static void retime_line(rl_mc6845_state *s)
{
    uint64_t hcc = (s->now - s->line_start) / s->div;
    uint64_t end;
    if (s->type >= 3) {
        end = (hcc > s->htotal ? hcc : s->htotal) + 1u;
    } else {
        uint64_t phase = hcc & 0xff;
        uint64_t whole = hcc - phase;
        end = whole + (phase > s->htotal ? 256u : 0u) + s->htotal + 1u;
    }
    s->line_expire = s->line_start + end * s->div;
}

void rl_mc6845_set_div(rl_mc6845 *c, uint64_t time, uint8_t div)
{
    rl_mc6845_catch_up(c, time);
    rl_mc6845_state *s = &c->s;
    if (div == s->div || div == 0)
        return;
    uint64_t chars = (s->now - s->line_start) / s->div;
    uint64_t *slots[8] = { &s->line_expire, &s->de_on_expire, &s->de_off_expire, &s->cur_on_expire,
                           &s->cur_off_expire, &s->hsync_on_expire, &s->hsync_off_expire, &s->lp_expire };
    for (int i = 0; i < 8; i++) {
        if (*slots[i] != NEVER) {
            uint64_t left = (*slots[i] - s->now + s->div - 1) / s->div;
            *slots[i] = s->now + left * div;
        }
    }
    s->line_start = s->now - chars * div;
    s->div = div;
}

void rl_mc6845_write_addr(rl_mc6845 *c, uint64_t time, uint8_t data)
{
    rl_mc6845_catch_up(c, time);
    c->s.addr = data & 0x1f;
}

void rl_mc6845_write_reg(rl_mc6845 *c, uint64_t time, uint8_t data)
{
    rl_mc6845_catch_up(c, time);
    rl_mc6845_state *s = &c->s;
    switch (s->addr) {
    case 0x00:
        s->htotal = data;
        if (s->cpc && s->started && s->line_expire != NEVER)
            retime_line(s);
        break;
    case 0x01: s->hdisp = data; break;
    case 0x02: s->hsync_pos = data; break;
    case 0x03: s->sync_width = data; break;
    case 0x04: s->vtotal = data & 0x7f; break;
    case 0x05: s->vadj = data & 0x1f; break;
    case 0x06: s->vdisp = data & 0x7f; break;
    case 0x07: s->vsync_pos = data & 0x7f; break;
    case 0x08: s->mode = !s->cpc ? data : cpc_type(s, 1, 2) ? (data & 0x03) : (data & 0xf3); break;
    case 0x09: s->max_ras = data & 0x1f; break;
    case 0x0a: s->cur_start = data & 0x7f; break;
    case 0x0b: s->cur_end = data & 0x1f; break;
    case 0x0c: s->disp_start = (uint16_t)(((data & 0x3f) << 8) | (s->disp_start & 0x00ff)); break;
    case 0x0d: s->disp_start = (uint16_t)((s->disp_start & 0xff00) | data); break;
    case 0x0e: s->cursor_addr = (uint16_t)(((data & 0x3f) << 8) | (s->cursor_addr & 0x00ff)); break;
    case 0x0f: s->cursor_addr = (uint16_t)((s->cursor_addr & 0xff00) | data); break;
    default: break;
    }
    maybe_start(c);
}

static uint8_t read_asic_status(const rl_mc6845_state *s, bool second)
{
    uint64_t hcc = s->started ? (s->now - s->line_start) / s->div : 0;
    bool at_total = hcc == s->htotal;
    bool last_ras = s->raster == s->max_ras;
    unsigned width = (s->sync_width & 0x0f) ? (s->sync_width & 0x0f) : 16u;
    unsigned v = 0;
    if (!second) {
        v |= at_total ? 0x01u : 0u;
        v |= hcc != (uint64_t)(s->htotal / 2u) ? 0x02u : 0u;
        v |= !(s->htotal >= s->hdisp && hcc + 1u == s->hdisp) ? 0x04u : 0u;
        v |= hcc != s->hsync_pos ? 0x08u : 0u;
        v |= hcc != (uint64_t)s->hsync_pos + width ? 0x10u : 0u;
        v |= 0x40u;
    } else {
        bool last = last_ras && at_total;
        v |= !(last && s->line_counter == s->vtotal) ? 0x01u : 0u;
        v |= !(last && s->line_counter + 1u == s->vdisp) ? 0x02u : 0u;
        v |= !(last && s->line_counter + 1u == s->vsync_pos) ? 0x04u : 0u;
        v |= ((s->cursor_blink >> 4) & 1u) ? 0x08u : 0u;
        v |= 0x10u;
        v |= !last_ras ? 0x20u : 0u;
        v |= (last || (s->raster == 0 && hcc < s->htotal)) ? 0x80u : 0u;
    }
    return (uint8_t)v;
}

static uint8_t read_selected(rl_mc6845_state *s, unsigned n)
{
    switch (n) {
    case 0x0a: return read_asic_status(s, false);
    case 0x0b: return read_asic_status(s, true);
    case 0x0c: return (uint8_t)(s->disp_start >> 8);
    case 0x0d: return (uint8_t)s->disp_start;
    case 0x0e: return (uint8_t)(s->cursor_addr >> 8);
    case 0x0f: return (uint8_t)s->cursor_addr;
    case 0x10:
        s->lp_latched = false;
        return (uint8_t)(s->lp_addr >> 8);
    case 0x11:
        s->lp_latched = false;
        return (uint8_t)s->lp_addr;
    default: return 0;
    }
}

uint8_t rl_mc6845_read_reg(rl_mc6845 *c, uint64_t time)
{
    rl_mc6845_catch_up(c, time);
    rl_mc6845_state *s = &c->s;
    if (!s->cpc)
        return (s->addr >= 0x0c && s->addr <= 0x11) ? read_selected(s, s->addr) : 0;
    switch (s->type) {
    case RL_MC6845_TYPE_0:
        return (s->addr >= 0x0c && s->addr <= 0x11) ? read_selected(s, s->addr) : 0;
    case RL_MC6845_TYPE_1:
        if (s->addr == 0x1f)
            return 0xff;
        return (s->addr >= 0x0e && s->addr <= 0x11) ? read_selected(s, s->addr) : 0;
    case RL_MC6845_TYPE_2:
        return (s->addr >= 0x0e && s->addr <= 0x11) ? read_selected(s, s->addr) : 0;
    default: {
        static const uint8_t map[8] = { 0x10, 0x11, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f };
        return read_selected(s, map[s->addr & 7]);
    }
    }
}

uint8_t rl_mc6845_read_status(rl_mc6845 *c, uint64_t time)
{
    rl_mc6845_catch_up(c, time);
    rl_mc6845_state *s = &c->s;
    if (!s->cpc)
        return 0;
    switch (s->type) {
    case RL_MC6845_TYPE_1: return (uint8_t)((s->lp_latched ? 0x40 : 0) | (s->line_enable_ff ? 0 : 0x20));
    case RL_MC6845_TYPE_0:
    case RL_MC6845_TYPE_2: return 0xff;
    default: return rl_mc6845_read_reg(c, time);
    }
}

void rl_mc6845_lpen(rl_mc6845 *c, uint64_t time, bool level)
{
    rl_mc6845_catch_up(c, time);
    if (level)
        c->s.lp_expire = time + c->s.div;
}

uint16_t rl_mc6845_ma(rl_mc6845 *c, uint64_t time)
{
    rl_mc6845_catch_up(c, time);
    uint64_t chars = c->s.started ? (c->s.now - c->s.line_start) / c->s.div : 0;
    return (uint16_t)((c->s.line_address + chars) & 0x3fff);
}

uint8_t rl_mc6845_ra(rl_mc6845 *c, uint64_t time)
{
    rl_mc6845_catch_up(c, time);
    return c->s.raster;
}

unsigned rl_mc6845_frame_lines(const rl_mc6845 *c)
{
    const rl_mc6845_state *s = &c->s;
    return (s->vtotal + 1u) * (s->max_ras + 1u) + s->vadj;
}
