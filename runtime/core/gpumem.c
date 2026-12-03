/**
 * @file gpumem.c
 * @brief The GPU memory report's accounting (gpumem.h): bindings per interval, the interval's time split by where its
 * memory lives, counters, and the report's text.
 */
#include "gpumem.h"

#include <relift/settings.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Bindings kept per interval record and per label; more are counted in `more`. */
#define BINDS 24u
/** @brief Pools, labels and records the tables hold. */
#define POOLS 512u
#define LABELS 1024u
#define LABEL_LEN 64u
#define TOP 12u
/** @brief Pools the per-pool table lists, by bytes the GPU binds. */
#define TOP_POOLS 16u

typedef struct bind {
    uint32_t pool; /* index into pools */
    uint32_t use;
    uint64_t bytes;
} bind;

typedef struct rec {
    bind b[BINDS];
    uint32_t n, more;
    /** @brief The interval may store (STORE/ATOMIC bits) anywhere. */
    uint32_t anywhere;
    uint32_t next_free;
    bool used;
} rec;

/** @brief Time classes of an interval, worst first. */
enum { CLS_HOST_WRITE, CLS_HOST_LOAD, CLS_DEVICE, CLS_N };
static const char *const cls_name[CLS_N] = { "host memory with stores or atomics", "host memory loads only",
                                             "device memory only" };

typedef struct pool {
    uint64_t key, size;
    char name[48];
    rl_gpumem_where where;
    /** @brief Per interval: commands that read it, commands that wrote it, bytes bound for each, CPU pages written. */
    uint64_t reads, writes, read_bytes, write_bytes, cpu_pages;
    /** @brief The command serial the pool was last counted in, for reads and for writes. */
    uint64_t read_cmd, write_cmd;
} pool;

typedef struct label {
    char name[LABEL_LEN];
    double ns, cls_ns[CLS_N];
    uint64_t count;
    bind b[BINDS];
    uint32_t n, more, anywhere;
} label;

static struct {
    pthread_mutex_t lock;
    _Atomic int on;
    pool pools[POOLS];
    uint32_t npools;
    label labels[LABELS];
    uint32_t nlabels;
    rec *recs;
    uint32_t nrecs, caprecs, free_head;
    rec cur;
    uint64_t cmd;
    _Atomic uint64_t counts[RL_GPUMEM_COUNT_N];
    double cls_ns[CLS_N];
} gm = { .lock = PTHREAD_MUTEX_INITIALIZER };

bool rl_gpumem_on(void)
{
    int on = atomic_load_explicit(&gm.on, memory_order_relaxed);
    if (!on) {
        on = rl_setting_bool("gpu.profile") && rl_setting_bool("gpu.profile_memory") ? 1 : -1;
        atomic_store_explicit(&gm.on, on, memory_order_relaxed);
    }
    return on > 0;
}

void rl_gpumem_reset(void)
{
    pthread_mutex_lock(&gm.lock);
    free(gm.recs);
    atomic_store_explicit(&gm.on, 0, memory_order_relaxed);
    gm.npools = gm.nlabels = 0;
    gm.recs = NULL;
    gm.nrecs = gm.caprecs = gm.free_head = 0;
    memset(&gm.cur, 0, sizeof gm.cur);
    gm.cmd = 0;
    for (int k = 0; k < RL_GPUMEM_COUNT_N; k++)
        atomic_store_explicit(&gm.counts[k], 0, memory_order_relaxed);
    memset(gm.cls_ns, 0, sizeof gm.cls_ns);
    pthread_mutex_unlock(&gm.lock);
}

const char *rl_gpumem_where_name(rl_gpumem_where where)
{
    switch (where) {
    case RL_GPUMEM_HOST:
        return "host";
    case RL_GPUMEM_MIRROR:
        return "device mirror";
    case RL_GPUMEM_DEVICE:
        return "device-local";
    case RL_GPUMEM_PLACED:
        return "placed";
    default:
        return "?";
    }
}

void rl_gpumem_command(void)
{
    if (!rl_gpumem_on())
        return;
    pthread_mutex_lock(&gm.lock);
    gm.cmd++;
    pthread_mutex_unlock(&gm.lock);
}

/** @brief The index of the pool with key, made when new (the table's last entry takes the overflow). */
static uint32_t pool_at(uint64_t key, const char *name, rl_gpumem_where where, uint64_t size)
{
    for (uint32_t i = 0; i < gm.npools; i++)
        if (gm.pools[i].key == key)
            return i;
    uint32_t i = gm.npools < POOLS ? gm.npools++ : POOLS - 1;
    gm.pools[i] = (pool){ .key = key, .size = size, .where = where };
    snprintf(gm.pools[i].name, sizeof gm.pools[i].name, "%s", name ? name : "pool");
    return i;
}

/** @brief Adds a binding of pool p to the list (b, n, more), merging with one of the same pool. */
static void add_bind(bind *b, uint32_t *n, uint32_t *more, uint32_t p, uint32_t use, uint64_t bytes, bool sum)
{
    for (uint32_t i = 0; i < *n; i++)
        if (b[i].pool == p) {
            b[i].use |= use;
            b[i].bytes = sum ? b[i].bytes + bytes : (bytes > b[i].bytes ? bytes : b[i].bytes);
            if (b[i].bytes > gm.pools[p].size && gm.pools[p].size)
                b[i].bytes = gm.pools[p].size;
            return;
        }
    if (*n == BINDS) {
        (*more)++;
        return;
    }
    b[(*n)++] = (bind){ p, use, bytes };
}

void rl_gpumem_bind(uint64_t key, const char *name, rl_gpumem_where where, uint64_t size, uint64_t bytes, uint32_t use)
{
    if (!rl_gpumem_on())
        return;
    pthread_mutex_lock(&gm.lock);
    uint32_t p = pool_at(key, name, where, size);
    pool *pl = &gm.pools[p];
    if (bytes > pl->size && pl->size)
        bytes = pl->size;
    if (use & RL_GPUMEM_LOAD) {
        pl->reads += pl->read_cmd != gm.cmd;
        pl->read_cmd = gm.cmd;
        pl->read_bytes += bytes;
    }
    if (use & (RL_GPUMEM_STORE | RL_GPUMEM_ATOMIC)) {
        pl->writes += pl->write_cmd != gm.cmd;
        pl->write_cmd = gm.cmd;
        pl->write_bytes += bytes;
    }
    add_bind(gm.cur.b, &gm.cur.n, &gm.cur.more, p, use, bytes, true);
    pthread_mutex_unlock(&gm.lock);
}

void rl_gpumem_bind_anywhere(uint32_t use)
{
    if (!rl_gpumem_on())
        return;
    pthread_mutex_lock(&gm.lock);
    gm.cur.anywhere |= use & (RL_GPUMEM_STORE | RL_GPUMEM_ATOMIC);
    pthread_mutex_unlock(&gm.lock);
}

uint32_t rl_gpumem_mark(const char *label)
{
    (void)label;
    if (!rl_gpumem_on())
        return 0;
    pthread_mutex_lock(&gm.lock);
    uint32_t id = 0;
    if (gm.cur.n || gm.cur.anywhere) {
        if (gm.free_head) {
            id = gm.free_head;
            gm.free_head = gm.recs[id - 1].next_free;
        } else if (gm.nrecs < gm.caprecs || (gm.caprecs < (1u << 20))) {
            if (gm.nrecs == gm.caprecs) {
                uint32_t cap = gm.caprecs ? 2 * gm.caprecs : 256;
                rec *r = realloc(gm.recs, cap * sizeof *r);
                if (r) {
                    gm.recs = r;
                    gm.caprecs = cap;
                }
            }
            if (gm.nrecs < gm.caprecs)
                id = ++gm.nrecs;
        }
        if (id) {
            gm.recs[id - 1] = gm.cur;
            gm.recs[id - 1].used = true;
        }
    }
    memset(&gm.cur, 0, sizeof gm.cur);
    pthread_mutex_unlock(&gm.lock);
    return id;
}

/** @brief The class an interval of record r has, by its worst binding. */
static int classify(const rec *r)
{
    int cls = CLS_DEVICE;
    bool host_pool = false;
    for (uint32_t i = 0; i < r->n; i++) {
        const pool *p = &gm.pools[r->b[i].pool];
        if (p->where != RL_GPUMEM_HOST)
            continue;
        host_pool = true;
        if (r->b[i].use & (RL_GPUMEM_STORE | RL_GPUMEM_ATOMIC))
            return CLS_HOST_WRITE;
        if (r->b[i].use & RL_GPUMEM_LOAD)
            cls = CLS_HOST_LOAD;
    }
    if (r->anywhere) {
        for (uint32_t i = 0; i < gm.npools && !host_pool; i++)
            host_pool = gm.pools[i].where == RL_GPUMEM_HOST;
        if (host_pool)
            return CLS_HOST_WRITE;
    }
    return cls;
}

void rl_gpumem_time(const char *name, uint32_t id, double ns)
{
    if (!id || !rl_gpumem_on())
        return;
    pthread_mutex_lock(&gm.lock);
    if (id <= gm.nrecs && gm.recs[id - 1].used) {
        rec *r = &gm.recs[id - 1];
        uint32_t k = 0;
        while (k < gm.nlabels && strcmp(gm.labels[k].name, name))
            k++;
        if (k == gm.nlabels) {
            bool full = gm.nlabels == LABELS;
            k = full ? LABELS - 1 : gm.nlabels++;
            if (!full || strcmp(gm.labels[k].name, "(more labels)")) {
                memset(&gm.labels[k], 0, sizeof gm.labels[k]);
                snprintf(gm.labels[k].name, LABEL_LEN, "%s", full ? "(more labels)" : name);
            }
        }
        label *l = &gm.labels[k];
        int cls = classify(r);
        l->ns += ns;
        l->cls_ns[cls] += ns;
        l->count++;
        l->anywhere |= r->anywhere;
        for (uint32_t i = 0; i < r->n; i++)
            add_bind(l->b, &l->n, &l->more, r->b[i].pool, r->b[i].use, r->b[i].bytes, false);
        gm.cls_ns[cls] += ns;
        r->used = false;
        r->next_free = gm.free_head;
        gm.free_head = id;
    }
    pthread_mutex_unlock(&gm.lock);
}

void rl_gpumem_count(rl_gpumem_count_kind kind, uint64_t n)
{
    if (kind >= RL_GPUMEM_COUNT_N || !rl_gpumem_on())
        return;
    atomic_fetch_add_explicit(&gm.counts[kind], n, memory_order_relaxed);
}

void rl_gpumem_cpu_pages(uint64_t key, const char *name, rl_gpumem_where where, uint64_t size, uint64_t pages)
{
    if (!pages || !rl_gpumem_on())
        return;
    pthread_mutex_lock(&gm.lock);
    uint32_t p = pool_at(key, name, where, size);
    gm.pools[p].cpu_pages += pages;
    pthread_mutex_unlock(&gm.lock);
}

/** @brief Formats bytes as KiB/MiB/GiB with one decimal. */
static void size_text(uint64_t b, char *out, size_t n)
{
    if (b >= 1ull << 30)
        snprintf(out, n, "%.1f GiB", (double)b / (double)(1ull << 30));
    else if (b >= 1ull << 20)
        snprintf(out, n, "%.1f MiB", (double)b / (double)(1ull << 20));
    else if (b >= 1ull << 10)
        snprintf(out, n, "%.1f KiB", (double)b / 1024.0);
    else
        snprintf(out, n, "%llu B", (unsigned long long)b);
}

static const char *use_text(uint32_t use, char *out, size_t n)
{
    snprintf(out, n, "%s%s%s", use & RL_GPUMEM_LOAD ? "load" : "", use & RL_GPUMEM_STORE ? (use & RL_GPUMEM_LOAD ? "+store" : "store") : "",
             use & RL_GPUMEM_ATOMIC ? (use & (RL_GPUMEM_LOAD | RL_GPUMEM_STORE) ? "+atomic" : "atomic") : "");
    return out;
}

void rl_gpumem_report(double frames, rl_gpumem_sink sink, void *ctx)
{
    if (!rl_gpumem_on() || frames <= 0 || !sink)
        return;
    pthread_mutex_lock(&gm.lock);
    char line[640], a[32], b[32], u[32];
    double total = gm.cls_ns[0] + gm.cls_ns[1] + gm.cls_ns[2];
    snprintf(line, sizeof line,
             "GPU memory per present: %.2f ms summed over the timed intervals (each timestamp waits for the work before it, so this "
             "is profile time, not frame time): host memory with stores or atomics %.2f ms, host memory loads only %.2f ms, "
             "device memory only %.2f ms",
             total / 1e6 / frames, gm.cls_ns[CLS_HOST_WRITE] / 1e6 / frames, gm.cls_ns[CLS_HOST_LOAD] / 1e6 / frames,
             gm.cls_ns[CLS_DEVICE] / 1e6 / frames);
    sink(ctx, line);
    uint64_t counts[RL_GPUMEM_COUNT_N];
    for (int k = 0; k < RL_GPUMEM_COUNT_N; k++)
        counts[k] = atomic_exchange_explicit(&gm.counts[k], 0, memory_order_relaxed);
    char up[32], rb[32], mu[32];
    size_text((uint64_t)((double)counts[RL_GPUMEM_UPLOAD_BYTES] / frames), up, sizeof up);
    size_text((uint64_t)((double)counts[RL_GPUMEM_READBACK_BYTES] / frames), rb, sizeof rb);
    size_text((uint64_t)((double)counts[RL_GPUMEM_MIRROR_UPLOAD_BYTES] / frames), mu, sizeof mu);
    snprintf(line, sizeof line,
             "GPU memory per present: uploads %s, readbacks %s, mirror uploads %s; full-readback fallbacks: all-store %.2f, "
             "unmarked store %.2f, write ranges lost %.2f, device may write %.2f",
             up, rb, mu, (double)counts[RL_GPUMEM_FALLBACK_ALL_STORE] / frames,
             (double)counts[RL_GPUMEM_FALLBACK_UNMARKED] / frames, (double)counts[RL_GPUMEM_FALLBACK_OVERFLOW] / frames,
             (double)counts[RL_GPUMEM_FALLBACK_DEVICE] / frames);
    sink(ctx, line);
    for (uint32_t k = 0; k < TOP; k++) {
        uint32_t best = LABELS;
        for (uint32_t i = 0; i < gm.nlabels; i++)
            if (gm.labels[i].ns > 0 && (best == LABELS || gm.labels[i].ns > gm.labels[best].ns))
                best = i;
        if (best == LABELS)
            break;
        label *l = &gm.labels[best];
        int worst = l->cls_ns[CLS_HOST_WRITE] > 0 ? CLS_HOST_WRITE : l->cls_ns[CLS_HOST_LOAD] > 0 ? CLS_HOST_LOAD : CLS_DEVICE;
        snprintf(line, sizeof line, "GPU memory %7.2f ms %6.1f per present  %s: %s", l->ns / 1e6 / frames,
                 (double)l->count / frames, l->name, cls_name[worst]);
        sink(ctx, line);
        for (uint32_t i = 0; i < l->n; i++) {
            const pool *p = &gm.pools[l->b[i].pool];
            size_text(l->b[i].bytes, a, sizeof a);
            size_text(p->size, b, sizeof b);
            snprintf(line, sizeof line, "GPU memory     %s (%s, %s): %s bound, %s", p->name, rl_gpumem_where_name(p->where), b, a,
                     use_text(l->b[i].use, u, sizeof u));
            sink(ctx, line);
        }
        if (l->anywhere) {
            snprintf(line, sizeof line, "GPU memory     + accesses outside the listed bindings: not attributed (stores through addresses the program builds: %s)",
                     use_text(l->anywhere, u, sizeof u));
            sink(ctx, line);
        }
        if (l->more) {
            snprintf(line, sizeof line, "GPU memory     and %u more bindings", l->more);
            sink(ctx, line);
        }
        l->ns = -l->ns;
    }
    bool shown[POOLS] = { false };
    for (uint32_t k = 0; k < TOP_POOLS; k++) {
        uint32_t i = POOLS;
        for (uint32_t j = 0; j < gm.npools; j++) {
            const pool *q = &gm.pools[j];
            if (!shown[j] && (q->reads || q->writes) &&
                (i == POOLS || q->read_bytes + q->write_bytes > gm.pools[i].read_bytes + gm.pools[i].write_bytes))
                i = j;
        }
        if (i == POOLS)
            break;
        shown[i] = true;
        const pool *p = &gm.pools[i];
        size_text(p->read_bytes, a, sizeof a);
        size_text(p->write_bytes, b, sizeof b);
        snprintf(line, sizeof line,
                 "GPU memory pool %s (%s): GPU reads %.1f (%s bound), GPU writes %.1f (%s bound), CPU pages written %.1f per "
                 "present",
                 p->name, rl_gpumem_where_name(p->where), (double)p->reads / frames, a, (double)p->writes / frames, b,
                 (double)p->cpu_pages / frames);
        sink(ctx, line);
    }
    uint64_t other_pools = 0, other_pages = 0;
    for (uint32_t j = 0; j < gm.npools; j++) {
        if (!shown[j] && (gm.pools[j].reads || gm.pools[j].writes || gm.pools[j].cpu_pages)) {
            other_pools++;
            other_pages += gm.pools[j].cpu_pages;
        }
    }
    if (other_pools) {
        snprintf(line, sizeof line, "GPU memory pools not listed: %llu pools, CPU pages written %.1f per present",
                 (unsigned long long)other_pools, (double)other_pages / frames);
        sink(ctx, line);
    }
    for (uint32_t j = 0; j < gm.npools; j++)
        gm.pools[j].reads = gm.pools[j].writes = gm.pools[j].read_bytes = gm.pools[j].write_bytes = gm.pools[j].cpu_pages = 0;
    gm.nlabels = 0;
    memset(gm.cls_ns, 0, sizeof gm.cls_ns);
    pthread_mutex_unlock(&gm.lock);
}
