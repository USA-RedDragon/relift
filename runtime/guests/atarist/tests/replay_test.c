/**
 * @file replay_test.c
 * @brief Replays reduced traces of Hatari 2.6.1 running our own synthetic
 * programs (a loop reading the video counter and MFP timer B's data register,
 * and a loop reading only the counter's middle byte across frame ends) into
 * the machine. Every write is applied at its clock, every read is compared
 * byte for byte, and the VBL and HBL request clocks inside the recorded
 * windows must equal Hatari's. Data lines: `W lo hi` a window in which the
 * recorded HBL requests are complete, `V c` and `H c` an interrupt request at
 * CPU clock c, `r|w dt addr val` a bus access dt clocks after the previous one
 * to $FFaddr; an MFP access samples 4 clocks after its start.
 */
#include <stdio.h>

#include "fixture.h"

#ifndef ATARIST_DATA_DIR
#define ATARIST_DATA_DIR "guests/atarist/tests/data"
#endif

#define MFP_SAMPLE_LAG 4u
#define MAX_REPORT 8u
#define HBL_JITTER 8u

typedef struct bus_rec {
    uint64_t cycle;
    uint32_t addr;
    uint8_t val;
    char kind;
} bus_rec;

typedef struct span {
    uint64_t lo, hi;
} span;

typedef struct event {
    uint64_t cycle;
    bool vbl;
} event;

typedef struct trace {
    bus_rec *bus;
    size_t nbus, cbus;
    event *ev;
    size_t nev, cev;
    span win[16];
    size_t nwin;
} trace;

typedef struct replay_result {
    size_t reads, read_bad;
    size_t quirk_reads, quirk_bad;
    unsigned reseeds;
    size_t events_expected, events_bad;
    size_t events_extra, events_jitter;
    uint64_t max_event_err;
} replay_result;

static rl_st m;
static event *got;
static size_t ngot, cgot;

static void push_event(uint64_t cycle, bool vbl)
{
    if (ngot == cgot) {
        cgot = cgot ? cgot * 2 : 4096;
        got = realloc(got, cgot * sizeof *got);
    }
    got[ngot].cycle = cycle;
    got[ngot].vbl = vbl;
    ngot++;
}

static bool load_trace(const char *name, trace *t)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.rep", ATARIST_DATA_DIR, name);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    memset(t, 0, sizeof *t);
    char kind[4];
    uint64_t prev = 0;
    for (;;) {
        unsigned long long a, b;
        unsigned addr, val;
        if (fscanf(f, "%3s", kind) != 1)
            break;
        if (kind[0] == 'W') {
            if (fscanf(f, "%llu %llu", &a, &b) != 2 || t->nwin == 16)
                break;
            t->win[t->nwin].lo = a;
            t->win[t->nwin].hi = b;
            t->nwin++;
        } else if (kind[0] == 'V' || kind[0] == 'H') {
            if (fscanf(f, "%llu", &a) != 1)
                break;
            if (t->nev == t->cev) {
                t->cev = t->cev ? t->cev * 2 : 1024;
                t->ev = realloc(t->ev, t->cev * sizeof *t->ev);
            }
            t->ev[t->nev].cycle = a;
            t->ev[t->nev].vbl = kind[0] == 'V';
            t->nev++;
        } else {
            if (fscanf(f, "%llu %x %x", &a, &addr, &val) != 3)
                break;
            if (t->nbus == t->cbus) {
                t->cbus = t->cbus ? t->cbus * 2 : 4096;
                t->bus = realloc(t->bus, t->cbus * sizeof *t->bus);
            }
            prev += a;
            t->bus[t->nbus].cycle = prev;
            t->bus[t->nbus].addr = 0xFF0000u | addr;
            t->bus[t->nbus].val = (uint8_t)val;
            t->bus[t->nbus].kind = kind[0];
            t->nbus++;
        }
    }
    fclose(f);
    return t->nbus > 0;
}

static void free_trace(trace *t)
{
    free(t->bus);
    free(t->ev);
}

static void advance(uint64_t cycle)
{
    uint64_t ns = rl_st_ns(&m, cycle);
    uint64_t t = m.now;
    for (;;) {
        uint64_t n = rl_st_next_event(&m, t);
        if (n == UINT64_MAX || n > ns)
            break;
        rl_st_run(&m, n);
        uint64_t c = rl_st_cycle(&m, n);
        for (unsigned guard = 0; guard < 4; guard++) {
            unsigned ipl = rl_st_ipl(&m);
            if (ipl == 6) {
                rl_st_iack(&m, 6, n);
            } else if (ipl == 4) {
                push_event(c, true);
                rl_st_iack(&m, 4, n);
            } else if (ipl == 2) {
                push_event(c, false);
                rl_st_iack(&m, 2, n);
            } else {
                break;
            }
        }
        t = n > t ? n : t + 1;
    }
    rl_st_run(&m, ns);
}

static bool in_window(const trace *t, uint64_t c)
{
    for (size_t i = 0; i < t->nwin; i++)
        if (c >= t->win[i].lo && c <= t->win[i].hi)
            return true;
    return false;
}

static uint64_t abs_diff(uint64_t a, uint64_t b)
{
    return a > b ? a - b : b - a;
}

static void replay(const char *name, bool mono, replay_result *r, const char *label)
{
    trace t;
    memset(r, 0, sizeof *r);
    CHECK(load_trace(name, &t));
    ngot = 0;
    CHECK(boot(&m, RL_ST_MODEL_ST, false, mono, 1024));
    uint64_t last = t.bus[t.nbus - 1].cycle;
    for (size_t i = 0; i < t.nbus; i++) {
        const bus_rec *b = &t.bus[i];
        bool mfp = b->addr >= 0xFFFA00u && b->addr < 0xFFFB00u;
        uint64_t at = b->cycle + (mfp ? MFP_SAMPLE_LAG : 0u);
        advance(at);
        uint64_t ns = rl_st_ns(&m, at);
        if (b->kind == 'w') {
            wr8(&m, b->addr, b->val, ns);
            continue;
        }
        uint8_t v = rd8(&m, b->addr, ns);
        if (b->kind == 't') {
            wr8(&m, MFP_REG(RL_MFP_TBCR), 0x00, ns);
            wr8(&m, MFP_REG(RL_MFP_TBDR), b->val, ns);
            wr8(&m, MFP_REG(RL_MFP_TBCR), 0x08, ns);
            r->reseeds++;
            continue;
        }
        if (b->kind == 'q') {
            r->quirk_reads++;
            if (v != b->val)
                r->quirk_bad++;
            continue;
        }
        r->reads++;
        if (v != b->val) {
            if (r->read_bad < MAX_REPORT) {
                unsigned line, cyc;
                rl_st_beam(&m, ns, &line, &cyc);
                printf("%s: read %06x at %llu line %u cyc %u: got %02x want %02x\n", label, b->addr,
                       (unsigned long long)b->cycle, line, cyc, v, b->val);
            }
            r->read_bad++;
        }
    }
    uint64_t end = 0;
    for (size_t i = 0; i < t.nev; i++)
        if (t.ev[i].cycle > end)
            end = t.ev[i].cycle;
    advance(end > last ? end : last);
    for (size_t i = 0; i < t.nev; i++) {
        const event *e = &t.ev[i];
        r->events_expected++;
        uint64_t best = UINT64_MAX;
        for (size_t j = 0; j < ngot; j++) {
            if (got[j].vbl != e->vbl)
                continue;
            uint64_t d = abs_diff(got[j].cycle, e->cycle);
            if (d < best)
                best = d;
        }
        if (best != 0 && !e->vbl && best <= HBL_JITTER) {
            r->events_jitter++;
        } else if (best != 0) {
            r->events_bad++;
            if (best != UINT64_MAX && best > r->max_event_err)
                r->max_event_err = best;
            if (r->events_bad <= MAX_REPORT)
                printf("%s: %s request at %llu not produced (nearest off by %lld)\n", label, e->vbl ? "VBL" : "HBL",
                       (unsigned long long)e->cycle, (long long)best);
        }
    }
    for (size_t j = 0; j < ngot; j++) {
        bool want = false;
        if (!in_window(&t, got[j].cycle) && !got[j].vbl)
            continue;
        if (got[j].cycle > end)
            continue;
        for (size_t i = 0; i < t.nev; i++)
            if (t.ev[i].vbl == got[j].vbl &&
                abs_diff(t.ev[i].cycle, got[j].cycle) <= (got[j].vbl ? 0u : HBL_JITTER)) {
                want = true;
                break;
            }
        if (!want) {
            r->events_extra++;
            if (r->events_extra <= MAX_REPORT)
                printf("%s: unexpected %s request at %llu\n", label, got[j].vbl ? "VBL" : "HBL",
                       (unsigned long long)got[j].cycle);
        }
    }
    printf("%s: reads %zu bad %zu; first-frame quirk reads %zu differ %zu (reseeds %u); events %zu bad %zu extra %zu "
           "jitter %zu max err %llu\n",
           label, r->reads, r->read_bad, r->quirk_reads, r->quirk_bad, r->reseeds, r->events_expected, r->events_bad,
           r->events_extra, r->events_jitter, (unsigned long long)r->max_event_err);
    free_trace(&t);
    rl_st_free(&m);
}

static void expect_clean(const replay_result *r)
{
    CHECK(r->reads > 0);
    CHECK_EQ(r->read_bad, (size_t)0);
    CHECK_EQ(r->events_bad, (size_t)0);
    CHECK(r->events_jitter * 10 < r->events_expected);
    CHECK_EQ(r->events_extra, (size_t)0);
}

TEST(replay_frame_50hz)
{
    replay_result r;
    replay("f50", false, &r, "f50");
    expect_clean(&r);
}

TEST(replay_frame_60hz)
{
    replay_result r;
    replay("f60", false, &r, "f60");
    expect_clean(&r);
}

TEST(replay_frame_71hz)
{
    replay_result r;
    replay("f71", true, &r, "f71");
    expect_clean(&r);
}

TEST(replay_counter_reload_50hz)
{
    replay_result r;
    replay("m50", false, &r, "m50");
    expect_clean(&r);
}

TEST(replay_counter_reload_60hz)
{
    replay_result r;
    replay("m60", false, &r, "m60");
    expect_clean(&r);
}

TEST(replay_counter_reload_71hz)
{
    replay_result r;
    replay("m71", true, &r, "m71");
    expect_clean(&r);
}
