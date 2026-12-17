/**
 * @file tg.c
 * @brief The support functions of the generated library thunks (tg.h).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tg.h"
#include <relift/finish.h>
#include "hostlib.h"

#include <dlfcn.h>
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/types.h>

static pthread_mutex_t tg_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local tg_call *tg_cur;
static uint64_t tg_epochs;

void tg_begin(tg_call *k, rl_ctx *c, uint8_t *mem)
{
    k->host_errno = errno;
    errno = 0;
    k->prev = tg_cur;
    tg_cur = k;
    k->epoch = __atomic_add_fetch(&tg_epochs, 1, __ATOMIC_RELAXED);
    k->c = c;
    k->mem = mem;
    k->esp = tg_i386_esp(c);
    k->used = 0;
    k->nspill = 0;
}

static void (*tg_syncs[16])(void);
static unsigned tg_nsync;

void tg_sync_register(void (*sync)(void))
{
    pthread_mutex_lock(&tg_lock);
    if (tg_nsync == sizeof tg_syncs / sizeof tg_syncs[0])
        tg_fail("tg_sync_register", "too many libraries with exported variables");
    tg_syncs[tg_nsync++] = sync;
    pthread_mutex_unlock(&tg_lock);
}

size_t tg_symbol_size(const void *p)
{
    Dl_info info;
    const ElfW(Sym) *sym = NULL;
    if (!dladdr1(p, &info, (void **)&sym, RTLD_DL_SYMENT) || !sym)
        return 0;
    return sym->st_size;
}

/**
 * @brief Gives the guest the errno the host library set during call k: a library function reports a failure in errno
 * (gzopen, SDL_RWFromFile through fopen), which the guest reads from its own C library's errno, not the host's. A
 * call that set none leaves the guest's errno as it was, as natively.
 */
static void tg_errno_out(tg_call *k, int e)
{
    if (!e)
        return;
    uint32_t f = tg_guest_symbol("libc.so.6", "__errno_location");
    if (!f)
        return;
    uint32_t at = tg_i386_call_guest(k->c, k->mem, f, NULL, 0, NULL);
    if (at) {
        int32_t v = tg_guest_errno(e);
        memcpy(k->mem + at, &v, 4);
    }
}

uint64_t tg_end(tg_call *k, uint32_t pop)
{
    tg_errno_out(k, errno);
    errno = k->host_errno;
    for (unsigned i = 0; i < tg_nsync; i++)
        tg_syncs[i]();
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

void *tg_cb_bind_host(uint32_t g, void *const *fns, const uint32_t *at, unsigned n)
{
    for (unsigned i = 0; g && i < n; i++)
        if (at[i] == g)
            return fns[i];
    return NULL;
}

uint32_t tg_cb_guest_host(const void *h, void **fns, uint32_t *at, const rl_fn *thunks, unsigned n, const char *sig)
{
    if (!h)
        return 0;
    pthread_mutex_lock(&tg_lock);
    unsigned free_slot = n;
    for (unsigned i = 0; i < n; i++) {
        if (fns[i] == h) {
            pthread_mutex_unlock(&tg_lock);
            return at[i];
        }
        if (!fns[i] && free_slot == n)
            free_slot = i;
    }
    if (free_slot == n)
        tg_fail(sig, "too many host functions of one signature held by the guest");
    if (!at[free_slot])
        at[free_slot] = tg_guest_slot(thunks[free_slot]);
    fns[free_slot] = (void *)h;
    uint32_t g = at[free_slot];
    pthread_mutex_unlock(&tg_lock);
    return g;
}

_Noreturn void tg_fail(const char *fn, const char *what)
{
    fprintf(stderr, "relift: thunk %s: %s\n", fn, what);
    rl_finish_exit(RL_EXIT_SOFTWARE);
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

static tg_table tg_handles;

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

/** @brief A guest copy of host data: the host address, the copy and its capacity. */
typedef struct tg_copy {
    const void *h;
    uint32_t g;
    size_t cap;
} tg_copy;

static tg_copy *tg_copies;
static size_t tg_ncopy, tg_capcopy;

uint32_t tg_wstr_out(tg_call *k, const void *h)
{
    if (!h)
        return 0;
    size_t n = 0;
    uint32_t ch;
    do {
        memcpy(&ch, (const uint8_t *)h + 4 * n, 4);
        n++;
    } while (ch);
    return tg_copy_out(k, h, 4 * n);
}

uint32_t tg_copy_out(tg_call *k, const void *h, size_t n)
{
    if (!h)
        return 0;
    uintptr_t d = (uintptr_t)h - (uintptr_t)k->mem;
    if ((uintptr_t)h >= (uintptr_t)k->mem && d <= UINT32_MAX)
        return (uint32_t)d;
    pthread_mutex_lock(&tg_lock);
    tg_copy *c = NULL;
    for (size_t i = 0; i < tg_ncopy; i++)
        if (tg_copies[i].h == h)
            c = &tg_copies[i];
    if (!c) {
        if (tg_ncopy == tg_capcopy) {
            size_t cap = tg_capcopy ? tg_capcopy * 2 : 64;
            tg_copy *v = realloc(tg_copies, cap * sizeof *v);
            if (!v)
                tg_fail("tg_copy_out", "out of memory");
            tg_copies = v;
            tg_capcopy = cap;
        }
        c = &tg_copies[tg_ncopy++];
        *c = (tg_copy){h, 0, 0};
    }
    if (n > c->cap) {
        size_t cap = n < 64 ? 64 : n;
        c->g = tg_guest_alloc(cap);
        if (!c->g)
            tg_fail("tg_copy_out", "out of guest memory");
        c->cap = cap;
    }
    memcpy(k->mem + c->g, h, n);
    uint32_t g = c->g;
    pthread_mutex_unlock(&tg_lock);
    return g;
}

/**
 * @brief Tokens are addresses inside guest memory reserved for them, so no
 * token is ever also a guest function or object address: TG_TOKENS_PER
 * tokens 16 bytes apart per block.
 */
#define TG_TOKENS_PER 4096u

static uint32_t *tg_token_blocks;
static size_t tg_ntoken_blocks;

/** @brief Token i; with tg_lock held. */
static uint32_t tg_token(size_t i)
{
    size_t b = i / TG_TOKENS_PER;
    if (b == tg_ntoken_blocks) {
        uint32_t *v = realloc(tg_token_blocks, (b + 1) * sizeof *v);
        uint32_t g = tg_guest_alloc(16u * TG_TOKENS_PER);
        if (!v || !g)
            tg_fail("tg_handle", "out of memory");
        v[b] = g;
        tg_token_blocks = v;
        tg_ntoken_blocks = b + 1;
    }
    return tg_token_blocks[b] + 16u * (uint32_t)(i % TG_TOKENS_PER);
}

/** @brief The index of token t, or SIZE_MAX when t is none; with tg_lock held. */
static size_t tg_token_index(uint32_t t)
{
    for (size_t b = 0; b < tg_ntoken_blocks; b++) {
        uint32_t d = t - tg_token_blocks[b];
        if (t >= tg_token_blocks[b] && d < 16u * TG_TOKENS_PER && d % 16 == 0) {
            size_t i = b * TG_TOKENS_PER + d / 16;
            return i < tg_handles.n ? i : SIZE_MAX;
        }
    }
    return SIZE_MAX;
}

uint32_t tg_handle(const void *h)
{
    if (!h)
        return 0;
    pthread_mutex_lock(&tg_lock);
    tg_pair *p = tg_find_h(&tg_handles, h);
    uint32_t g = p ? p->g : tg_token(tg_handles.n);
    if (!p)
        tg_add(&tg_handles, h, g);
    pthread_mutex_unlock(&tg_lock);
    return g;
}

int tg_is_handle(uint32_t t)
{
    pthread_mutex_lock(&tg_lock);
    int ok = tg_token_index(t) != SIZE_MAX;
    pthread_mutex_unlock(&tg_lock);
    return ok;
}

void *tg_unhandle(uint32_t t, const char *fn)
{
    if (!t)
        return NULL;
    pthread_mutex_lock(&tg_lock);
    size_t i = tg_token_index(t);
    void *h = i != SIZE_MAX ? (void *)tg_handles.v[i].h : NULL;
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
    /* through relift's one library loader (core/hostlib.c), as the release guard requires */
    void *lib = rl_hostlib_open((const char *const[]){ soname, NULL });
    if (!lib)
        return NULL;
    void *f = rl_hostlib_sym(lib, name);
    if (!f && lookup) {
        void *(*get)(const unsigned char *) = (void *(*)(const unsigned char *))rl_hostlib_sym(lib, lookup);
        if (get)
            f = get((const unsigned char *)name);
    }
    return f;
}

/** @brief One mirror: its key, the guest copy, its last image and the call that last wrote it. */
typedef struct tg_mirror_rec {
    uint32_t kind, g;
    const void *h;
    size_t gsize;
    uint8_t *last;
    uint64_t epoch;
} tg_mirror_rec;

static tg_mirror_rec *tg_mirrors;
static size_t tg_nmirror, tg_capmirror;

uint32_t tg_mirror(tg_call *k, uint32_t kind, const void *h, size_t gsize, uint8_t **last, int *convert)
{
    *convert = 0;
    if (!h)
        return 0;
    pthread_mutex_lock(&tg_lock);
    for (size_t i = 0; i < tg_nmirror; i++) {
        tg_mirror_rec *m = &tg_mirrors[i];
        if (m->kind == kind && m->h == h) {
            *last = m->last;
            *convert = m->epoch != k->epoch;
            m->epoch = k->epoch;
            uint32_t g = m->g;
            pthread_mutex_unlock(&tg_lock);
            return g;
        }
    }
    if (tg_nmirror == tg_capmirror) {
        size_t cap = tg_capmirror ? tg_capmirror * 2 : 16;
        tg_mirror_rec *v = realloc(tg_mirrors, cap * sizeof *v);
        if (!v)
            tg_fail("tg_mirror", "out of memory");
        tg_mirrors = v;
        tg_capmirror = cap;
    }
    uint32_t g = tg_guest_alloc(gsize);
    uint8_t *l = calloc(1, gsize ? gsize : 1);
    if (!g || !l)
        tg_fail("tg_mirror", "out of memory");
    tg_mirrors[tg_nmirror++] = (tg_mirror_rec){kind, g, h, gsize, l, k->epoch};
    pthread_mutex_unlock(&tg_lock);
    *last = l;
    *convert = 1;
    return g;
}

void *tg_mirror_host(uint32_t kind, uint32_t g, uint8_t **last, const char *fn)
{
    pthread_mutex_lock(&tg_lock);
    for (size_t i = 0; i < tg_nmirror; i++) {
        if (tg_mirrors[i].kind == kind && tg_mirrors[i].g == g) {
            void *h = (void *)tg_mirrors[i].h;
            *last = tg_mirrors[i].last;
            pthread_mutex_unlock(&tg_lock);
            return h;
        }
    }
    pthread_mutex_unlock(&tg_lock);
    tg_fail(fn, "a record the host library did not make");
}

void tg_mirror_drop(uint32_t kind, uint32_t g)
{
    pthread_mutex_lock(&tg_lock);
    for (size_t i = 0; i < tg_nmirror; i++) {
        if (tg_mirrors[i].kind == kind && tg_mirrors[i].g == g) {
            tg_guest_free(g, tg_mirrors[i].gsize);
            free(tg_mirrors[i].last);
            tg_mirrors[i] = tg_mirrors[--tg_nmirror];
            break;
        }
    }
    pthread_mutex_unlock(&tg_lock);
}

/** @brief Heap block header: the usable size, kept 16 bytes before the block. */
typedef struct tg_heap_hdr {
    size_t size;
    size_t pad;
} tg_heap_hdr;

/** @brief Free lists of the heap by size class (16 << i bytes). */
static uint32_t tg_heap_free_list[28];
static pthread_mutex_t tg_heap_lock = PTHREAD_MUTEX_INITIALIZER;

static unsigned tg_heap_class(size_t n)
{
    unsigned c = 0;
    while (((size_t)16 << c) < n)
        c++;
    return c;
}

void *tg_heap_malloc(size_t n)
{
    unsigned c = tg_heap_class(n ? n : 1);
    if (c >= sizeof tg_heap_free_list / sizeof tg_heap_free_list[0])
        return NULL;
    size_t size = (size_t)16 << c;
    uint8_t *base = tg_mem_base();
    pthread_mutex_lock(&tg_heap_lock);
    uint32_t g = tg_heap_free_list[c];
    if (g) {
        memcpy(&tg_heap_free_list[c], base + g, 4);
    } else {
        uint32_t blk = tg_guest_alloc(size + sizeof(tg_heap_hdr));
        g = blk ? blk + (uint32_t)sizeof(tg_heap_hdr) : 0;
    }
    pthread_mutex_unlock(&tg_heap_lock);
    if (!g)
        return NULL;
    tg_heap_hdr h = {size, c};
    memcpy(base + g - sizeof h, &h, sizeof h);
    return base + g;
}

void *tg_heap_calloc(size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size)
        return NULL;
    void *p = tg_heap_malloc(n * size);
    if (p)
        memset(p, 0, n * size);
    return p;
}

void tg_heap_free(void *p)
{
    if (!p)
        return;
    uint8_t *base = tg_mem_base();
    tg_heap_hdr h;
    memcpy(&h, (uint8_t *)p - sizeof h, sizeof h);
    uint32_t g = (uint32_t)((uint8_t *)p - base);
    pthread_mutex_lock(&tg_heap_lock);
    memcpy(p, &tg_heap_free_list[h.pad], 4);
    tg_heap_free_list[h.pad] = g;
    pthread_mutex_unlock(&tg_heap_lock);
}

void *tg_heap_realloc(void *p, size_t n)
{
    if (!p)
        return tg_heap_malloc(n);
    tg_heap_hdr h;
    memcpy(&h, (uint8_t *)p - sizeof h, sizeof h);
    if (n <= h.size)
        return p;
    void *q = tg_heap_malloc(n);
    if (q) {
        memcpy(q, p, h.size);
        tg_heap_free(p);
    }
    return q;
}

/** @brief A growing host string for tg_vformat. */
typedef struct tg_buf {
    char *p;
    size_t n, cap;
} tg_buf;

static void tg_buf_add(tg_buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        while (cap < b->n + n + 1)
            cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p)
            tg_fail("tg_vformat", "out of memory");
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

/** @brief Reads an i386 vararg of n bytes at *ap and moves past it (slots are 4-byte aligned). */
static uint64_t tg_va(tg_call *k, uint32_t *ap, unsigned n)
{
    uint64_t v = 0;
    memcpy(&v, k->mem + *ap, n > 8 ? 8 : n);
    *ap += (n + 3) & ~3u;
    return v;
}

char *tg_vformat(tg_call *k, const char *fmt, uint32_t ap, tg_fmt1 *one, size_t *len)
{
    tg_buf b = {0};
    tg_buf_add(&b, "", 0);
    char piece[512];
    const char *f = fmt;
    while (*f) {
        if (*f != '%') {
            const char *e = strchr(f, '%');
            size_t n = e ? (size_t)(e - f) : strlen(f);
            tg_buf_add(&b, f, n);
            f += n;
            continue;
        }
        const char *start = f++;
        char spec[64];
        size_t sn = 0;
        spec[sn++] = '%';
        while (*f && strchr("-+ #0'", *f) && sn < 40)
            spec[sn++] = *f++;
        if (*f == '*') {
            sn += (size_t)snprintf(spec + sn, sizeof spec - sn, "%d", (int)(int32_t)tg_va(k, &ap, 4));
            f++;
        } else {
            while (*f >= '0' && *f <= '9' && sn < 50)
                spec[sn++] = *f++;
        }
        if (*f == '.') {
            spec[sn++] = *f++;
            if (*f == '*') {
                sn += (size_t)snprintf(spec + sn, sizeof spec - sn, "%d", (int)(int32_t)tg_va(k, &ap, 4));
                f++;
            } else {
                while (*f >= '0' && *f <= '9' && sn < 58)
                    spec[sn++] = *f++;
            }
        }
        int lng = 0;
        if (*f == 'h') {
            lng = -1;
            f++;
            if (*f == 'h') {
                lng = -2;
                f++;
            }
        } else if (*f == 'l') {
            lng = 1;
            f++;
            if (*f == 'l') {
                lng = 2;
                f++;
            }
        } else if (*f == 'L' || *f == 'q' || *f == 'j') {
            lng = *f == 'L' ? 3 : 2;
            f++;
        } else if (*f == 'z' || *f == 't') {
            lng = 1;
            f++;
        }
        char conv = *f ? *f++ : 0;
        int n = 0;
        switch (conv) {
        case '%':
            tg_buf_add(&b, "%", 1);
            continue;
        case 'd':
        case 'i': {
            int64_t v = lng == 2 ? (int64_t)tg_va(k, &ap, 8) : (int64_t)(int32_t)tg_va(k, &ap, 4);
            if (lng == -1)
                v = (int16_t)v;
            if (lng == -2)
                v = (int8_t)v;
            spec[sn++] = 'l';
            spec[sn++] = 'l';
            spec[sn++] = conv;
            spec[sn] = 0;
            n = one(piece, sizeof piece, spec, (long long)v);
            break;
        }
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            uint64_t v = lng == 2 ? tg_va(k, &ap, 8) : (uint64_t)(uint32_t)tg_va(k, &ap, 4);
            if (lng == -1)
                v = (uint16_t)v;
            if (lng == -2)
                v = (uint8_t)v;
            spec[sn++] = 'l';
            spec[sn++] = 'l';
            spec[sn++] = conv;
            spec[sn] = 0;
            n = one(piece, sizeof piece, spec, (unsigned long long)v);
            break;
        }
        case 'c':
            spec[sn++] = 'c';
            spec[sn] = 0;
            n = one(piece, sizeof piece, spec, (int)(int32_t)tg_va(k, &ap, 4));
            break;
        case 'p':
            spec[sn++] = 'p';
            spec[sn] = 0;
            n = one(piece, sizeof piece, spec, (void *)(uintptr_t)(uint32_t)tg_va(k, &ap, 4));
            break;
        case 's': {
            if (lng >= 1)
                tg_fail("tg_vformat", "a wide string conversion");
            uint32_t g = (uint32_t)tg_va(k, &ap, 4);
            spec[sn++] = 's';
            spec[sn] = 0;
            const char *str = g ? (const char *)k->mem + g : NULL;
            int need = one(NULL, 0, spec, str);
            if (need < 0)
                tg_fail("tg_vformat", "the host formatter failed");
            char *big = malloc((size_t)need + 1);
            if (!big)
                tg_fail("tg_vformat", "out of memory");
            one(big, (size_t)need + 1, spec, str);
            tg_buf_add(&b, big, (size_t)need);
            free(big);
            continue;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G':
        case 'a':
        case 'A':
            if (lng == 3) {
                long double v = 0;
                memcpy(&v, k->mem + ap, 10);
                ap += 12;
                spec[sn++] = 'L';
                spec[sn++] = conv;
                spec[sn] = 0;
                n = one(piece, sizeof piece, spec, v);
            } else {
                uint64_t bits = tg_va(k, &ap, 8);
                double v;
                memcpy(&v, &bits, 8);
                spec[sn++] = conv;
                spec[sn] = 0;
                n = one(piece, sizeof piece, spec, v);
            }
            break;
        case 'n': {
            uint32_t g = (uint32_t)tg_va(k, &ap, 4);
            uint64_t v = b.n;
            tg_st(k->mem + g, lng == 2 ? 8 : lng == -1 ? 2 : lng == -2 ? 1 : 4, v);
            continue;
        }
        default:
            tg_buf_add(&b, start, (size_t)(f - start));
            continue;
        }
        if (n < 0)
            tg_fail("tg_vformat", "the host formatter failed");
        if ((size_t)n >= sizeof piece)
            tg_fail("tg_vformat", "a conversion wider than 511 characters");
        tg_buf_add(&b, piece, (size_t)n);
    }
    *len = b.n;
    return b.p;
}

uint32_t tg_va_to_guest(tg_call *k, const char *fmt, va_list *ap, unsigned *nslots)
{
    uint32_t slots[64];
    size_t n = 0, chars = 0;
    const char *strs[64];
    int str_at[64];
    size_t nstr = 0;
    for (const char *f = fmt; *f; f++) {
        if (*f != '%')
            continue;
        f++;
        if (*f == '%')
            continue;
        while (*f && strchr("-+ #0'", *f))
            f++;
        if (*f == '*') {
            slots[n++] = (uint32_t)va_arg(*ap, int);
            f++;
        } else {
            while (*f >= '0' && *f <= '9')
                f++;
        }
        if (*f == '.') {
            f++;
            if (*f == '*') {
                slots[n++] = (uint32_t)va_arg(*ap, int);
                f++;
            } else {
                while (*f >= '0' && *f <= '9')
                    f++;
            }
        }
        int lng = 0;
        while (*f && strchr("hlLqjzt", *f)) {
            lng += *f == 'l' ? 1 : (*f == 'L' || *f == 'q' || *f == 'j') ? 2 : *f == 'z' || *f == 't' ? 3 : 0;
            f++;
        }
        if (n + 3 >= sizeof slots / sizeof slots[0])
            tg_fail("tg_va_to_guest", "too many arguments");
        switch (*f) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'c':
            if (lng >= 2 && lng != 3) {
                uint64_t v = va_arg(*ap, unsigned long long);
                slots[n++] = (uint32_t)v;
                slots[n++] = (uint32_t)(v >> 32);
            } else if (lng == 1 || lng == 3) {
                slots[n++] = (uint32_t)va_arg(*ap, unsigned long);
            } else {
                slots[n++] = (uint32_t)va_arg(*ap, unsigned);
            }
            break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
            if (lng == 2) {
                long double v = va_arg(*ap, long double);
                uint8_t b[12] = {0};
                memcpy(b, &v, 10);
                memcpy(&slots[n], b, 12);
                n += 3;
            } else {
                double v = va_arg(*ap, double);
                memcpy(&slots[n], &v, 8);
                n += 2;
            }
            break;
        case 's': {
            const char *s = va_arg(*ap, const char *);
            if (s && nstr < 64) {
                strs[nstr] = s;
                str_at[nstr++] = (int)n;
                chars += strlen(s) + 1;
            }
            slots[n++] = 0;
            break;
        }
        case 'p': {
            const void *p = va_arg(*ap, const void *);
            uintptr_t d = (uintptr_t)p - (uintptr_t)k->mem;
            slots[n++] = (uintptr_t)p >= (uintptr_t)k->mem && d <= UINT32_MAX ? (uint32_t)d : tg_handle(p);
            break;
        }
        case 'n':
            tg_fail("tg_va_to_guest", "%n in a format the host passes to the guest");
        default:
            break;
        }
        if (!*f)
            break;
    }
    uint8_t *blk = tg_heap_malloc(4 * n + chars + 4);
    if (!blk)
        tg_fail("tg_va_to_guest", "out of guest memory");
    uint32_t g = (uint32_t)(blk - k->mem), at = g + 4 * (uint32_t)n;
    for (size_t i = 0; i < nstr; i++) {
        size_t len = strlen(strs[i]) + 1;
        memcpy(k->mem + at, strs[i], len);
        slots[str_at[i]] = at;
        at += (uint32_t)len;
    }
    memcpy(blk, slots, 4 * n);
    *nslots = (unsigned)n;
    return g;
}

/** @brief A host FILE over a guest stdio stream: the guest stream and whether closing the host one closes it. */
typedef struct tg_cookie {
    uint32_t fp;
    int close;
} tg_cookie;

uint64_t tg_guest_libc(const char *name, const uint32_t *slots, unsigned n)
{
    tg_call *k = tg_current(name);
    uint32_t f = tg_guest_symbol("libc.so.6", name);
    if (!f)
        tg_fail(name, "missing in the guest's C library");
    uint32_t hi = 0;
    uint32_t lo = tg_i386_call_guest(k->c, k->mem, f, slots, n, &hi);
    return (uint64_t)hi << 32 | lo;
}

static ssize_t tg_cookie_io(tg_cookie *c, const char *fn, const char *buf, size_t n)
{
    tg_call *k = tg_current(fn);
    uint8_t *t = tg_heap_malloc(n ? n : 1);
    if (!t)
        return -1;
    uint32_t g = (uint32_t)(t - k->mem);
    if (fn[1] == 'w')
        memcpy(t, buf, n);
    uint32_t a[4] = {g, 1, (uint32_t)n, c->fp};
    size_t done = (uint32_t)tg_guest_libc(fn, a, 4);
    if (fn[1] == 'r')
        memcpy((char *)buf, t, done);
    tg_heap_free(t);
    return (ssize_t)done;
}

static ssize_t tg_cookie_read(void *c, char *buf, size_t n)
{
    return tg_cookie_io(c, "fread", buf, n);
}

static ssize_t tg_cookie_write(void *c, const char *buf, size_t n)
{
    ssize_t r = tg_cookie_io(c, "fwrite", buf, n);
    uint32_t a[1] = {((tg_cookie *)c)->fp};
    tg_guest_libc("fflush", a, 1);
    return r;
}

static int tg_cookie_seek(void *c, off64_t *off, int whence)
{
    uint32_t a[3] = {((tg_cookie *)c)->fp, (uint32_t)(int32_t)*off, (uint32_t)whence};
    if ((int32_t)tg_guest_libc("fseek", a, 3) != 0)
        return -1;
    *off = (int32_t)tg_guest_libc("ftell", a, 1);
    return 0;
}

static int tg_cookie_close(void *c)
{
    tg_cookie *ck = c;
    int r = 0;
    if (ck->close) {
        uint32_t a[1] = {ck->fp};
        r = (int32_t)tg_guest_libc("fclose", a, 1);
    }
    free(ck);
    return r;
}

FILE *tg_host_file(uint32_t fp, const char *mode, int close)
{
    tg_cookie *c = malloc(sizeof *c);
    if (!c)
        return NULL;
    *c = (tg_cookie){fp, close};
    cookie_io_functions_t io = {tg_cookie_read, tg_cookie_write, tg_cookie_seek, tg_cookie_close};
    FILE *f = fopencookie(c, mode, io);
    if (!f) {
        free(c);
        return NULL;
    }
    setvbuf(f, NULL, _IONBF, 0);
    return f;
}
