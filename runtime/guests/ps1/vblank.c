/**
 * @file vblank.c
 * @brief The vertical blank (ps1.h): once per frame the GPU's vertical
 * retrace raises I_STAT bit 0 (IRQ0) whether or not the display is on. A
 * frame is 263 lines of 3413 cycles of the NTSC video clock (53.693175 MHz,
 * 59.826 Hz); frame n ends at CPU cycle floor(n * 3413 * 263 * 33868800 /
 * 53693175) after attach, so no rounding accumulates.
 *
 * Facts: psx-spx "GPU Timings" (video clock, lines, refresh rate). The
 * oracle agrees: Mednafen makes 736.98 SPU samples per frame over 2700
 * frames (768 CPU cycles each), 59.839 Hz. inferred: the first retrace is a
 * whole frame after attach; PAL is not modeled.
 */
#include "ps1_int.h"

/** @brief The CPU cycle, from attach, at which frame n ends. */
static uint64_t frame_end(uint64_t n) { return n * 3413u * 263u * 33868800u / 53693175u; }

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    rl_ps1 *m = e->opaque;
    m->vblanks++;
    rl_ps1_irq_raise(m, RL_PS1_IRQ_VBLANK);
    if (m->vblank_hook)
        m->vblank_hook(m->vblank_user, m->vblanks);
    (void)when;
    rl_sched_post(s, e, m->vblank_base + frame_end(m->vblanks + 1));
}

void ps1_vblank_attach(rl_ps1 *m)
{
    if (!m->s)
        return;
    m->vblank_event.fire = fire;
    m->vblank_event.opaque = m;
    if (!rl_event_queued(&m->vblank_event))
    {
        m->vblank_base = ps1_now(m);
        rl_sched_post(m->s, &m->vblank_event, m->vblank_base + frame_end(1));
    }
}

uint64_t rl_ps1_vblanks(const rl_ps1 *m) { return m->vblanks; }

void rl_ps1_set_vblank_hook(rl_ps1 *m, void (*hook)(void *user, uint64_t count), void *user)
{
    m->vblank_hook = hook;
    m->vblank_user = user;
}
