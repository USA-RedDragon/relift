/**
 * @file ramcode.c
 * @brief Dispatch into RAM code versions (relift/ramcode.h): an index of
 * every instruction of every version by place, generation counters per
 * source page, and a match cache per version checked against them.
 */
#include <relift/ramcode.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

/** @brief An instruction start of a version, for the index. */
typedef struct rc_entry {
    uint16_t src, ctx;
    uint64_t off;
    uint64_t addr;
    uint32_t version;
} rc_entry;

/** @brief A source page's generation. */
typedef struct rc_page {
    uint16_t src;
    uint64_t page;
    uint32_t gen;
} rc_page;

/** @brief What a version's last match saw. */
typedef struct rc_cache {
    /** @brief Its pages: first index and count in the version page array. */
    uint32_t first, count;
    /** @brief The pages' generations at the last check. */
    uint32_t *seen;
    /** @brief 0 not checked, 1 matched, -1 differed. */
    int state;
} rc_cache;

struct rl_rc_ctx {
    const rl_rc_table *t;
    const rl_rc_view *view;
    rc_entry *idx;
    size_t idx_n;
    rc_page *pages;
    size_t pages_n;
    uint32_t *version_pages;
    rc_cache *cache;
    const rl_rc_version *last;
    rl_rc_stats st;
};

static int entry_cmp(const void *a, const void *b)
{
    const rc_entry *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    if (x->ctx != y->ctx)
        return x->ctx < y->ctx ? -1 : 1;
    if (x->off != y->off)
        return x->off < y->off ? -1 : 1;
    return x->version < y->version ? -1 : x->version > y->version;
}

static int page_cmp(const void *a, const void *b)
{
    const rc_page *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    return x->page < y->page ? -1 : x->page > y->page;
}

static uint64_t version_len(const rl_rc_version *v)
{
    uint64_t n = 0;
    for (uint32_t i = 0; i < v->insn_count; i++)
        n += v->insns[i].len;
    return n;
}

static rc_page *find_page(const rl_rc_ctx *x, uint16_t src, uint64_t page)
{
    rc_page key = {src, page, 0};
    return bsearch(&key, x->pages, x->pages_n, sizeof *x->pages, page_cmp);
}

rl_rc_ctx *rl_rc_new(const rl_rc_table *t, const rl_rc_view *view)
{
    rl_rc_ctx *x = calloc(1, sizeof *x);
    if (!x)
        return NULL;
    x->t = t;
    x->view = view;
    size_t ni = 0, np = 0;
    for (uint32_t k = 0; k < t->count; k++) {
        const rl_rc_version *v = &t->versions[k];
        ni += v->insn_count;
        uint64_t len = version_len(v);
        np += ((v->off + (len ? len : 1) - 1) >> 8) - (v->off >> 8) + 1;
    }
    x->idx = calloc(ni ? ni : 1, sizeof *x->idx);
    x->pages = calloc(np ? np : 1, sizeof *x->pages);
    x->version_pages = calloc(np ? np : 1, sizeof *x->version_pages);
    x->cache = calloc(t->count ? t->count : 1, sizeof *x->cache);
    if (!x->idx || !x->pages || !x->version_pages || !x->cache) {
        rl_rc_free(x);
        return NULL;
    }
    size_t pi = 0;
    for (uint32_t k = 0; k < t->count; k++) {
        const rl_rc_version *v = &t->versions[k];
        uint64_t off = v->off;
        for (uint32_t i = 0; i < v->insn_count; i++) {
            x->idx[x->idx_n++] = (rc_entry){v->src, v->ctx, off, v->insns[i].addr, k};
            off += v->insns[i].len;
        }
        uint64_t len = version_len(v);
        for (uint64_t p = v->off >> 8; p <= (v->off + (len ? len : 1) - 1) >> 8; p++)
            x->pages[pi++] = (rc_page){v->src, p, 0};
    }
    qsort(x->idx, x->idx_n, sizeof *x->idx, entry_cmp);
    qsort(x->pages, pi, sizeof *x->pages, page_cmp);
    size_t u = 0;
    for (size_t i = 0; i < pi; i++)
        if (!u || page_cmp(&x->pages[u - 1], &x->pages[i]) != 0)
            x->pages[u++] = x->pages[i];
    x->pages_n = u;
    size_t vp = 0;
    for (uint32_t k = 0; k < t->count; k++) {
        const rl_rc_version *v = &t->versions[k];
        uint64_t len = version_len(v);
        x->cache[k].first = (uint32_t)vp;
        for (uint64_t p = v->off >> 8; p <= (v->off + (len ? len : 1) - 1) >> 8; p++)
            x->version_pages[vp++] = (uint32_t)(find_page(x, v->src, p) - x->pages);
        x->cache[k].count = (uint32_t)vp - x->cache[k].first;
        x->cache[k].seen = calloc(x->cache[k].count ? x->cache[k].count : 1, sizeof(uint32_t));
        if (!x->cache[k].seen) {
            rl_rc_free(x);
            return NULL;
        }
    }
    return x;
}

void rl_rc_free(rl_rc_ctx *x)
{
    if (!x)
        return;
    if (x->cache)
        for (uint32_t k = 0; k < x->t->count; k++)
            free(x->cache[k].seen);
    free(x->idx);
    free(x->pages);
    free(x->version_pages);
    free(x->cache);
    free(x);
}

int rl_rc_watched(const rl_rc_ctx *x, uint16_t src, uint64_t off)
{
    return find_page(x, src, off >> 8) != NULL;
}

void rl_rc_store(rl_rc_ctx *x, uint16_t src, uint64_t off)
{
    rc_page *p = find_page(x, src, off >> 8);
    if (p) {
        p->gen++;
        x->st.stores++;
    }
}

static int byte_at(const rl_rc_ctx *x, uint16_t src, uint64_t off)
{
    return x->view->byte(x->view->opaque, src, off);
}

/** @brief Whether memory holds the matched bytes of version k now, using the cache while its pages are unchanged. */
static int matches(rl_rc_ctx *x, uint32_t k)
{
    rc_cache *c = &x->cache[k];
    int fresh = c->state != 0;
    for (uint32_t i = 0; fresh && i < c->count; i++)
        fresh = c->seen[i] == x->pages[x->version_pages[c->first + i]].gen;
    if (fresh) {
        x->st.hits++;
        return c->state > 0;
    }
    x->st.checks++;
    const rl_rc_version *v = &x->t->versions[k];
    uint64_t off = v->off;
    int ok = 1;
    for (uint32_t i = 0; ok && i < v->insn_count; i++) {
        const rl_rc_insn *in = &v->insns[i];
        for (uint16_t j = 0; ok && j < in->len; j++)
            if (in->mask[j] && byte_at(x, v->src, off + j) != in->bytes[j])
                ok = 0;
        off += in->len;
    }
    for (uint32_t i = 0; i < c->count; i++)
        c->seen[i] = x->pages[x->version_pages[c->first + i]].gen;
    c->state = ok ? 1 : -1;
    return ok;
}

static rl_fn unit_fn(const rl_unit *u, uint64_t addr)
{
    if (!u)
        return NULL;
    for (uint32_t i = 0; i < u->fn_count; i++) {
        const rl_fn_entry *e = &u->fns[i];
        if (e->guest_addr == addr)
            return e->fn;
        if ((e->flags & RL_FN_RANGE) && addr >= e->guest_addr && addr < e->guest_addr + e->guest_size)
            return e->fn;
    }
    return NULL;
}

/** @brief The first index entry at (src, ctx, off), or idx_n. */
static size_t lower(const rl_rc_ctx *x, uint16_t src, uint16_t ctx, uint64_t off)
{
    rc_entry key = {src, ctx, off, 0, 0};
    size_t lo = 0, hi = x->idx_n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (entry_cmp(&x->idx[mid], &key) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

rl_fn rl_rc_find(rl_rc_ctx *x, uint64_t addr, uint16_t ctx)
{
    x->st.finds++;
    uint16_t src;
    uint64_t off;
    if (!x->view->place(x->view->opaque, addr, &src, &off)) {
        x->st.misses++;
        return NULL;
    }
    for (size_t i = lower(x, src, ctx, off); i < x->idx_n; i++) {
        const rc_entry *e = &x->idx[i];
        if (e->src != src || e->ctx != ctx || e->off != off)
            break;
        if (matches(x, e->version)) {
            const rl_rc_version *v = &x->t->versions[e->version];
            rl_fn f = unit_fn(v->unit, addr);
            if (f) {
                x->last = v;
                return f;
            }
        }
    }
    x->st.misses++;
    return NULL;
}

const rl_rc_version *rl_rc_last(const rl_rc_ctx *x) { return x->last; }

uint64_t rl_rc_hash_at(const rl_rc_ctx *x, uint16_t src, uint64_t off, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) {
        int b = byte_at(x, src, off + i);
        h ^= (uint64_t)(b < 0 ? 0xFF : b);
        h *= 0x100000001b3ull;
    }
    return h;
}

const char *rl_rc_describe(const rl_rc_ctx *x, uint64_t addr, uint16_t ctx, const char *const *source_names,
                           uint32_t source_count, char *buf, size_t n)
{
    uint16_t src;
    uint64_t off;
    if (!x->view->place(x->view->opaque, addr, &src, &off)) {
        snprintf(buf, n, "no lifted code at guest 0x%llx (not writable memory)", (unsigned long long)addr);
        return buf;
    }
    const char *name = source_names && src < source_count && source_names[src] ? source_names[src] : "source";
    int b[3];
    for (int i = 0; i < 3; i++)
        b[i] = byte_at(x, src, off + (uint64_t)i);
    size_t used = (size_t)snprintf(
        buf, n, "no lifted code at guest 0x%llx (%s+0x%llx, mode %u), bytes %02x %02x %02x, hash %016llx; versions there:",
        (unsigned long long)addr, name, (unsigned long long)off, ctx, b[0] & 0xFF, b[1] & 0xFF, b[2] & 0xFF,
        (unsigned long long)rl_rc_hash_at(x, src, off, 16));
    int any = 0;
    for (size_t i = lower(x, src, ctx, off); i < x->idx_n && used < n; i++) {
        const rc_entry *e = &x->idx[i];
        if (e->src != src || e->ctx != ctx || e->off != off)
            break;
        used += (size_t)snprintf(buf + used, n - used, " %016llx", (unsigned long long)x->t->versions[e->version].hash);
        any = 1;
    }
    if (!any && used < n)
        snprintf(buf + used, n - used, " none");
    return buf;
}

int rl_rc_missed(rl_rc_ctx *x, rl_ctx *c, uint64_t addr, uint16_t ctx, const char *const *source_names,
                 uint32_t source_count)
{
    char what[512];
    rl_rc_describe(x, addr, ctx, source_names, source_count, what, sizeof what);
    rl_miss_info mi = {addr, RL_SITE_NONE, RL_MISS_JUMP, 0};
    rl_report_stop(c, "missed code", what, &mi, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

rl_rc_stats rl_rc_get_stats(const rl_rc_ctx *x) { return x->st; }
