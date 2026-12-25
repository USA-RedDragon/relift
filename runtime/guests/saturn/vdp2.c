/**
 * @file vdp2.c
 * @brief The VDP2's screen timing and register file: line and H-blank events
 * on the scheduler that raise the SCU's V-blank-in, V-blank-out and
 * H-blank-in sources (and drive the slave SH-2's blanking IRL inputs), with
 * TVSTAT, HCNT and VCNT read from the beam position; every other register is
 * stored (no rendering yet).
 *
 * Fresh C from the VDP2 User's Manual ST-058-R2 (TVMD, TVSTAT, HCNT, VCNT)
 * and the SCU manual's blanking interrupts. A dot is four SH-2 clocks; a
 * line is 427 dots in 320 mode or 455 in 352 mode (SMPC DOTSEL); a frame is
 * 263 lines (NTSC) or 313 (PAL). The display area is 320 or 352 dots
 * (TVMD HRESO, high resolution counted in the same four-clock dots) by 224,
 * 240 or 256 lines (VRESO). Line 0 starts the display (V-blank-out);
 * V-blank-in starts the first line past the display; H-blank-in comes at the
 * end of each line's display area. HCNT and VCNT read the live beam (no
 * external latch), HCNT in the normal modes' two-dot units.
 */
#include "saturn_int.h"

enum {
    TVMD = 0x000,
    TVSTAT = 0x004,
    HCNT = 0x008,
    VCNT = 0x00A,
};

void sat_vdp2_reset(rl_saturn *m)
{
    sat_vdp2 *v = &m->vdp2;
    sat_event a = v->line_ev, b = v->hblank_ev;
    *v = (sat_vdp2){0};
    v->line_ev = a;
    v->hblank_ev = b;
    v->dots = RL_SATURN_DOTS_320;
}

static uint32_t lines(const rl_saturn *m) { return m->cfg.pal ? RL_SATURN_LINES_PAL : RL_SATURN_LINES_NTSC; }

uint32_t sat_vdp2_vdisp(const rl_saturn *m)
{
    switch (m->vdp2.regs[TVMD >> 1] >> 4 & 3u) {
    case 1:
        return 240;
    case 2:
    case 3:
        return 256;
    default:
        return 224;
    }
}

uint32_t sat_vdp2_hdisp(const rl_saturn *m) { return m->vdp2.regs[TVMD >> 1] & 1u ? 352u : 320u; }

void sat_vdp2_clock(rl_saturn *m) { m->vdp2.dots = m->smpc.dotsel352 ? RL_SATURN_DOTS_352 : RL_SATURN_DOTS_320; }

static void beam(rl_saturn *m, uint64_t now, uint32_t *line, uint32_t *dot)
{
    sat_vdp2 *v = &m->vdp2;
    uint64_t d = now > v->line_start ? (now - v->line_start) / RL_SATURN_CLOCKS_PER_DOT : 0;
    *line = v->line;
    *dot = d < v->dots ? (uint32_t)d : v->dots - 1u;
}

void rl_saturn_beam(rl_saturn *m, unsigned cpu, uint32_t *line, uint32_t *dot)
{
    uint64_t now = sat_now(m, cpu);
    if (m->sched)
        rl_sched_sync(m->sched, rl_device_bit(&m->d_vdp2.dev), now);
    beam(m, now, line, dot);
}

static void hblank_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_saturn *m = ((sat_event *)e->opaque)->m;
    sat_scu_raise(m, SCU_HBLANK_IN, when);
    sat_slave_irl(m, (uint8_t)(m->slave_irl | 2u), when);
    sat_scu_hblank(m, when);
}

static void line_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    rl_saturn *m = ((sat_event *)e->opaque)->m;
    sat_vdp2 *v = &m->vdp2;
    v->line++;
    v->line_start = when;
    uint8_t irl = (uint8_t)(m->slave_irl & ~2u);
    if (v->line >= lines(m)) {
        v->line = 0;
        v->frames++;
        irl &= (uint8_t)~1u;
        sat_slave_irl(m, irl, when);
        sat_scu_vblank_out(m, when);
        sat_scu_raise(m, SCU_VBLANK_OUT, when);
    } else if (v->line == sat_vdp2_vdisp(m)) {
        irl |= 1u;
        sat_slave_irl(m, irl, when);
        sat_scu_raise(m, SCU_VBLANK_IN, when);
    } else {
        sat_slave_irl(m, irl, when);
    }
    sat_vdp2_clock(m);
    rl_sched_post(s, &v->hblank_ev.ev, when + (uint64_t)sat_vdp2_hdisp(m) * RL_SATURN_CLOCKS_PER_DOT);
    rl_sched_post(s, &v->line_ev.ev, when + (uint64_t)v->dots * RL_SATURN_CLOCKS_PER_DOT);
}

uint32_t sat_vdp2_read(rl_saturn *m, uint32_t off, uint32_t size, uint64_t now)
{
    if (size == 4)
        return sat_vdp2_read(m, off & ~3u, 2, now) << 16 | sat_vdp2_read(m, (off & ~3u) + 2u, 2, now);
    uint32_t r = off & 0x1FEu, v;
    uint32_t line, dot;
    beam(m, now, &line, &dot);
    switch (r) {
    case TVSTAT:
        v = (m->vdp2.exltfg ? 0x200u : 0) | (line >= sat_vdp2_vdisp(m) ? 8u : 0) | (dot >= sat_vdp2_hdisp(m) ? 4u : 0) |
            2u | (m->cfg.pal ? 1u : 0);
        m->vdp2.exltfg = false;
        break;
    case HCNT:
        v = (dot << 1) & 0x3FFu;
        break;
    case VCNT:
        v = line & 0x3FFu;
        break;
    default:
        v = m->vdp2.regs[r >> 1];
        break;
    }
    return size == 1 ? (off & 1u ? v & 0xFFu : v >> 8) : v;
}

void sat_vdp2_write(rl_saturn *m, uint32_t off, uint32_t size, uint32_t v, uint64_t now)
{
    if (size == 1) {
        m->width_drops++;
        return;
    }
    if (size == 4) {
        sat_vdp2_write(m, off & ~3u, 2, v >> 16, now);
        sat_vdp2_write(m, (off & ~3u) + 2u, 2, v & 0xFFFFu, now);
        return;
    }
    uint32_t r = off & 0x1FEu;
    if (r == TVSTAT || r == HCNT || r == VCNT)
        return;
    m->vdp2.regs[r >> 1] = (uint16_t)v;
}

void sat_vdp2_stop(rl_saturn *m)
{
    if (!m->sched)
        return;
    rl_sched_cancel(m->sched, &m->vdp2.line_ev.ev);
    rl_sched_cancel(m->sched, &m->vdp2.hblank_ev.ev);
}

int sat_vdp2_attach(rl_saturn *m)
{
    sat_vdp2 *v = &m->vdp2;
    v->line_ev = (sat_event){.ev = {.fire = line_fire, .dev = &m->d_vdp2.dev}, .m = m};
    v->line_ev.ev.opaque = &v->line_ev;
    v->hblank_ev = (sat_event){.ev = {.fire = hblank_fire, .dev = &m->d_vdp2.dev}, .m = m};
    v->hblank_ev.ev.opaque = &v->hblank_ev;
    v->line = 0;
    v->line_start = rl_sched_time(m->sched);
    sat_vdp2_clock(m);
    rl_sched_post(m->sched, &v->hblank_ev.ev, v->line_start + (uint64_t)sat_vdp2_hdisp(m) * RL_SATURN_CLOCKS_PER_DOT);
    rl_sched_post(m->sched, &v->line_ev.ev, v->line_start + (uint64_t)v->dots * RL_SATURN_CLOCKS_PER_DOT);
    return 0;
}
