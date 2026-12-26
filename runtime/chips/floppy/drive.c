/**
 * @file drive.c
 * @brief The floppy drive: spindle and index, head stepping, side select,
 * flux reads with weak zones and flux writes. A port of the parts of
 * MAME's floppy_image_device (src/devices/imagedev/floppy.cpp,
 * BSD-3-Clause, Nathan Woods, Olivier Galibert, Miodrag Milanovic; see
 * NOTICE) that a controller sees. Queries are pure functions of the time
 * given, so a controller may look ahead of the machine and replay.
 */
#include "floppy.h"

#include <stdlib.h>
#include <string.h>

#define INDEX_UNITS 2000000u
#define WEAK_SLOT_NS 60000u
#define WEAK_SPREAD_NS 50000u
#define PS 1000u

const rl_floppy_drive_type rl_floppy_35_dd = {RL_FLOPPY_FORM_3_5, 84, 2, 300, 0, RL_FLOPPY_RATE_250 | RL_FLOPPY_RATE_300, 2, 15000000};
const rl_floppy_drive_type rl_floppy_35_hd = {RL_FLOPPY_FORM_3_5, 84, 2, 300, 0,
                                              RL_FLOPPY_RATE_250 | RL_FLOPPY_RATE_300 | RL_FLOPPY_RATE_500, 2, 15000000};
const rl_floppy_drive_type rl_floppy_35_hd_3mode = {RL_FLOPPY_FORM_3_5, 84, 2, 300, 360,
                                                    RL_FLOPPY_RATE_250 | RL_FLOPPY_RATE_300 | RL_FLOPPY_RATE_500, 2,
                                                    15000000};
const rl_floppy_drive_type rl_floppy_525_ss40 = {RL_FLOPPY_FORM_5_25, 42, 1, 300, 0, RL_FLOPPY_RATE_250, 2, 15000000};
const rl_floppy_drive_type rl_floppy_525_ds40 = {RL_FLOPPY_FORM_5_25, 42, 2, 300, 0, RL_FLOPPY_RATE_250, 2, 15000000};
const rl_floppy_drive_type rl_floppy_525_ds80 = {RL_FLOPPY_FORM_5_25, 84, 2, 300, 0, RL_FLOPPY_RATE_250, 2, 15000000};
const rl_floppy_drive_type rl_floppy_525_hd = {RL_FLOPPY_FORM_5_25, 84, 2, 360, 0,
                                               RL_FLOPPY_RATE_300 | RL_FLOPPY_RATE_500, 2, 15000000};
const rl_floppy_drive_type rl_floppy_3_ss40 = {RL_FLOPPY_FORM_3, 42, 1, 300, 0, RL_FLOPPY_RATE_250, 2, 15000000};
const rl_floppy_drive_type rl_floppy_3_ds40 = {RL_FLOPPY_FORM_3, 42, 2, 300, 0, RL_FLOPPY_RATE_250, 2, 15000000};

static uint64_t rev_time(uint16_t rpm) { return 60000000000ull / (rpm ? rpm : 300); }

void rl_floppy_drive_init(rl_floppy_drive *d, const rl_floppy_drive_type *type, uint64_t seed)
{
    memset(d, 0, sizeof *d);
    d->type = type;
    d->rpm = type->rpm;
    d->rev_ns = rev_time(d->rpm);
    d->seed = seed;
}

void rl_floppy_drive_callbacks(rl_floppy_drive *d, rl_floppy_line_fn on_index, rl_floppy_line_fn on_ready, void *user)
{
    d->on_index = on_index;
    d->on_ready = on_ready;
    d->user = user;
}

void rl_floppy_drive_free(rl_floppy_drive *d)
{
    free(d->write_buf);
    d->write_buf = NULL;
    d->write_cap = d->write_count = 0;
}

static bool turning(const rl_floppy_drive *d) { return d->motor && d->disk; }

typedef unsigned __int128 u128;

static bool fine(const rl_floppy_drive *d) { return d->rev_frac || d->start_frac || d->span_ns; }
static uint64_t rev_ps(const rl_floppy_drive *d) { return d->rev_ns * PS + d->rev_frac; }
static uint64_t span_ps(const rl_floppy_drive *d) { return d->span_ns ? (uint64_t)d->span_ns * PS : rev_ps(d); }
static uint64_t start_ps(const rl_floppy_drive *d) { return d->rev_start * PS + d->start_frac; }

static void set_start_ps(rl_floppy_drive *d, uint64_t ps)
{
    d->rev_start = ps / PS;
    d->start_frac = (uint16_t)(ps % PS);
}

static int64_t revs_at_ps(const rl_floppy_drive *d, uint64_t t)
{
    uint64_t s = start_ps(d), r = rev_ps(d);
    if (t >= s)
        return (int64_t)((t - s) / r);
    return -(int64_t)((s - t + r - 1) / r);
}

static uint64_t base_ps(const rl_floppy_drive *d, int64_t k)
{
    uint64_t s = start_ps(d), r = rev_ps(d);
    return k >= 0 ? s + (uint64_t)k * r : s - (uint64_t)(-k) * r;
}

static uint32_t pos_at(const rl_floppy_drive *d, uint64_t base, uint64_t t)
{
    u128 p = (u128)(t - base) * RL_FLOPPY_ROTATION / span_ps(d);
    return p >= RL_FLOPPY_ROTATION ? RL_FLOPPY_ROTATION - 1 : (uint32_t)p;
}

static uint64_t time_at(const rl_floppy_drive *d, uint64_t base, uint32_t pos)
{
    return base + (uint64_t)(((u128)pos * span_ps(d) + RL_FLOPPY_ROTATION - 1) / RL_FLOPPY_ROTATION);
}

static uint32_t pos_near(const rl_floppy_drive *d, uint64_t base, uint64_t t)
{
    uint64_t sp = span_ps(d);
    u128 p = ((u128)(t - base) * RL_FLOPPY_ROTATION + sp / 2) / sp;
    return p >= RL_FLOPPY_ROTATION ? RL_FLOPPY_ROTATION - 1 : (uint32_t)p;
}

static uint64_t ps_up_to_ns(uint64_t ps) { return ps == UINT64_MAX ? UINT64_MAX : (ps + PS - 1) / PS; }

static int64_t revs_at(const rl_floppy_drive *d, uint64_t ns) { return revs_at_ps(d, ns * PS); }

static bool ready_at(const rl_floppy_drive *d, uint64_t ns)
{
    if (!turning(d))
        return false;
    int64_t k = revs_at(d, ns);
    return k >= 0 && d->revs_since_motor + (uint64_t)k >= d->type->spin_up_revolutions;
}

static bool index_at(const rl_floppy_drive *d, uint64_t ns)
{
    if (!turning(d))
        return false;
    int64_t k = revs_at(d, ns);
    return pos_at(d, base_ps(d, k), ns * PS) < INDEX_UNITS;
}

static void commit_write(rl_floppy_drive *d, uint64_t ns);

static void signal_lines(rl_floppy_drive *d, uint64_t ns)
{
    bool idx = index_at(d, ns);
    bool rdy = ready_at(d, ns);
    if (idx != d->index) {
        d->index = idx;
        if (d->on_index)
            d->on_index(d->user, ns, idx);
    }
    if (rdy != d->ready) {
        d->ready = rdy;
        if (d->on_ready)
            d->on_ready(d->user, ns, rdy);
    }
}

static void advance(rl_floppy_drive *d, uint64_t ns)
{
    if (ns > d->now)
        d->now = ns;
}

static void restart_rotation(rl_floppy_drive *d, uint64_t ns)
{
    int64_t k = revs_at(d, ns);
    d->rev += (uint64_t)(k > 0 ? k : 0) + 1;
    if (fine(d)) {
        uint64_t t = ns * PS;
        uint64_t back = (uint64_t)(((u128)d->stopped_pos * span_ps(d) + RL_FLOPPY_ROTATION / 2) / RL_FLOPPY_ROTATION);
        set_start_ps(d, (t >= back ? t - back : t + rev_ps(d) - back));
    } else {
        uint64_t back = ((uint64_t)d->stopped_pos * d->rev_ns + RL_FLOPPY_ROTATION / 2) / RL_FLOPPY_ROTATION;
        d->rev_start = ns >= back ? ns - back : ns + d->rev_ns - back;
    }
    d->revs_since_motor = d->stopped_pos < INDEX_UNITS ? 1u : 0u;
}

static void stop_rotation(rl_floppy_drive *d, uint64_t ns)
{
    if (!d->disk)
        return;
    uint64_t t = ns * PS;
    uint64_t base = base_ps(d, revs_at_ps(d, t));
    uint64_t p;
    if (fine(d)) {
        uint64_t sp = span_ps(d);
        p = (uint64_t)(((u128)(t - base) * RL_FLOPPY_ROTATION + sp / 2) / sp);
    } else {
        p = ((t - base) / PS * RL_FLOPPY_ROTATION + d->rev_ns / 2) / d->rev_ns;
    }
    d->stopped_pos = p >= RL_FLOPPY_ROTATION ? (uint32_t)(p - RL_FLOPPY_ROTATION) : (uint32_t)p;
}

void rl_floppy_drive_insert(rl_floppy_drive *d, uint64_t ns, rl_floppy_image *disk)
{
    if (d->disk)
        rl_floppy_drive_eject(d, ns);
    advance(d, ns);
    d->disk = disk;
    d->stopped_pos = 0;
    restart_rotation(d, ns);
    signal_lines(d, ns);
}

void rl_floppy_drive_eject(rl_floppy_drive *d, uint64_t ns)
{
    advance(d, ns);
    if (d->writing)
        commit_write(d, ns);
    d->writing = false;
    d->disk = NULL;
    signal_lines(d, ns);
}

void rl_floppy_mon_w(rl_floppy_drive *d, uint64_t ns, bool on)
{
    advance(d, ns);
    if (d->motor == on)
        return;
    if (d->writing)
        commit_write(d, ns);
    if (!on)
        stop_rotation(d, ns);
    d->motor = on;
    if (on)
        restart_rotation(d, ns);
    signal_lines(d, ns);
}

void rl_floppy_dir_w(rl_floppy_drive *d, uint64_t ns, bool in)
{
    advance(d, ns);
    d->dir_in = in;
}

void rl_floppy_stp_w(rl_floppy_drive *d, uint64_t ns, bool level)
{
    advance(d, ns);
    if (d->step_level == level)
        return;
    d->step_level = level;
    if (level)
        return;
    if (d->writing)
        commit_write(d, ns);
    if (d->dir_in) {
        if (d->cylinder + 1 < d->type->max_cylinders)
            d->cylinder++;
    } else if (d->cylinder) {
        d->cylinder--;
    }
    if (d->writing)
        d->write_from = ns;
    signal_lines(d, ns);
}

void rl_floppy_ss_w(rl_floppy_drive *d, uint64_t ns, unsigned side)
{
    advance(d, ns);
    uint8_t s = d->type->heads > 1 ? (uint8_t)(side & 1) : 0;
    if (s == d->side)
        return;
    if (d->writing)
        commit_write(d, ns);
    d->side = s;
    if (d->writing)
        d->write_from = ns;
}

void rl_floppy_rpm_w(rl_floppy_drive *d, uint64_t ns, uint16_t rpm)
{
    advance(d, ns);
    if (rpm != d->type->rpm && rpm != d->type->rpm2)
        return;
    if (rpm == d->rpm)
        return;
    if (d->writing)
        commit_write(d, ns);
    int64_t k = revs_at(d, ns);
    uint32_t pos = pos_at(d, base_ps(d, k), ns * PS);
    if (k > 0) {
        d->rev += (uint64_t)k;
        d->revs_since_motor += (uint32_t)k;
    }
    d->rpm = rpm;
    d->rev_ns = rev_time(rpm);
    d->rev_frac = 0;
    d->start_frac = 0;
    d->span_ns = 0;
    d->rev_start = ns - (uint64_t)pos * d->rev_ns / RL_FLOPPY_ROTATION;
    if (d->writing)
        d->write_from = ns;
    signal_lines(d, ns);
}

void rl_floppy_drive_set_timing(rl_floppy_drive *d, uint64_t ns, uint64_t rev_ps_new, uint32_t span_ns)
{
    advance(d, ns);
    if (!rev_ps_new || (uint64_t)span_ns * PS > rev_ps_new)
        return;
    if (d->writing)
        commit_write(d, ns);
    uint64_t t = ns * PS;
    int64_t k = revs_at_ps(d, t);
    uint32_t pos = pos_at(d, base_ps(d, k), t);
    if (k > 0) {
        d->rev += (uint64_t)k;
        d->revs_since_motor += (uint32_t)k;
    }
    d->rev_ns = rev_ps_new / PS;
    d->rev_frac = (uint16_t)(rev_ps_new % PS);
    d->span_ns = span_ns == d->rev_ns && !d->rev_frac ? 0 : span_ns;
    set_start_ps(d, t - (uint64_t)((u128)pos * span_ps(d) / RL_FLOPPY_ROTATION));
    if (d->writing)
        d->write_from = ns;
    signal_lines(d, ns);
}

bool rl_floppy_ready_r(rl_floppy_drive *d, uint64_t ns) { return ready_at(d, ns); }
bool rl_floppy_idx_r(rl_floppy_drive *d, uint64_t ns) { return index_at(d, ns); }
bool rl_floppy_trk00_r(rl_floppy_drive *d, uint64_t ns)
{
    (void)ns;
    return d->cylinder == 0;
}
bool rl_floppy_wpt_r(rl_floppy_drive *d, uint64_t ns)
{
    (void)ns;
    return !d->disk || d->disk->write_protected;
}
bool rl_floppy_twosid_r(rl_floppy_drive *d, uint64_t ns)
{
    (void)ns;
    return d->disk && d->disk->heads > 1;
}
unsigned rl_floppy_cylinder(const rl_floppy_drive *d) { return d->cylinder; }

uint64_t rl_floppy_next_index_ps(rl_floppy_drive *d, uint64_t ps)
{
    if (!turning(d))
        return UINT64_MAX;
    int64_t k = revs_at_ps(d, ps);
    uint64_t base = base_ps(d, k);
    return base == ps ? ps : base_ps(d, k + 1);
}

uint64_t rl_floppy_next_index(rl_floppy_drive *d, uint64_t ns)
{
    return ps_up_to_ns(rl_floppy_next_index_ps(d, ns * PS));
}

static rl_floppy_track *current(rl_floppy_drive *d)
{
    if (!d->disk || d->side >= d->disk->heads)
        return NULL;
    return rl_floppy_image_track(d->disk, d->cylinder, d->side);
}

static uint32_t hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

static bool is_zone(uint32_t c)
{
    uint32_t k = c & RL_FLOPPY_MG_MASK;
    return k == RL_FLOPPY_MG_N || k == RL_FLOPPY_MG_D;
}

static uint64_t weak_next(const rl_floppy_drive *d, uint64_t start, uint64_t end, uint64_t after, uint64_t rev,
                          uint32_t zone)
{
    uint32_t key = hash32(hash32((uint32_t)rev ^ 0x4242u) + zone + (uint32_t)d->seed);
    uint64_t slot = after > start ? (after - start) / WEAK_SLOT_NS : 0;
    for (;; slot++) {
        uint32_t h = hash32(key + (uint32_t)slot * 0x9e3779b9U);
        uint64_t trig = start + slot * WEAK_SLOT_NS + h % WEAK_SPREAD_NS;
        if (trig >= end)
            return UINT64_MAX;
        if (trig > after)
            return trig;
    }
}

static uint64_t weak_ps(uint64_t ns) { return ns == UINT64_MAX ? UINT64_MAX : ns * PS; }

static uint64_t transition_after(rl_floppy_drive *d, uint64_t ps)
{
    if (!turning(d))
        return UINT64_MAX;
    rl_floppy_track *t = current(d);
    if (!t || t->kind == RL_FLOPPY_TRACK_NONE)
        return UINT64_MAX;
    uint64_t ns = ps / PS;
    int64_t k = revs_at_ps(d, ps);
    for (int pass = 0; pass < 3; pass++, k++) {
        uint64_t base = base_ps(d, k);
        uint64_t rev = d->rev + (uint64_t)k;
        uint32_t n;
        const uint32_t *c = rl_floppy_render(t, rev, d->seed, &n);
        if (!c || !n)
            return UINT64_MAX;
        uint32_t from = pass ? 0 : pos_at(d, base, ps);
        uint32_t lo = 0, hi = n;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if ((c[mid] & RL_FLOPPY_POS_MASK) <= from)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo > 0 && is_zone(c[lo - 1])) {
            uint32_t zs = c[lo - 1] & RL_FLOPPY_POS_MASK;
            uint32_t ze = lo < n ? c[lo] & RL_FLOPPY_POS_MASK : RL_FLOPPY_ROTATION;
            uint64_t w = weak_next(d, ps_up_to_ns(time_at(d, base, zs)), ps_up_to_ns(time_at(d, base, ze)), ns, rev, lo - 1);
            if (w != UINT64_MAX)
                return weak_ps(w);
        }
        for (uint32_t i = lo; i < n; i++) {
            uint32_t pos = c[i] & RL_FLOPPY_POS_MASK;
            uint32_t kind = c[i] & RL_FLOPPY_MG_MASK;
            uint64_t at = time_at(d, base, pos);
            if (at <= ps)
                continue;
            if (kind == RL_FLOPPY_MG_F)
                return at;
            if (is_zone(c[i])) {
                uint32_t ze = i + 1 < n ? c[i + 1] & RL_FLOPPY_POS_MASK : RL_FLOPPY_ROTATION;
                uint64_t an = ps_up_to_ns(at);
                uint64_t w = weak_next(d, an, ps_up_to_ns(time_at(d, base, ze)), an - 1, rev, i);
                if (w != UINT64_MAX)
                    return weak_ps(w);
            }
        }
    }
    return UINT64_MAX;
}

uint64_t rl_floppy_next_transition(rl_floppy_drive *d, uint64_t ns) { return ps_up_to_ns(transition_after(d, ns * PS)); }

uint64_t rl_floppy_next_transition_ps(rl_floppy_drive *d, uint64_t ps)
{
    if (fine(d))
        return transition_after(d, ps);
    uint64_t e = rl_floppy_next_transition(d, ps / PS);
    while (e != UINT64_MAX && e * PS <= ps)
        e = rl_floppy_next_transition(d, e);
    return e == UINT64_MAX ? UINT64_MAX : e * PS;
}

const uint8_t *rl_floppy_raw_track(rl_floppy_drive *d, uint32_t *len, uint32_t *sync)
{
    rl_floppy_track *t = current(d);
    if (!t || t->kind != RL_FLOPPY_TRACK_SECTORS || !t->sec.raw)
        return NULL;
    *len = t->sec.raw_len;
    *sync = t->sec.raw_sync;
    return t->sec.raw;
}

void rl_floppy_write_start(rl_floppy_drive *d, uint64_t ns)
{
    if (d->writing)
        commit_write(d, ns);
    d->writing = true;
    d->write_from = ns;
    d->write_count = 0;
}

static void write_flux_at(rl_floppy_drive *d, uint64_t ps)
{
    if (!d->writing)
        return;
    uint64_t *buf = (uint64_t *)(void *)d->write_buf;
    while (d->write_count && buf[d->write_count - 1] >= ps)
        d->write_count--;
    if (ps / PS < d->write_from)
        d->write_from = ps / PS;
    if (d->write_count == d->write_cap) {
        uint32_t cap = d->write_cap ? d->write_cap * 2 : 4096;
        uint64_t *b = realloc(d->write_buf, (size_t)cap * sizeof *b);
        if (!b)
            return;
        d->write_buf = (uint32_t *)(void *)b;
        d->write_cap = cap;
    }
    ((uint64_t *)(void *)d->write_buf)[d->write_count++] = ps;
}

void rl_floppy_write_flux(rl_floppy_drive *d, uint64_t ns) { write_flux_at(d, ns * PS); }

void rl_floppy_write_flux_ps(rl_floppy_drive *d, uint64_t ps) { write_flux_at(d, fine(d) ? ps : ps / PS * PS); }

void rl_floppy_write_end(rl_floppy_drive *d, uint64_t ns)
{
    if (!d->writing)
        return;
    commit_write(d, ns);
    d->writing = false;
}

static bool make_cells(rl_floppy_track *t, uint64_t rev, uint64_t seed)
{
    if (t->kind == RL_FLOPPY_TRACK_CELLS)
        return true;
    if (t->kind == RL_FLOPPY_TRACK_SECTORS) {
        uint32_t n;
        if (!rl_floppy_render(t, rev, seed, &n))
            return false;
    } else {
        t->count = 0;
    }
    t->kind = RL_FLOPPY_TRACK_CELLS;
    t->render_valid = false;
    return true;
}

static bool reserve(rl_floppy_track *t, uint32_t need)
{
    if (t->capacity >= need)
        return true;
    uint32_t cap = need + need / 2 + 16;
    uint32_t *c = realloc(t->capacity ? t->cells : NULL, (size_t)cap * sizeof *c);
    if (!c)
        return false;
    if (!t->capacity && t->count)
        memcpy(c, t->cells, (size_t)t->count * sizeof *c);
    t->cells = c;
    t->capacity = cap;
    return true;
}

static uint32_t zone_kind_before(const rl_floppy_track *t, uint32_t i)
{
    for (uint32_t k = i; k > 0; k--) {
        uint32_t kind = t->cells[k - 1] & RL_FLOPPY_MG_MASK;
        if (kind == RL_FLOPPY_MG_E || kind == RL_FLOPPY_MG_F)
            return kind == RL_FLOPPY_MG_E ? RL_FLOPPY_MG_E : RL_FLOPPY_MG_F;
        return kind;
    }
    return RL_FLOPPY_MG_F;
}

static void write_span(rl_floppy_track *t, uint32_t start, uint32_t end, const uint32_t *flux, uint32_t nflux)
{
    uint32_t i = 0;
    while (i < t->count && (t->cells[i] & RL_FLOPPY_POS_MASK) < start)
        i++;
    uint32_t j = i;
    while (j < t->count && (t->cells[j] & RL_FLOPPY_POS_MASK) < end)
        j++;
    uint32_t open = zone_kind_before(t, i);
    uint32_t close = zone_kind_before(t, j);
    bool damaged = open == RL_FLOPPY_MG_D || close == RL_FLOPPY_MG_D;
    for (uint32_t k = i; k < j && !damaged; k++)
        if ((t->cells[k] & RL_FLOPPY_MG_MASK) == RL_FLOPPY_MG_D)
            damaged = true;
    if (damaged)
        return;
    bool zone_open = open == RL_FLOPPY_MG_N;
    bool zone_after = close == RL_FLOPPY_MG_N;
    uint32_t add = nflux + (zone_open ? 1 : 0) + (zone_after ? 1 : 0);
    uint32_t newn = t->count - (j - i) + add;
    if (!reserve(t, newn + 1))
        return;
    memmove(t->cells + i + add, t->cells + j, (size_t)(t->count - j) * sizeof *t->cells);
    uint32_t w = i;
    if (zone_open)
        t->cells[w++] = RL_FLOPPY_MG_E | start;
    for (uint32_t k = 0; k < nflux; k++)
        t->cells[w++] = RL_FLOPPY_MG_F | flux[k];
    if (zone_after)
        t->cells[w++] = RL_FLOPPY_MG_N | end;
    t->count = newn;
}

static void commit_write(rl_floppy_drive *d, uint64_t ns)
{
    uint64_t *buf = (uint64_t *)(void *)d->write_buf;
    uint32_t committed = 0;
    while (committed < d->write_count && buf[committed] < ns * PS)
        committed++;
    rl_floppy_track *t = current(d);
    if (ns <= d->write_from || !turning(d) || !t || d->disk->write_protected) {
        memmove(buf, buf + committed, (size_t)(d->write_count - committed) * sizeof *buf);
        d->write_count -= committed;
        d->write_from = ns > d->write_from ? ns : d->write_from;
        return;
    }
    int64_t k = revs_at(d, d->write_from);
    if (!make_cells(t, d->rev + (uint64_t)(k > 0 ? k : 0), d->seed))
        return;
    uint64_t from = d->write_from * PS;
    uint64_t end = ns * PS;
    uint64_t until = end - from > rev_ps(d) ? from + rev_ps(d) : end;
    uint32_t i = 0;
    while (from < until) {
        uint64_t base = base_ps(d, revs_at_ps(d, from));
        uint64_t rev_end = base + rev_ps(d);
        uint64_t stop = until < rev_end ? until : rev_end;
        uint32_t sp = pos_at(d, base, from);
        uint32_t ep = stop >= rev_end ? RL_FLOPPY_ROTATION : pos_at(d, base, stop);
        uint32_t tmp[4096];
        uint32_t nf = 0;
        while (i < committed && buf[i] < stop) {
            if (buf[i] >= from) {
                uint32_t p = fine(d) ? pos_near(d, base, buf[i]) : pos_at(d, base, buf[i]);
                if (nf == 4096) {
                    write_span(t, sp, p, tmp, nf);
                    sp = p;
                    nf = 0;
                }
                tmp[nf++] = p;
            }
            i++;
        }
        write_span(t, sp, ep, tmp, nf);
        from = stop;
    }
    t->dirty = true;
    memmove(buf, buf + committed, (size_t)(d->write_count - committed) * sizeof *buf);
    d->write_count -= committed;
    d->write_from = ns;
}

#define STATE_LEN 72u

size_t rl_floppy_drive_state_size(void) { return STATE_LEN; }

static void put64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static uint64_t get64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

void rl_floppy_drive_state_save(const rl_floppy_drive *d, uint8_t *out)
{
    memset(out, 0, STATE_LEN);
    put64(out, d->now);
    put64(out + 8, d->rev_start);
    put64(out + 16, d->rev_ns);
    put64(out + 24, d->rev);
    put64(out + 32, d->revs_since_motor);
    put64(out + 40, d->write_from);
    put64(out + 48, d->seed);
    out[56] = (uint8_t)(d->rpm & 0xff);
    out[57] = (uint8_t)(d->rpm >> 8);
    out[58] = (uint8_t)((d->motor ? 1 : 0) | (d->ready ? 2 : 0) | (d->index ? 4 : 0) | (d->dir_in ? 8 : 0) |
                        (d->step_level ? 16 : 0) | (d->writing ? 32 : 0));
    out[59] = d->cylinder;
    out[60] = d->side;
    out[61] = 1;
    out[62] = (uint8_t)d->stopped_pos;
    out[63] = (uint8_t)(d->stopped_pos >> 8);
    out[64] = (uint8_t)(d->stopped_pos >> 16);
    out[65] = (uint8_t)(d->stopped_pos >> 24);
    uint64_t f = (uint64_t)d->span_ns | (uint64_t)d->rev_frac << 28 | (uint64_t)d->start_frac << 38;
    for (int i = 0; i < 6; i++)
        out[66 + i] = (uint8_t)(f >> (8 * i));
}

bool rl_floppy_drive_state_load(rl_floppy_drive *d, const uint8_t *in, size_t len)
{
    if (len < STATE_LEN || in[61] != 1 || !get64(in + 16))
        return false;
    d->now = get64(in);
    d->rev_start = get64(in + 8);
    d->rev_ns = get64(in + 16);
    d->rev = get64(in + 24);
    d->revs_since_motor = (uint32_t)get64(in + 32);
    d->write_from = get64(in + 40);
    d->seed = get64(in + 48);
    d->rpm = (uint16_t)(in[56] | (in[57] << 8));
    d->motor = in[58] & 1;
    d->ready = in[58] & 2;
    d->index = in[58] & 4;
    d->dir_in = in[58] & 8;
    d->step_level = in[58] & 16;
    d->writing = in[58] & 32;
    d->cylinder = in[59] < d->type->max_cylinders ? in[59] : 0;
    d->side = in[60] & 1;
    d->stopped_pos = (uint32_t)in[62] | (uint32_t)in[63] << 8 | (uint32_t)in[64] << 16 | (uint32_t)in[65] << 24;
    if (d->stopped_pos >= RL_FLOPPY_ROTATION)
        d->stopped_pos = 0;
    uint64_t f = 0;
    for (int i = 5; i >= 0; i--)
        f = (f << 8) | in[66 + i];
    d->span_ns = (uint32_t)(f & 0x0FFFFFFFu);
    d->rev_frac = (uint16_t)((f >> 28) & 0x3FFu);
    d->start_frac = (uint16_t)((f >> 38) & 0x3FFu);
    if (d->rev_frac >= PS || d->start_frac >= PS || (uint64_t)d->span_ns * PS > rev_ps(d)) {
        d->rev_frac = 0;
        d->start_frac = 0;
        d->span_ns = 0;
    }
    d->write_count = 0;
    return true;
}
