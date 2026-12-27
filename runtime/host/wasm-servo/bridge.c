#define _GNU_SOURCE
#include "wasm.h"
#include <pthread.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

extern const rl_wasm_module m_module;
#include <stdlib.h>

typedef bool (*cb_t)(void *, void *);
struct frame {
    void *cx, *vp;
    cb_t cb;
    uint64_t *b;
    bool failed;
    jmp_buf interrupted;
};
static _Thread_local struct frame *active;
static _Thread_local rl_ctx *instance;
static _Thread_local uint8_t *base;
static _Thread_local uint64_t token;
static _Thread_local unsigned imports, exports;
static pthread_key_t key;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int key_error;

/* Record CPU only for threads inside the actual wbg_rayon_start_worker
 * export. An elapsed interval wider than the sampling window is deliberate:
 * sum(CPU) > wall then demonstrates real overlap, not just pool startup. */
enum { MAX_SAMPLES = 32 };
struct worker {
    uint64_t heap;
    int tid;
    clockid_t clock;
    struct worker *next;
};
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local struct worker self;
static struct worker *workers;
static int64_t rayon_entry;

struct heap {
    struct heap *next;
    uint64_t token;
    uint8_t *base;
    struct rl_wasm_shared *memory;
    unsigned refs;
};
static pthread_mutex_t heaps_lock = PTHREAD_MUTEX_INITIALIZER;
static struct heap *heaps;
static uint64_t next_token;

static void engine_free(rl_ctx *c)
{
    pthread_mutex_lock(&heaps_lock);
    struct heap **link = &heaps;
    while ((*link)->memory != c->shared)
        link = &(*link)->next;
    struct heap *heap = *link;
    rl_wasm_free(c, heap->base);
    if (!--heap->refs) {
        *link = heap->next;
        rl_wasm_shared_release(heap->memory);
        free(heap);
    }
    pthread_mutex_unlock(&heaps_lock);
}

static void stop(void *c)
{
    pthread_mutex_lock(&pool_lock);
    struct worker **link = &workers;
    while (*link && *link != &self)
        link = &(*link)->next;
    if (*link)
        *link = self.next;
    pthread_mutex_unlock(&pool_lock);
    engine_free(c);
}

static void make_key(void)
{
    key_error = pthread_key_create(&key, stop);
    rayon_entry = rl_wasm_export_index(&m_module, "wbg_rayon_start_worker", RL_WASM_FUNC);
}

static void register_worker(void)
{
    if (self.tid || pthread_getcpuclockid(pthread_self(), &self.clock))
        return;
    self.tid = gettid();
    self.heap = token;
    pthread_mutex_lock(&pool_lock);
    self.next = workers;
    workers = &self;
    pthread_mutex_unlock(&pool_lock);
}

static uint64_t nanos(clockid_t id)
{
    struct timespec ts;
    if (clock_gettime(id, &ts))
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

struct interval {
    uint64_t start;
    unsigned count;
    struct { int tid; clockid_t clock; uint64_t cpu; } sample[MAX_SAMPLES];
};

static void begin(struct interval *v)
{
    v->start = nanos(CLOCK_MONOTONIC);
    pthread_mutex_lock(&pool_lock);
    for (struct worker *w = workers; w && v->count < MAX_SAMPLES; w = w->next) {
        if (w->heap != token)
            continue;
        unsigned i = v->count++;
        v->sample[i].tid = w->tid;
        v->sample[i].clock = w->clock;
        v->sample[i].cpu = nanos(w->clock);
    }
    pthread_mutex_unlock(&pool_lock);
}

static void finish(struct interval *v, int op)
{
    uint64_t total = 0;
    for (unsigned i = 0; i < v->count; i++) {
        uint64_t before = v->sample[i].cpu, after = nanos(v->sample[i].clock);
        v->sample[i].cpu = before && after >= before ? (after - before) / 1000 : 0;
        total += v->sample[i].cpu;
    }
    if (total < 1000)
        return;
    uint64_t wall = (nanos(CLOCK_MONOTONIC) - v->start + 999) / 1000;
    flockfile(stderr);
    fprintf(stderr, "native pool heap=%lu op=%d wall_us=%lu cpu_us=", token, op, wall);
    for (unsigned i = 0; i < v->count; i++)
        fprintf(stderr, "%s%d:%lu", i ? "," : "", v->sample[i].tid, v->sample[i].cpu);
    fputc('\n', stderr);
    funlockfile(stderr);
}

static bool callback(struct frame *f)
{
    if (!f->failed && f->cb && f->cb(f->cx, f->vp))
        return true;
    f->failed = true;
    return false;
}

static uint64_t call_import(rl_ctx *c, uint8_t *memory, int i)
{
    if (c != instance || memory != base)
        return RL_PENDING;
    struct frame *f = active;
    uint32_t inputs = rl_wasm_word_arity(&m_module, (uint32_t)i, 0);
    uint32_t results = rl_wasm_word_arity(&m_module, (uint32_t)i, 1);
    if (inputs > 30 || results > 30)
        return RL_PENDING;
    memcpy(f->b, c->fp, inputs * 8);
    f->b[31] = i;
    if (++imports <= 3 || imports % 10000 == 0)
        fprintf(stderr, "native import %d total=%u exports=%u tid=%d\n", i, imports, exports, gettid());
    if (!callback(f))
        return RL_PENDING;
    memcpy(c->fp, f->b, results * 8);
    return RL_OK;
}
#define invoke(context, index) call_import(context, mem, index)
#include "imp.h"
#undef invoke

uint32_t engine_grow(rl_ctx *c, uint32_t n)
{
    struct frame *f = active;
    f->b[31] = UINT32_MAX;
    f->b[0] = n;
    if (!callback(f))
        return UINT32_MAX;
    uint32_t old = f->b[0];
    if (old != UINT32_MAX) {
        uint64_t size = ((uint64_t)old + n) * 65536;
        if (size > c->mem_max)
            return UINT32_MAX;
        rl_wasm_publish_size(c, size);
        fprintf(stderr, "native grow heap=%lu tid=%d pages=%u+%u\n", token, gettid(), old, n);
    }
    return old;
}

uint32_t engine_wait(uint64_t a, uint64_t expected, uint64_t timeout, uint64_t width)
{
    struct frame *f = active;
    f->b[31] = UINT32_MAX - 2;
    f->b[0] = a;
    f->b[1] = expected;
    f->b[2] = timeout;
    f->b[3] = width;
    /* The JS callback has already returned. Unwind only lifted C frames if
     * the worker was interrupted, rather than spinning on a failed wait. */
    if (!callback(f))
        longjmp(f->interrupted, 1);
    return f->b[0];
}

uint32_t engine_notify(uint64_t a, uint32_t n)
{
    struct frame *f = active;
    f->b[31] = UINT32_MAX - 1;
    f->b[0] = a;
    f->b[1] = n;
    return callback(f) ? f->b[0] : 0;
}

/* A cloned identifier is not a pointer. An agent must also present the
 * original, rooted engine allocation before it can join an existing heap. */
static rl_ctx *engine_import(const rl_wasm_module *m, uint8_t *mem, size_t len, uint64_t *id)
{
    static const rl_wasm_memory_ops ops = {engine_grow, engine_wait, engine_notify};
    if (!mem || len % 65536 || len < m->mem_min * 65536 || len > m->mem_max * 65536)
        return NULL;
    rl_ctx *c = NULL;
    pthread_mutex_lock(&heaps_lock);
    struct heap *h = heaps;
    if (*id) {
        while (h && h->token != *id)
            h = h->next;
        if (!h || h->base != mem)
            goto out;
    } else {
        h = calloc(1, sizeof *h);
        if (!h)
            goto out;
        h->memory = rl_wasm_external_memory(mem, len, m->mem_max * 65536, &ops);
        if (!h->memory) {
            free(h);
            goto out;
        }
        h->token = ++next_token;
        h->base = mem;
        h->next = heaps;
        heaps = h;
    }
    c = rl_wasm_new_on_memory(m, h->memory, &mem);
    if (c) {
        h->refs++;
        *id = h->token;
        rl_wasm_publish_size(c, len);
    } else if (!h->refs) {
        heaps = h->next;
        rl_wasm_shared_release(h->memory);
        free(h);
    }
out:
    pthread_mutex_unlock(&heaps_lock);
    return c;
}

static int start(uint8_t *mem, size_t len, uint64_t *b)
{
    pthread_once(&once, make_key);
    if (key_error || active->failed)
        return 99;
    rl_ctx *created = engine_import(&m_module, mem, len, &b[30]);
    if (!created)
        return 99;
    if (pthread_setspecific(key, created)) {
        engine_free(created);
        return 99;
    }
    if (instance)
        engine_free(instance);
    instance = created;
    base = mem;
    token = b[30];
    imports = exports = 0;
    fprintf(stderr, "native instantiate size=%zu heap=%lu tid=%d\n", len, token, gettid());
    return rl_wasm_instantiate(instance, mem);
}

static int dispatch(int op, uint8_t *mem, size_t len, uint64_t *b, bool nested)
{
    if (op == -1)
        return nested ? 97 : start(mem, len, b);
    if (!instance || mem != base || b[30] != token || len % 65536 ||
        len < m_module.mem_min * 65536 || len > instance->mem_max)
        return 98;
    rl_wasm_publish_size(instance, len);
    if (op == -2 || op == -3) {
        if (m_module.ntables <= 1 || b[0] >= instance->tables[1].size)
            return 96;
        if (op == -2)
            b[0] = instance->tables[1].e[b[0]].value;
        else
            instance->tables[1].e[b[0]].value = b[1];
    } else if (op == -4) {
        if (m_module.nglobals <= 1)
            return 96;
        b[0] = instance->g[1];
    } else if (op == -5) {
        b[0] = rl_wasm_size(instance);
    } else if (op >= 0 && (uint32_t)op < m_module.nfuncs &&
               rl_wasm_word_arity(&m_module, (uint32_t)op, 0) <= 30 &&
               rl_wasm_word_arity(&m_module, (uint32_t)op, 1) <= 30) {
        uint64_t *save = instance->fp;
        unsigned depth = instance->depth;
        if (nested) {
            if (instance->fp_hi - save < 128)
                return RL_WASM_TRAP_STACK;
            instance->fp += 128;
        }
        if (++exports <= 4)
            fprintf(stderr, "native export %d heap=%lu tid=%d\n", op, token, gettid());
        if (op == rayon_entry)
            register_worker();
        struct interval sample = {0};
        if (!nested && !self.tid)
            begin(&sample);
        int rc = rl_wasm_call(instance, mem, op, b, b);
        if (sample.count)
            finish(&sample, op);
        instance->fp = save;
        instance->depth = depth;
        return rc;
    } else {
        return 95;
    }
    return 0;
}

int bridge_run(uint8_t *mem, size_t len, uint64_t *b, void *cx, void *vp, cb_t cb)
{
    struct frame f = {.cx = cx, .vp = vp, .cb = cb, .b = b}, *prev = active;
    uint64_t *fp = instance ? instance->fp : NULL;
    unsigned depth = instance ? instance->depth : 0;
    if (setjmp(f.interrupted)) {
        active = prev;
        if (fp) {
            instance->fp = fp;
            instance->depth = depth;
        }
        return -1;
    }
    active = &f;
    int op = (int)b[31];
    int rc = dispatch(op, mem, len, b, prev != NULL);
    if (rc)
        fprintf(stderr, "native trap=%d op=%d imports=%u exports=%u heap=%lu tid=%d\n",
                rc, op, imports, exports, token, gettid());
    active = prev;
    return f.failed ? -1 : rc;
}