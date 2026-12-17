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

static uint64_t dot_ticks_in_video(const rl_ps1 *m, uint64_t video)
{
    uint64_t line = ps1_video_line_cycles(m);
    uint64_t dots = dots_per_line(m), partial = (video % line) / (2u * ps1_video_dot_div(m));
    return (video / line) * dots + (partial < dots ? partial : dots);
}

static uint64_t dots_at(const rl_ps1 *m, uint64_t cycle)
{
    return dot_ticks_in_video(m, ps1_video_cycles(m, cycle));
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

static uint32_t ticks_to_target(const ps1_timer *t, uint32_t p)
{
    uint32_t c = t->counter, wrap = c < p ? p : 0x10000u;
    return t->target > c ? (uint32_t)t->target - c : wrap - c + t->target;
}

static uint32_t ticks_to_overflow(const ps1_timer *t, uint32_t p)
{
    uint32_t c = t->counter;
    if (p != 0x10000u && (c < p || c == 0xFFFFu))
        return UINT32_MAX;
    return c < 0xFFFFu ? 0xFFFFu - c : 0x10000u;
}

/** @brief Set sticky flags and fold the IRQ requests since the previous observation. */
static void hits(rl_ps1 *m, uint32_t n, uint64_t target, uint64_t overflow)
{
    ps1_timer *t = &m->timer[n];
    if (target)
        t->mode |= MODE_REACHED_TARGET;
    if (overflow)
        t->mode |= MODE_REACHED_FFFF;
    uint64_t requests = (t->mode & MODE_IRQ_TARGET) ? target : 0;
    if ((t->mode & MODE_IRQ_FFFF) && (t->target != 0xFFFFu || !(t->mode & MODE_IRQ_TARGET)))
        requests += overflow;
    if (!requests || (!(t->mode & MODE_REPEAT) && t->fired))
        return;
    t->fired = true;
    if (!(t->mode & MODE_REPEAT))
        requests = 1;
    /* The pending interrupt is sticky, while bit 10 records toggle parity. */
    bool raised = !(t->mode & MODE_TOGGLE) || (t->mode & MODE_IRQ_N) || requests > 1;
    if (!(t->mode & MODE_TOGGLE))
        t->mode |= MODE_IRQ_N;
    else if (requests & 1u)
        t->mode ^= MODE_IRQ_N;
    if (raised)
        rl_ps1_irq_raise(m, RL_PS1_IRQ_TMR0 << n);
}

static uint64_t crossings(uint64_t k, uint32_t first, uint32_t p)
{
    return first != UINT32_MAX && k >= first ? 1u + (k - first) / p : 0;
}

/** @brief Advance the counter, including the non-periodic wrap after a write above target. */
static void count(rl_ps1 *m, uint32_t n, uint64_t k)
{
    ps1_timer *t = &m->timer[n];
    uint32_t c = t->counter, p = period(t), to_wrap = (c < p ? p : 0x10000u) - c;
    uint64_t target = crossings(k, ticks_to_target(t, p), p);
    uint64_t overflow = crossings(k, ticks_to_overflow(t, p), 0x10000u);
    t->counter = (uint16_t)(k < to_wrap ? c + k : (k - to_wrap) % p);
    hits(m, n, target, p == 0x10000u ? overflow : overflow != 0);
}

/** @brief Source ticks from timer n's counter to its next interrupt, or UINT64_MAX when none is due. */
static uint64_t to_next_irq(const ps1_timer *t)
{
    if (!(t->mode & MODE_REPEAT) && t->fired)
        return UINT64_MAX;
    uint32_t p = period(t);
    uint32_t target = (t->mode & MODE_IRQ_TARGET) ? ticks_to_target(t, p) : UINT32_MAX;
    uint32_t overflow = (t->mode & MODE_IRQ_FFFF) ? ticks_to_overflow(t, p) : UINT32_MAX;
    uint32_t first = target < overflow ? target : overflow;
    return first == UINT32_MAX ? UINT64_MAX : first;
}

static uint32_t horizontal_blank(const rl_ps1 *m, uint32_t *start)
{
    uint32_t h = m->gpu.hrange_written ? m->gpu.hrange : (0xC00u << 12 | 0x200u);
    uint32_t x1 = 2u * (h & 0xFFFu), x2 = 2u * (h >> 12 & 0xFFFu);
    uint32_t line = ps1_video_line_cycles(m);
    *start = x2;
    return (x2 <= x1 || x2 >= line + x1) ? line : line + x1 - x2;
}

static uint32_t vertical_blank(const rl_ps1 *m)
{
    uint32_t v = m->gpu.vrange_written ? m->gpu.vrange : (0x100u << 10 | 0x10u);
    uint32_t y1 = v & 0x3FFu, y2 = v >> 10 & 0x3FFu;
    uint32_t shown2 = y2 > y1 ? 2u * (y2 - y1) : 0, lines2 = ps1_video_frame_half_lines(m);
    return shown2 < lines2 ? lines2 - shown2 : 0;
}

/** @brief Gate state at c and its next edge, UINT64_MAX if there is no edge. */
static bool blank_at(const rl_ps1 *m, uint32_t n, uint64_t c, uint64_t *edge)
{
    if (n == 0) {
        /* Measure from the first start so windows also work when x2 exceeds one line. */
        uint32_t x2, len = horizontal_blank(m, &x2), line = ps1_video_line_cycles(m);
        if (len == line) {
            *edge = UINT64_MAX;
            return true;
        }
        uint64_t v = ps1_video_cycles(m, c);
        if (v < x2) {
            *edge = ps1_video_to_cpu(m, x2);
            return false;
        }
        uint64_t phase = (v - x2) % line;
        bool blank = phase < len;
        *edge = ps1_video_to_cpu(m, v - phase + (blank ? len : line));
        return blank;
    }
    /* VBlank begins at the GPU's frame edge and covers the undisplayed lines. */
    uint32_t hidden = vertical_blank(m), lines2 = ps1_video_frame_half_lines(m);
    if (hidden == 0 || hidden == lines2) {
        *edge = UINT64_MAX;
        return hidden == lines2;
    }
    uint64_t st, nx;
    ps1_vblank_edges(m, c, &st, &nx);
    uint64_t end = st + ps1_video_half_lines_to_cpu(m, hidden);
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

/** @brief Sum floor((a*i + b)/d), 0 <= i < n, by Euclidean reduction. */
static unsigned __int128 floor_sum(uint64_t n, uint64_t d, uint64_t a, uint64_t b)
{
    unsigned __int128 sum = 0;
    for (;;) {
        sum += (unsigned __int128)n * (n - 1u) / 2u * (a / d) + (unsigned __int128)n * (b / d);
        a %= d;
        b %= d;
        unsigned __int128 y = (unsigned __int128)n * a + b;
        if (y < d)
            return sum;
        n = (uint64_t)(y / d);
        b = (uint64_t)(y % d);
        uint64_t swap = d;
        d = a;
        a = swap;
    }
}

/** @brief A repeating gate, with every edge represented as base + floor((i*period + offset)/den). */
typedef struct gate_period {
    uint64_t base, period, rise, fall, field, den;
} gate_period;

#define CPU_HZ 33868800ull

static gate_period gate_period_at(const rl_ps1 *m, uint32_t n)
{
    gate_period p = {.den = 2u * ps1_video_hz(m)};
    uint64_t line = ps1_video_line_cycles(m) * CPU_HZ;
    if (n == 0) {
        uint32_t start, length = horizontal_blank(m, &start);
        p.rise = 2u * start * CPU_HZ + p.den - 1u; /* HBlank edges round up. */
        p.fall = p.rise + 2u * length * CPU_HZ;
        p.period = 2u * line;
    } else {
        uint32_t lines2 = ps1_video_frame_half_lines(m);
        p.base = m->vblank_base + m->vblank_delay;
        p.period = lines2 * line;
        p.fall = ps1_video_half_lines_to_cpu(m, vertical_blank(m)) * p.den;
        /* Two interlaced fields are needed for a whole number of HBlank clocks. */
        if (lines2 & 1u) {
            p.field = p.period;
            p.period *= 2u;
        }
    }
    return p;
}

/** @brief Source ticks at an edge, minus the common shift of i whole video periods. */
static uint64_t gate_edge_ticks(const rl_ps1 *m, uint32_t n, bool video, const gate_period *p,
                                uint64_t offset, uint64_t phase, uint64_t *next_phase)
{
    uint64_t cycle = (phase + offset) / p->den;
    uint64_t next = (cycle + 1u) * p->den - offset;
    if (next < *next_phase)
        *next_phase = next;
    if (!video)
        return cycle;
    /* Add one line so an edge rounded down can still be represented when its
     * phase puts it just before the nominal period start. It cancels in differences. */
    const uint64_t unit = 2u * CPU_HZ;
    unsigned __int128 scaled = ((unsigned __int128)p->base + cycle) * p->den + ps1_video_line_cycles(m) * unit;
    uint64_t v = (uint64_t)((scaled - phase) / unit);
    next = phase + (uint64_t)((scaled - phase) % unit) + 1u;
    if (next < *next_phase)
        *next_phase = next;
    return n == 0 ? dot_ticks_in_video(m, v) : v / ps1_video_line_cycles(m);
}

/** @brief Fold complete copies of one window; only the clock conversion residue varies. */
static void gate_skip_window(rl_ps1 *m, uint32_t n, uint32_t g, const gate_period *p,
                             uint64_t start, uint64_t end, uint64_t first_phase, uint64_t groups)
{
    ps1_timer *t = &m->timer[n];
    bool video = (t->mode & 0x100u) != 0;
    uint64_t step = p->period % p->den;
    unsigned __int128 sum = floor_sum(groups, p->den, step, first_phase);
    uint64_t ticks = 0, target = 0, overflow = 0, covered = 0;
    for (uint64_t phase = 0, next = 0; phase < p->den; phase = next) {
        next = p->den;
        uint64_t a = gate_edge_ticks(m, n, video, p, start, phase, &next);
        uint64_t b = gate_edge_ticks(m, n, video, p, end, phase, &next);
        /* Adding den-next moves exactly the residues >= next into the next quotient. */
        uint64_t below = groups - (uint64_t)(floor_sum(groups, p->den, step, first_phase + p->den - next) - sum);
        uint64_t copies = below - covered;
        covered = below;
        if (g == 0) {
            ticks += copies * (b - a);
        } else {
            uint32_t cycle = period(t);
            target += copies * crossings(b - a, t->target ? t->target : cycle, cycle);
            if (cycle == 0x10000u)
                overflow += copies * crossings(b - a, 0xFFFFu, cycle);
        }
    }
    if (g == 0)
        count(m, n, ticks);
    else
        hits(m, n, target, overflow);
}

/** @brief From a processed blank start, jump to the last complete period before b. */
static uint64_t gate_skip(rl_ps1 *m, uint32_t n, uint32_t g, uint64_t pos, uint64_t b)
{
    gate_period p = gate_period_at(m, n);
    if (pos < p.base || b - pos < p.period / p.den)
        return pos;
    unsigned __int128 start = ((unsigned __int128)(pos - p.base) + 1u) * p.den - 1u;
    if (start < p.rise)
        return pos;
    uint64_t first = (uint64_t)((start - p.rise) / p.period);
    unsigned __int128 origin = (unsigned __int128)first * p.period;
    /* Frame zero omits vblank_delay, so never treat it as periodic. */
    if ((n != 0 && first == 0) || p.base + (origin + p.rise) / p.den != pos)
        return pos;
    unsigned __int128 end = ((unsigned __int128)(b - p.base) + 1u) * p.den - 1u;
    uint64_t last = (uint64_t)((end - p.rise) / p.period);
    if (last == first)
        return pos;
    uint64_t phase = (uint64_t)(origin % p.den), groups = last - first;
    uint64_t frame = p.field ? p.field : p.period;
    for (uint64_t f = 0; f < p.period; f += frame) {
        uint64_t a = f + (g == 0 ? p.fall : p.rise);
        uint64_t z = f + (g == 2 ? p.fall : p.rise + frame);
        gate_skip_window(m, n, g, &p, a, z, phase, groups);
    }
    return p.base + (uint64_t)(((unsigned __int128)last * p.period + p.rise) / p.den);
}

/** @brief Counts across blank windows; the source tick on an edge uses the old gate. */
static void count_gated(rl_ps1 *m, uint32_t n, uint64_t a, uint64_t b)
{
    ps1_timer *t = &m->timer[n];
    uint32_t g = (t->mode >> 1) & 3u;
    uint64_t pos = a, edge;
    bool blank = blank_at(m, n, pos, &edge);
    while (pos < b && !t->synced) {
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
            if (g != 3 && edge < b) {
                uint64_t skipped = gate_skip(m, n, g, pos, b);
                if (skipped != pos) {
                    pos = skipped;
                    blank = blank_at(m, n, pos, &edge);
                }
            }
        }
    }
    if (pos < b)
        count(m, n, raw_ticks(m, t, n, pos, b)); /* mode 3 released */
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
