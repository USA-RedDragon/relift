/**
 * @file wasm.c
 * @brief The WebAssembly CPU layer: linear memory reserved once at its
 * largest size so its base never moves, growth by page protection, the value
 * stack, tables, traps, instantiation and calls into lifted functions.
 */
#include "wasm.h"
#include <relift/finish.h>

#include <string.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#if defined(__wasi__)
/** WASI has no virtual reservation. Keep a stable base and zero pages on growth. */
static void *reserve(uint64_t n) { return n <= SIZE_MAX ? malloc((size_t)n) : NULL; }
static int commit(uint8_t *p, uint64_t n)
{
    memset(p, 0, (size_t)n);
    return 0;
}
#elif defined(_WIN32)
#include <windows.h>
static void *reserve(uint64_t n) { return VirtualAlloc(NULL, (SIZE_T)n, MEM_RESERVE, PAGE_NOACCESS); }
static int commit(uint8_t *p, uint64_t n) { return VirtualAlloc(p, (SIZE_T)n, MEM_COMMIT, PAGE_READWRITE) ? 0 : -1; }
#else
#include <sys/mman.h>
static void *reserve(uint64_t n)
{
    void *p = mmap(NULL, (size_t)n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
static int commit(uint8_t *p, uint64_t n) { return mprotect(p, (size_t)n, PROT_READ | PROT_WRITE); }
#endif

#define PAGE (UINT64_C(65536))

RL_TEXT_BOUNDS_DEFINE()

int rl_wasm_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    (void)mem;
    if (!c->trap) {
        c->trap = code;
        c->trap_pc = pc;
    }
    return RL_PENDING;
}

typedef struct shared_memory {
    struct rl_wasm_shared state;
    pthread_mutex_t mutex;
    uint32_t refs;
    uint8_t *base;
    uint64_t max;
    rl_wasm_memory_ops ops;
} shared_memory;

struct rl_wasm_shared *rl_wasm_external_memory(uint8_t *base, uint64_t size, uint64_t max,
                                                const rl_wasm_memory_ops *ops)
{
    if (!base || size % PAGE || max % PAGE || size > max || !ops || !ops->grow || !ops->wait || !ops->notify)
        return NULL;
    shared_memory *m = calloc(1, sizeof *m);
    if (!m || pthread_mutex_init(&m->mutex, NULL)) {
        free(m);
        return NULL;
    }
    m->refs = 1;
    m->base = base;
    m->max = max;
    m->ops = *ops;
    m->state.size = size;
    m->state.lock = &m->mutex;
    return &m->state;
}

void rl_wasm_publish_size(rl_ctx *c, uint64_t size)
{
    if (!c->shared || size > c->mem_max || size % PAGE)
        return;
    uint64_t old = rl_wasm_size(c);
    while (old < size && !__atomic_compare_exchange_n(&c->shared->size, &old, size, 0,
                                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
    c->mem_size = rl_wasm_size(c);
}

static void unreserve(uint8_t *mem, uint64_t max)
{
#if defined(__wasi__)
    (void)max;
    free(mem);
#elif defined(_WIN32)
    (void)max;
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    munmap(mem, (size_t)(max + PAGE));
#endif
}

void rl_wasm_shared_retain(struct rl_wasm_shared *shared)
{
    shared_memory *m = (shared_memory *)shared;
    __atomic_add_fetch(&m->refs, 1, __ATOMIC_RELAXED);
}

void rl_wasm_shared_release(struct rl_wasm_shared *shared)
{
    shared_memory *m = (shared_memory *)shared;
    if (!__atomic_sub_fetch(&m->refs, 1, __ATOMIC_ACQ_REL)) {
        pthread_mutex_destroy(&m->mutex);
        if (!m->ops.grow)
            unreserve(m->base, m->max);
        free(m);
    }
}

void rl_wasm_free(rl_ctx *c, uint8_t *mem)
{
    if (!c)
        return;
    if (c->shared)
        rl_wasm_shared_release(c->shared);
    else if (mem)
        unreserve(mem, c->mem_max);
    if (c->tables)
        for (uint32_t i = 0; i < c->mod->ntables; i++)
            free(c->tables[i].e);
    free(c->tables);
    free(c->g);
    if (c->fp_hi)
        free(c->fp_hi - RL_WASM_STACK_SLOTS);
    free(c->dropped);
    free(c->elem_dropped);
    free(c);
}

static uint32_t grow_shared(rl_ctx *c, uint8_t *mem, uint32_t delta)
{
    struct rl_wasm_shared *s = c->shared;
    const rl_wasm_memory_ops *ops = &((shared_memory *)s)->ops;
    if (ops->grow)
        return ops->grow(c, delta);
    pthread_mutex_lock(s->lock);
    uint64_t size = s->size;
    uint64_t old = size / PAGE, want = old + delta;
    uint32_t r = (uint32_t)old;
    if (want * PAGE > c->mem_max || (delta && commit(mem + size, (uint64_t)delta * PAGE) != 0))
        r = UINT32_MAX;
    else
        __atomic_store_n(&s->size, want * PAGE, __ATOMIC_RELEASE);
    pthread_mutex_unlock(s->lock);
    return r;
}

uint32_t rl_wasm_grow(rl_ctx *c, uint8_t *mem, uint64_t size, uint32_t delta)
{
    if (c->shared)
        return grow_shared(c, mem, delta);
    uint64_t old = size / PAGE;
    uint64_t want = old + delta;
    if (want * PAGE > c->mem_max)
        return UINT32_MAX;
    if (delta && commit(mem + size, (uint64_t)delta * PAGE) != 0)
        return UINT32_MAX;
    c->mem_size = want * PAGE;
    return (uint32_t)old;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { return (uint64_t)rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, c->pc); }

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)insn;
    return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, pc);
}

const char *rl_wasm_trap_message(uint32_t code)
{
    switch (code) {
    case RL_WASM_TRAP_UNREACHABLE: return "unreachable";
    case RL_WASM_TRAP_MEMORY: return "out of bounds memory access";
    case RL_WASM_TRAP_DIV_ZERO: return "integer divide by zero";
    case RL_WASM_TRAP_INT_OVERFLOW: return "integer overflow";
    case RL_WASM_TRAP_INVALID_CONV: return "invalid conversion to integer";
    case RL_WASM_TRAP_UNDEFINED_ELEMENT: return "undefined element";
    case RL_WASM_TRAP_UNINITIALIZED_ELEMENT: return "uninitialized element";
    case RL_WASM_TRAP_SIGNATURE: return "indirect call type mismatch";
    case RL_WASM_TRAP_STACK: return "call stack exhausted";
    case RL_WASM_TRAP_TABLE: return "out of bounds table access";
    case RL_WASM_TRAP_UNSUPPORTED: return "unsupported instruction";
    case RL_WASM_TRAP_UNALIGNED: return "unaligned atomic";
    case RL_WASM_TRAP_UNSHARED: return "expected shared memory";
    case RL_WASM_TRAP_EXCEPTION: return "uncaught host exception";
    case RL_WASM_TRAP_EXIT: return "exit";
    default: return "trap";
    }
}

static rl_ctx *ctx_rest(rl_ctx *c, const rl_wasm_module *m);
static rl_ctx *create(const rl_wasm_module *m, uint64_t min_pages, uint64_t max_pages, uint8_t **mem);

uint64_t rl_wasm_seg_len(const rl_ctx *c, uint64_t k) { return c->dropped[k] ? 0 : c->mod->data_len[k]; }

void rl_wasm_init_seg(rl_ctx *c, uint8_t *mem, uint64_t k, uint64_t d, uint64_t s, uint64_t n)
{
    memcpy(mem + d, c->mod->data[k] + s, (size_t)n);
}

uint64_t rl_wasm_elem_len(const rl_ctx *c, uint64_t k) { return c->elem_dropped[k] ? 0 : c->mod->elem_len[k]; }

void rl_wasm_table_set(rl_ctx *c, uint64_t t, uint64_t i, uint64_t v, uint64_t external)
{
    if (external)
        c->tables[t].e[i].value = v;
    else
        rl_wasm_set_elem(c, &c->tables[t], i, v);
}

uint32_t rl_wasm_table_grow(rl_ctx *c, uint64_t t, uint64_t v, uint32_t n, uint64_t external)
{
    rl_wasm_table *tb = &c->tables[t];
    uint32_t old = tb->size;
    if (!n)
        return old;
    if (n > tb->max - old || (uint64_t)old + n > SIZE_MAX / sizeof(*tb->e))
        return UINT32_MAX;
    rl_wasm_elem *e = realloc(tb->e, (size_t)(old + n) * sizeof(*e));
    if (!e)
        return UINT32_MAX;
    tb->e = e;
    tb->size += n;
    memset(e + old, 0, (size_t)n * sizeof(*e));
    if (v)
        for (uint32_t i = old; i < tb->size; i++)
            rl_wasm_table_set(c, t, i, v, external);
    return old;
}

void rl_wasm_table_init(rl_ctx *c, uint64_t t, uint64_t k, uint64_t d, uint64_t s, uint64_t n)
{
    rl_wasm_table *tb = &c->tables[t];
    for (uint64_t i = 0; i < n; i++)
        rl_wasm_set_elem(c, tb, d + i, c->mod->elem[k][s + i]);
}

void rl_wasm_table_copy(rl_ctx *c, uint64_t dt, uint64_t st, uint64_t d, uint64_t s, uint64_t n)
{
    memmove(&c->tables[dt].e[d], &c->tables[st].e[s], (size_t)n * sizeof(rl_wasm_elem));
}

void rl_wasm_table_fill(rl_ctx *c, uint64_t t, uint64_t d, uint64_t v, uint64_t n, uint64_t external)
{
    for (uint64_t i = 0; i < n; i++)
        rl_wasm_table_set(c, t, d + i, v, external);
}

rl_ctx *rl_wasm_new(const rl_wasm_module *m, uint8_t **mem) { return create(m, m->mem_min, m->mem_max, mem); }

rl_ctx *rl_wasm_new_import(const rl_wasm_module *m, uint64_t pages, uint64_t max_pages, uint8_t **mem)
{
    if (!m->has_memory || pages < m->mem_min || max_pages > m->mem_max || pages > max_pages)
        return NULL;
    return create(m, pages, max_pages, mem);
}

static rl_ctx *create(const rl_wasm_module *m, uint64_t min_pages, uint64_t max_pages, uint8_t **mem)
{
    rl_ctx *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->mod = m;
    uint64_t max = m->has_memory ? max_pages * PAGE : 0;
    uint64_t size = max + PAGE;
    uint8_t *base = reserve(size);
    if (!base)
        return NULL;
    c->mem_max = max;
    c->mem_size = 0;
    if (m->has_memory && min_pages && rl_wasm_grow(c, base, 0, (uint32_t)min_pages) == UINT32_MAX)
        return NULL;
    *mem = base;
    if (m->mem_shared) {
        shared_memory *storage = calloc(1, sizeof *storage);
        if (!storage || pthread_mutex_init(&storage->mutex, NULL)) {
            free(storage);
            rl_wasm_free(c, base);
            return NULL;
        }
        storage->base = base;
        storage->max = max;
        storage->refs = 1;
        c->shared = &storage->state;
        c->shared->lock = &storage->mutex;
        c->shared->size = c->mem_size;
    }
    return ctx_rest(c, m);
}

static rl_ctx *ctx_rest(rl_ctx *c, const rl_wasm_module *m)
{
    c->g = calloc(m->nglobals ? m->nglobals : 1, sizeof(uint64_t) * (m->func_wide ? 2 : 1));
    c->tables = calloc(m->ntables ? m->ntables : 1, sizeof(rl_wasm_table));
    for (uint32_t i = 0; i < m->ntables; i++) {
        c->tables[i].size = m->table_lim[i][0];
        c->tables[i].max = m->table_lim[i][1];
        c->tables[i].e = calloc(c->tables[i].size ? c->tables[i].size : 1, sizeof(rl_wasm_elem));
    }
    uint64_t *stack = calloc((size_t)RL_WASM_STACK_SLOTS, sizeof(uint64_t));
    if (!c->g || !c->tables || !stack)
        return NULL;
    c->fp = stack;
    c->fp_hi = stack + RL_WASM_STACK_SLOTS;
    c->depth_max = RL_WASM_DEPTH_MAX;
    c->dropped = calloc(m->ndata ? m->ndata : 1, 1);
    c->elem_dropped = calloc(m->nelems ? m->nelems : 1, 1);
    if (!c->dropped || !c->elem_dropped)
        return NULL;
    return c;
}

rl_ctx *rl_wasm_new_sharing(const rl_wasm_module *m, const rl_ctx *with)
{
    uint8_t *mem;
    return rl_wasm_new_on_memory(m, with->shared, &mem);
}

rl_ctx *rl_wasm_new_on_memory(const rl_wasm_module *m, struct rl_wasm_shared *shared, uint8_t **mem)
{
    shared_memory *storage = (shared_memory *)shared;
    if (!shared || !m->mem_shared || storage->max > m->mem_max * PAGE ||
        __atomic_load_n(&shared->size, __ATOMIC_ACQUIRE) < m->mem_min * PAGE)
        return NULL;
    rl_ctx *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->mod = m;
    rl_wasm_shared_retain(shared);
    c->shared = shared;
    c->mem_max = storage->max;
    c->mem_size = rl_wasm_size(c);
    *mem = storage->base;
    if (!ctx_rest(c, m)) {
        rl_wasm_free(c, *mem);
        return NULL;
    }
    return c;
}

enum { BUCKETS = 64 };

typedef struct waiter {
    struct waiter *next;
    uint64_t addr;
    pthread_cond_t cond;
    int woken;
    void (*wake)(void *);
    void *user;
    unsigned bucket;
} waiter;

static struct {
    pthread_mutex_t lock;
    waiter *head;
} g_wait[BUCKETS];
static pthread_once_t g_wait_once = PTHREAD_ONCE_INIT;

static void wait_init(void)
{
    for (int i = 0; i < BUCKETS; i++)
        pthread_mutex_init(&g_wait[i].lock, NULL);
}

static unsigned bucket(const uint8_t *mem, uint64_t a) { return (unsigned)(((uintptr_t)(mem + a) >> 2) % BUCKETS); }

uint32_t rl_wasm_wait(rl_ctx *c, uint8_t *mem, uint64_t a, uint64_t expected, uint64_t timeout, uint64_t size)
{
    if (c->shared && ((shared_memory *)c->shared)->ops.wait)
        return ((shared_memory *)c->shared)->ops.wait(a, expected, timeout, size);
    pthread_once(&g_wait_once, wait_init);
    unsigned b = bucket(mem, a);
    pthread_mutex_lock(&g_wait[b].lock);
    uint64_t now = rl_ldar(mem, a, (unsigned)size);
    if (now != expected) {
        pthread_mutex_unlock(&g_wait[b].lock);
        return 1;
    }
    waiter w = {.next = g_wait[b].head, .addr = (uint64_t)(uintptr_t)(mem + a)};
    pthread_cond_init(&w.cond, NULL);
    g_wait[b].head = &w;
    struct timespec until;
    int forever = (int64_t)timeout < 0;
    if (!forever) {
        clock_gettime(CLOCK_REALTIME, &until);
        uint64_t ns = (uint64_t)until.tv_nsec + timeout % 1000000000u;
        until.tv_sec += (time_t)(timeout / 1000000000u + ns / 1000000000u);
        until.tv_nsec = (long)(ns % 1000000000u);
    }
    int timed_out = 0;
    while (!w.woken && !timed_out) {
        if (forever)
            pthread_cond_wait(&w.cond, &g_wait[b].lock);
        else if (pthread_cond_timedwait(&w.cond, &g_wait[b].lock, &until) != 0)
            timed_out = !w.woken;
    }
    if (!w.woken) {
        for (waiter **p = &g_wait[b].head; *p; p = &(*p)->next)
            if (*p == &w) {
                *p = w.next;
                break;
            }
    }
    pthread_mutex_unlock(&g_wait[b].lock);
    pthread_cond_destroy(&w.cond);
    return w.woken ? 0 : 2;
}

rl_wasm_waiter *rl_wasm_wait_async(uint8_t *mem, uint64_t a, uint32_t expected, void (*wake)(void *), void *user)
{
    pthread_once(&g_wait_once, wait_init);
    unsigned b = bucket(mem, a);
    waiter *w = calloc(1,sizeof *w);
    if (!w)
        rl_stop("wasm", "could not allocate a memory waiter at offset %llu", (unsigned long long)a);
    w->addr = (uint64_t)(uintptr_t)(mem+a);
    w->bucket = b;
    w->wake = wake;
    w->user = user;
    pthread_mutex_lock(&g_wait[b].lock);
    if (rl_ldar(mem,a,4) != expected) {
        pthread_mutex_unlock(&g_wait[b].lock);
        free(w);
        return NULL;
    }
    w->next = g_wait[b].head;
    g_wait[b].head = w;
    pthread_mutex_unlock(&g_wait[b].lock);
    return w;
}

void rl_wasm_wait_cancel(rl_wasm_waiter *w)
{
    if (!w)
        return;
    unsigned b = w->bucket;
    pthread_mutex_lock(&g_wait[b].lock);
    if (!w->woken) {
        for (waiter **p = &g_wait[b].head; *p; p = &(*p)->next)
            if (*p == w) {
                *p = w->next;
                break;
            }
    }
    pthread_mutex_unlock(&g_wait[b].lock);
    free(w);
}

uint32_t rl_wasm_notify(rl_ctx *c, uint8_t *mem, uint64_t a, uint32_t count)
{
    if (c->shared && ((shared_memory *)c->shared)->ops.notify)
        return ((shared_memory *)c->shared)->ops.notify(a, count);
    pthread_once(&g_wait_once, wait_init);
    unsigned b = bucket(mem, a);
    uint64_t key = (uint64_t)(uintptr_t)(mem + a);
    uint32_t n = 0;
    pthread_mutex_lock(&g_wait[b].lock);
    for (waiter **p = &g_wait[b].head; *p && n < count;) {
        waiter *w = *p;
        if (w->addr == key) {
            *p = w->next;
            w->woken = 1;
            if (w->wake)
                w->wake(w->user);
            else
                pthread_cond_signal(&w->cond);
            n++;
        } else {
            p = &w->next;
        }
    }
    pthread_mutex_unlock(&g_wait[b].lock);
    return n;
}

void rl_wasm_set_elem(rl_ctx *c, rl_wasm_table *tb, uint64_t i, uint64_t v)
{
    rl_wasm_elem *e = &tb->e[i];
    e->value = v;
    if (!v) {
        e->fn = 0;
        return;
    }
    uint32_t f = (uint32_t)(v - 1);
    e->fn = c->mod->funcs[f];
    e->type = c->mod->func_type[f];
    e->frame = c->mod->func_frame[f];
}

int rl_wasm_call(rl_ctx *c, uint8_t *mem, uint32_t func, const uint64_t *args, uint64_t *results)
{
    const rl_wasm_module *m = c->mod;
    uint32_t np = m->func_arity[func][0], nr = m->func_arity[func][1];
    uint64_t *fp = c->fp;
    if (m->func_wide) {
        const uint8_t *wide = m->func_wide[func][0];
        size_t word = np;
        if (wide)
            for (uint32_t i = 0; i < np; i++)
                word += wide[i] != 0;
        for (size_t i = np; i-- > 0;) {
            fp[2 * i + 1] = wide && wide[i] ? args[--word] : 0;
            fp[2 * i] = args[--word];
        }
    } else {
        for (uint32_t i = 0; i < np; i++)
            fp[i] = args[i];
    }
    c->trap = 0;
    c->depth = 1;
    uint64_t rc = m->funcs[func](c, mem);
    c->fp = fp;
    c->depth = 0;
    if (rc != RL_OK)
        return c->trap ? (int)c->trap : RL_WASM_TRAP_UNSUPPORTED;
    if (m->func_wide) {
        const uint8_t *wide = m->func_wide[func][1];
        size_t word = 0;
        for (size_t i = 0; i < nr; i++) {
            results[word++] = fp[2 * i];
            if (wide && wide[i])
                results[word++] = fp[2 * i + 1];
        }
    } else {
        for (uint32_t i = 0; i < nr; i++)
            results[i] = fp[i];
    }
    return 0;
}

int rl_wasm_instantiate(rl_ctx *c, uint8_t *mem)
{
    c->trap = 0;
    if (c->mod->instantiate(c, mem) != RL_OK)
        return c->trap ? (int)c->trap : RL_WASM_TRAP_UNSUPPORTED;
    if (c->mod->start >= 0)
        return rl_wasm_call(c, mem, (uint32_t)c->mod->start, NULL, NULL);
    return 0;
}

int64_t rl_wasm_export_index(const rl_wasm_module *m, const char *name, uint32_t kind)
{
    for (uint32_t i = 0; i < m->nexports; i++)
        if (m->exports[i].kind == kind && strcmp(m->exports[i].name, name) == 0)
            return m->exports[i].index;
    return -1;
}