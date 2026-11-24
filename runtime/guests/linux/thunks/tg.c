/**
 * @file tg.c
 * @brief The support functions of the generated library thunks (tg.h).
 */
#include "tg.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static pthread_mutex_t tg_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local tg_call *tg_cur;

void tg_begin(tg_call *k, rl_ctx *c, uint8_t *mem)
{
    k->prev = tg_cur;
    tg_cur = k;
    k->c = c;
    k->mem = mem;
    k->esp = tg_i386_esp(c);
    k->used = 0;
    k->nspill = 0;
}

uint64_t tg_end(tg_call *k, uint32_t pop)
{
    for (unsigned i = 0; i < k->nspill; i++)
        free(k->spill[i]);
    k->nspill = 0;
    tg_cur = k->prev;
    return tg_i386_return(k->c, k->mem, pop);
}

void *tg_alloc(tg_call *k, size_t n)
{
    size_t r = (n + 15) & ~(size_t)15;
    if (r == 0)
        r = 16;
    if (k->used + r <= TG_ARENA) {
        void *p = k->arena + k->used;
        k->used += r;
        memset(p, 0, n);
        return p;
    }
    if (k->nspill == sizeof k->spill / sizeof k->spill[0])
        tg_fail("tg_alloc", "too many large conversions in one call");
    void *p = calloc(1, r);
    if (!p)
        tg_fail("tg_alloc", "out of memory");
    k->spill[k->nspill++] = p;
    return p;
}

tg_call *tg_current(const char *fn)
{
    if (!tg_cur)
        tg_fail(fn, "a callback on a thread that is not in a guest call");
    return tg_cur;
}

void *tg_cb_bind(uint32_t *fns, void *const *tramps, unsigned n, uint32_t g, const char *sig)
{
    if (!g)
        return NULL;
    if (tg_is_handle(g))
        return tg_unhandle(g, sig);
    pthread_mutex_lock(&tg_lock);
    unsigned free_slot = n;
    for (unsigned i = 0; i < n; i++) {
        if (fns[i] == g) {
            pthread_mutex_unlock(&tg_lock);
            return tramps[i];
        }
        if (!fns[i] && free_slot == n)
            free_slot = i;
    }
    if (free_slot == n)
        tg_fail(sig, "too many guest callbacks of one signature");
    fns[free_slot] = g;
    pthread_mutex_unlock(&tg_lock);
    return tramps[free_slot];
}

uint32_t tg_cb_guest(const uint32_t *fns, void *const *tramps, unsigned n, const void *h)
{
    for (unsigned i = 0; i < n; i++)
        if (tramps[i] == h)
            return fns[i];
    return 0;
}

_Noreturn void tg_fail(const char *fn, const char *what)
{
    fprintf(stderr, "relift: thunk %s: %s\n", fn, what);
    abort();
}

uint64_t tg_bits_get(const uint8_t *p, uint64_t b, unsigned w)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < w; i++) {
        uint64_t at = b + i;
        v |= (uint64_t)((p[at / 8] >> (at % 8)) & 1) << i;
    }
    return v;
}

void tg_bits_put(uint8_t *p, uint64_t b, unsigned w, uint64_t v)
{
    for (unsigned i = 0; i < w; i++) {
        uint64_t at = b + i;
        uint8_t m = (uint8_t)(1u << (at % 8));
        if ((v >> i) & 1)
            p[at / 8] |= m;
        else
            p[at / 8] &= (uint8_t)~m;
    }
}

uint32_t tg_unptr(tg_call *k, const void *h, const char *fn)
{
    if (!h)
        return 0;
    uintptr_t d = (uintptr_t)h - (uintptr_t)k->mem;
    if ((uintptr_t)h < (uintptr_t)k->mem || d > UINT32_MAX)
        tg_fail(fn, "the host returned a pointer outside guest memory");
    return (uint32_t)d;
}

/** @brief One entry of a pointer-keyed table: a host pointer and its guest value. */
typedef struct tg_pair {
    const void *h;
    uint32_t g;
} tg_pair;

/** @brief A growable table of tg_pair, searched linearly (tables stay small). */
typedef struct tg_table {
    tg_pair *v;
    size_t n, cap;
} tg_table;

static tg_table tg_strings, tg_handles;

static tg_pair *tg_find_h(tg_table *t, const void *h)
{
    for (size_t i = 0; i < t->n; i++)
        if (t->v[i].h == h)
            return &t->v[i];
    return NULL;
}

static void tg_add(tg_table *t, const void *h, uint32_t g)
{
    if (t->n == t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 64;
        tg_pair *v = realloc(t->v, cap * sizeof *v);
        if (!v)
            tg_fail("tg_add", "out of memory");
        t->v = v;
        t->cap = cap;
    }
    t->v[t->n++] = (tg_pair){h, g};
}

uint32_t tg_str_out(tg_call *k, const char *h)
{
    return h ? tg_copy_out(k, h, strlen(h) + 1) : 0;
}

uint32_t tg_copy_out(tg_call *k, const void *h, size_t n)
{
    if (!h)
        return 0;
    uintptr_t d = (uintptr_t)h - (uintptr_t)k->mem;
    if ((uintptr_t)h >= (uintptr_t)k->mem && d <= UINT32_MAX)
        return (uint32_t)d;
    pthread_mutex_lock(&tg_lock);
    tg_pair *p = tg_find_h(&tg_strings, h);
    uint32_t g = p ? p->g : 0;
    if (!p) {
        g = tg_guest_alloc(n);
        if (!g)
            tg_fail("tg_copy_out", "out of guest memory");
        memcpy(k->mem + g, h, n);
        tg_add(&tg_strings, h, g);
    }
    pthread_mutex_unlock(&tg_lock);
    return g;
}

/** @brief The first token; tokens step by 16 so they look like aligned addresses. */
#define TG_TOKEN0 0x10u

uint32_t tg_handle(const void *h)
{
    if (!h)
        return 0;
    pthread_mutex_lock(&tg_lock);
    tg_pair *p = tg_find_h(&tg_handles, h);
    uint32_t g = p ? p->g : TG_TOKEN0 + 16u * (uint32_t)tg_handles.n;
    if (!p)
        tg_add(&tg_handles, h, g);
    pthread_mutex_unlock(&tg_lock);
    return g;
}

int tg_is_handle(uint32_t t)
{
    pthread_mutex_lock(&tg_lock);
    int ok = t >= TG_TOKEN0 && (t - TG_TOKEN0) % 16 == 0 && (t - TG_TOKEN0) / 16 < tg_handles.n;
    pthread_mutex_unlock(&tg_lock);
    return ok;
}

void *tg_unhandle(uint32_t t, const char *fn)
{
    if (!t)
        return NULL;
    pthread_mutex_lock(&tg_lock);
    size_t i = (t - TG_TOKEN0) / 16;
    void *h = (t >= TG_TOKEN0 && (t - TG_TOKEN0) % 16 == 0 && i < tg_handles.n) ? (void *)tg_handles.v[i].h : NULL;
    pthread_mutex_unlock(&tg_lock);
    if (!h)
        tg_fail(fn, "an unknown handle");
    return h;
}

void tg_f64_to_x87(double d, uint8_t out[10])
{
    uint64_t b;
    memcpy(&b, &d, 8);
    uint16_t sign = (uint16_t)((b >> 63) << 15);
    int exp = (int)((b >> 52) & 0x7ff);
    uint64_t frac = b & 0xfffffffffffffull;
    uint64_t mant;
    uint16_t e;
    if (exp == 0x7ff) {
        e = 0x7fff;
        mant = (1ull << 63) | (frac << 11);
    } else if (exp == 0) {
        if (frac == 0) {
            e = 0;
            mant = 0;
        } else {
            int shift = 0;
            while (!(frac & (1ull << 52))) {
                frac <<= 1;
                shift++;
            }
            e = (uint16_t)(1 - 1023 + 16383 - shift);
            mant = frac << 11;
        }
    } else {
        e = (uint16_t)(exp - 1023 + 16383);
        mant = (1ull << 63) | (frac << 11);
    }
    memcpy(out, &mant, 8);
    uint16_t se = (uint16_t)(sign | e);
    memcpy(out + 8, &se, 2);
}

/** @brief One shadow: its key, the host copy and the last guest image. */
typedef struct tg_shadow_rec {
    uint32_t kind, g;
    uint8_t *host, *last;
} tg_shadow_rec;

static tg_shadow_rec *tg_shadows;
static size_t tg_nshadow, tg_capshadow;

uint8_t *tg_shadow(uint32_t kind, uint32_t g, size_t hsize, size_t gsize, uint8_t **last, int *fresh)
{
    pthread_mutex_lock(&tg_lock);
    for (size_t i = 0; i < tg_nshadow; i++) {
        if (tg_shadows[i].kind == kind && tg_shadows[i].g == g) {
            *last = tg_shadows[i].last;
            *fresh = 0;
            uint8_t *h = tg_shadows[i].host;
            pthread_mutex_unlock(&tg_lock);
            return h;
        }
    }
    if (tg_nshadow == tg_capshadow) {
        size_t cap = tg_capshadow ? tg_capshadow * 2 : 16;
        tg_shadow_rec *v = realloc(tg_shadows, cap * sizeof *v);
        if (!v)
            tg_fail("tg_shadow", "out of memory");
        tg_shadows = v;
        tg_capshadow = cap;
    }
    uint8_t *h = aligned_alloc(16, (hsize + 15) & ~(size_t)15);
    uint8_t *l = calloc(1, gsize ? gsize : 1);
    if (!h || !l)
        tg_fail("tg_shadow", "out of memory");
    memset(h, 0, hsize);
    tg_shadows[tg_nshadow++] = (tg_shadow_rec){kind, g, h, l};
    pthread_mutex_unlock(&tg_lock);
    *last = l;
    *fresh = 1;
    return h;
}

void tg_shadow_drop(uint32_t kind, uint32_t g)
{
    pthread_mutex_lock(&tg_lock);
    for (size_t i = 0; i < tg_nshadow; i++) {
        if (tg_shadows[i].kind == kind && tg_shadows[i].g == g) {
            free(tg_shadows[i].host);
            free(tg_shadows[i].last);
            tg_shadows[i] = tg_shadows[--tg_nshadow];
            break;
        }
    }
    pthread_mutex_unlock(&tg_lock);
}

void *tg_dlsym(const char *soname, const char *name, const char *lookup)
{
    void *lib = dlopen(soname, RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        return NULL;
    void *f = dlsym(lib, name);
    if (!f && lookup) {
        void *(*get)(const unsigned char *) = (void *(*)(const unsigned char *))dlsym(lib, lookup);
        if (get)
            f = get((const unsigned char *)name);
    }
    return f;
}
