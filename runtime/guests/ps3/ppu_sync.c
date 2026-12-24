/**
 * @file ppu_sync.c
 * @brief PPU threads and LV2 synchronization (ps3-guest.md section 3): each
 * guest PPU thread is a host thread (rl_thread_spawn) with its own context
 * and a stack in user memory; mutexes, condition variables, semaphores,
 * event queues and ports are kernel objects behind one host lock, each with
 * a host condition variable its waiters sleep on. The lightweight mutexes
 * and condition variables of sysPrxForUser (firmware, so answered here) are
 * the same kernel objects, found through the id the control block keeps.
 * Numbers, arguments and structure layouts are PSL1GHT's lv2 headers'
 * (sys/thread.h, sys/mutex.h, sys/cond.h, sys/sem.h, sys/event_queue.h,
 * lv2/mutex.h, lv2/cond.h); error codes are psdevwiki's.
 */
#include "ps3.h"
#include "ppc.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define THREADS 64u
#define OBJECTS 256u
#define QUEUE_MAX 127u
#define MAIN_ID 0x01000000u
#define LW_FREE 0xFFFFFFFFu

typedef struct ppu {
    uint32_t id;
    struct rl_thread *rt;
    int32_t prio;
    uint32_t stack, stack_size;
    uint32_t entry, toc, tls;
    uint64_t arg;
    uint64_t exit;
    bool joinable, started, ended, exiting, main;
    pthread_cond_t cv;
} ppu;

enum kind { K_NONE, K_MUTEX, K_COND, K_SEM, K_QUEUE, K_PORT };

typedef struct obj {
    uint32_t id;
    enum kind kind;
    pthread_cond_t cv;
    uint32_t owner, count, waiters, signals, mutex;
    bool recursive, destroyed;
    int32_t value, max;
    uint64_t ev[QUEUE_MAX][4];
    uint32_t head, n, size;
    uint64_t name;
    uint32_t queue;
} obj;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static ppu g_ppu[THREADS];
static obj g_obj[OBJECTS];
static _Atomic uint32_t g_next_id;
static bool g_ready;

uint32_t rl_ps3_new_id(void) { return 0x01000000u + atomic_fetch_add(&g_next_id, 1) + 1; }

uint32_t rl_ps3_tls_init(uint32_t block, uint32_t size)
{
    uint32_t va = 0, file = 0, mem = 0;
    rl_ps3_tls(&va, &file, &mem);
    if (mem > size)
        mem = size;
    if (file > mem)
        file = mem;
    uint8_t *m = rl_ps3_mem();
    memmove(m + block, m + va, file);
    memset(m + block + file, 0, mem - file);
    return block + 0x7000u;
}

/** @brief The TLS bytes a thread's block takes, rounded to 64 KiB pages. */
static uint32_t tls_bytes(void)
{
    uint32_t va = 0, file = 0, mem = 0;
    rl_ps3_tls(&va, &file, &mem);
    return (mem + 0xFFFFu) & ~0xFFFFu;
}

static ppu *self(void)
{
    struct rl_thread *t = rl_thread_current();
    return t ? t->guest : NULL;
}

static uint32_t self_id(void)
{
    ppu *p = self();
    return p ? p->id : MAIN_ID;
}

/** @brief The absolute host deadline of a timeout in microseconds, 0 for none. */
static bool deadline(uint64_t usec, struct timespec *at)
{
    if (!usec)
        return false;
    timespec_get(at, TIME_UTC);
    uint64_t ns = (uint64_t)at->tv_nsec + (usec % 1000000u) * 1000u;
    at->tv_sec += (time_t)(usec / 1000000u + ns / 1000000000u);
    at->tv_nsec = (long)(ns % 1000000000u);
    return true;
}

/** @brief One wait on cv under g_lock; false when the deadline passed. */
static bool wait_on(pthread_cond_t *cv, bool timed, const struct timespec *at)
{
    if (!timed)
        return pthread_cond_wait(cv, &g_lock) == 0;
    return pthread_cond_timedwait(cv, &g_lock, at) == 0;
}

static ppu *thread_by(uint32_t id)
{
    for (unsigned i = 0; i < THREADS; i++)
        if (g_ppu[i].id && g_ppu[i].id == id)
            return &g_ppu[i];
    return NULL;
}

static obj *get(uint32_t id, enum kind k)
{
    for (unsigned i = 0; i < OBJECTS; i++)
        if (g_obj[i].id && g_obj[i].id == id && g_obj[i].kind == k)
            return &g_obj[i];
    return NULL;
}

static obj *make(enum kind k)
{
    for (unsigned i = 0; i < OBJECTS; i++)
        if (!g_obj[i].id) {
            obj *o = &g_obj[i];
            pthread_cond_t cv = o->cv;
            memset(o, 0, sizeof *o);
            o->cv = cv;
            o->id = rl_ps3_new_id();
            o->kind = k;
            return o;
        }
    return NULL;
}

static uint32_t drop(uint32_t id, enum kind k)
{
    obj *o = get(id, k);
    if (!o)
        return RL_PS3_ESRCH;
    if ((k == K_MUTEX && o->owner) || o->waiters)
        return RL_PS3_EBUSY;
    o->id = 0;
    o->kind = K_NONE;
    return RL_PS3_OK;
}

void rl_ps3_threads_reset(struct rl_thread *main_thread, uint32_t stack, uint32_t size)
{
    pthread_mutex_lock(&g_lock);
    if (!g_ready) {
        for (unsigned i = 0; i < THREADS; i++)
            pthread_cond_init(&g_ppu[i].cv, NULL);
        for (unsigned i = 0; i < OBJECTS; i++)
            pthread_cond_init(&g_obj[i].cv, NULL);
        g_ready = true;
    }
    for (unsigned i = 0; i < THREADS; i++) {
        g_ppu[i].id = 0;
        g_ppu[i].rt = NULL;
    }
    for (unsigned i = 0; i < OBJECTS; i++) {
        g_obj[i].id = 0;
        g_obj[i].kind = K_NONE;
    }
    ppu *p = &g_ppu[0];
    p->id = MAIN_ID;
    p->rt = main_thread;
    p->prio = 1001;
    p->stack = stack;
    p->stack_size = size;
    p->joinable = false;
    p->started = true;
    p->ended = p->exiting = false;
    p->main = true;
    main_thread->guest = p;
    pthread_mutex_unlock(&g_lock);
}

bool rl_ps3_thread_exiting(void)
{
    ppu *p = self();
    return p && p->exiting;
}

static uint32_t mutex_lock(obj *m, uint32_t tid, uint64_t usec, bool try)
{
    struct timespec at;
    bool timed = deadline(usec, &at);
    if (m->owner == tid) {
        if (!m->recursive)
            return RL_PS3_EDEADLK;
        m->count++;
        return RL_PS3_OK;
    }
    if (try && m->owner)
        return RL_PS3_EBUSY;
    while (m->owner)
        if (!wait_on(&m->cv, timed, &at) && m->owner)
            return RL_PS3_ETIMEDOUT;
    m->owner = tid;
    m->count = 1;
    return RL_PS3_OK;
}

static uint32_t mutex_unlock(obj *m, uint32_t tid)
{
    if (m->owner != tid)
        return RL_PS3_EPERM;
    if (--m->count == 0) {
        m->owner = 0;
        pthread_cond_broadcast(&m->cv);
    }
    return RL_PS3_OK;
}

static uint32_t cond_wait(obj *cv, uint32_t tid, uint64_t usec)
{
    obj *m = get(cv->mutex, K_MUTEX);
    if (!m)
        return RL_PS3_ESRCH;
    if (m->owner != tid)
        return RL_PS3_EPERM;
    struct timespec at;
    bool timed = deadline(usec, &at);
    uint32_t count = m->count;
    m->owner = 0;
    m->count = 0;
    pthread_cond_broadcast(&m->cv);
    cv->waiters++;
    uint32_t r = RL_PS3_OK;
    while (!cv->signals)
        if (!wait_on(&cv->cv, timed, &at) && !cv->signals) {
            r = RL_PS3_ETIMEDOUT;
            break;
        }
    if (r == RL_PS3_OK)
        cv->signals--;
    cv->waiters--;
    while (m->owner)
        wait_on(&m->cv, false, NULL);
    m->owner = tid;
    m->count = count;
    return r;
}

static uint32_t cond_signal(obj *cv, bool all)
{
    if (all)
        cv->signals = cv->waiters;
    else if (cv->signals < cv->waiters)
        cv->signals++;
    pthread_cond_broadcast(&cv->cv);
    return RL_PS3_OK;
}

static uint32_t sem_wait(obj *s, uint64_t usec, bool try)
{
    struct timespec at;
    bool timed = deadline(usec, &at);
    if (try && s->value <= 0)
        return RL_PS3_EBUSY;
    s->waiters++;
    while (s->value <= 0)
        if (!wait_on(&s->cv, timed, &at) && s->value <= 0) {
            s->waiters--;
            return RL_PS3_ETIMEDOUT;
        }
    s->waiters--;
    s->value--;
    return RL_PS3_OK;
}

static uint32_t sem_post(obj *s, int32_t count)
{
    if (count < 0 || (int64_t)s->value + count > s->max)
        return count < 0 ? RL_PS3_EINVAL : RL_PS3_EBUSY;
    s->value += count;
    pthread_cond_broadcast(&s->cv);
    return RL_PS3_OK;
}

static uint32_t queue_receive(rl_ctx *c, obj *q, uint64_t usec, bool try)
{
    struct timespec at;
    bool timed = deadline(usec, &at);
    if (try && !q->n)
        return RL_PS3_EBUSY;
    q->waiters++;
    while (!q->n && !q->destroyed)
        if (!wait_on(&q->cv, timed, &at) && !q->n && !q->destroyed) {
            q->waiters--;
            return RL_PS3_ETIMEDOUT;
        }
    q->waiters--;
    if (q->destroyed) {
        pthread_cond_broadcast(&q->cv);
        return RL_PS3_ECANCELED;
    }
    uint64_t *e = q->ev[q->head];
    q->head = (q->head + 1) % QUEUE_MAX;
    q->n--;
    for (unsigned i = 0; i < 4; i++)
        c->r[4 + i] = e[i];
    return RL_PS3_OK;
}

static uint32_t port_send(obj *p, uint64_t d1, uint64_t d2, uint64_t d3)
{
    obj *q = p->queue ? get(p->queue, K_QUEUE) : NULL;
    if (!q)
        return RL_PS3_ENOTCONN;
    if (q->n == q->size)
        return RL_PS3_EBUSY;
    uint64_t *e = q->ev[(q->head + q->n) % QUEUE_MAX];
    e[0] = p->name;
    e[1] = d1;
    e[2] = d2;
    e[3] = d3;
    q->n++;
    pthread_cond_broadcast(&q->cv);
    return RL_PS3_OK;
}

/** @brief The host body of a guest PPU thread: the entry's code with its TOC, the argument in r3, its stack in r1. */
static void thread_body(struct rl_thread *t)
{
    ppu *p = t->guest;
    rl_ctx *c = t->ctx;
    c->r[1] = p->stack + p->stack_size - 0x100u;
    c->r[2] = p->toc;
    c->r[3] = p->arg;
    c->r[13] = p->tls;
    c->lr = 0;
    int rc = rl_call_guest(c, rl_ps3_mem(), p->entry);
    pthread_mutex_lock(&g_lock);
    if (!p->exiting && rc != RL_OK) {
        pthread_mutex_unlock(&g_lock);
        int status = 1;
        rl_ps3_exited(&status);
        fflush(stdout);
        fflush(stderr);
        rl_ps3_fs_shutdown();
        rl_process_exit((uint32_t)status);
        return;
    }
    if (!p->exiting)
        p->exit = c->r[3];
    p->ended = true;
    pthread_cond_broadcast(&p->cv);
    if (!p->joinable) {
        p->id = 0;
        p->rt = NULL;
    }
    pthread_mutex_unlock(&g_lock);
}

/** @brief Creates a thread (not started) from an entry descriptor; gives its id or 0 on CELL_EAGAIN-like exhaustion. */
static uint32_t thread_create(uint32_t opd, uint64_t arg, int32_t prio, uint64_t stack, uint64_t flags, uint32_t *id)
{
    uint32_t at = 0, tls = tls_bytes();
    if (!stack)
        stack = 0x4000u;
    stack = (stack + 0xFFFFu) & ~0xFFFFull;
    uint32_t r = stack > 0x10000000u ? RL_PS3_ENOMEM : rl_ps3_memory_allocate(stack + tls, 0, &at);
    if (r != RL_PS3_OK)
        return r;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return RL_PS3_ENOMEM;
    pthread_mutex_lock(&g_lock);
    ppu *p = NULL;
    for (unsigned i = 1; i < THREADS && !p; i++)
        if (!g_ppu[i].id && !g_ppu[i].rt)
            p = &g_ppu[i];
    if (!p) {
        pthread_mutex_unlock(&g_lock);
        rl_thread_free(t);
        return RL_PS3_EAGAIN;
    }
    p->id = rl_ps3_new_id();
    p->rt = t;
    p->prio = prio;
    p->stack = at + tls;
    p->stack_size = (uint32_t)stack;
    p->tls = tls ? rl_ps3_tls_init(at, tls) : 0;
    p->entry = rl_ps3_ld32(opd);
    p->toc = rl_ps3_ld32(opd + 4);
    p->arg = arg;
    p->exit = 0;
    p->joinable = (flags & 1u) != 0;
    p->started = p->ended = p->exiting = p->main = false;
    t->guest = p;
    *id = p->id;
    pthread_mutex_unlock(&g_lock);
    return RL_PS3_OK;
}

static uint32_t thread_start(uint32_t id)
{
    pthread_mutex_lock(&g_lock);
    ppu *p = thread_by(id);
    if (!p || p->started) {
        pthread_mutex_unlock(&g_lock);
        return p ? RL_PS3_EBUSY : RL_PS3_ESRCH;
    }
    p->started = true;
    struct rl_thread *t = p->rt;
    bool joinable = p->joinable;
    pthread_mutex_unlock(&g_lock);
    if (rl_thread_spawn(t, thread_body) != 0)
        return RL_PS3_EAGAIN;
    if (!joinable)
        rl_thread_detach(t);
    return RL_PS3_OK;
}

static uint32_t thread_join(uint32_t id, uint32_t out)
{
    pthread_mutex_lock(&g_lock);
    ppu *p = thread_by(id);
    if (!p) {
        pthread_mutex_unlock(&g_lock);
        return RL_PS3_ESRCH;
    }
    if (p == self()) {
        pthread_mutex_unlock(&g_lock);
        return RL_PS3_EDEADLK;
    }
    if (!p->joinable || p->main) {
        pthread_mutex_unlock(&g_lock);
        return RL_PS3_EINVAL;
    }
    p->joinable = false;
    while (!p->ended)
        wait_on(&p->cv, false, NULL);
    uint64_t v = p->exit;
    struct rl_thread *t = p->rt;
    pthread_mutex_unlock(&g_lock);
    rl_thread_join(t);
    rl_thread_free(t);
    pthread_mutex_lock(&g_lock);
    p->id = 0;
    p->rt = NULL;
    pthread_mutex_unlock(&g_lock);
    if (out)
        rl_ps3_st64(out, v);
    return RL_PS3_OK;
}

static uint32_t thread_detach(uint32_t id)
{
    pthread_mutex_lock(&g_lock);
    ppu *p = thread_by(id);
    if (!p || p->main || !p->joinable) {
        pthread_mutex_unlock(&g_lock);
        return p ? RL_PS3_EINVAL : RL_PS3_ESRCH;
    }
    p->joinable = false;
    bool ended = p->ended;
    struct rl_thread *t = p->rt;
    if (ended) {
        p->id = 0;
        p->rt = NULL;
    }
    pthread_mutex_unlock(&g_lock);
    if (ended) {
        rl_thread_join(t);
        rl_thread_free(t);
    } else {
        rl_thread_detach(t);
    }
    return RL_PS3_OK;
}

static void thread_exit(rl_ctx *c, uint64_t value)
{
    pthread_mutex_lock(&g_lock);
    ppu *p = self();
    if (p) {
        p->exit = value;
        p->exiting = true;
    }
    pthread_mutex_unlock(&g_lock);
    c->pend.kind = RL_PEND_UNWIND;
    c->pend.sp = RL_SP_NONE;
}

bool rl_ps3_sync_call(rl_ctx *c, uint64_t n, uint64_t *ret, bool *stop)
{
    uint32_t a0 = (uint32_t)c->r[3], a1 = (uint32_t)c->r[4], a2 = (uint32_t)c->r[5];
    uint64_t r = RL_PS3_OK;
    uint32_t tid = self_id();
    obj *o = NULL;
    switch (n) {
    case 41:
        thread_exit(c, c->r[3]);
        *stop = true;
        *ret = RL_PENDING;
        return true;
    case 43:
        rl_host_yield();
        break;
    case 44:
        r = thread_join(a0, a1);
        break;
    case 45:
        r = thread_detach(a0);
        break;
    case 46: {
        pthread_mutex_lock(&g_lock);
        ppu *p = self();
        bool j = p && p->joinable;
        pthread_mutex_unlock(&g_lock);
        rl_ps3_st32(a0, j);
        break;
    }
    case 47:
    case 48: {
        pthread_mutex_lock(&g_lock);
        ppu *p = thread_by(a0);
        if (!p)
            r = RL_PS3_ESRCH;
        else if (n == 47)
            p->prio = (int32_t)a1;
        else
            rl_ps3_st32(a1, (uint32_t)p->prio);
        pthread_mutex_unlock(&g_lock);
        break;
    }
    case 49: {
        ppu *p = self();
        rl_ps3_st32(a0, p ? p->stack : 0);
        rl_ps3_st32(a0 + 4, p ? p->stack_size : 0);
        break;
    }
    case 52: {
        uint32_t id = 0;
        r = thread_create(rl_ps3_ld32(a1), c->r[5], (int32_t)c->r[7], c->r[8], c->r[9], &id);
        if (r == RL_PS3_OK)
            rl_ps3_st64(a0, id);
        break;
    }
    case 53:
        r = thread_start(a0);
        break;
    default:
        break;
    }
    if (n >= 41 && n <= 53) {
        if (n == 42 || n == 50 || n == 51)
            return false;
        *ret = r;
        return true;
    }
    pthread_mutex_lock(&g_lock);
    switch (n) {
    case 90: {
        o = make(K_SEM);
        if (!o || (int32_t)a2 < 0 || (int32_t)c->r[6] <= 0 || (int32_t)a2 > (int32_t)c->r[6]) {
            if (o)
                o->id = 0;
            r = RL_PS3_EINVAL;
            break;
        }
        o->value = (int32_t)a2;
        o->max = (int32_t)c->r[6];
        rl_ps3_st32(a0, o->id);
        break;
    }
    case 91:
        r = drop(a0, K_SEM);
        break;
    case 92:
    case 93:
        r = (o = get(a0, K_SEM)) ? sem_wait(o, n == 92 ? c->r[4] : 0, n == 93) : RL_PS3_ESRCH;
        break;
    case 94:
        r = (o = get(a0, K_SEM)) ? sem_post(o, (int32_t)a1) : RL_PS3_ESRCH;
        break;
    case 114:
        if ((o = get(a0, K_SEM)))
            rl_ps3_st32(a1, (uint32_t)o->value);
        else
            r = RL_PS3_ESRCH;
        break;
    case 95:
    case 100: {
        o = make(K_MUTEX);
        if (!o) {
            r = RL_PS3_ENOMEM;
            break;
        }
        o->recursive = n == 100 ? rl_ps3_ld32(a1 + 4) == 0x10u : false;
        rl_ps3_st32(a0, o->id);
        break;
    }
    case 96:
    case 101:
        r = drop(a0, K_MUTEX);
        break;
    case 97:
    case 102:
        r = (o = get(a0, K_MUTEX)) ? mutex_lock(o, tid, c->r[4], false) : RL_PS3_ESRCH;
        break;
    case 99:
    case 103:
        r = (o = get(a0, K_MUTEX)) ? mutex_lock(o, tid, 0, true) : RL_PS3_ESRCH;
        break;
    case 98:
    case 104:
        r = (o = get(a0, K_MUTEX)) ? mutex_unlock(o, tid) : RL_PS3_ESRCH;
        break;
    case 105:
    case 111: {
        if (!get(a1, K_MUTEX)) {
            r = RL_PS3_ESRCH;
            break;
        }
        o = make(K_COND);
        if (!o) {
            r = RL_PS3_ENOMEM;
            break;
        }
        o->mutex = a1;
        rl_ps3_st32(a0, o->id);
        break;
    }
    case 106:
    case 112:
        r = drop(a0, K_COND);
        break;
    case 107:
        r = (o = get(a0, K_COND)) ? cond_wait(o, tid, c->r[4]) : RL_PS3_ESRCH;
        break;
    case 113:
        r = (o = get(a0, K_COND)) ? cond_wait(o, tid, c->r[5]) : RL_PS3_ESRCH;
        break;
    case 108:
    case 109:
    case 110:
    case 115:
    case 116:
        r = (o = get(a0, K_COND)) ? cond_signal(o, n == 109 || n == 116) : RL_PS3_ESRCH;
        break;
    case 128: {
        int32_t size = (int32_t)c->r[6];
        if (size <= 0 || size > (int32_t)QUEUE_MAX) {
            r = RL_PS3_EINVAL;
            break;
        }
        o = make(K_QUEUE);
        if (!o) {
            r = RL_PS3_ENOMEM;
            break;
        }
        o->size = (uint32_t)size;
        rl_ps3_st32(a0, o->id);
        break;
    }
    case 129:
        if (!(o = get(a0, K_QUEUE))) {
            r = RL_PS3_ESRCH;
            break;
        }
        if (o->waiters && !(a1 & 1u)) {
            r = RL_PS3_EBUSY;
            break;
        }
        o->destroyed = true;
        pthread_cond_broadcast(&o->cv);
        o->id = 0;
        o->kind = K_NONE;
        for (unsigned i = 0; i < OBJECTS; i++)
            if (g_obj[i].kind == K_PORT && g_obj[i].queue == a0)
                g_obj[i].queue = 0;
        break;
    case 130:
    case 131:
        r = (o = get(a0, K_QUEUE)) ? queue_receive(c, o, n == 130 ? c->r[5] : 0, n == 131) : RL_PS3_ESRCH;
        break;
    case 133:
        if ((o = get(a0, K_QUEUE)))
            o->n = 0;
        else
            r = RL_PS3_ESRCH;
        break;
    case 134:
        if (a1 != 1u) {
            r = RL_PS3_EINVAL;
            break;
        }
        o = make(K_PORT);
        if (!o) {
            r = RL_PS3_ENOMEM;
            break;
        }
        o->name = c->r[5];
        rl_ps3_st32(a0, o->id);
        break;
    case 135:
        r = drop(a0, K_PORT);
        break;
    case 136:
        if (!(o = get(a0, K_PORT)))
            r = RL_PS3_ESRCH;
        else if (o->queue)
            r = RL_PS3_EISCONN;
        else if (!get(a1, K_QUEUE))
            r = RL_PS3_ESRCH;
        else
            o->queue = a1;
        break;
    case 137:
        if (!(o = get(a0, K_PORT)))
            r = RL_PS3_ESRCH;
        else if (!o->queue)
            r = RL_PS3_ENOTCONN;
        else
            o->queue = 0;
        break;
    case 138:
        r = (o = get(a0, K_PORT)) ? port_send(o, c->r[4], c->r[5], c->r[6]) : RL_PS3_ESRCH;
        break;
    default:
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    pthread_mutex_unlock(&g_lock);
    *ret = r;
    return true;
}

uint64_t rl_ps3_hle_thread_create(rl_ctx *c)
{
    uint32_t id = 0;
    uint32_t r = thread_create((uint32_t)c->r[4], c->r[5], (int32_t)c->r[6], c->r[7], c->r[8], &id);
    if (r == RL_PS3_OK)
        r = thread_start(id);
    if (r == RL_PS3_OK)
        rl_ps3_st64((uint32_t)c->r[3], id);
    return r;
}

uint64_t rl_ps3_hle_thread_exit(rl_ctx *c)
{
    thread_exit(c, c->r[3]);
    return RL_PS3_OK;
}

uint64_t rl_ps3_hle_thread_get_id(rl_ctx *c)
{
    rl_ps3_st64((uint32_t)c->r[3], self_id());
    return RL_PS3_OK;
}

uint64_t rl_ps3_hle_system_time(rl_ctx *c)
{
    (void)c;
    return rl_clock_ns() / 1000u;
}

/** @brief The kernel mutex of a sys_lwmutex_t (lock_var u64, attribute, recursive_count, sleep_queue, pad). */
static obj *lwmutex(uint32_t p) { return get(rl_ps3_ld32(p + 16), K_MUTEX); }

static void lw_mirror(uint32_t p, const obj *m)
{
    rl_ps3_st32(p, m->owner ? m->owner : LW_FREE);
    rl_ps3_st32(p + 12, m->owner ? m->count - 1u : 0);
}

uint64_t rl_ps3_hle_lwmutex(rl_ctx *c, unsigned op)
{
    uint32_t p = (uint32_t)c->r[3];
    uint32_t tid = self_id();
    uint32_t r = RL_PS3_OK;
    pthread_mutex_lock(&g_lock);
    obj *m = op ? lwmutex(p) : NULL;
    if (op && !m) {
        pthread_mutex_unlock(&g_lock);
        return RL_PS3_ESRCH;
    }
    switch (op) {
    case 0: {
        uint32_t a = (uint32_t)c->r[4];
        uint32_t protocol = rl_ps3_ld32(a), rec = rl_ps3_ld32(a + 4);
        if (!(m = make(K_MUTEX))) {
            r = RL_PS3_ENOMEM;
            break;
        }
        m->recursive = rec == 0x10u;
        rl_ps3_st32(p + 4, 0);
        rl_ps3_st32(p + 8, protocol | rec);
        rl_ps3_st32(p + 16, m->id);
        rl_ps3_st32(p + 20, 0);
        lw_mirror(p, m);
        break;
    }
    case 1:
        r = drop(m->id, K_MUTEX);
        if (r == RL_PS3_OK)
            rl_ps3_st32(p + 16, 0);
        break;
    case 2:
        r = mutex_lock(m, tid, c->r[4], false);
        lw_mirror(p, m);
        break;
    case 3:
        r = mutex_lock(m, tid, 0, true);
        lw_mirror(p, m);
        break;
    default:
        r = mutex_unlock(m, tid);
        lw_mirror(p, m);
        break;
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}

uint64_t rl_ps3_hle_lwcond(rl_ctx *c, unsigned op)
{
    uint32_t p = (uint32_t)c->r[3];
    uint32_t r = RL_PS3_OK;
    pthread_mutex_lock(&g_lock);
    if (op == 0) {
        uint32_t lw = (uint32_t)c->r[4];
        obj *m = lwmutex(lw);
        obj *cv = m ? make(K_COND) : NULL;
        if (!cv) {
            pthread_mutex_unlock(&g_lock);
            return m ? RL_PS3_ENOMEM : RL_PS3_ESRCH;
        }
        cv->mutex = m->id;
        rl_ps3_st32(p, lw);
        rl_ps3_st32(p + 4, cv->id);
        pthread_mutex_unlock(&g_lock);
        return RL_PS3_OK;
    }
    obj *cv = get(rl_ps3_ld32(p + 4), K_COND);
    if (!cv) {
        pthread_mutex_unlock(&g_lock);
        return RL_PS3_ESRCH;
    }
    switch (op) {
    case 1:
        r = drop(cv->id, K_COND);
        break;
    case 2: {
        r = cond_wait(cv, self_id(), c->r[4]);
        obj *m = get(cv->mutex, K_MUTEX);
        if (m)
            lw_mirror(rl_ps3_ld32(p), m);
        break;
    }
    case 3:
        r = cond_signal(cv, false);
        break;
    default:
        r = cond_signal(cv, true);
        break;
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}