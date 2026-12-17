/**
 * @file tg64.c
 * @brief The 64-bit core of the GPU-API forwarding (tg64.h).
 */
#include "tg64.h"

#include <string.h>

#include <errno.h>

#include "hostlib.h"
#include <relift/finish.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static pthread_mutex_t tg64_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local tg64_call *tg64_cur;

void tg64_begin(tg64_call *k, rl_ctx *c, uint8_t *mem)
{
    k->host_errno = errno;
    errno = 0;
    k->prev = tg64_cur;
    tg64_cur = k;
    k->c = c;
    k->mem = mem;
    k->used = 0;
    k->nspill = 0;
    tg64_arch_args(c, mem, &k->a);
}

static void (*tg64_drain)(tg64_call *k);

void tg64_set_drain(void (*drain)(tg64_call *k)) { __atomic_store_n(&tg64_drain, drain, __ATOMIC_RELEASE); }

tg64_call *tg64_current(void) { return tg64_cur; }

/**
 * @brief Gives the guest the errno the host library stored during call k (on success or failure: the host errno was
 * cleared at entry, and no library function stores 0), through the guest C library's __errno_location; a call that
 * stored none leaves the guest's errno as it was, as natively.
 */
static void tg64_errno_out(tg64_call *k, int e)
{
    if (!e)
        return;
    uint64_t f = tg64_guest_symbol("libc.so.6", "__errno_location");
    if (!f)
        return;
    uint64_t at = tg64_guest_call(k, f, NULL, 0);
    if (at) {
        int32_t v = tg64_guest_errno(e);
        memcpy(k->mem + at, &v, 4);
    }
}

uint64_t tg64_end(tg64_call *k)
{
    int e = errno;
    void (*drain)(tg64_call *) = __atomic_load_n(&tg64_drain, __ATOMIC_ACQUIRE);
    if (drain)
        drain(k);
    tg64_errno_out(k, e);
    errno = k->host_errno;
    for (unsigned i = 0; i < k->nspill; i++)
        free(k->spill[i]);
    k->nspill = 0;
    tg64_cur = k->prev;
    return tg64_arch_return(k->c, k->mem);
}

void *tg64_alloc(tg64_call *k, size_t n)
{
    size_t r = (n + 15) & ~(size_t)15;
    if (r == 0)
        r = 16;
    if (k->used + r <= TG64_ARENA) {
        void *p = k->arena + k->used;
        k->used += r;
        memset(p, 0, n);
        return p;
    }
    if (k->nspill == sizeof k->spill / sizeof k->spill[0])
        tg64_fail("tg64_alloc", "too many large conversions in one call");
    void *p = calloc(1, r);
    if (!p)
        tg64_fail("tg64_alloc", "out of memory");
    k->spill[k->nspill++] = p;
    return p;
}

void tg64_fail(const char *fn, const char *what)
{
    fprintf(stderr, "relift: %s: %s\n", fn, what);
    rl_finish_exit(RL_EXIT_SOFTWARE);
}

/** @brief A guest copy of host data: the host address, the copy and its capacity. */
typedef struct tg64_copy {
    const void *h;
    uint64_t g;
    size_t cap;
} tg64_copy;

static tg64_copy *tg64_copies;
static size_t tg64_ncopy, tg64_capcopy;

uint64_t tg64_str_out(tg64_call *k, const char *h)
{
    if (!h)
        return 0;
    uintptr_t d = (uintptr_t)h - (uintptr_t)k->mem;
    if ((uintptr_t)h >= (uintptr_t)k->mem && d < ((uint64_t)1 << 47))
        return d;
    size_t n = strlen(h) + 1;
    pthread_mutex_lock(&tg64_lock);
    tg64_copy *c = NULL;
    for (size_t i = 0; i < tg64_ncopy; i++)
        if (tg64_copies[i].h == h)
            c = &tg64_copies[i];
    if (!c || c->cap < n) {
        uint64_t g = tg64_guest_alloc(n);
        if (!g) {
            pthread_mutex_unlock(&tg64_lock);
            tg64_fail("tg64_str_out", "out of guest memory");
        }
        if (!c) {
            if (tg64_ncopy == tg64_capcopy) {
                size_t cap = tg64_capcopy ? tg64_capcopy * 2 : 64;
                tg64_copy *v = realloc(tg64_copies, cap * sizeof *v);
                if (!v) {
                    pthread_mutex_unlock(&tg64_lock);
                    tg64_fail("tg64_str_out", "out of memory");
                }
                tg64_copies = v;
                tg64_capcopy = cap;
            }
            c = &tg64_copies[tg64_ncopy++];
        } else {
            tg64_guest_free(c->g, c->cap);
        }
        *c = (tg64_copy){h, g, n};
    }
    memcpy(k->mem + c->g, h, n);
    uint64_t g = c->g;
    pthread_mutex_unlock(&tg64_lock);
    return g;
}

void *tg64_dlsym(const char *soname, const char *name, const char *lookup)
{
    const char *const names[] = { soname, NULL };
    void *lib = rl_hostlib_open(names);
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
