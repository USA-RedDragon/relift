/**
 * @file perf.c
 * @brief Per-thread, per-present time split for registered render and replay threads (relift/perf.h).
 */
#include <relift/perf.h>

#if !defined(RL_NO_DEBUG_STUB)

#include "core.h"
#include "number.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define THREADS 16u
#define NAMES 64u
#define DEPTH 16u
#define DEFAULT_WINDOW 300u

int rl_perf_enabled;

typedef struct counts {
    uint64_t busy, wait[RL_PERF_WAIT_N], idle, tool, transitions;
    uint64_t phase[NAMES], reason[NAMES];
} counts;

typedef struct pthr {
    char name[32];
    counts c; /* written by the owner thread only, read relaxed by the reporter */
    uint64_t t_last;
    uint32_t depth;
    uint8_t kind[DEPTH];
    uint8_t id[DEPTH];
    counts prev; /* the reporter's copy at the last window */
} pthr;

static struct {
    pthread_mutex_t mu;
    pthr threads[THREADS];
    uint32_t nthreads;
    char names[NAMES][32];
    uint32_t nnames;
    uint64_t (*clock)(void);
    uint32_t window, presents;
    uint64_t window_t0;
    void (*sink)(const char *line);
} P = { .mu = PTHREAD_MUTEX_INITIALIZER, .clock = rl_clock_ns, .window = DEFAULT_WINDOW, .nnames = 1 };

static _Thread_local pthr *me;

__attribute__((constructor)) static void perf_env(void)
{
    const char *e = getenv("RELIFT_PERF");
    rl_perf_enabled = e && *e && strcmp(e, "0");
    const char *w = getenv("RELIFT_PERF_WINDOW");
    if (w) {
        uint64_t value;
        char error[160];
        if (!rl_number_u64("RELIFT_PERF_WINDOW", w, 10, 1, UINT32_MAX, &value, error, sizeof error)) {
            fprintf(stderr, "relift: %s\n", error);
            exit(2);
        }
        P.window = (uint32_t)value;
    }
    snprintf(P.names[0], sizeof P.names[0], "unnamed");
}

#define LD(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define ADD(x, d) __atomic_store_n(&(x), LD(x) + (d), __ATOMIC_RELAXED)

void rl_perf_thread_(const char *name)
{
    if (me)
        return;
    pthread_mutex_lock(&P.mu);
    if (P.nthreads < THREADS) {
        pthr *t = &P.threads[P.nthreads];
        memset(t, 0, sizeof *t);
        snprintf(t->name, sizeof t->name, "%s", name ? name : "thread");
        t->t_last = P.clock();
        __atomic_store_n(&P.nthreads, P.nthreads + 1, __ATOMIC_RELEASE);
        me = t;
    }
    pthread_mutex_unlock(&P.mu);
}

uint32_t rl_perf_name_(const char *name)
{
    if (!name)
        return 0;
    pthread_mutex_lock(&P.mu);
    uint32_t i = 1;
    while (i < P.nnames && strcmp(P.names[i], name))
        i++;
    if (i == P.nnames) {
        if (P.nnames < NAMES)
            snprintf(P.names[P.nnames++], sizeof P.names[0], "%s", name);
        else
            i = 0;
    }
    pthread_mutex_unlock(&P.mu);
    return i;
}

/** @brief Charges the time since the last transition to what the thread was doing. */
static void charge(pthr *t, uint64_t now)
{
    uint64_t d = now - t->t_last;
    if (!t->depth) {
        ADD(t->c.idle, d);
        return;
    }
    uint32_t k = t->kind[t->depth - 1], id = t->id[t->depth - 1];
    if (k == 0) {
        ADD(t->c.busy, d);
        ADD(t->c.phase[id], d);
    } else {
        ADD(t->c.wait[k - 1], d);
        ADD(t->c.reason[id], d);
    }
}

void rl_perf_push_(uint32_t kind, uint32_t id)
{
    pthr *t = me;
    if (!t)
        return;
    uint64_t t0 = P.clock();
    charge(t, t0);
    if (t->depth < DEPTH) {
        t->kind[t->depth] = (uint8_t)kind;
        t->id[t->depth] = (uint8_t)(id < NAMES ? id : 0);
    }
    t->depth++;
    ADD(t->c.transitions, 1);
    uint64_t t1 = P.clock();
    ADD(t->c.tool, t1 - t0);
    t->t_last = t1;
}

void rl_perf_pop_(void)
{
    pthr *t = me;
    if (!t || !t->depth)
        return;
    uint64_t t0 = P.clock();
    if (t->depth <= DEPTH)
        charge(t, t0);
    else
        ADD(t->c.busy, t0 - t->t_last); /* deeper than kept: charged as unnamed busy */
    t->depth--;
    ADD(t->c.transitions, 1);
    uint64_t t1 = P.clock();
    ADD(t->c.tool, t1 - t0);
    t->t_last = t1;
}

RL_PRINTF(1, 2) static void emit(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    rl_log(RL_LOG_INFO, "perf", "%s", line);
    if (P.sink)
        P.sink(line);
}

/** @brief Appends the named parts of v (ns over n presents) above 1 us/present, largest first, to out. */
static void parts(char *out, size_t size, const uint64_t *v, double n)
{
    bool shown[NAMES] = { false };
    size_t used = strlen(out);
    for (uint32_t k = 0; k < NAMES && used + 48 < size; k++) {
        uint32_t best = NAMES;
        for (uint32_t i = 0; i < P.nnames; i++)
            if (!shown[i] && v[i] && (best == NAMES || v[i] > v[best]))
                best = i;
        if (best == NAMES || (double)v[best] / n < 1000.0)
            break;
        shown[best] = true;
        used += (size_t)snprintf(out + used, size - used, "%s%s %.3f", k ? ", " : " (", P.names[best],
                                 (double)v[best] / n / 1e6);
    }
    if (used > 0 && strchr(out, '(') && used + 2 < size && out[used - 1] != ')')
        snprintf(out + used, size - used, ")");
}

static void report(uint32_t presents, uint64_t wall)
{
    double n = presents;
    uint32_t nt = __atomic_load_n(&P.nthreads, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < nt; i++) {
        pthr *t = &P.threads[i];
        counts now, d;
        now.busy = LD(t->c.busy);
        now.idle = LD(t->c.idle);
        now.tool = LD(t->c.tool);
        now.transitions = LD(t->c.transitions);
        for (int k = 0; k < RL_PERF_WAIT_N; k++)
            now.wait[k] = LD(t->c.wait[k]);
        for (uint32_t k = 0; k < NAMES; k++) {
            now.phase[k] = LD(t->c.phase[k]);
            now.reason[k] = LD(t->c.reason[k]);
        }
        d.busy = now.busy - t->prev.busy;
        d.idle = now.idle - t->prev.idle;
        d.tool = now.tool - t->prev.tool;
        d.transitions = now.transitions - t->prev.transitions;
        for (int k = 0; k < RL_PERF_WAIT_N; k++)
            d.wait[k] = now.wait[k] - t->prev.wait[k];
        for (uint32_t k = 0; k < NAMES; k++) {
            d.phase[k] = now.phase[k] - t->prev.phase[k];
            d.reason[k] = now.reason[k] - t->prev.reason[k];
        }
        t->prev = now;
        uint64_t waits = d.wait[0] + d.wait[1] + d.wait[2];
        int64_t edge = (int64_t)wall - (int64_t)(d.busy + waits + d.idle + d.tool);
        char busy[400] = "", wait[400] = "";
        snprintf(busy, sizeof busy, "busy %.3f", (double)d.busy / n / 1e6);
        parts(busy, sizeof busy, d.phase, n);
        snprintf(wait, sizeof wait, "waits %.3f: gpu %.3f, thread %.3f, other %.3f", (double)waits / n / 1e6,
                 (double)d.wait[0] / n / 1e6, (double)d.wait[1] / n / 1e6, (double)d.wait[2] / n / 1e6);
        parts(wait, sizeof wait, d.reason, n);
        emit("perf %s: %.3f ms/present = %s; %s; idle %.3f; perf tool %.4f (%.0f transitions/present); open at the "
             "window edges %.3f",
             t->name, (double)wall / n / 1e6, busy, wait, (double)d.idle / n / 1e6, (double)d.tool / n / 1e6,
             (double)d.transitions / n, (double)edge / n / 1e6);
    }
}

static int guest_ticks;

void rl_perf_present_(int from)
{
    if (from == 0)
        __atomic_store_n(&guest_ticks, 1, __ATOMIC_RELAXED);
    else if (__atomic_load_n(&guest_ticks, __ATOMIC_RELAXED))
        return;
    uint64_t now = P.clock();
    pthread_mutex_lock(&P.mu);
    if (!P.window_t0)
        P.window_t0 = now;
    else if (++P.presents >= P.window) {
        report(P.presents, now - P.window_t0);
        P.presents = 0;
        P.window_t0 = now;
    }
    pthread_mutex_unlock(&P.mu);
}

bool rl_perf_get(uint32_t i, char *name, uint32_t name_size, rl_perf_totals *out)
{
    if (i >= __atomic_load_n(&P.nthreads, __ATOMIC_ACQUIRE))
        return false;
    pthr *t = &P.threads[i];
    if (name && name_size)
        snprintf(name, name_size, "%s", t->name);
    memset(out, 0, sizeof *out);
    out->busy = LD(t->c.busy);
    out->idle = LD(t->c.idle);
    out->tool = LD(t->c.tool);
    out->transitions = LD(t->c.transitions);
    for (int k = 0; k < RL_PERF_WAIT_N; k++)
        out->wait[k] = LD(t->c.wait[k]);
    for (uint32_t k = 0; k < NAMES; k++) {
        out->phase[k] = LD(t->c.phase[k]);
        out->reason[k] = LD(t->c.reason[k]);
    }
    return true;
}

void rl_perf_test_reset(uint64_t (*clock)(void), bool on, uint32_t window)
{
    pthread_mutex_lock(&P.mu);
    memset(P.threads, 0, sizeof P.threads);
    P.nthreads = 0;
    P.nnames = 1;
    P.clock = clock ? clock : rl_clock_ns;
    P.window = window ? window : DEFAULT_WINDOW;
    P.presents = 0;
    P.window_t0 = 0;
    me = NULL;
    guest_ticks = 0;
    rl_perf_enabled = on;
    pthread_mutex_unlock(&P.mu);
}

void rl_perf_test_sink(void (*fn)(const char *line)) { P.sink = fn; }

#endif
