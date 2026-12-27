/**
 * @file ramcode.c
 * @brief Dispatch into RAM code versions (relift/ramcode.h): per memory, a
 * generation counter and a watched flag per source page indexed directly;
 * per CPU, an index of the pages each version spans and a match cache per
 * version checked against the memory's epoch and page generations.
 */
#include <relift/ramcode.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

/** @brief One source of a memory: its pages' generations and watched flags. */
typedef struct rc_source {
    uint64_t pages;
    uint32_t *gen;
    uint8_t *watched;
} rc_source;

struct rl_rc_mem {
    rc_source *src;
    uint32_t count;
    /** @brief Advanced by every watched store: an unchanged epoch means no watched page changed. */
    uint64_t epoch;
};

/** @brief A page a version spans, for the per-CPU index. */
typedef struct rc_entry {
    uint16_t src, ctx;
    uint64_t page;
    uint32_t version;
} rc_entry;

/** @brief What a version's last check saw. */
typedef struct rc_cache {
    /** @brief The memory's epoch at the last check. */
    uint64_t epoch;
    /** @brief Its first page and page count. */
    uint64_t first, count;
    /** @brief Each page's generation at its last compare. */
    uint32_t *seen;
    /** @brief Each page's result: 1 its bytes matched, 0 not. */
    uint8_t *ok;
    /** @brief Pages that did not match. */
    uint64_t bad;
    /** @brief Whether it was checked at all. */
    int checked;
} rc_cache;

struct rl_rc_cpu {
    rl_rc_mem *mem;
    const rl_rc_table *t;
    const rl_rc_view *view;
    rc_entry *idx;
    size_t idx_n;
    rc_cache *cache;
    const rl_rc_version *last;
    rl_rc_stats st;
};

rl_rc_mem *rl_rc_mem_new(const uint64_t *sizes, uint32_t source_count)
{
    rl_rc_mem *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->count = source_count;
    m->src = calloc(source_count ? source_count : 1, sizeof *m->src);
    if (!m->src) {
        free(m);
        return NULL;
    }
    for (uint32_t i = 0; i < source_count; i++) {
        uint64_t pages = (sizes[i] + 255) >> 8;
        m->src[i].pages = pages;
        m->src[i].gen = calloc(pages ? pages : 1, sizeof(uint32_t));
        m->src[i].watched = calloc(pages ? pages : 1, 1);
        if (!m->src[i].gen || !m->src[i].watched) {
            rl_rc_mem_free(m);
            return NULL;
        }
    }
    return m;
}

void rl_rc_mem_free(rl_rc_mem *m)
{
    if (!m)
        return;
    for (uint32_t i = 0; i < m->count; i++) {
        free(m->src[i].gen);
        free(m->src[i].watched);
    }
    free(m->src);
    free(m);
}

int rl_rc_watched(const rl_rc_mem *m, uint16_t src, uint64_t off)
{
    uint64_t p = off >> 8;
    return src < m->count && p < m->src[src].pages && m->src[src].watched[p];
}

void rl_rc_store(rl_rc_mem *m, uint16_t src, uint64_t off)
{
    uint64_t p = off >> 8;
    if (src < m->count && p < m->src[src].pages && m->src[src].watched[p]) {
        m->src[src].gen[p]++;
        m->epoch++;
    }
}

uint64_t rl_rc_mem_stores(const rl_rc_mem *m) { return m->epoch; }

static int entry_cmp(const void *a, const void *b)
{
    const rc_entry *x = a, *y = b;
    if (x->src != y->src)
        return x->src < y->src ? -1 : 1;
    if (x->ctx != y->ctx)
        return x->ctx < y->ctx ? -1 : 1;
    if (x->page != y->page)
        return x->page < y->page ? -1 : 1;
    return x->version < y->version ? -1 : x->version > y->version;
}

static uint64_t first_page(const rl_rc_version *v) { return v->off >> 8; }

static uint64_t page_count(const rl_rc_version *v)
{
    uint64_t len = v->len ? v->len : 1;
    return ((v->off + len - 1) >> 8) - (v->off >> 8) + 1;
}

rl_rc_cpu *rl_rc_cpu_new(rl_rc_mem *m, const rl_rc_table *t, const rl_rc_view *view)
{
    rl_rc_cpu *x = calloc(1, sizeof *x);
    if (!x)
        return NULL;
    x->mem = m;
    x->t = t;
    x->view = view;
    size_t n = 0;
    for (uint32_t k = 0; k < t->count; k++)
        n += (size_t)page_count(&t->versions[k]);
    x->idx = calloc(n ? n : 1, sizeof *x->idx);
    x->cache = calloc(t->count ? t->count : 1, sizeof *x->cache);
    if (!x->idx || !x->cache) {
        rl_rc_cpu_free(x);
        return NULL;
    }
    for (uint32_t k = 0; k < t->count; k++) {
        const rl_rc_version *v = &t->versions[k];
        rc_cache *c = &x->cache[k];
        c->first = first_page(v);
        c->count = page_count(v);
        c->seen = calloc((size_t)c->count, sizeof *c->seen);
        c->ok = calloc((size_t)c->count, 1);
        if (!c->seen || !c->ok) {
            rl_rc_cpu_free(x);
            return NULL;
        }
        for (uint64_t i = 0; i < c->count; i++) {
            uint64_t p = c->first + i;
            x->idx[x->idx_n++] = (rc_entry){v->src, v->ctx, p, k};
            if (v->src < m->count && p < m->src[v->src].pages)
                m->src[v->src].watched[p] = 1;
        }
    }
    qsort(x->idx, x->idx_n, sizeof *x->idx, entry_cmp);
    return x;
}

void rl_rc_cpu_free(rl_rc_cpu *x)
{
    if (!x)
        return;
    if (x->cache)
        for (uint32_t k = 0; k < x->t->count; k++) {
            free(x->cache[k].seen);
            free(x->cache[k].ok);
        }
    free(x->idx);
    free(x->cache);
    free(x);
}

static int byte_at(const rl_rc_cpu *x, uint16_t src, uint64_t off)
{
    return x->view->byte(x->view->opaque, src, off);
}

/** @brief Whether bytes [from, to) of v (relative to its first byte) equal memory outside its skipped ranges. */
static int compare(const rl_rc_cpu *x, const rl_rc_version *v, uint64_t from, uint64_t to)
{
    uint64_t pos = from;
    uint32_t s = 0;
    while (pos < to) {
        while (s < v->skip_count && v->skips[s].off + v->skips[s].len <= pos)
            s++;
        uint64_t end = to;
        if (s < v->skip_count && v->skips[s].off <= pos) {
            pos = v->skips[s].off + v->skips[s].len;
            continue;
        }
        if (s < v->skip_count && v->skips[s].off < end)
            end = v->skips[s].off;
        for (uint64_t i = pos; i < end; i++)
            if (byte_at(x, v->src, v->off + i) != v->bytes[i])
                return 0;
        pos = end;
    }
    return 1;
}

static uint32_t gen_of(const rl_rc_mem *m, uint16_t src, uint64_t page)
{
    return src < m->count && page < m->src[src].pages ? m->src[src].gen[page] : 0;
}

/** @brief Whether memory holds the matched bytes of version k now: O(1) while the memory's epoch is unchanged, else only changed pages are compared again. */
static int matches(rl_rc_cpu *x, uint32_t k)
{
    rc_cache *c = &x->cache[k];
    if (c->checked && c->epoch == x->mem->epoch) {
        x->st.hits++;
        return c->bad == 0;
    }
    x->st.checks++;
    const rl_rc_version *v = &x->t->versions[k];
    for (uint64_t i = 0; i < c->count; i++) {
        uint64_t page = c->first + i;
        uint32_t g = gen_of(x->mem, v->src, page);
        if (c->checked && c->seen[i] == g)
            continue;
        uint64_t lo = page << 8 > v->off ? (page << 8) - v->off : 0;
        uint64_t hi = ((page + 1) << 8) - v->off;
        if (hi > v->len)
            hi = v->len;
        int ok = compare(x, v, lo, hi);
        x->st.pages_checked++;
        if (c->checked && c->ok[i] && !ok)
            c->bad++;
        else if (c->checked && !c->ok[i] && ok)
            c->bad--;
        else if (!c->checked && !ok)
            c->bad++;
        c->ok[i] = (uint8_t)ok;
        c->seen[i] = g;
    }
    c->checked = 1;
    c->epoch = x->mem->epoch;
    return c->bad == 0;
}

static rl_fn unit_fn(const rl_unit *u, uint64_t block)
{
    if (!u)
        return NULL;
    for (uint32_t i = 0; i < u->fn_count; i++) {
        const rl_fn_entry *e = &u->fns[i];
        if (e->guest_addr == block)
            return e->fn;
        if ((e->flags & RL_FN_RANGE) && block >= e->guest_addr && block < e->guest_addr + e->guest_size)
            return e->fn;
    }
    return NULL;
}

/** @brief The first index entry at (src, ctx, page), or idx_n. */
static size_t lower(const rl_rc_cpu *x, uint16_t src, uint16_t ctx, uint64_t page)
{
    rc_entry key = {src, ctx, page, 0};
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

static int covers(const rl_rc_version *v, uint64_t off)
{
    return off >= v->off && off < v->off + (v->len ? v->len : 1);
}

static rl_fn find(rl_rc_cpu *x, uint64_t addr, uint16_t ctx, int exact)
{
    x->st.finds++;
    uint16_t src;
    uint64_t off;
    if (!x->view->place(x->view->opaque, addr, &src, &off)) {
        x->st.misses++;
        return NULL;
    }
    for (size_t i = lower(x, src, ctx, off >> 8); i < x->idx_n; i++) {
        const rc_entry *e = &x->idx[i];
        if (e->src != src || e->ctx != ctx || e->page != off >> 8)
            break;
        const rl_rc_version *v = &x->t->versions[e->version];
        if (!(exact ? v->off == off : covers(v, off)) || !matches(x, e->version))
            continue;
        rl_fn f = unit_fn(v->unit, v->block + (off - v->off));
        if (f) {
            x->last = v;
            return f;
        }
    }
    x->st.misses++;
    return NULL;
}

rl_fn rl_rc_find(rl_rc_cpu *x, uint64_t addr, uint16_t ctx) { return find(x, addr, ctx, 0); }

rl_fn rl_rc_find_exact(rl_rc_cpu *x, uint64_t addr, uint16_t ctx) { return find(x, addr, ctx, 1); }

const rl_rc_version *rl_rc_last(const rl_rc_cpu *x) { return x->last; }

uint64_t rl_rc_hash_at(const rl_rc_cpu *x, uint16_t src, uint64_t off, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) {
        int b = byte_at(x, src, off + i);
        h ^= (uint64_t)(b < 0 ? 0xFF : b);
        h *= 0x100000001b3ull;
    }
    return h;
}

const char *rl_rc_describe(const rl_rc_cpu *x, uint64_t addr, uint16_t ctx, const char *const *source_names,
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
    for (size_t i = lower(x, src, ctx, off >> 8); i < x->idx_n && used < n; i++) {
        const rc_entry *e = &x->idx[i];
        if (e->src != src || e->ctx != ctx || e->page != off >> 8)
            break;
        const rl_rc_version *v = &x->t->versions[e->version];
        if (!covers(v, off))
            continue;
        used += (size_t)snprintf(buf + used, n - used, " %016llx", (unsigned long long)v->hash);
        any = 1;
    }
    if (!any && used < n)
        snprintf(buf + used, n - used, " none");
    return buf;
}

int rl_rc_missed(rl_rc_cpu *x, rl_ctx *c, uint64_t addr, uint16_t ctx, const char *const *source_names,
                 uint32_t source_count)
{
    char what[512];
    rl_rc_describe(x, addr, ctx, source_names, source_count, what, sizeof what);
    rl_miss_info mi = {addr, RL_SITE_NONE, RL_MISS_JUMP, 0};
    return rl_pend_exit_process(c, rl_stop_code_miss(c, "missed code", &mi, "%s", what));
}

rl_rc_stats rl_rc_get_stats(const rl_rc_cpu *x)
{
    rl_rc_stats s = x->st;
    s.stores = x->mem->epoch;
    return s;
}
