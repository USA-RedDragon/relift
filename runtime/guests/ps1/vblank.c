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
 * whole frame after attach; PAL runs 314 lines of 3406 cycles at 53.203425 MHz (50.0 Hz); a mode change restarts the frame count from the next retrace.
 */
#include "ps1_int.h"

#define CPU_HZ 33868800ull

/* Video clock arithmetic for the display mode in GPUSTAT (gpu.c): bit 20 is PAL, bits 16-18 the horizontal resolution (bit 16: 368 wide). */
uint64_t ps1_video_hz(const rl_ps1 *m) { return (m->gpu.stat >> 20 & 1u) ? 53203425ull : 53693175ull; }
uint32_t ps1_video_line_cycles(const rl_ps1 *m) { return (m->gpu.stat >> 20 & 1u) ? 3406u : 3413u; }
uint32_t ps1_video_lines(const rl_ps1 *m) { return (m->gpu.stat >> 20 & 1u) ? 314u : 263u; }
uint32_t ps1_video_dot_div(const rl_ps1 *m)
{
    static const uint32_t div[4] = {10, 8, 5, 4};
    return (m->gpu.stat >> 16 & 1u) ? 7u : div[m->gpu.stat >> 17 & 3u];
}
uint64_t ps1_video_cycles(const rl_ps1 *m, uint64_t c) { return (uint64_t)((unsigned __int128)c * ps1_video_hz(m) / CPU_HZ); }
uint64_t ps1_video_to_cpu(const rl_ps1 *m, uint64_t v)
{
    return (uint64_t)(((unsigned __int128)v * CPU_HZ + ps1_video_hz(m) - 1) / ps1_video_hz(m));
}

/** @brief The CPU cycle, from attach, at which frame n ends in the current mode. */
static uint64_t frame_end(const rl_ps1 *m, uint64_t n)
{
    return (uint64_t)((unsigned __int128)n * ps1_video_line_cycles(m) * ps1_video_lines(m) * CPU_HZ / ps1_video_hz(m));
}

/** @brief The vertical blank edges around CPU cycle c: *start = the latest edge at or before c, *next = the one after. */
void ps1_vblank_edges(const rl_ps1 *m, uint64_t c, uint64_t *start, uint64_t *next)
{
    uint64_t base = m->vblank_base;
    uint64_t j = c > base ? (c - base) / frame_end(m, 1) : 0;
    while (base + frame_end(m, j + 1) <= c)
        j++;
    while (j && base + frame_end(m, j) > c)
        j--;
    *start = base + frame_end(m, j);
    *next = base + frame_end(m, j + 1);
}

/** @brief GPUSTAT bit 31: in a 480-line interlaced mode the field alternates each frame, else 0. */
uint32_t ps1_video_field(const rl_ps1 *m)
{
    if (!(m->gpu.stat >> 22 & 1u) || !(m->gpu.stat >> 19 & 1u))
        return 0;
    uint64_t frame_cycles = (uint64_t)ps1_video_line_cycles(m) * ps1_video_lines(m);
    return (uint32_t)((ps1_video_cycles(m, ps1_now(m)) / frame_cycles) & 1u);
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    rl_ps1 *m = e->opaque;
    m->vblanks++;
    rl_ps1_irq_raise(m, RL_PS1_IRQ_VBLANK);
    if (m->vblank_hook)
        m->vblank_hook(m->vblank_user, m->vblanks);
    (void)when;
    rl_sched_post(s, e, m->vblank_base + frame_end(m, m->vblanks + 1));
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
        rl_sched_post(m->s, &m->vblank_event, m->vblank_base + frame_end(m, m->vblanks + 1));
    }
}

uint64_t rl_ps1_vblanks(const rl_ps1 *m) { return m->vblanks; }

void rl_ps1_set_vblank_hook(rl_ps1 *m, void (*hook)(void *user, uint64_t count), void *user)
{
    m->vblank_hook = hook;
    m->vblank_user = user;
}
