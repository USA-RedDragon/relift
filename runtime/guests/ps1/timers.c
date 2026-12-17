/**
 * @file timers.c
 * @brief The three root counters (ps1.h): the counter, mode and target
 * registers at 0x1F801100 + 0x10 * n, counting the system clock or, for
 * timer 2, the system clock divided by 8. Counters are lazy: each access
 * and each interrupt event brings a counter up to the current tick, and the
 * next interrupt the counter will raise is a scheduler event at its tick.
 *
 * Timer 0's dot clock and timer 1's hblank source count the video clock
 * (vblank.c arithmetic: 53.693175 MHz NTSC, 53.203425 MHz PAL, 3412.5 or 3405
 * cycles a line, dot divider by horizontal resolution) from CPU cycle 0.
 *
 * Facts: psx-spx "Timers" and the hardware log of ps1-tests timers (MIT):
 * a counter that resets at its target holds the target for one tick, then
 * counts from 0, and never reaches target + 1.
 */
#include "ps1_int.h"

#include <string.h>

enum {
    MODE_SYNC = 1u << 0,
    /* coverage: ps1/modes tmr.reset.target */
    MODE_RESET_AT_TARGET = 1u << 3,
    /* coverage: ps1/modes tmr.irq.target */
    MODE_IRQ_TARGET = 1u << 4,
    /* coverage: ps1/modes tmr.irq.ffff */
    MODE_IRQ_FFFF = 1u << 5,
    /* coverage: ps1/modes tmr.repeat */
    MODE_REPEAT = 1u << 6,
    /* coverage: ps1/modes tmr.toggle */
    MODE_TOGGLE = 1u << 7,
    MODE_IRQ_N = 1u << 10,
    /* coverage: ps1/modes tmr.flags */
    MODE_REACHED_TARGET = 1u << 11,
    MODE_REACHED_FFFF = 1u << 12,
    /* coverage: ps1/registers 0x1F801104 0x1F801114 0x1F801124 */
    MODE_WRITABLE = 0x3FFu,
};

/** @brief Whole timer 0 dots per line; the PAL 320-wide mode rounds up the final dot. */
static uint64_t dots_per_line(const rl_ps1 *m)
{
    uint32_t div = ps1_video_dot_div(m);
    if ((m->gpu.stat & (1u << 20)) && div == 8u)
        return 426u;
    return ps1_video_line_cycles(m) / (2u * div);
}

static uint64_t dots_at(const rl_ps1 *m, uint64_t cycle)
{
    uint64_t line = ps1_video_line_cycles(m), video = ps1_video_cycles(m, cycle);
    uint64_t dots = dots_per_line(m), partial = (video % line) / (2u * ps1_video_dot_div(m));
    return (video / line) * dots + (partial < dots ? partial : dots);
}

/** @brief First CPU cycle at which the specified dot has completed. */
static uint64_t dot_cycle(const rl_ps1 *m, uint64_t dot)
{
    uint64_t dots = dots_per_line(m), line = ps1_video_line_cycles(m);
    uint64_t within = ((dot - 1) % dots + 1) * 2u * ps1_video_dot_div(m);
    return ps1_video_to_cpu(m, ((dot - 1) / dots) * line + (within < line ? within : line));
}

/** @brief Source ticks before applying blank gating: CPU, CPU/8, whole GPU dots or lines. */
/* coverage: ps1/modes tmr.sync.t2 tmr.src.t0 tmr.src.t1 */
static uint64_t raw_ticks(const rl_ps1 *m, const ps1_timer *t, uint32_t n, uint64_t a, uint64_t b)
{
    uint32_t src = (t->mode >> 8) & 3u;
    if (n == 2) {
        if ((t->mode & MODE_SYNC) && (((t->mode >> 1) & 3u) == 0 || ((t->mode >> 1) & 3u) == 3))
            return 0;
        if (src >= 2)
            /* coverage: ps1/modes tmr.src.t2 */
            return b / 8u - a / 8u;
        return b - a;
    }
    if (src & 1u) {
        if (n == 0)
            return dots_at(m, b) - dots_at(m, a);
        uint64_t unit = ps1_video_line_cycles(m);
        return ps1_video_cycles(m, b) / unit - ps1_video_cycles(m, a) / unit;
    }
    return b - a;
}

/** @brief The counter's period: target + 1 when it resets at its target, else 0x10000. */
static uint32_t period(const ps1_timer *t)
{
    /* coverage: ps1/registers 0x1F801108 0x1F801118 0x1F801128 */
    return (t->mode & MODE_RESET_AT_TARGET) ? (uint32_t)t->target + 1u : 0x10000u;
}

/** @brief Raises the timer's interrupt as its mode says: a pulse (or a toggle of bit 10), once unless repeat is set. */
static void irq(rl_ps1 *m, uint32_t n)
{
    ps1_timer *t = &m->timer[n];
    if ((t->mode & MODE_REPEAT) == 0 && t->fired)
        return;
    t->fired = true;
    if (t->mode & MODE_TOGGLE) {
        t->mode ^= MODE_IRQ_N;
        if (t->mode & MODE_IRQ_N)
            return;
    } else {
        t->mode &= ~(uint32_t)MODE_IRQ_N;
        t->mode |= MODE_IRQ_N;
    }
    rl_ps1_irq_raise(m, RL_PS1_IRQ_TMR0 << n);
}

/** @brief Counts timer n on by k source ticks: the reached flags and the interrupts of every target and 0xFFFF it passes. */
static void count(rl_ps1 *m, uint32_t n, uint64_t k)
{
    ps1_timer *t = &m->timer[n];
    while (k) {
        uint32_t c = t->counter;
        uint32_t p = period(t);
        uint32_t to_target = t->target >= c ? (uint32_t)t->target - c : 0x10000u + t->target - c;
        uint32_t to_ffff = 0xFFFFu - c;
        /* Above the reset target, the counter must finish its natural wrap. */
        uint32_t to_wrap = (c < p ? p : 0x10000u) - c;
        uint64_t step = k;
        if (to_target && to_target < step)
            step = to_target;
        if (to_ffff && to_ffff < step)
            step = to_ffff;
        if (to_wrap < step)
            step = to_wrap;
        uint32_t now = c + (uint32_t)step;
        k -= step;
        if (step == to_wrap)
            now = 0;
        t->counter = (uint16_t)now;
        if (now == t->target && step) {
            t->mode |= MODE_REACHED_TARGET;
            if (t->mode & MODE_IRQ_TARGET)
                irq(m, n);
        }
        if (c + step == 0xFFFFu) {
            t->mode |= MODE_REACHED_FFFF;
            if (t->mode & MODE_IRQ_FFFF)
                irq(m, n);
        }
        if (!step)
            break;
    }
}

/** @brief Source ticks from timer n's counter to its next interrupt, or UINT64_MAX when none is due. */
static uint64_t to_next_irq(const ps1_timer *t)
{
    if (((t->mode & MODE_REPEAT) == 0 && t->fired) || !(t->mode & (MODE_IRQ_TARGET | MODE_IRQ_FFFF)))
        return UINT64_MAX;
    uint32_t c = t->counter, p = period(t);
    uint64_t best = UINT64_MAX;
    if (t->mode & MODE_IRQ_TARGET) {
        uint32_t wrap = c < p ? p : 0x10000u;
        best = t->target > c ? (uint32_t)t->target - c : wrap - c + t->target;
    }
    if ((t->mode & MODE_IRQ_FFFF) && (p == 0x10000u || (c >= p && c < 0xFFFFu))) {
        uint64_t d = c < 0xFFFFu ? 0xFFFFu - c : 0x10000u;
        if (d < best)
            best = d;
    }
    return best;
}

/** @brief Gate state at c and its next edge, UINT64_MAX if there is no edge. */
static bool blank_at(const rl_ps1 *m, uint32_t n, uint64_t c, uint64_t *edge)
{
    if (n == 0) {
        /* In half clocks: blank from x2 to the next line's x1. Measure
         * from the first start so windows also work when x2 exceeds one line. */
        uint32_t h = m->gpu.hrange_written ? m->gpu.hrange : (0xC00u << 12 | 0x200u);
        uint32_t x1 = 2u * (h & 0xFFFu), x2 = 2u * (h >> 12 & 0xFFFu);
        uint32_t line = ps1_video_line_cycles(m);
        if (x2 <= x1 || x2 >= line + x1) {
            *edge = UINT64_MAX;
            return true;
        }
        uint64_t v = ps1_video_cycles(m, c);
        if (v < x2) {
            *edge = ps1_video_to_cpu(m, x2);
            return false;
        }
        uint64_t phase = (v - x2) % line;
        uint32_t len = line + x1 - x2;
        bool blank = phase < len;
        *edge = ps1_video_to_cpu(m, v - phase + (blank ? len : line));
        return blank;
    }
    /* VBlank begins at the GPU's frame edge and covers the undisplayed lines. */
    uint32_t v = m->gpu.vrange_written ? m->gpu.vrange : (0x100u << 10 | 0x10u);
    uint32_t y1 = v & 0x3FFu, y2 = v >> 10 & 0x3FFu;
    uint32_t shown2 = y2 > y1 ? 2u * (y2 - y1) : 0, lines2 = ps1_video_frame_half_lines(m);
    if (shown2 == 0 || shown2 >= lines2) {
        *edge = UINT64_MAX;
        return shown2 == 0;
    }
    uint64_t st, nx;
    ps1_vblank_edges(m, c, &st, &nx);
    uint64_t end = st + ps1_video_half_lines_to_cpu(m, lines2 - shown2);
    bool blank = c < end;
    *edge = blank ? end : nx;
    return blank;
}

static bool has_gate(const ps1_timer *t, uint32_t n)
{
    return n < 2 && (t->mode & MODE_SYNC) && !t->synced;
}

static bool gate_counts(const ps1_timer *t, uint32_t g, bool blank)
{
    return g == 0 ? !blank : g == 1 ? true : g == 2 ? blank : t->synced;
}

static void gate_edge(ps1_timer *t, uint32_t g, bool blank)
{
    if (g == 2 || (g == 1 && blank))
        t->counter = 0; /* mode 2 also reads zero outside the blank */
    if (g == 3 && blank)
        t->synced = true;
}

/** @brief Counts across blank windows; the source tick on an edge uses the old gate. */
static void count_gated(rl_ps1 *m, uint32_t n, uint64_t a, uint64_t b)
{
    ps1_timer *t = &m->timer[n];
    uint32_t g = (t->mode >> 1) & 3u;
    uint64_t pos = a, edge;
    bool blank = blank_at(m, n, pos, &edge);
    for (uint32_t guard = 0; pos < b && guard < 8192 && !(g == 3 && t->synced); guard++) {
        uint64_t end = b < edge ? b : edge;
        if (gate_counts(t, g, blank))
            count(m, n, raw_ticks(m, t, n, pos, end));
        pos = end;
        if (pos == edge) {
            bool next = blank_at(m, n, pos, &edge);
            gate_edge(t, g, !blank);
            /* A sub-CPU-clock window can start and end on the same cycle. */
            if (next == blank)
                gate_edge(t, g, blank);
            blank = next;
        }
    }
    if (pos < b)
        count(m, n, raw_ticks(m, t, n, pos, b)); /* released or catch-up guard */
}

/** @brief Brings timer n up to cycle now. */
static void update(rl_ps1 *m, uint32_t n, uint64_t now)
{
    ps1_timer *t = &m->timer[n];
    if (now > t->at) {
        if (has_gate(t, n))
            count_gated(m, n, t->at, now);
        else
            count(m, n, raw_ticks(m, t, n, t->at, now));
    }
    t->at = now;
}

static void post(rl_ps1 *m, uint32_t n);

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_ps1 *m = e->opaque;
    uint32_t n = (uint32_t)(e - m->timer_event);
    update(m, n, when);
    post(m, n);
}

/** @brief Convert k future source ticks to their absolute CPU cycle. */
static uint64_t source_deadline(const rl_ps1 *m, const ps1_timer *t, uint32_t n, uint64_t k)
{
    uint32_t src = (t->mode >> 8) & 3u;
    uint64_t at = t->at;
    if (n < 2 && (src & 1u)) {
        if (n == 0)
            return dot_cycle(m, dots_at(m, at) + k);
        uint64_t line = ps1_video_line_cycles(m);
        return ps1_video_to_cpu(m, (ps1_video_cycles(m, at) / line + k) * line);
    }
    if (n == 2 && src >= 2)
        return (at / 8u + k) * 8u;
    return at + k;
}

/** @brief Queue either the exact IRQ tick or the next intervening gate edge. */
static void post(rl_ps1 *m, uint32_t n)
{
    if (!m->s)
        return;
    rl_event *e = &m->timer_event[n];
    if (rl_event_queued(e))
        rl_sched_cancel(m->s, e);
    ps1_timer *t = &m->timer[n];
    uint64_t k = to_next_irq(t);
    if (k == UINT64_MAX || (n == 2 && raw_ticks(m, t, n, 0, 8) == 0))
        return;
    if (!k)
        k = 1;

    uint64_t at = UINT64_MAX;
    uint32_t g = (t->mode >> 1) & 3u;
    if (has_gate(t, n)) {
        /* Walk the gating windows one scheduler event at a time. This also
         * bounds work for a target that cannot fit between gate resets. */
        bool blank = blank_at(m, n, t->at, &at);
        if (gate_counts(t, g, blank) && (at == UINT64_MAX || k <= raw_ticks(m, t, n, t->at, at)))
            at = source_deadline(m, t, n, k);
    } else {
        at = source_deadline(m, t, n, k);
    }
    if (at == UINT64_MAX)
        return;
    e->fire = fire;
    e->opaque = m;
    rl_sched_post(m->s, e, at > t->at ? at : t->at + 1);
}

uint32_t ps1_timers_video_sync(rl_ps1 *m)
{
    uint64_t now = ps1_now(m), edge;
    uint32_t blanks = 0;
    for (uint32_t n = 0; n < 2; n++) {
        update(m, n, now);
        if ((m->timer[n].mode & MODE_SYNC) && blank_at(m, n, now, &edge))
            blanks |= 1u << n;
    }
    return blanks;
}

void ps1_timers_video_changed(rl_ps1 *m, uint32_t old_blanks)
{
    uint64_t edge;
    for (uint32_t n = 0; n < 2; n++) {
        ps1_timer *t = &m->timer[n];
        if (t->mode & MODE_SYNC) {
            bool blank = blank_at(m, n, t->at, &edge);
            if (blank != ((old_blanks >> n) & 1u))
                gate_edge(t, (t->mode >> 1) & 3u, blank);
        }
        post(m, n);
    }
}

void ps1_timers_reset(rl_ps1 *m)
{
    memset(m->timer, 0, sizeof m->timer);
    for (uint32_t n = 0; n < 3; n++)
        m->timer[n].mode = MODE_IRQ_N;
}

bool ps1_timers_read(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t *value)
{
    uint32_t off = paddr - RL_PS1_TIMER_BASE;
    uint32_t n = off >> 4;
    if (n > 2)
        return false;
    ps1_timer *t = &m->timer[n];
    update(m, n, ps1_now(m));
    uint32_t v;
    switch (off & 0xCu) {
    /* coverage: ps1/registers 0x1F801100 0x1F801110 0x1F801120 */
    case 0x0:
        v = t->counter;
        break;
    case 0x4:
        v = t->mode;
        t->mode &= ~(uint32_t)(MODE_REACHED_TARGET | MODE_REACHED_FFFF);
        break;
    case 0x8:
        v = t->target;
        break;
    default:
        v = 0;
        break;
    }
    *value = size == 4 ? v : (v >> (8u * (paddr & 1u))) & ((1u << (8u * size)) - 1u);
    return true;
}

bool ps1_timers_write(rl_ps1 *m, uint32_t paddr, uint32_t size, uint32_t value)
{
    (void)size;
    uint32_t off = paddr - RL_PS1_TIMER_BASE;
    uint32_t n = off >> 4;
    if (n > 2)
        return false;
    ps1_timer *t = &m->timer[n];
    update(m, n, ps1_now(m));
    switch (off & 0xCu) {
    case 0x0:
        t->counter = (uint16_t)value;
        break;
    case 0x4:
        t->mode = (t->mode & (MODE_REACHED_TARGET | MODE_REACHED_FFFF)) | (value & MODE_WRITABLE) | MODE_IRQ_N;
        t->counter = 0;
        t->fired = false;
        t->synced = false;
        break;
    case 0x8:
        t->target = (uint16_t)value;
        break;
    default:
        break;
    }
    post(m, n);
    return true;
}

uint32_t rl_ps1_timer_counter(rl_ps1 *m, uint32_t n)
{
    update(m, n, ps1_now(m));
    return m->timer[n].counter;
}
