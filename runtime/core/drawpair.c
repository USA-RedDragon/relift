/**
 * @file drawpair.c
 * @brief Pairing a frame's draws with the frame before's (relift/drawpair.h).
 */
#include <relift/drawpair.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DRAWS 65536u

typedef struct entry {
    uint64_t model;
    uint32_t index;
    float place[3];
} entry;

typedef struct frame {
    entry *e;
    uint32_t n, cap;
} frame;

typedef struct candidate {
    double d;
    uint32_t other, i, j;
} candidate;

struct rl_drawpair {
    double reach;
    frame f[2];
    uint32_t cur;
    /* scratch for one model's pairing */
    candidate *c;
    uint32_t *a, *b;
    uint8_t *taken;
};

static uint64_t mix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xbf58476d1ce4e5b9ull;
}

static uint64_t model_of(const rl_drawkey *k)
{
    uint64_t h = 0x243f6a8885a308d3ull;
    h = mix(h, k->vbuf);
    h = mix(h, k->ibuf);
    h = mix(h, k->program);
    h = mix(h, k->count);
    h = mix(h, (uint32_t)k->base_vertex);
    return h;
}

rl_drawpair *rl_drawpair_new(float reach)
{
    rl_drawpair *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->reach = reach;
    t->c = malloc(sizeof *t->c * RL_DRAWPAIR_MAX_PLACED * RL_DRAWPAIR_MAX_PLACED);
    t->a = malloc(sizeof *t->a * RL_DRAWPAIR_MAX_PLACED * 2);
    t->b = t->a + RL_DRAWPAIR_MAX_PLACED;
    t->taken = malloc(RL_DRAWPAIR_MAX_PLACED);
    if (!t->c || !t->a || !t->taken) {
        rl_drawpair_free(t);
        return NULL;
    }
    return t;
}

void rl_drawpair_free(rl_drawpair *t)
{
    if (!t)
        return;
    free(t->f[0].e);
    free(t->f[1].e);
    free(t->c);
    free(t->a);
    free(t->taken);
    free(t);
}

void rl_drawpair_begin(rl_drawpair *t)
{
    t->cur ^= 1;
    t->f[t->cur].n = 0;
}

uint32_t rl_drawpair_count(const rl_drawpair *t) { return t->f[t->cur].n; }

uint32_t rl_drawpair_add(rl_drawpair *t, const rl_drawkey *k, const float place[3])
{
    frame *f = &t->f[t->cur];
    if (f->n == f->cap) {
        uint32_t cap = f->cap ? f->cap * 2 : 256;
        if (cap > MAX_DRAWS)
            return RL_DRAWPAIR_NONE;
        entry *e = realloc(f->e, sizeof *e * cap);
        if (!e)
            return RL_DRAWPAIR_NONE;
        f->e = e;
        f->cap = cap;
    }
    entry *e = &f->e[f->n];
    e->model = model_of(k);
    e->index = f->n;
    memcpy(e->place, place, sizeof e->place);
    return f->n++;
}

/* Sorted by model, then draw order: a model's copies are a run, its n-th copy n into the run. */
static int by_model(const void *pa, const void *pb)
{
    const entry *a = pa, *b = pb;
    if (a->model != b->model)
        return a->model < b->model ? -1 : 1;
    return a->index < b->index ? -1 : a->index > b->index;
}

static int by_distance(const void *pa, const void *pb)
{
    const candidate *a = pa, *b = pb;
    if (a->d != b->d)
        return a->d < b->d ? -1 : 1;
    if (a->other != b->other)
        return a->other < b->other ? -1 : 1;
    if (a->i != b->i)
        return a->i < b->i ? -1 : 1;
    return a->j < b->j ? -1 : a->j > b->j;
}

static double dist2(const entry *a, const entry *b)
{
    double s = 0;
    for (int c = 0; c < 3; c++) {
        double e = (double)a->place[c] - (double)b->place[c];
        s += e * e;
    }
    return s;
}

/* One model's copies: now[0..na) and then[0..nb), each in draw order. Writes out[now index] = then index. */
static uint32_t pair_model(rl_drawpair *t, const entry *now, uint32_t na, const entry *then, uint32_t nb,
                           uint32_t *out)
{
    double r2 = t->reach * t->reach;
    /* By draw order: the n-th copy with the n-th, when every such pair is within the reach. */
    uint32_t order_n = 0;
    double order_total = 0;
    bool order_ok = true;
    for (uint32_t i = 0; i < na && i < nb; i++) {
        double d = dist2(&now[i], &then[i]);
        if (!(d <= r2)) {
            order_ok = false;
            break;
        }
        order_n++;
        order_total += sqrt(d);
    }
    if (na > RL_DRAWPAIR_MAX_PLACED || nb > RL_DRAWPAIR_MAX_PLACED) {
        /* Too many to place (particles): draw order, each pair within the reach on its own. */
        uint32_t n = 0;
        for (uint32_t i = 0; i < na && i < nb; i++)
            if (dist2(&now[i], &then[i]) <= r2) {
                out[now[i].index] = then[i].index;
                n++;
            }
        return n;
    }
    /* Nearest first, all copies at once. */
    uint32_t nc = 0;
    for (uint32_t i = 0; i < na; i++)
        for (uint32_t j = 0; j < nb; j++) {
            double d = dist2(&now[i], &then[j]);
            if (isfinite(d) && d <= r2)
                t->c[nc++] = (candidate){ d, i != j, i, j };
        }
    qsort(t->c, nc, sizeof *t->c, by_distance);
    for (uint32_t i = 0; i < na; i++)
        t->a[i] = RL_DRAWPAIR_NONE;
    memset(t->taken, 0, nb);
    uint32_t near_n = 0;
    double near_total = 0;
    for (uint32_t k = 0; k < nc; k++) {
        const candidate *c = &t->c[k];
        if (t->a[c->i] != RL_DRAWPAIR_NONE || t->taken[c->j])
            continue;
        t->a[c->i] = c->j;
        t->taken[c->j] = 1;
        near_n++;
        near_total += sqrt(c->d);
    }
    if (order_ok && (order_n > near_n || (order_n == near_n && order_total <= near_total + 1e-6))) {
        for (uint32_t i = 0; i < na && i < nb; i++)
            out[now[i].index] = then[i].index;
        return order_n;
    }
    for (uint32_t i = 0; i < na; i++)
        if (t->a[i] != RL_DRAWPAIR_NONE)
            out[now[i].index] = then[t->a[i]].index;
    return near_n;
}

uint32_t rl_drawpair_pair(rl_drawpair *t, uint32_t *before)
{
    frame *fa = &t->f[t->cur], *fb = &t->f[t->cur ^ 1];
    for (uint32_t i = 0; i < fa->n; i++)
        before[i] = RL_DRAWPAIR_NONE;
    if (!fa->n || !fb->n)
        return 0;
    /* Sorted copies, so the frame's own order (entry i at index i) stays for rl_drawpair_add's next frame. */
    entry *a = malloc(sizeof *a * fa->n), *b = malloc(sizeof *b * fb->n);
    if (!a || !b) {
        free(a);
        free(b);
        return 0;
    }
    memcpy(a, fa->e, sizeof *a * fa->n);
    memcpy(b, fb->e, sizeof *b * fb->n);
    qsort(a, fa->n, sizeof *a, by_model);
    qsort(b, fb->n, sizeof *b, by_model);
    uint32_t paired = 0, i = 0, j = 0;
    while (i < fa->n && j < fb->n) {
        if (a[i].model != b[j].model) {
            if (a[i].model < b[j].model)
                i++;
            else
                j++;
            continue;
        }
        uint32_t ie = i, je = j;
        while (ie < fa->n && a[ie].model == a[i].model)
            ie++;
        while (je < fb->n && b[je].model == b[j].model)
            je++;
        paired += pair_model(t, a + i, ie - i, b + j, je - j, before);
        i = ie;
        j = je;
    }
    free(a);
    free(b);
    return paired;
}
