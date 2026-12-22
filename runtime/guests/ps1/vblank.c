/**
 * @file vblank.c
 * @brief The vertical blank (ps1.h): once per frame the GPU's vertical
 * retrace raises I_STAT bit 0 (IRQ0) whether or not the display is on. A
 * progressive frame is 263 NTSC or 314 PAL lines; an interlaced field is
 * 262.5 or 312.5 lines respectively (psx-spx "GPU Timings"). NTSC lines
 * average 3412.5 video clocks, PAL lines are 3405. Count in half clocks
 * and half lines, rounding only the final CPU cycle of each frame edge.
 */
#include "ps1_int.h"

#define CPU_HZ 33868800ull

/* Video clock arithmetic for the display mode in GPUSTAT (gpu.c): bit 20 is PAL, bits 16-18 the horizontal resolution (bit 16: 368 wide). */
uint64_t ps1_video_hz(const rl_ps1 *m) { return (m->gpu.stat >> 20 & 1u) ? 2u * 53203425ull : 2u * 53693175ull; }
uint32_t ps1_video_line_cycles(const rl_ps1 *m) { return (m->gpu.stat >> 20 & 1u) ? 6810u : 6825u; }
uint32_t ps1_video_frame_half_lines(const rl_ps1 *m)
{
    bool pal = (m->gpu.stat >> 20 & 1u) != 0;
    bool interlaced = (m->gpu.stat >> 22 & 1u) != 0;
    return pal ? (interlaced ? 625u : 628u) : (interlaced ? 525u : 526u);
}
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

uint64_t ps1_video_half_lines_to_cpu(const rl_ps1 *m, uint32_t half_lines)
{
    uint64_t hz4 = 2u * ps1_video_hz(m);
    return ((uint64_t)half_lines * ps1_video_line_cycles(m) * CPU_HZ + hz4 - 1) / hz4;
}

static uint64_t frame_video_ticks_x2(const rl_ps1 *m)
{
    return (uint64_t)ps1_video_line_cycles(m) * ps1_video_frame_half_lines(m);
}

static uint32_t frame_denominator(const rl_ps1 *m)
{
    return (uint32_t)(2u * ps1_video_hz(m));
}

void rl_ps1_video_frame_period_ns(const rl_ps1 *m, uint64_t *numerator, uint32_t *denominator)
{
    *numerator = frame_video_ticks_x2(m) * 1000000000u;
    *denominator = frame_denominator(m);
}

/** @brief The exact duration of a frame in CPU cycles has this numerator. */
static uint64_t frame_numerator(const rl_ps1 *m)
{
    return frame_video_ticks_x2(m) * CPU_HZ;
}

/** @brief The CPU cycles from the phase origin through n frames of the current mode. */
static uint64_t frame_end(const rl_ps1 *m, uint64_t n)
{
    return (uint64_t)((unsigned __int128)n * frame_numerator(m) / frame_denominator(m));
}

static uint64_t frame_edge(const rl_ps1 *m, uint64_t n)
{
    return m->vblank_base + (n ? m->vblank_delay + frame_end(m, n) : 0);
}

/** @brief The index of the most recent frame edge at or before c. */
static uint64_t frame_index(const rl_ps1 *m, uint64_t c)
{
    uint64_t origin = m->vblank_base + m->vblank_delay;
    if (c < origin)
        return 0;
    /* floor(j * num / den) <= elapsed iff j * num < (elapsed + 1) * den. */
    unsigned __int128 elapsed = (unsigned __int128)c - origin;
    return (uint64_t)(((elapsed + 1u) * frame_denominator(m) - 1u) / frame_numerator(m));
}

void ps1_vblank_edges(const rl_ps1 *m, uint64_t c, uint64_t *start, uint64_t *next)
{
    uint64_t j = frame_index(m, c);
    *start = frame_edge(m, j);
    *next = frame_edge(m, j + 1);
}

/** @brief GPUSTAT bit 31: in a 480-line interlaced mode the field alternates each frame, else 0. */
uint32_t ps1_video_field(const rl_ps1 *m)
{
    if (!(m->gpu.stat >> 22 & 1u) || !(m->gpu.stat >> 19 & 1u))
        return 0;
    return (uint32_t)((m->vblank_n0 + frame_index(m, ps1_now(m))) & 1u);
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    rl_ps1 *m = e->opaque;
    m->vblanks++;
    m->vblank_last = when;
    rl_sched_post(s, e, frame_edge(m, m->vblanks - m->vblank_n0 + 1u));
    rl_ps1_irq_raise(m, RL_PS1_IRQ_VBLANK);
    if (m->vblank_hook)
        m->vblank_hook(m->vblank_user, m->vblanks);
}

void ps1_vblank_rephase(rl_ps1 *m, uint32_t old_stat)
{
    if (!((old_stat ^ m->gpu.stat) & ((1u << 20) | (1u << 22))) ||
        !m->s || !rl_event_queued(&m->vblank_event))
        return;
    m->vblank_base = m->vblank_last;
    m->vblank_n0 = m->vblanks;
    uint64_t next = m->vblank_base + frame_end(m, 1);
    uint64_t now = ps1_now(m);
    /* Don't backdate a new edge. Keep the delay in the shared timeline so
     * the timer gate and field bit see the same edge as the IRQ event. */
    m->vblank_delay = next <= now ? now - next + 1u : 0;
    rl_sched_post(m->s, &m->vblank_event, frame_edge(m, 1));
}

void ps1_vblank_attach(rl_ps1 *m)
{
    if (!m->s)
        return;
    m->vblank_event.fire = fire;
    m->vblank_event.opaque = m;
    if (!rl_event_queued(&m->vblank_event))
    {
        m->vblank_base = m->vblank_last = ps1_now(m);
        m->vblank_n0 = m->vblanks;
        m->vblank_delay = 0;
        rl_sched_post(m->s, &m->vblank_event, frame_edge(m, 1));
    }
}

uint64_t rl_ps1_vblanks(const rl_ps1 *m) { return m->vblanks; }
uint64_t rl_ps1_vblank_cycle(const rl_ps1 *m) { return m->vblank_last; }

void rl_ps1_set_vblank_hook(rl_ps1 *m, void (*hook)(void *user, uint64_t count), void *user)
{
    m->vblank_hook = hook;
    m->vblank_user = user;
}
