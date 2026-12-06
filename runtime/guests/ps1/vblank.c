/**
 * @file vblank.c
 * @brief The vertical blank (ps1.h): once per frame the GPU's vertical
 * retrace raises I_STAT bit 0 (IRQ0) whether or not the display is on. A
 * frame is 263 lines of 3413 video cycles, a video cycle being 7/11 of a CPU
 * cycle (NTSC, 59.826 Hz), counted from reset.
 *
 * Facts: psx-spx "GPU Timings". inferred: the first retrace is a whole frame
 * after reset, and PAL is not modeled.
 */
#include "ps1_int.h"

enum { FRAME_CYCLES = 3413u * 263u * 7u / 11u };

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    rl_ps1 *m = e->opaque;
    m->vblanks++;
    rl_ps1_irq_raise(m, RL_PS1_IRQ_VBLANK);
    if (m->vblank_hook)
        m->vblank_hook(m->vblank_user, m->vblanks);
    rl_sched_post(s, e, when + FRAME_CYCLES);
}

void ps1_vblank_attach(rl_ps1 *m)
{
    if (!m->s)
        return;
    m->vblank_event.fire = fire;
    m->vblank_event.opaque = m;
    if (!rl_event_queued(&m->vblank_event))
        rl_sched_post(m->s, &m->vblank_event, ps1_now(m) + FRAME_CYCLES);
}

uint64_t rl_ps1_vblanks(const rl_ps1 *m) { return m->vblanks; }

void rl_ps1_set_vblank_hook(rl_ps1 *m, void (*hook)(void *user, uint64_t count), void *user)
{
    m->vblank_hook = hook;
    m->vblank_user = user;
}
