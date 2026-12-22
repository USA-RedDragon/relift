/**
 * @file framegen.c
 * @brief Frame generation (framegen.h): the timing of a set, the motion field ring written at the upscaler call and
 * the made frames recorded by the presenter.
 */
#include "framegen.h"
#include "vendorup.h"

#include "core.h"
#include "ffx.h"
#include "ffxfi.h"
#include "post_data.h"
#include "scenein.h"
#include "slotpool.h"

#include <relift/frame.h>
#include <relift/sceneup.h>
#include <relift/settings.h>

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------------------------------ timing */

int64_t rl_fg_interval(rl_fg_pacer *p, int64_t completed)
{
    int64_t delta = completed - p->last;
    if (!p->last || delta <= 0 || delta > RL_FG_HITCH_NS) {
        *p = (rl_fg_pacer){ .last = completed };
        return 0;
    }
    p->last = completed;
    const unsigned n = sizeof p->history / sizeof p->history[0];
    p->history[p->next] = delta;
    p->next = (p->next + 1) % n;
    if (p->count < n && ++p->count < n)
        return 0;

    /* FidelityFX SDK 1.1.4 FrameInterpolationSwapchainVK: shorten the half-frame by a tenth of the
     * population standard deviation and a 100 us margin, so jitter doesn't lock in a slower rate. */
    double mean = 0, squares = 0;
    for (unsigned i = 0; i < n; i++)
        mean += (double)p->history[i];
    mean /= n;
    for (unsigned i = 0; i < n; i++) {
        double error = (double)p->history[i] - mean;
        squares += error * error;
    }
    int64_t interval = (int64_t)(mean * 0.5 - sqrt(squares / n) * 0.1) - 100000;
    return interval > 0 ? interval : 0;
}

uint32_t rl_fg_source_hint(uint32_t hz, uint32_t shown, bool fixed)
{
    return fixed && shown == 1 ? hz : 0;
}

bool rl_fg_near_divisor(int64_t frame, int64_t refresh, uint32_t shown)
{
    if (shown != 1 || refresh <= 0 || frame <= 0)
        return false;
    int64_t rem = frame % refresh;
    return rem <= frame / 32 || refresh - rem <= frame / 32;
}

int64_t rl_fg_source_slot(int64_t last, int64_t now, int64_t refresh, uint32_t hz)
{
    if (!hz || refresh <= 0)
        return 0;
    int64_t frame = 1000000000 / hz;
    int64_t period = ((frame + refresh / 2) / refresh) * refresh;
    if (!period || !rl_fg_near_divisor(frame, refresh, 1))
        return 0;
    if (!last || now - last >= period * 2 || last > now)
        return now;
    return last + period;
}

int64_t rl_fg_display_time(int64_t last, int64_t now, int64_t refresh, uint32_t hz)
{
    if (!hz || refresh <= 0)
        return 0;

    int64_t lead = 3 * refresh, frame = 1000000000 / hz;
    int64_t target = now + (lead < frame ? lead : frame);
    int64_t due = rl_fg_source_slot(last, target, refresh, hz);
    return due && llabs(due - target) > refresh ? target : due;
}

const rl_fg_target *rl_fg_target_for(const rl_fg_target *slots, size_t count, int64_t now, int64_t due)
{
    if (count < 2)
        return NULL;
    int64_t tick = slots[1].expected - slots[0].expected;
    for (size_t i = 0; i < count; i++)
        if (slots[i].deadline > now && slots[i].deadline - now <= tick && slots[i].expected >= due)
            return &slots[i];
    return NULL;
}

const rl_fg_target *rl_fg_target_after(const rl_fg_target *slots, size_t count, int64_t now, int64_t previous, int64_t period)
{
    if (count < 2 || previous <= 0 || period <= 0)
        return NULL;
    int64_t tick = slots[1].expected - slots[0].expected;
    for (size_t i = 0; i < count; i++) {
        if (slots[i].expected < previous + period - tick / 2 || slots[i].deadline <= now)
            continue;
        return slots[i].deadline - now <= tick ? &slots[i] : NULL;
    }
    return NULL;
}

int64_t rl_fg_observed_tick(int64_t nominal, int64_t previous, int64_t actual)
{
    if (nominal <= 0 || previous <= 0 || actual <= previous || actual - previous >= RL_FG_HITCH_NS)
        return nominal;
    int64_t gap = actual - previous;
    int64_t count = (gap + nominal / 2) / nominal;
    if (!count || llabs(gap / count - nominal) > nominal / 32)
        return nominal;
    return gap / count;
}

int64_t rl_fg_timeline_slot(int64_t last, int64_t now, int64_t refresh, uint32_t hz, int64_t display, int64_t deadline)
{
    if (!hz || refresh <= 0 || deadline <= 0 || deadline >= display || llabs(display - now) > RL_FG_HITCH_NS)
        return 0;
    int64_t period = rl_fg_source_slot(1, 1, refresh, hz) - 1;
    if (period < 4 * refresh)
        return 0;

    if (last) {
        int64_t delta = last + period - display;
        int64_t ticks = (delta + (delta < 0 ? -refresh : refresh) / 2) / refresh;
        int64_t latch = deadline + ticks * refresh;
        if (latch > now && latch <= now + 3 * refresh)
            return display + ticks * refresh;

        if (latch <= now && now - latch < period)
            return display + (ticks + (now - latch) / refresh + 1) * refresh;
    }
    int64_t margin = now + refresh * 3 / 4 - deadline;
    return display + ((margin + (margin > 0 ? refresh - 1 : 0)) / refresh) * refresh;
}

int64_t rl_fg_display_period(int64_t frame, int64_t refresh, uint32_t shown, bool variable)
{
    if (variable || frame <= 0 || refresh <= 0)
        return 0;
    if (shown > 1 && frame <= refresh * RL_FG_MADE_MAX)
        return refresh;
    return rl_fg_period(frame, refresh, shown);
}

bool rl_fg_tracks_ready(int64_t queued, int64_t shown, int64_t refresh)
{
    if (refresh <= 0 || shown < refresh || shown > 50000000 || llabs(queued - shown) > refresh / 10)
        return false;
    int64_t rem = shown % refresh;
    return rem > refresh / 6 && rem < refresh - refresh / 6;
}

int64_t rl_fg_period(int64_t frame, int64_t refresh, uint32_t shown)
{
    if (frame <= 0 || refresh <= 0 || !shown)
        return 0;
    /* Without interpolation never ask for more pictures than the game delivers. Ignore rounding
     * at integer ratios (including 59.94 vs 60). Otherwise pick the closer output rate. */
    int64_t target = frame / shown;
    int64_t ticks = target / refresh;
    if (shown == 1) {
        /* Never hold back a finished game frame: an even cadence only where it is the game's own (an exact divisor
         * of the refresh); elsewhere 0, so each frame is shown on the first vblank after it is ready. */
        ticks = (frame + refresh / 2) / refresh;
        return ticks && llabs(frame - ticks * refresh) <= frame / 200 ? ticks * refresh : 0;
    }
    if (!ticks)
        return refresh;
    int64_t rem = target - ticks * refresh;
    /* Within 0.5% of a tie prefer two refreshes over either one or three. */
    int64_t delta = rem * (2 * ticks + 1) - ticks * refresh;
    if (delta > (ticks == 1 ? -target : target) / 200)
        ticks++;
    return ticks * refresh;
}

uint32_t rl_fg_grid(int64_t *next, int64_t now, int64_t gap, int64_t period, int64_t *due, float *phase)
{
    if (period <= 0 || gap <= 0)
        return 0;
    int64_t start = now - gap;
    if (!*next || *next <= start)
        *next = start + period;
    /* Don't issue a burst of catch-up work after a stall. */
    if (now - *next >= RL_FG_MADE_MAX * period)
        *next = now;
    uint32_t n = 0;
    while (*next <= now) {
        due[n] = *next;
        phase[n++] = (float)(*next - start) / (float)gap;
        *next += period;
    }
    return n;
}

uint32_t rl_fg_shown(uint32_t choice, int64_t frame_ns, int64_t refresh_ns)
{
    if (choice >= 2 && choice < RL_FG_CHOICES)
        return choice;
    if (choice != RL_FG_AUTO || frame_ns <= 0)
        return 1;
    if (refresh_ns <= 0)
        refresh_ns = 16666667;
    int64_t n = (frame_ns + refresh_ns / 2) / refresh_ns;
    uint32_t shown = n < 1 ? 1 : n > (int64_t)RL_FG_MADE_MAX + 1 ? RL_FG_MADE_MAX + 1 : (uint32_t)n;
    rl_fg_publish_auto_multiplier(shown);
    return shown;
}

int64_t rl_fg_lead(int64_t frame_ns, uint32_t shown)
{
    return shown > 1 && frame_ns > 0 ? frame_ns * (int64_t)(shown - 1) / (int64_t)shown : 0;
}

void rl_fg_dues(int64_t last, int64_t now, int64_t lead, uint32_t shown, int64_t *due)
{
    for (uint32_t k = 0; k < shown; k++)
        due[k] = last + (now - last) * (int64_t)(k + 1) / (int64_t)shown + lead;
}

int64_t rl_fg_align(int64_t delay, int64_t due, int64_t flip, int64_t refresh, bool flips)
{
    if (flips && refresh > 0 && flip && due > flip && due - flip < RL_FG_HITCH_NS)
        delay += (refresh / 2 - (due - flip) % refresh) / 4;
    return delay;
}

static int compare_gap(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

bool rl_fg_fifo_update(rl_fg_fifo *f, bool fifo, int64_t at, int64_t period)
{
    if (period <= 0) {
        *f = (rl_fg_fifo){ 0 };
        return false;
    }
    if (f->retry_at) {
        if (fifo || at < f->retry_at)
            return true;
        rl_log(RL_LOG_INFO, "present", "mailbox -> fifo probe after %.2f s, grid %.2f ms",
               (at - f->last) / 1e9, period / 1e6);
        *f = (rl_fg_fifo){ .period = period, .probing = true };
    }
    if (!fifo)
        return false;
    if (period != f->period)
        *f = (rl_fg_fifo){ .period = period, .probing = f->probing };
    int64_t last = f->last;
    f->last = at;
    if (!last)
        return false;

    f->gaps[f->cursor] = at - last;
    f->cursor = (f->cursor + 1) % RL_FG_FIFO_WINDOW;
    if (f->count < 24)
        f->count++;
    if (f->count < RL_FG_FIFO_WINDOW)
        return false;
    int64_t sorted[RL_FG_FIFO_WINDOW];
    memcpy(sorted, f->gaps, sizeof sorted);
    qsort(sorted, RL_FG_FIFO_WINDOW, sizeof sorted[0], compare_gap);
    int64_t median = sorted[RL_FG_FIFO_WINDOW / 2];
    f->slow = median > period + period / 2 ? f->slow + 1 : 0;
    if (f->probing) {
        f->healthy = llabs(median - period) <= period * 15 / 100 ? f->healthy + 1 : 0;
        if (f->healthy >= 5) {
            f->probing = false;
            rl_log(RL_LOG_INFO, "present", "fifo probe kept: p50 %.2f ms, grid %.2f ms, %u healthy windows",
                   median / 1e6, period / 1e6, f->healthy);
        }
    }
    if (f->slow >= 3 || (f->probing && f->count >= 24)) {
        unsigned seconds = f->probing ? 60 : 10;
        f->retry_at = at + seconds * 1000000000ll;
        rl_log(RL_LOG_INFO, "present", "%s -> mailbox: p50 %.2f ms, grid %.2f ms, retry in %u s",
               f->probing ? "fifo probe" : "fifo", median / 1e6, period / 1e6, seconds);
        return true;
    }
    return false;
}

int64_t rl_fg_smooth(int64_t avg, int64_t sample)
{
    sample = sample < 2000000 ? 2000000 : sample > 100000000 ? 100000000 : sample;
    return avg <= 0 ? sample : avg + (sample - avg) / 8;
}

/* ------------------------------------------------------------------------------------------------ camera */

/** @brief Inverts the row major 4x4 m into out (Gauss-Jordan, partial pivoting); false when singular or not finite. */
static bool invert4(const double m[16], double out[16])
{
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            a[r][c] = m[r * 4 + c];
            a[r][4 + c] = r == c;
        }
    for (int col = 0; col < 4; col++) {
        int best = col;
        for (int r = col + 1; r < 4; r++)
            if (fabs(a[r][col]) > fabs(a[best][col]))
                best = r;
        if (!(fabs(a[best][col]) > 1e-30))
            return false;
        for (int c = 0; c < 8; c++) {
            double t = a[col][c];
            a[col][c] = a[best][c];
            a[best][c] = t;
        }
        double d = 1.0 / a[col][col];
        for (int c = 0; c < 8; c++)
            a[col][c] *= d;
        for (int r = 0; r < 4; r++)
            if (r != col) {
                double k = a[r][col];
                for (int c = 0; c < 8; c++)
                    a[r][c] -= k * a[col][c];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            out[r * 4 + c] = a[r][4 + c];
            if (!isfinite(out[r * 4 + c]))
                return false;
        }
    return true;
}

static void mul4(const double a[16], const double b[16], double out[16])
{
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            out[r * 4 + c] = 0;
            for (int k = 0; k < 4; k++)
                out[r * 4 + c] += a[r * 4 + k] * b[k * 4 + c];
        }
}

static void to_float(const double *in, float *out)
{
    for (int i = 0; i < 16; i++)
        out[i] = (float)in[i];
}

bool rl_fg_camera_from(const float vp[16], const float reproject[16], bool depth_minus_one, rl_fg_camera *out)
{
    double m[16], re[16];
    for (int i = 0; i < 16; i++) {
        m[i] = vp[i];
        re[i] = reproject[i];
        if (!isfinite(m[i]) || !isfinite(re[i]))
            return false;
    }
    /* clip = proj * view * p, where proj has w = view depth: the w row is the view's depth axis (unit length). */
    const double *r0 = m, *r1 = m + 4, *r2 = m + 8, *r3 = m + 12;
    double g2 = r3[0] * r3[0] + r3[1] * r3[1] + r3[2] * r3[2];
    if (!(g2 > 1e-12) || (m[12] == 0 && m[13] == 0 && m[14] == 0))
        return false;
    double cx = (r0[0] * r3[0] + r0[1] * r3[1] + r0[2] * r3[2]) / g2;
    double cy = (r1[0] * r3[0] + r1[1] * r3[1] + r1[2] * r3[2]) / g2;
    double ex[3] = { r0[0] - cx * r3[0], r0[1] - cx * r3[1], r0[2] - cx * r3[2] };
    double ey[3] = { r1[0] - cy * r3[0], r1[1] - cy * r3[1], r1[2] - cy * r3[2] };
    double fx = sqrt(ex[0] * ex[0] + ex[1] * ex[1] + ex[2] * ex[2]), fy = sqrt(ey[0] * ey[0] + ey[1] * ey[1] + ey[2] * ey[2]);
    double a = (r2[0] * r3[0] + r2[1] * r3[1] + r2[2] * r3[2]) / g2, b = r2[3] - a * r3[3];
    if (!(fx > 1e-9) || !(fy > 1e-9))
        return false;
    /* To depth 0 to 1: z' = (z + w) / 2. */
    const double z01[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.5, 0.5, 0, 0, 0, 1 };
    const double id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    const double *t = depth_minus_one ? z01 : id;
    if (depth_minus_one) {
        a = (a + 1.0) * 0.5;
        b *= 0.5;
    }
    double proj[16] = { fx, 0, cx, 0, 0, fy, cy, 0, 0, 0, a, b, 0, 0, 1, 0 }, inv[16], ti[16], tr[16], prev[16], back[16];
    if (!invert4(proj, inv) || !invert4(t, ti))
        return false;
    mul4(t, re, tr);
    mul4(tr, ti, prev);
    if (!invert4(prev, back))
        return false;
    to_float(proj, out->view_to_clip);
    to_float(inv, out->clip_to_view);
    to_float(prev, out->clip_to_prev);
    to_float(back, out->prev_to_clip);
    /* Depth 0 and 1 are where view depth is -b / a and b / (1 - a); zero or negative: not on that side. */
    double d0 = fabs(a) > 1e-12 ? -b / a : -1.0, d1 = fabs(1.0 - a) > 1e-12 ? b / (1.0 - a) : -1.0;
    double lo = d0 > 0 && d1 > 0 ? fmin(d0, d1) : d1 > 0 ? d1 : d0, hi = d0 > 0 && d1 > 0 ? fmax(d0, d1) : 1e10;
    out->near_plane = (float)(lo > 0 ? lo : 0.1);
    out->far_plane = (float)(hi > lo ? hi : 1e10);
    out->fov_y = (float)(2.0 * atan(1.0 / fy));
    return true;
}

/* ------------------------------------------------------------------------------------------------ stats */

#define STATS_NS 5000000000ll
#define INTERVALS 4096u

rl_fg_break rl_fg_history_begin(rl_fg_history *h, uint64_t previous, bool flow)
{
    rl_fg_break reason = !h->last ? RL_FG_START : h->last != previous ? (h->pending ? h->pending : RL_FG_MISSED)
                                : h->flow != flow ? RL_FG_SOURCE : RL_FG_CONTINUE;
    h->pending = RL_FG_CONTINUE;
    h->breaks[reason]++;
    return reason;
}

void rl_fg_history_end(rl_fg_history *h, uint64_t current, bool flow)
{
    h->last = current;
    h->flow = flow;
}

bool rl_fg_vendor_seed(rl_fg_history *h, uint64_t previous, uint64_t current, bool flow)
{
    if (h->pending)
        h->last = 0;
    bool seed = rl_fg_history_begin(h, previous, flow) != RL_FG_CONTINUE;
    rl_fg_history_end(h, current, flow);
    return seed;
}

void rl_fg_history_skip(rl_fg_history *h, rl_fg_break why)
{
    if (!h->pending)
        h->pending = why;
}

static struct {
    pthread_mutex_t mu;
    int64_t since, last_queued;
    uint64_t made, game, on_time, skipped;
    const char *skip_why;
    rl_fg_history history;
    bool seeded;
    uint32_t n;
    int32_t gap_us[INTERVALS];
} S = { .mu = PTHREAD_MUTEX_INITIALIZER };

static int cmp_i32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

static void stats_flush(int64_t now)
{
    double secs = (double)(now - S.since) / 1e9;
    uint64_t total = S.made + S.game;
    if (total && secs > 0) {
        qsort(S.gap_us, S.n, sizeof S.gap_us[0], cmp_i32);
        double p50 = S.n ? S.gap_us[S.n / 2] / 1000.0 : 0, p90 = S.n ? S.gap_us[S.n * 9 / 10] / 1000.0 : 0,
               p99 = S.n ? S.gap_us[S.n * 99 / 100] / 1000.0 : 0;
        rl_log(RL_LOG_INFO, "present",
               "frame generation: %.1f presents/s (%.1f made, %.1f game), %llu game frames without made frames%s%s, "
               "present interval p50 %.2f p90 %.2f p99 %.2f ms, %.0f%% within 1 ms of due",
               total / secs, S.made / secs, S.game / secs, (unsigned long long)S.skipped, S.skip_why ? ": last " : "",
               S.skip_why ? S.skip_why : "", p50, p90, p99, 100.0 * (double)S.on_time / (double)total);
    }
    uint32_t *b = S.history.breaks;
    rl_log(RL_LOG_INFO, "present", "FI history in %.3f s: continued %u, start %u, hitch %u, missing field %u, "
           "resize %u, failed %u, motion source changed %u, missed image %u, HUD unavailable %u", secs, b[RL_FG_CONTINUE],
           b[RL_FG_START], b[RL_FG_HITCH], b[RL_FG_NO_FIELD], b[RL_FG_SIZE], b[RL_FG_FAILED], b[RL_FG_SOURCE],
           b[RL_FG_MISSED], b[RL_FG_HUD]);
    memset(b, 0, sizeof S.history.breaks);
    S.since = now;
    S.made = S.game = S.on_time = S.skipped = 0;
    S.skip_why = NULL;
    S.n = 0;
}

void rl_fg_note_present(bool made, int64_t due, int64_t queued)
{
    pthread_mutex_lock(&S.mu);
    if (!S.since)
        S.since = queued;
    if (S.last_queued && S.n < INTERVALS) {
        int64_t gap = (queued - S.last_queued) / 1000;
        S.gap_us[S.n++] = gap > INT32_MAX ? INT32_MAX : (int32_t)gap;
    }
    S.last_queued = queued;
    if (made)
        S.made++;
    else
        S.game++;
    if (due > 0 && llabs(queued - due) <= 1000000)
        S.on_time++;
    if (queued - S.since >= STATS_NS)
        stats_flush(queued);
    pthread_mutex_unlock(&S.mu);
}

void rl_fg_note_skip(rl_fg_break why)
{
    pthread_mutex_lock(&S.mu);
    S.skipped++;
    static const char *const reasons[RL_FG_BREAKS] = {
        [RL_FG_START] = "no game frame before", [RL_FG_HITCH] = "a hitch", [RL_FG_NO_FIELD] = "no motion",
        [RL_FG_SIZE] = "the size changed", [RL_FG_FAILED] = "the make failed", [RL_FG_HUD] = "the HUD pass was unavailable"
    };
    if (S.seeded && why == RL_FG_FAILED)
        S.skip_why = "seeding frame history";
    else {
        S.skip_why = reasons[why];
        rl_fg_history_skip(&S.history, why);
    }
    S.seeded = false;
    pthread_mutex_unlock(&S.mu);
}

/* ------------------------------------------------------------------------------------------------ GPU state */

#define RING 6u
#define RECORDS 32u
#define CB_STRIDE 256u
#define GRAVE 16u
#define MUTABLE_EXTENDED 0x108u
/** @brief Guest frames a capture's descriptors live: the presenter never runs further behind than its slots. */
#define CAP_FRAMES 6u

/** @brief fg_field.comp's Params, std140. */
typedef struct cb_field {
    int32_t origin[2], size[2];
    float scale[2], unjitter[2];
    int32_t morigin[2], msize[2];
    int32_t flags, pad[3];
} cb_field;

static const rl_ffx_bind g_mvec_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
};
static const rl_ffx_bind g_field_binds[] = {
    { 0, 0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
    { 0, 2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
    { 0, 3, RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER },
    { 0, 4, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
};
/** @brief One motion field of the ring: its image (as large as the largest render size seen), the frame's part. */
typedef struct field {
    rl_ffx_image im;
    /** @brief The depth as the game wrote it (R32F, as large as im), for a vendor generator. */
    rl_ffx_image depth;
    /** @brief The camera the game's frame was drawn with (rl_fg_camera_from), when the layer gave a view-projection. */
    rl_fg_camera camera;
    bool has_camera, depth_inverted, has_depth;
    uint32_t cap_w, cap_h, w, h;
    uint64_t number, previous;
    float rect[4];
    bool reset, fresh, tentative;
    /** @brief The upscaler's output when it was captured (unless RELIFT_FG_HUDLESS=0): the frame before its UI. */
    rl_ffx_image hudless, ui;
    bool has_ui;
    uint32_t hl_w, hl_h;
    bool has_hudless;
    bool linear_scene;
} field;

/** @brief A uniform buffer and descriptor pool used by one side. */
typedef struct side {
    rlvk_handle pool, cb, cb_memory;
    uint32_t used;
} side;

/** @brief A made frame's image: the frame's format, mutable, with a UNORM storage view. */
typedef struct made_image {
    rlvk_handle image, memory, view;
    uint32_t w, h;
    int32_t format;
    bool encode;
} made_image;

/* The host ABI is plain Vulkan handles. No provider headers or libraries at build time. */
typedef struct vendor_device {
    uint64_t instance, physical, device;
    uint32_t width, height, inverted_depth;
} vendor_device;

typedef rl_fg_vendor_frame vendor_frame;
enum { VF_DEPTH_INVERTED = RL_FG_VF_DEPTH_INVERTED, VF_CAMERA = RL_FG_VF_CAMERA, VF_HUDLESS = RL_FG_VF_HUDLESS,
       VF_DEPTH = RL_FG_VF_DEPTH, VF_MOTION = RL_FG_VF_MOTION };

typedef struct vendor_fg {
    int (*create)(const vendor_device *);
    int (*record)(const vendor_frame *);
    int (*destroy)(void);
    uint32_t w, h;
    uint64_t id;
    bool failed, reported;
    rl_ffx_image color, motion, depth, uv;
    made_image hudless;
    /** @brief The presentation slot in its own format (DLSS), and the descriptors of the motion pass. */
    made_image backbuffer;
    side mvec;
    /** @brief The last field's depth and camera, held through the game's still-camera frames (scene only). */
    bool has_depth, depth_inverted, has_camera;
    rl_fg_camera camera;
} vendor_fg;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static struct {
    vendor_fg vendor[2];
    int using_vendor;
    bool started, failed;
    rl_post_device dev;
    rl_ffx_vk vk;
    rl_ffx_pipeline field_pipe, mvec_pipe;
    /** @brief The optical flow's field (rl_fg_make with RL_FG_FLOW): none, FidelityFX gets a zero field. */
    field flow;
    field ring[RING];
    /** @brief A candidate scene before the UI draw; the guest layer checks the target again at present. */
    field pending;
    uint64_t number;
    float prev_jitter[2];
    /** @brief The capture side's constants and sets, one per guest frame in flight, up to CAP_FRAMES (reset when the last batch holding it is reaped). */
    side caps[CAP_FRAMES];
    /** @brief The batch slots whose batches hold each capture side, the side this guest frame captures into, and its frame. */
    rl_slot_ring cap_held;
    uint64_t cap_frame;
    uint32_t cap_cur;
    /** @brief The camera motion passes for captures made from a detected camera, one per guest frame as caps. */
    rl_scenein *scene[CAP_FRAMES];
    made_image made[RL_FG_MADE_MAX];
    /**
     * @brief Views the last make read (the game frames, and the field's nearness as depth), destroyed at the next
     * (after the presenter's fence).
     */
    rlvk_handle views[3];
    /** @brief FidelityFX frame interpolation, its output (RGBA16F, blitted into the made frame) and a zero field. */
    rl_ffxfi *fi;
    bool fi_failed;
    rl_ffx_image fi_out, fi_alternate, zero;
    uint32_t fi_out_w, fi_out_h, fi_alt_w, fi_alt_h, zero_w, zero_h;
    /** @brief The current and previous HUD-less frames in the presented frames' format, as FidelityFX compares them. */
    made_image hl[2];

    /** @brief Field images replaced while captures may still read them, freed GRAVE captures later. */
    rl_ffx_image grave[RING];
    uint64_t grave_at[RING];
} G;

static bool side_new(side *s)
{
    rlvk_descriptor_pool_size ps[4] = {
        { RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, RECORDS * 5 },
        { RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, RECORDS * 2 },
        { RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, RECORDS },
        { RLVK_DESCRIPTOR_TYPE_SAMPLER, RECORDS },
    };
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = RECORDS, .poolSizeCount = 4, .pPoolSizes = ps
    };
    if (G.vk.vkCreateDescriptorPool(G.vk.device, &dp, NULL, &s->pool) != RLVK_SUCCESS)
        return false;
    rlvk_buffer_create_info bi = { .sType = RLVK_ST_BUFFER_CREATE_INFO,
                                   .size = CB_STRIDE * RECORDS,
                                   .usage = RLVK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (G.vk.vkCreateBuffer(G.vk.device, &bi, NULL, &s->cb) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    G.vk.vkGetBufferMemoryRequirements(G.vk.device, s->cb, &req);
    return rl_ffx_bind_memory(&G.vk, &req, &s->cb_memory) &&
           G.vk.vkBindBufferMemory(G.vk.device, s->cb, s->cb_memory, 0) == RLVK_SUCCESS;
}

static void side_free(side *s)
{
    if (s->cb)
        G.vk.vkDestroyBuffer(G.vk.device, s->cb, NULL);
    if (s->cb_memory)
        G.vk.vkFreeMemory(G.vk.device, s->cb_memory, NULL);
    if (s->pool)
        G.vk.vkDestroyDescriptorPool(G.vk.device, s->pool, NULL);
    memset(s, 0, sizeof *s);
}

/** @brief Brings the pipelines up on d (lock held); false (and off for the run) when they cannot start. */
static bool start(const rl_post_device *d)
{
    if (G.started)
        return G.dev.device == d->device;
    if (G.failed)
        return false;
    G.failed = true;
    G.dev = *d;
    if (!rl_ffx_vk_load(&G.vk, d, "frame generation"))
        return false;
    bool sides = true;
    for (uint32_t i = 0; i < CAP_FRAMES; i++)
        sides = sides && side_new(&G.caps[i]);
    if (!rl_ffx_pipeline_new(&G.vk, rl_post_spv_fg_field, sizeof rl_post_spv_fg_field, g_field_binds, 5, 0, NULL, 0, 0,
                             &G.field_pipe) ||
        !rl_ffx_pipeline_new(&G.vk, rl_post_spv_fg_mvec, sizeof rl_post_spv_fg_mvec, g_mvec_binds, 2, 0, NULL, 0, 0,
                             &G.mvec_pipe) ||
        !sides) {
        rl_log(RL_LOG_WARN, "present", "frame generation did not start: its pipelines or buffers failed");
        return false;
    }
    G.failed = false;
    G.started = true;
    rl_log(RL_LOG_INFO, "present", "frame generation: motion fields from the upscaler's inputs");
    return true;
}

/** @brief A descriptor set of p from side s, with n writes (their dstSet filled in here). */
static rlvk_handle set_of(side *s, const rl_ffx_pipeline *p, rlvk_write_descriptor_set *wr, uint32_t n)
{
    rlvk_handle set = 0;
    rlvk_descriptor_set_allocate_info da = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = s->pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &p->set_layout };
    if (G.vk.vkAllocateDescriptorSets(G.vk.device, &da, &set) != RLVK_SUCCESS)
        return 0;
    for (uint32_t i = 0; i < n; i++)
        wr[i].dstSet = set;
    G.vk.vkUpdateDescriptorSets(G.vk.device, n, wr, 0, NULL);
    return set;
}

static rlvk_write_descriptor_set img_write(uint32_t binding, int32_t type, const rlvk_descriptor_image_info *ii)
{
    return (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                        .dstBinding = binding,
                                        .descriptorCount = 1,
                                        .descriptorType = type,
                                        .pImageInfo = ii };
}

static rlvk_write_descriptor_set cb_write(uint32_t binding, const rlvk_descriptor_buffer_info *bi)
{
    return (rlvk_write_descriptor_set){ .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                                        .dstBinding = binding,
                                        .descriptorCount = 1,
                                        .descriptorType = RLVK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                        .pBufferInfo = bi };
}

static void to_layout(uint64_t cmd, rlvk_handle image, int32_t from, int32_t to, uint32_t src_access, uint32_t dst_access)
{
    const uint32_t stages = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    rlvk_image_memory_barrier ib = { .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
                                     .srcAccessMask = src_access,
                                     .dstAccessMask = dst_access,
                                     .oldLayout = from,
                                     .newLayout = to,
                                     .srcQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = (uint32_t)RLVK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    G.vk.vkCmdPipelineBarrier(cmd, stages, stages, 0, 0, NULL, 0, NULL, 1, &ib);
}

static const uint32_t RW = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT;

/** @brief Writes constants c (n bytes) at the side's next record and barriers them; the offset, or ~0u when full. */
static uint32_t constants(side *s, uint64_t cmd, const void *c, uint32_t n)
{
    if (s->used == RECORDS)
        return ~0u;
    uint32_t off = s->used++ * CB_STRIDE;
    G.vk.vkCmdUpdateBuffer(cmd, s->cb, off, n, c);
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT | RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_WRITE_BIT, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   RW | RLVK_ACCESS_UNIFORM_READ_BIT);
    return off;
}

static void dispatch(uint64_t cmd, const rl_ffx_pipeline *p, rlvk_handle set, uint32_t w, uint32_t h)
{
    G.vk.vkCmdBindPipeline(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->pipe);
    G.vk.vkCmdBindDescriptorSets(cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->layout, 0, 1, &set, 0, NULL);
    G.vk.vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
}

static void bury(rl_ffx_image *im)
{
    for (uint32_t i = 0; i < RING; i++)
        if (!G.grave[i].image) {
            G.grave[i] = *im;
            G.grave_at[i] = G.number;
            memset(im, 0, sizeof *im);
            return;
        }
    rl_ffx_image_free(&G.vk, im);
}

static void dig(bool all)
{
    for (uint32_t i = 0; i < RING; i++)
        if (G.grave[i].image && (all || G.number >= G.grave_at[i] + GRAVE))
            rl_ffx_image_free(&G.vk, &G.grave[i]);
}

/* ------------------------------------------------------------------------------------------------ capture */

/**
 * @brief Whether the upscaler's output is kept as the frame without its UI (unless RELIFT_FG_HUDLESS=0): right for a
 * game that draws only its UI after the upscaler, wrong for one that also runs post effects there (FidelityFX then
 * takes every changed pixel for UI and shows the new frame).
 */
static bool hudless_wanted(void)
{
    const char *e = getenv("RELIFT_FG_HUDLESS");
    return !e || !*e || !strcmp(e, "upscaler");
}

/** @brief Copies in's output rectangle (the upscaler's output, general layout) into f's HUD-less image (RGBA16F). */
static void keep_hudless(uint64_t cmd, field *f, const rl_upscale_inputs *in)
{
    f->has_hudless = false;
    uint32_t w = in->out_rect.width, h = in->out_rect.height;
    if (!in->out.image || !w || !h)
        return;
    if (!f->hudless.image || f->hl_w != w || f->hl_h != h) {
        if (f->hudless.image)
            bury(&f->hudless);
        if (f->ui.image)
            bury(&f->ui);
        f->hl_w = f->hl_h = 0;
        if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, &f->hudless)) {
            rl_ffx_image_free(&G.vk, &f->hudless);
            return;
        }
        f->hl_w = w;
        f->hl_h = h;
        to_layout(cmd, f->hudless.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
    }
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_WRITE_BIT, RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RLVK_ACCESS_TRANSFER_READ_BIT | RLVK_ACCESS_TRANSFER_WRITE_BIT);
    rlvk_image_blit b = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, in->out.level, in->out.layer, 1 },
                          .srcOffsets = { { (int32_t)in->out_rect.x, (int32_t)in->out_rect.y, 0 },
                                          { (int32_t)(in->out_rect.x + w), (int32_t)(in->out_rect.y + h), 1 } },
                          .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)w, (int32_t)h, 1 } } };
    G.vk.vkCmdBlitImage(cmd, in->out.image, RLVK_IMAGE_LAYOUT_GENERAL, f->hudless.image, RLVK_IMAGE_LAYOUT_GENERAL, 1,
                        &b, RLVK_FILTER_NEAREST);
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                   RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_READ_BIT);
    f->has_hudless = true;
    f->linear_scene = in->out.format == RLVK_FORMAT_B10G11R11_UFLOAT_PACK32;
}

uint64_t rl_fg_scene_capture(const rl_post_device *d, uint64_t cmd, const rl_upscale_image *image, rl_upscale_rect rect)
{
    if (!d || !cmd || !image || !image->image || !rect.width || !rect.height || rect.width > image->width ||
        rect.height > image->height || rect.x > image->width - rect.width || rect.y > image->height - rect.height ||
        !rl_fg_wanted() || !hudless_wanted())
        return 0;
    pthread_mutex_lock(&g_mu);
    uint64_t token = 0;
    if (start(d)) {
        rl_upscale_inputs in = { .out = *image, .out_rect = rect };
        G.pending.has_ui = false;
        keep_hudless(cmd, &G.pending, &in);
        if (G.pending.has_hudless)
            token = ++G.pending.number;
    }
    pthread_mutex_unlock(&g_mu);
    return token;
}

bool rl_fg_ui_target(uint64_t token, uint64_t cmd, rl_upscale_image *target)
{
    pthread_mutex_lock(&g_mu);
    field *f = &G.pending;
    bool ok = target && cmd && token && token == f->number && f->has_hudless;
    if (ok && !f->ui.image) {
        ok = rl_ffx_image_new_usage(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, f->hl_w, f->hl_h, 1,
                                    RLVK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &f->ui);
        if (ok)
            to_layout(cmd, f->ui.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
        else
            rl_ffx_image_free(&G.vk, &f->ui);
    }
    if (ok) {
        *target = (rl_upscale_image){ .image = f->ui.image, .handle = f->ui.view, .width = f->hl_w,
                                      .height = f->hl_h, .format = RLVK_FORMAT_R16G16B16A16_SFLOAT };
        f->has_ui = true;
    }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

bool rl_fg_scene_attach(uint64_t token, uint64_t number, uint64_t previous)
{
    pthread_mutex_lock(&g_mu);
    bool flow = !number;
    bool ok = (flow || number == G.number) && token && token == G.pending.number && G.pending.has_hudless;
    if (ok) {
        if (flow)
            number = G.number + 1;
        field *f = &G.ring[number % RING];
        /* Reuse the old ring slot's allocation for the next candidate. No transfer or host wait at present. */
        field old = *f;
        f->previous = previous;
        f->hudless = G.pending.hudless;
        f->ui = G.pending.ui;
        f->has_ui = G.pending.has_ui;
        G.pending.ui = old.ui;
        f->hl_w = G.pending.hl_w;
        f->hl_h = G.pending.hl_h;
        f->has_hudless = true;
        f->linear_scene = G.pending.linear_scene;
        G.pending.hudless = old.hudless;
        G.pending.hl_w = old.hl_w;
        G.pending.hl_h = old.hl_h;
        G.pending.has_hudless = false;
        if (flow) {
            /* Publish the scene even without a camera. A zero active width means optical flow only. */
            f->number = number;
            f->w = f->h = 0;
            f->reset = false;
            __atomic_store_n(&G.number, number, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

/** @brief The batch slot being recorded (rl_fg_slot). */
static uint32_t g_slot;

void rl_fg_slot(uint32_t slot) { g_slot = slot; }

/**
 * @brief The place of this guest frame's capture side (lock held, started), held by the batch slot being recorded:
 * the first side from the frame's own place in the ring that no unfinished batch holds; -1 when every side is held.
 */
static int32_t cap_entry(void)
{
    uint64_t f = rl_frame_count();
    if (G.cap_frame != f + 1) {
        int32_t pick = rl_slot_ring_pick(&G.cap_held, CAP_FRAMES, (uint32_t)(f % CAP_FRAMES));
        if (pick < 0)
            return -1;
        G.cap_cur = (uint32_t)pick;
        G.cap_frame = f + 1;
    }
    rl_slot_ring_hold(&G.cap_held, G.cap_cur, g_slot);
    return (int32_t)G.cap_cur;
}

static void capture(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in, bool tentative)
{
    if (!d || !cmd || !in || !rl_fg_wanted())
        return;
    bool motion = in->motion.handle != 0, depth = in->depth.handle != 0;
    uint32_t rw = in->in.width, rh = in->in.height;
    if (!motion || !rw || !rh || !in->out.width || !in->out.height)
        return;
    pthread_mutex_lock(&g_mu);
    int32_t entry = start(d) ? cap_entry() : -1;
    side *cap = entry < 0 ? NULL : &G.caps[entry];
    if (!cap || cap->used + 1 > RECORDS) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    dig(false);
    uint64_t number = G.number + 1;
    field *f = &G.ring[number % RING];
    if (f->cap_w < rw || f->cap_h < rh) {
        if (f->im.image)
            bury(&f->im);
        if (f->depth.image)
            bury(&f->depth);
        f->cap_w = f->cap_h = 0;
        if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, rw, rh, 1, &f->im) ||
            !rl_ffx_image_new(&G.vk, RLVK_FORMAT_R32_SFLOAT, rw, rh, 1, &f->depth)) {
            rl_ffx_image_free(&G.vk, &f->im);
            rl_ffx_image_free(&G.vk, &f->depth);
            pthread_mutex_unlock(&g_mu);
            return;
        }
        f->cap_w = rw;
        f->cap_h = rh;
        f->fresh = true;
    }
    if (f->fresh) {
        to_layout(cmd, f->im.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
        to_layout(cmd, f->depth.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
        f->fresh = false;
    }
    cb_field c = {
        .origin = { (int32_t)in->in.x, (int32_t)in->in.y },
        .size = { (int32_t)rw, (int32_t)rh },
        .scale = { in->motion_scale[0], in->motion_scale[1] },
        .morigin = { (int32_t)in->out_rect.x, (int32_t)in->out_rect.y },
        .msize = { (int32_t)in->out_rect.width, (int32_t)in->out_rect.height },
        .flags = (in->motion_display_size ? 1 : 0) | (in->depth_inverted ? 2 : 0) | (depth ? 4 : 0) | (motion ? 8 : 0),
    };
    if (in->motion_jittered && !in->reset) {
        c.unjitter[0] = G.prev_jitter[0] - in->jitter[0];
        c.unjitter[1] = G.prev_jitter[1] - in->jitter[1];
    }
    G.prev_jitter[0] = in->jitter[0];
    G.prev_jitter[1] = in->jitter[1];
    uint32_t off = constants(cap, cmd, &c, sizeof c);
    rlvk_descriptor_image_info ii[4] = {
        { .imageView = motion ? in->motion.handle : in->depth.handle, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = depth ? in->depth.handle : in->motion.handle, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = f->im.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = f->depth.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
    };
    rlvk_descriptor_buffer_info bi = { .buffer = cap->cb, .offset = off, .range = sizeof c };
    rlvk_write_descriptor_set wr[5] = { img_write(0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[0]),
                                        img_write(1, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[1]),
                                        img_write(2, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[2]), cb_write(3, &bi),
                                        img_write(4, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[3]) };
    rlvk_handle set = set_of(cap, &G.field_pipe, wr, 5);
    if (!set) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    dispatch(cmd, &G.field_pipe, set, rw, rh);
    rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW,
                   RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                   RW | RLVK_ACCESS_TRANSFER_READ_BIT);
    /* Camera reconstruction may feed an actual upscaler. Only standalone camera captures lack an output image. */
    f->has_ui = false;
    if (in->out.image && hudless_wanted())
        keep_hudless(cmd, f, in);
    else
        f->has_hudless = false;
    f->has_depth = depth;
    f->depth_inverted = in->depth_inverted;
    f->has_camera = in->has_view_proj && rl_fg_camera_from(in->view_proj, in->reproject, in->depth_minus_one, &f->camera);
    f->w = rw;
    f->h = rh;
    f->reset = in->reset;
    f->tentative = tentative;
    f->previous = number - 1;
    f->rect[0] = (float)in->out_rect.x / (float)in->out.width;
    f->rect[1] = (float)in->out_rect.y / (float)in->out.height;
    f->rect[2] = (float)in->out_rect.width / (float)in->out.width;
    f->rect[3] = (float)in->out_rect.height / (float)in->out.height;
    f->number = number;
    __atomic_store_n(&G.number, number, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_mu);
}

void rl_fg_capture(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in)
{
    capture(d, cmd, in, false);
}

bool rl_motion_camera(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in, rl_upscale_inputs *staged)
{
    if (!d || !cmd || !in || !staged || !in->depth.handle || !in->camera_motion || !rl_motion_wanted())
        return false;
    pthread_mutex_lock(&g_mu);
    bool ok = start(d);
    rl_scenein *sc = NULL;
    if (ok) {
        int32_t i = cap_entry();
        if (i >= 0) {
            if (!G.scene[i])
                G.scene[i] = rl_scenein_new(d);
            sc = G.scene[i];
        }
    }
    pthread_mutex_unlock(&g_mu);
    if (!sc || !rl_scenein_before(sc, cmd, in, staged, false) || !staged->motion.handle)
        return false;
    return true;
}

bool rl_fg_capture_camera(const rl_post_device *d, uint64_t cmd, const rl_upscale_inputs *in, bool tentative)
{
    rl_upscale_inputs staged;
    if (!rl_fg_wanted() || !rl_motion_camera(d, cmd, in, &staged))
        return false;
    uint64_t before = rl_fg_latest();
    capture(d, cmd, &staged, tentative);
    return rl_fg_latest() != before;
}

void rl_fg_capture_retire_slot(uint32_t slot)
{
    pthread_mutex_lock(&g_mu);
    uint32_t freed = G.started ? rl_slot_ring_release(&G.cap_held, CAP_FRAMES, slot) : 0;
    for (uint32_t i = 0; i < CAP_FRAMES; i++)
        if (freed & (1u << i)) {
            G.vk.vkResetDescriptorPool(G.vk.device, G.caps[i].pool, 0);
            G.caps[i].used = 0;
            rl_scenein_retire(G.scene[i]);
        }
    pthread_mutex_unlock(&g_mu);
}

bool rl_fg_scene_only(uint64_t number)
{
    pthread_mutex_lock(&g_mu);
    const field *f = &G.ring[number % RING];
    bool scene = number && f->number == number && !f->w;
    pthread_mutex_unlock(&g_mu);
    return scene;
}

bool rl_fg_flow_allowed(void)
{
    const char *e = getenv("RELIFT_FG_FLOW");
    return !(e && !strcmp(e, "0"));
}

uint32_t rl_fg_most(void) { return 2; }

bool rl_fg_still_is_field(uint32_t method) { return method == RL_FG_METHOD_DLSSG; }

bool rl_fg_wanted(void)
{
#ifdef __ANDROID__
    static rl_setting_cache method;
    if (rl_setting_cached("video.frame_generation_method", RL_SETTING_ENUM, &method) == RL_FG_METHOD_ADRENO)
        return false;
#endif
    static rl_setting_cache generation;
    return rl_setting_cached("video.frame_generation", RL_SETTING_ENUM, &generation) != RL_FG_OFF;
}

uint64_t rl_fg_latest(void) { return __atomic_load_n(&G.number, __ATOMIC_ACQUIRE); }

/* ------------------------------------------------------------------------------------------------ make */

static bool made_fit(made_image *m, uint32_t w, uint32_t h, int32_t format)
{
    if (m->image && m->w == w && m->h == h && m->format == format)
        return true;
    if (m->view)
        G.vk.vkDestroyImageView(G.vk.device, m->view, NULL);
    if (m->image)
        G.vk.vkDestroyImage(G.vk.device, m->image, NULL);
    if (m->memory)
        G.vk.vkFreeMemory(G.vk.device, m->memory, NULL);
    memset(m, 0, sizeof *m);
    rlvk_image_create_info ci = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO,
        .flags = MUTABLE_EXTENDED,
        .imageType = RLVK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL,
        .usage = RLVK_IMAGE_USAGE_STORAGE_BIT | RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT |
                 RLVK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (G.vk.vkCreateImage(G.vk.device, &ci, NULL, &m->image) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    G.vk.vkGetImageMemoryRequirements(G.vk.device, m->image, &req);
    if (!rl_ffx_bind_memory(&G.vk, &req, &m->memory) ||
        G.vk.vkBindImageMemory(G.vk.device, m->image, m->memory, 0) != RLVK_SUCCESS ||
        !(m->view = rl_ffx_view(&G.vk, m->image, RLVK_FORMAT_R8G8B8A8_UNORM, 0, 1)))
        return false;
    m->w = w;
    m->h = h;
    m->format = format;
    return true;
}

static void drop_views(void)
{
    for (uint32_t i = 0; i < 3; i++)
        if (G.views[i]) {
            G.vk.vkDestroyImageView(G.vk.device, G.views[i], NULL);
            G.views[i] = 0;
        }
}

void rl_fg_prepare(const rl_post_device *d)
{
    if (!d)
        return;
    pthread_mutex_lock(&g_mu);
    (void)start(d);
    pthread_mutex_unlock(&g_mu);
}

/** @brief Makes *im w by h (RGBA16F) when its size differs; *fresh when it was made (its layout undefined). */
static bool fit_image(rl_ffx_image *im, uint32_t *iw, uint32_t *ih, uint32_t w, uint32_t h, bool *fresh)
{
    if (im->image && *iw == w && *ih == h)
        return true;
    rl_ffx_image_free(&G.vk, im);
    *iw = *ih = 0;
    if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, im))
        return false;
    *iw = w;
    *ih = h;
    *fresh = true;
    return true;
}

/**
 * @brief Makes *m a sampled image of format, w by h, with a view of it (a transfer destination); keeps it when it fits.
 */
static bool plain_fit(made_image *m, uint32_t w, uint32_t h, int32_t format, bool linear)
{
    /* A linear scene can be encoded by the game's last draw into a UNORM display image.
     * Blit to sRGB to do the same conversion, then sample the encoded bytes like the slot. */
    bool encode = linear && format == RLVK_FORMAT_R8G8B8A8_UNORM;
    if (m->image && m->w == w && m->h == h && m->format == format && m->encode == encode)
        return true;
    if (m->view)
        G.vk.vkDestroyImageView(G.vk.device, m->view, NULL);
    if (m->image)
        G.vk.vkDestroyImage(G.vk.device, m->image, NULL);
    if (m->memory)
        G.vk.vkFreeMemory(G.vk.device, m->memory, NULL);
    memset(m, 0, sizeof *m);
    rlvk_image_create_info ci = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO,
        /* Mutable: a vendor generator views it as the UNORM sibling of the slot format, as it does the output. */
        .flags = RLVK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
        .imageType = RLVK_IMAGE_TYPE_2D,
        .format = encode ? RLVK_FORMAT_R8G8B8A8_SRGB : format,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL,
        .usage = RLVK_IMAGE_USAGE_SAMPLED_BIT | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (G.vk.vkCreateImage(G.vk.device, &ci, NULL, &m->image) != RLVK_SUCCESS)
        return false;
    rlvk_memory_requirements req;
    G.vk.vkGetImageMemoryRequirements(G.vk.device, m->image, &req);
    if (!rl_ffx_bind_memory(&G.vk, &req, &m->memory) ||
        G.vk.vkBindImageMemory(G.vk.device, m->image, m->memory, 0) != RLVK_SUCCESS ||
        !(m->view = rl_ffx_view(&G.vk, m->image, format, 0, 1)))
        return false;
    m->w = w;
    m->h = h;
    m->format = format;
    m->encode = encode;
    return true;
}

/** @brief Blits src (general layout, w by h) into dst (its own format, left in the general layout). */
static void blit_into(uint64_t cmd, rlvk_handle src, const made_image *dst)
{
    to_layout(cmd, dst->image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RLVK_ACCESS_TRANSFER_WRITE_BIT);
    rlvk_image_blit b = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .srcOffsets = { { 0, 0, 0 }, { (int32_t)dst->w, (int32_t)dst->h, 1 } },
                          .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)dst->w, (int32_t)dst->h, 1 } } };
    G.vk.vkCmdBlitImage(cmd, src, RLVK_IMAGE_LAYOUT_GENERAL, dst->image, RLVK_IMAGE_LAYOUT_GENERAL, 1, &b,
                        RLVK_FILTER_NEAREST);
}

/** @brief A view of the field image whose red is the field's nearness (its blue), as FidelityFX reads depth. */
static rlvk_handle nearness_view(rlvk_handle image)
{
    rlvk_image_view_create_info vi = {
        .sType = RLVK_ST_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = RLVK_IMAGE_VIEW_TYPE_2D,
        .format = RLVK_FORMAT_R16G16B16A16_SFLOAT,
        .components = { 5 /* VK_COMPONENT_SWIZZLE_B */, 0, 0, 0 },
        .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    rlvk_handle v = 0;
    return G.vk.vkCreateImageView(G.vk.device, &vi, NULL, &v) == RLVK_SUCCESS ? v : 0;
}

static float ffx_phase(const float *phase, uint32_t k, uint32_t made)
{
    return phase ? phase[k] : (float)(k + 1) / (float)(made + 1);
}

static void ffx_to_made(uint64_t cmd, const rl_ffx_image *src, const made_image *m)
{
    const uint32_t rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    to_layout(cmd, src->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, RW, rd);
    to_layout(cmd, m->image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              RLVK_ACCESS_TRANSFER_WRITE_BIT);
    rlvk_image_blit b = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .srcOffsets = { { 0, 0, 0 }, { (int32_t)m->w, (int32_t)m->h, 1 } },
                          .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)m->w, (int32_t)m->h, 1 } } };
    G.vk.vkCmdBlitImage(cmd, src->image, RLVK_IMAGE_LAYOUT_GENERAL, m->image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        1, &b, RLVK_FILTER_NEAREST);
    to_layout(cmd, m->image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_TRANSFER_WRITE_BIT, rd);
    to_layout(cmd, src->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_GENERAL, rd, RW);
}

/**
 * @brief rl_fg_make with FidelityFX frame interpolation (lock held, started, views dropped): the field (or, for optical
 * flow alone, a zero field) as the game's motion and nearness, prev and cur bound as they are; the frame half-way is
 * blitted into the first made image (the blit encodes sRGB), and each out[k] is the nearest of prev, it and cur.
 */
static bool ffx_make(uint64_t cmd, const field *f, bool flow, const rl_fg_frame *prev, const rl_fg_frame *cur,
                     uint32_t made, const float *phase, uint64_t out[RL_FG_MADE_MAX])
{
    const field *pf = &G.ring[f->previous % RING];
    bool previous_valid = f->previous && pf->number == f->previous;
    bool named_ui = prev->hud_field || cur->hud_field;
    if (named_ui && (!cur->hud_field || cur->hud_field != f->number || !prev->hud_field ||
                     prev->hud_field != f->previous))
        return false;
    bool explicit_ui = named_ui || f->has_ui || (previous_valid && pf->has_ui);
    bool hudless = f->has_hudless && previous_valid && pf->has_hudless &&
                   f->hl_w == cur->width && f->hl_h == cur->height && pf->hl_w == cur->width && pf->hl_h == cur->height;
    if (explicit_ui && (!hudless || !f->has_ui || !pf->has_ui))
        return false;
    bool use_prev_ui = false, use_cur_ui = false;
    for (uint32_t k = 0; explicit_ui && k < made; k++) {
        float t = ffx_phase(phase, k, made);
        use_prev_ui |= t >= 0.25f && t < 0.5f;
        use_cur_ui |= t >= 0.5f && t < 0.75f;
    }
    bool alternate = use_prev_ui && use_cur_ui;
    if (!G.fi && !G.fi_failed) {
        G.fi = rl_ffxfi_new(&G.dev);
        G.fi_failed = !G.fi;
        if (G.fi)
            rl_log(RL_LOG_INFO, "present", "frame generation: FidelityFX frame interpolation, motion from %s",
                   rl_ffxfi_has_optical_flow(G.fi) ? "the game or relift's camera search, and FidelityFX optical flow"
                                                   : "the game or relift's camera search only (no optical flow: "
                                                     "this GPU's subgroups are not 32 or 64 wide)");
    }
    if (!G.fi)
        return false;
    if (!flow && f->tentative && !rl_ffxfi_has_optical_flow(G.fi))
        return false;
    rl_ffxfi_retire(G.fi);
    bool out_fresh = false, zero_fresh = false, alt_fresh = false;
    bool copy_scenes = hudless && plain_fit(&G.hl[0], cur->width, cur->height, cur->format, f->linear_scene) &&
                       plain_fit(&G.hl[1], cur->width, cur->height, cur->format, pf->linear_scene);
    if (explicit_ui && !copy_scenes)
        return false;
    if (!fit_image(&G.fi_out, &G.fi_out_w, &G.fi_out_h, cur->width, cur->height, &out_fresh) ||
        (flow && !fit_image(&G.zero, &G.zero_w, &G.zero_h, cur->width, cur->height, &zero_fresh)) ||
        !made_fit(&G.made[0], cur->width, cur->height, cur->format) ||
        (alternate && (!made_fit(&G.made[1], cur->width, cur->height, cur->format) ||
                       !fit_image(&G.fi_alternate, &G.fi_alt_w, &G.fi_alt_h, cur->width, cur->height, &alt_fresh))))
        return false;
    const rl_ffx_image *motion = flow ? &G.zero : &f->im;
    uint32_t rw = flow ? cur->width : f->w, rh = flow ? cur->height : f->h;
    G.views[0] = rl_ffx_view(&G.vk, prev->image, prev->format, 0, 1);
    G.views[1] = rl_ffx_view(&G.vk, cur->image, cur->format, 0, 1);
    G.views[2] = nearness_view(motion->image);
    if (!G.views[0] || !G.views[1] || !G.views[2])
        return false;
    if (out_fresh)
        to_layout(cmd, G.fi_out.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
    if (alt_fresh)
        to_layout(cmd, G.fi_alternate.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0, RW);
    if (zero_fresh) {
        to_layout(cmd, G.zero.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_GENERAL, 0,
                  RLVK_ACCESS_TRANSFER_WRITE_BIT);
        rl_ffx_clear(&G.vk, cmd, G.zero.image, 0.0f, 0.0f);
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                       RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW);
    }
    const uint32_t rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    to_layout(cmd, prev->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_IMAGE_LAYOUT_GENERAL, rd,
              RLVK_ACCESS_SHADER_READ_BIT);
    to_layout(cmd, cur->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_IMAGE_LAYOUT_GENERAL, rd,
              RLVK_ACCESS_SHADER_READ_BIT);
    rl_ffxfi_prepare_in pin = {
        .depth = { .handle = G.views[2], .width = rw, .height = rh },
        .motion = { .handle = motion->view, .width = rw, .height = rh },
        .render_w = rw,
        .render_h = rh,
        .display_w = cur->width,
        .display_h = cur->height,
        .motion_scale = { (float)rw, (float)rh },
        .depth_inverted = true,
    };
    pthread_mutex_lock(&S.mu);
    bool continuous = rl_fg_history_begin(&S.history, prev->image, flow) == RL_FG_CONTINUE;
    pthread_mutex_unlock(&S.mu);
    rl_ffxfi_frame_in fin = {
        .color = { .handle = G.views[1], .width = cur->width, .height = cur->height, .image = cur->image,
                   .format = cur->format },
        .previous = { .handle = G.views[0], .width = prev->width, .height = prev->height },
        .out = { .handle = G.fi_out.view, .width = cur->width, .height = cur->height, .image = G.fi_out.image,
                 .format = RLVK_FORMAT_R16G16B16A16_SFLOAT },
        .optical_flow_only = flow,
        .gate_camera = !flow && f->tentative,
        .rect_x = flow ? 0 : (uint32_t)lroundf(f->rect[0] * (float)cur->width),
        .rect_y = flow ? 0 : (uint32_t)lroundf(f->rect[1] * (float)cur->height),
        .rect_w = flow ? 0 : (uint32_t)lroundf(f->rect[2] * (float)cur->width),
        .rect_h = flow ? 0 : (uint32_t)lroundf(f->rect[3] * (float)cur->height),
        .camera_near = 0.1f,
        .camera_far = 10000.0f,
        .fov_y = 1.0471976f,
        .frame_ms = 1000.0f / 60.0f,
        .reset = !continuous,
    };
    /* The last pass keeps the real pixel wherever it differs from the scene, so compare both
     * pictures at the precision and transfer function of the real frame. */
    if (copy_scenes) {
        blit_into(cmd, f->hudless.image, &G.hl[0]);
        blit_into(cmd, pf->hudless.image, &G.hl[1]);
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                       RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                       RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_TRANSFER_READ_BIT);
        fin.hudless_encoded = G.hl[0].encode;
        fin.ui = explicit_ui ? (use_prev_ui && !use_cur_ui ? pf->ui.view : f->ui.view) : 0;
        if (alternate) {
            fin.alternate_ui = pf->ui.view;
            fin.alternate_out = fin.out;
            fin.alternate_out.image = G.fi_alternate.image;
            fin.alternate_out.handle = G.fi_alternate.view;
        }
        fin.hudless = (rl_upscale_image){ .handle = G.hl[0].view, .width = cur->width, .height = cur->height,
                                          .image = G.hl[0].image, .format = cur->format };
        fin.previous = (rl_upscale_image){ .handle = G.hl[1].view, .width = cur->width, .height = cur->height };
    }
    hudless = fin.hudless.handle != 0;
    /* FidelityFX keeps the frame before as history (its optical flow's luminance among it) and makes nothing on a
     * reset dispatch: when the chain is broken, a reset dispatch on prev first gives it that history. */
    bool ok = true;
    if (!continuous) {
        rl_ffxfi_frame_in prime = fin;
        prime.color = (rl_upscale_image){ .handle = G.views[0], .width = prev->width, .height = prev->height };
        prime.hudless = hudless ? fin.previous : (rl_upscale_image){ 0 };
        prime.previous = hudless ? fin.previous : prime.color;
        prime.ui = 0;
        prime.alternate_ui = 0;
        prime.reset = true;
        ok = rl_ffxfi_prepare(G.fi, cmd, &pin) && rl_ffxfi_dispatch(G.fi, cmd, &prime);
        fin.reset = false;
    }
    ok = ok && rl_ffxfi_prepare(G.fi, cmd, &pin) && rl_ffxfi_dispatch(G.fi, cmd, &fin);
    to_layout(cmd, prev->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_SHADER_READ_BIT, rd);
    to_layout(cmd, cur->image, RLVK_IMAGE_LAYOUT_GENERAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              RLVK_ACCESS_SHADER_READ_BIT, rd);
    pthread_mutex_lock(&S.mu);
    rl_fg_history_end(&S.history, ok ? cur->image : 0, flow);
    pthread_mutex_unlock(&S.mu);
    if (!ok)
        return false;
    ffx_to_made(cmd, &G.fi_out, &G.made[0]);
    if (alternate)
        ffx_to_made(cmd, &G.fi_alternate, &G.made[1]);
    for (uint32_t k = 0; k < made; k++) {
        float t = ffx_phase(phase, k, made);
        out[k] = t < 0.25f ? prev->image : t >= 0.75f ? cur->image : G.made[alternate && t < 0.5f].image;
    }
    return true;
}

static void made_free(made_image *m)
{
    if (m->view)
        G.vk.vkDestroyImageView(G.vk.device, m->view, NULL);
    if (m->image)
        G.vk.vkDestroyImage(G.vk.device, m->image, NULL);
    if (m->memory)
        G.vk.vkFreeMemory(G.vk.device, m->memory, NULL);
    memset(m, 0, sizeof *m);
}

static void vendor_drop(vendor_fg *v)
{
    if (v->w)
        v->destroy();
    rl_ffx_image_free(&G.vk, &v->color);
    rl_ffx_image_free(&G.vk, &v->motion);
    rl_ffx_image_free(&G.vk, &v->depth);
    rl_ffx_image_free(&G.vk, &v->uv);
    made_free(&v->hudless);
    made_free(&v->backbuffer);
    side_free(&v->mvec);
    *v = (vendor_fg){ 0 };
}

static bool vendor_fit(vendor_fg *v, rl_vendor_kind kind, uint32_t w, uint32_t h)
{
    if (v->failed)
        return false;
    if (v->w == w && v->h == h)
        return true;
    vendor_drop(v);
    char why[256];
    const char *label = rl_vendor_label(kind);
    if (!rl_vendor_ready(kind, G.dev.device, why, sizeof why)) {
        rl_log(RL_LOG_WARN, "present", "%s unavailable: %s", label, why);
        v->failed = true;
        return false;
    }
    void *sym = rl_vendor_sym(kind, "fsrfgCreate");
    memcpy(&v->create, &sym, sizeof sym);
    sym = rl_vendor_sym(kind, "reliftFgRecord");
    memcpy(&v->record, &sym, sizeof sym);
    sym = rl_vendor_sym(kind, "fsrfgDestroy");
    memcpy(&v->destroy, &sym, sizeof sym);
    vendor_device device = { G.dev.instance, G.dev.physical_device, G.dev.device, w, h, 1 };
    const bool real = kind == RL_VENDOR_DLSSGFG;
    if (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R8G8B8A8_UNORM, w, h, 1, &v->color) ||
        !rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, &v->motion) ||
        (real && (!rl_ffx_image_new(&G.vk, RLVK_FORMAT_R32_SFLOAT, w, h, 1, &v->depth) ||
                  !rl_ffx_image_new(&G.vk, RLVK_FORMAT_R16G16_SFLOAT, w, h, 1, &v->uv) || !side_new(&v->mvec))) ||
        v->create(&device)) {
        rl_log(RL_LOG_WARN, "present", "%s initialization failed at %ux%u", label, w, h);
        vendor_drop(v);
        v->failed = true;
        return false;
    }
    v->w = w;
    v->h = h;
    return true;
}

/** @brief Scales the render-size src (general layout) over the whole of dst (general layout), nearest. */
static void blit_scaled(uint64_t cmd, rlvk_handle src, uint32_t sw, uint32_t sh, rlvk_handle dst, uint32_t dw, uint32_t dh)
{
    const rlvk_image_subresource_layers l = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    rlvk_image_blit b = { .srcSubresource = l, .dstSubresource = l,
                          .srcOffsets = { { 0, 0, 0 }, { (int32_t)sw, (int32_t)sh, 1 } },
                          .dstOffsets = { { 0, 0, 0 }, { (int32_t)dw, (int32_t)dh, 1 } } };
    G.vk.vkCmdBlitImage(cmd, src, RLVK_IMAGE_LAYOUT_GENERAL, dst, RLVK_IMAGE_LAYOUT_GENERAL, 1, &b, RLVK_FILTER_NEAREST);
}

/** @brief Writes v's motion image (output UV) into v->uv in output pixels, one vector per pixel (MvecScale 1). */
static bool vendor_pixels(uint64_t cmd, vendor_fg *v)
{
    side *s = &v->mvec;
    s->used = 0;
    G.vk.vkResetDescriptorPool(G.vk.device, s->pool, 0);
    rlvk_descriptor_image_info ii[2] = {
        { .imageView = v->motion.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
        { .imageView = v->uv.view, .imageLayout = RLVK_IMAGE_LAYOUT_GENERAL },
    };
    rlvk_write_descriptor_set wr[2] = { img_write(0, RLVK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[0]),
                                        img_write(1, RLVK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[1]) };
    rlvk_handle set = set_of(s, &G.mvec_pipe, wr, 2);
    if (!set)
        return false;
    dispatch(cmd, &G.mvec_pipe, set, v->w, v->h);
    return true;
}

static bool vendor_hud_pair(const field *f, const rl_fg_frame *prev, const rl_fg_frame *cur)
{
    if (!prev->hud_field && !cur->hud_field)
        return true;
    if (!f->previous || prev->hud_field != f->previous || !f->number || cur->hud_field != f->number)
        return false;
    const field *pf = &G.ring[f->previous % RING];
    return pf->number == f->previous && f->has_hudless && pf->has_hudless && f->has_ui && pf->has_ui &&
           f->hl_w == cur->width && f->hl_h == cur->height && pf->hl_w == prev->width && pf->hl_h == prev->height;
}

/**
 * @brief A provider owns history across calls. One dispatch per presenter fence, including the reset frame. The kind
 * that wants the real inputs (DLSS) gets the presentation slot as the back buffer, the game's depth
 * as written at the output size, motion in output pixels with the jitter taken out, the frame before its UI (else
 * the presented frame) and the camera. A frame of the game's that carries no motion (a still camera: the scene before
 * its UI only) is handed with zero motion and the last field's depth and camera; it resets nothing. The generator
 * resets only at its start, at the game's cut and where the pair chain broke.
 */
static bool vendor_make(rl_vendor_kind kind, uint64_t cmd, const field *f, bool flow, const rl_fg_frame *prev,
                        const rl_fg_frame *cur, uint64_t *out)
{
    if (!vendor_hud_pair(f, prev, cur))
        return false;
    vendor_fg *v = &G.vendor[kind == RL_VENDOR_DLSSGFG];
    const bool real = kind == RL_VENDOR_DLSSGFG;
    made_image *m = &G.made[0];
    uint32_t w = cur->width, h = cur->height;
    /* A scene-only field: the game's frame is still. Optical flow alone (no scene) has no motion DLSS can use. */
    const bool still = real && f->number && !f->w && f->has_hudless;
    if (real && ((flow && !still) || (!still && (!f->has_depth || !f->w))))
        return false;
    if (!vendor_fit(v, kind, w, h) || !made_fit(m, w, h, cur->format))
        return false;
    if (still && !v->has_depth)
        return false;
    enum { sampled = 5, general = RLVK_IMAGE_LAYOUT_GENERAL, write = RLVK_ACCESS_TRANSFER_WRITE_BIT,
           read = RLVK_ACCESS_TRANSFER_READ_BIT, shader = RLVK_ACCESS_SHADER_READ_BIT };
    rlvk_image_copy copy = { .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                             .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .extent = { w, h, 1 } };
    uint64_t color = v->color.image;
    int32_t color_format = RLVK_FORMAT_R8G8B8A8_UNORM;
    if (real) {
        /* Copy the presentation slot byte for byte, before the final blit to the swapchain. */
        if (!plain_fit(&v->backbuffer, w, h, cur->format, false))
            return false;
        to_layout(cmd, v->backbuffer.image, RLVK_IMAGE_LAYOUT_UNDEFINED, general, 0, write);
        G.vk.vkCmdCopyImage(cmd, cur->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v->backbuffer.image, general, 1,
                            &copy);
        to_layout(cmd, v->backbuffer.image, general, sampled, write, shader);
        color = v->backbuffer.image;
        color_format = cur->format;
    } else {
        /* Preserve encoded bytes even when the presentation slot is sRGB. */
        to_layout(cmd, v->color.image, RLVK_IMAGE_LAYOUT_UNDEFINED, general, 0, write);
        G.vk.vkCmdCopyImage(cmd, cur->image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v->color.image, general, 1, &copy);
        to_layout(cmd, v->color.image, general, sampled, write, shader);
    }
    to_layout(cmd, v->motion.image, RLVK_IMAGE_LAYOUT_UNDEFINED, general, 0, write);
    if (flow || still)
        rl_ffx_clear(&G.vk, cmd, v->motion.image, 0, 0);
    else {
        /* XY is normalized displacement, B is nearness. Scale the active region, not the ring allocation. */
        to_layout(cmd, f->im.image, general, general, RW, read);
        blit_scaled(cmd, f->im.image, f->w, f->h, v->motion.image, w, h);
        to_layout(cmd, f->im.image, general, general, read, RW);
    }
    uint32_t flags = 0;
    bool hudless = false;
    if (real) {
        if (!still) {
            /* The game's depth at the output size; kept for the still frames after it. */
            to_layout(cmd, v->depth.image, RLVK_IMAGE_LAYOUT_UNDEFINED, general, 0, write);
            to_layout(cmd, f->depth.image, general, general, RW, read);
            blit_scaled(cmd, f->depth.image, f->w, f->h, v->depth.image, w, h);
            to_layout(cmd, f->depth.image, general, general, read, RW);
            v->has_depth = true;
            v->depth_inverted = f->depth_inverted;
            v->has_camera = f->has_camera;
            if (f->has_camera)
                v->camera = f->camera;
        } else {
            to_layout(cmd, v->depth.image, sampled, general, shader, write);
            if (v->has_camera) {
                /* The camera did not move since the last field: no reprojection. */
                static const float id[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
                memcpy(v->camera.clip_to_prev, id, sizeof id);
                memcpy(v->camera.prev_to_clip, id, sizeof id);
            }
        }
        /* Motion in output pixels (MvecScale 1), per pixel. */
        to_layout(cmd, v->motion.image, general, general, write, shader);
        to_layout(cmd, v->uv.image, RLVK_IMAGE_LAYOUT_UNDEFINED, general, 0, RW);
        if (!vendor_pixels(cmd, v))
            return false;
        rl_ffx_barrier(&G.vk, cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RW);
        to_layout(cmd, v->depth.image, general, sampled, write, shader);
        to_layout(cmd, v->uv.image, general, sampled, RW, shader);
        flags = VF_DEPTH | VF_MOTION | (v->depth_inverted ? VF_DEPTH_INVERTED : 0) | (v->has_camera ? VF_CAMERA : 0);
        /* The upscaled scene before the game's UI, in the slot's format. Without that split, none: the
         * presented frame as the scene would have the generator move the UI with it. */
        hudless = f->has_hudless && f->hl_w == w && f->hl_h == h &&
                  plain_fit(&v->hudless, w, h, cur->format, f->linear_scene);
        if (hudless) {
            to_layout(cmd, f->hudless.image, general, general, RW, read);
            blit_into(cmd, f->hudless.image, &v->hudless);
            to_layout(cmd, f->hudless.image, general, general, read, RW);
            to_layout(cmd, v->hudless.image, general, sampled, write, shader);
            flags |= VF_HUDLESS;
        }
    }
    if (!real)
        to_layout(cmd, v->motion.image, general, sampled, write, shader);
    else
        to_layout(cmd, v->motion.image, general, sampled, shader, shader);
    to_layout(cmd, m->image, RLVK_IMAGE_LAYOUT_UNDEFINED, general, 0, RW);
    pthread_mutex_lock(&S.mu);
    if (!v->id)
        S.history.last = 0;
    /* DLSS: a still frame's zero field is no break. A cut's field makes no pair, so the pair after it resets. */
    bool seed = rl_fg_vendor_seed(&S.history, prev->image, cur->image, real ? false : flow);
    pthread_mutex_unlock(&S.mu);
    vendor_frame frame = { .cmd = cmd, .color = color, .depth = v->motion.image, .motion = v->motion.image,
                           .output = m->image, .id = ++v->id, .reset = seed, .scale_x = (float)w, .scale_y = (float)h,
                           .delta_ms = 1000.0f / 60.0f, .near_plane = 0.1f, .far_plane = 10000.0f, .fov_y = 1.0471976f,
                           .real_depth = real ? v->depth.image : 0, .motion_uv = real ? v->uv.image : 0,
                           .hudless = hudless ? v->hudless.image : 0, .flags = flags,
                           .color_format = color_format, .width = w, .height = h,
                           .mvec_scale_x = real ? 1.0f : (float)w, .mvec_scale_y = real ? 1.0f : (float)h };
    if (real && v->has_camera) {
        memcpy(frame.view_to_clip, v->camera.view_to_clip, sizeof frame.view_to_clip);
        memcpy(frame.clip_to_view, v->camera.clip_to_view, sizeof frame.clip_to_view);
        memcpy(frame.clip_to_prev, v->camera.clip_to_prev, sizeof frame.clip_to_prev);
        memcpy(frame.prev_to_clip, v->camera.prev_to_clip, sizeof frame.prev_to_clip);
        frame.near_plane = v->camera.near_plane;
        frame.far_plane = v->camera.far_plane;
        frame.fov_y = v->camera.fov_y;
    }
    int rc = v->record(&frame);
    to_layout(cmd, m->image, general, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RW, read);
    if (rc) {
        rl_log(RL_LOG_WARN, "present", "%s record failed (%d)", rl_vendor_label(kind), rc);
        v->failed = true;
        return false;
    }
    if (seed) {
        pthread_mutex_lock(&S.mu);
        S.seeded = true;
        pthread_mutex_unlock(&S.mu);
        return false;
    }
    if (!v->reported) {
        rl_log(RL_LOG_INFO, "present", "recorded %s midpoint at %ux%u", rl_vendor_label(kind), w, h);
        v->reported = true;
    }
    *out = m->image;
    return true;
}

bool rl_fg_make(const rl_post_device *dev, uint64_t cmd, uint64_t number, const rl_fg_frame *prev,
                const rl_fg_frame *cur, uint32_t made, const float *phase, uint64_t out[RL_FG_MADE_MAX])
{
    if (!dev || !cmd || !prev || !cur || !made || made > RL_FG_MADE_MAX || !number || !rl_fg_wanted())
        return false;
    pthread_mutex_lock(&g_mu);
    bool ok = false, flow = number == RL_FG_FLOW;
    if (flow && !G.started)
        (void)start(dev);
    field *f = flow ? &G.flow : &G.ring[number % RING];
    flow = flow || (f->number == number && !f->w && f->has_hudless);
    if (G.started && G.dev.device == dev->device && (flow || (f->number == number && !f->reset && f->w)) &&
        prev->width == cur->width && prev->height == cur->height && prev->format == cur->format) {
        drop_views();
        uint32_t method = rl_setting_enum("video.frame_generation_method");
        int vendor = method == RL_FG_METHOD_FSR4 ? 1 : method == RL_FG_METHOD_DLSSG ? 2 : 0;
        if (vendor != G.using_vendor) {
            pthread_mutex_lock(&S.mu);
            S.history.last = 0;
            pthread_mutex_unlock(&S.mu);
            G.using_vendor = vendor;
        }
        ok = vendor ? made == 1 && vendor_make(vendor == 2 ? RL_VENDOR_DLSSGFG : RL_VENDOR_FSR4FG, cmd, f, flow, prev,
                                               cur, out)
                    : ffx_make(cmd, f, flow, prev, cur, made, phase, out);
    }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

void rl_fg_reset(void)
{
    pthread_mutex_lock(&g_mu);
    if (G.started) {
        drop_views();
        for (uint32_t i = 0; i < RING; i++) {
            rl_ffx_image_free(&G.vk, &G.ring[i].im);
            rl_ffx_image_free(&G.vk, &G.ring[i].depth);
            rl_ffx_image_free(&G.vk, &G.ring[i].hudless);
            rl_ffx_image_free(&G.vk, &G.ring[i].ui);
        }
        rl_ffx_image_free(&G.vk, &G.pending.ui);
        rl_ffx_image_free(&G.vk, &G.pending.hudless);
        dig(true);
        for (uint32_t k = 0; k < RL_FG_MADE_MAX; k++) {
            made_image *m = &G.made[k];
            if (m->view)
                G.vk.vkDestroyImageView(G.vk.device, m->view, NULL);
            if (m->image)
                G.vk.vkDestroyImage(G.vk.device, m->image, NULL);
            if (m->memory)
                G.vk.vkFreeMemory(G.vk.device, m->memory, NULL);
        }
        for (uint32_t i = 0; i < CAP_FRAMES; i++) {
            side_free(&G.caps[i]);
            rl_scenein_free(G.scene[i]);
        }
        rl_ffx_pipeline_free(&G.vk, &G.field_pipe);
        rl_ffx_pipeline_free(&G.vk, &G.mvec_pipe);
        vendor_drop(&G.vendor[0]);
        vendor_drop(&G.vendor[1]);
        rl_ffxfi_free(G.fi);
        rl_ffx_image_free(&G.vk, &G.fi_out);
        rl_ffx_image_free(&G.vk, &G.fi_alternate);
        rl_ffx_image_free(&G.vk, &G.zero);
        for (uint32_t i = 0; i < 2; i++) {
            if (G.hl[i].view)
                G.vk.vkDestroyImageView(G.vk.device, G.hl[i].view, NULL);
            if (G.hl[i].image)
                G.vk.vkDestroyImage(G.vk.device, G.hl[i].image, NULL);
            if (G.hl[i].memory)
                G.vk.vkFreeMemory(G.vk.device, G.hl[i].memory, NULL);
        }
    }
    memset(&G, 0, sizeof G);
    pthread_mutex_lock(&S.mu);
    S.history = (rl_fg_history){ 0 };
    pthread_mutex_unlock(&S.mu);
    pthread_mutex_unlock(&g_mu);
}
