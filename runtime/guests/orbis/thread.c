/**
 * @file thread.c
 * @brief Guest threads: a host thread over one guest address space, each
 * with a context, a stack, and a kernel block holding its TLS image, its
 * control block (FS points at it; its first word is its own address and
 * the second the dynamic thread vector) and its errno word. pthread_self,
 * pthread_join and pthread_detach work on the handles of these threads.
 * The program's main thread is the only one the layer starts; threads the
 * program creates come with pthread_create.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdlib.h>

static _Thread_local rl_orbis_thread *t_self;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ended = PTHREAD_COND_INITIALIZER;
static rl_orbis_thread *g_threads;
static uint64_t g_tls_init, g_tls_init_size, g_tls_size, g_tls_align;
static uint64_t g_proc_param;

void rl_orbis_set_tls_template(uint64_t init, uint64_t init_size, uint64_t size, uint64_t align)
{
    g_tls_init = init;
    g_tls_init_size = init_size;
    g_tls_size = size;
    g_tls_align = align;
}

void rl_orbis_set_proc_param(uint64_t addr) { g_proc_param = addr; }

uint64_t rl_orbis_proc_param(void) { return g_proc_param; }

rl_orbis_thread *rl_orbis_self(void) { return t_self; }

uint64_t rl_orbis_errno_addr(const rl_orbis_thread *t) { return t->tp + RL_ORBIS_TCB_ERRNO; }

uint64_t rl_orbis_thread_handle(const rl_orbis_thread *t) { return t->tp; }

rl_ctx *rl_orbis_thread_ctx(const rl_orbis_thread *t) { return t->ctx; }

bool rl_orbis_pending(const rl_ctx *c) { return rl_common((rl_ctx *)c)->pend.kind != RL_PEND_NONE; }

void rl_orbis_set_errno(int e)
{
    if (t_self) {
        int32_t v = e;
        (void)rl_orbis_write(rl_orbis_errno_addr(t_self), &v, 4);
    }
}

int rl_orbis_errno(void)
{
    int32_t v = 0;
    if (t_self)
        (void)rl_orbis_read(rl_orbis_errno_addr(t_self), &v, 4);
    return v;
}

bool rl_orbis_thread_block(rl_orbis_thread *t)
{
    uint64_t tls_align = g_tls_align < 8 ? 8 : g_tls_align;
    uint64_t align = tls_align < 64 ? 64 : tls_align;
    uint64_t tls = (g_tls_size + tls_align - 1) & ~(tls_align - 1);
    uint64_t len = tls + align + RL_ORBIS_TCB_SIZE;
    uint64_t a = rl_orbis_kernel_alloc(len);
    if (!a)
        return false;
    t->block = a;
    t->block_len = len;
    uint64_t tp = (a + tls + align - 1) & ~(align - 1);
    t->tp = tp;
    uint64_t tls_base = tp - tls;
    if (g_tls_init_size && g_tls_init) {
        uint8_t *tmp = malloc(g_tls_init_size);
        if (!tmp || !rl_orbis_read(g_tls_init, tmp, g_tls_init_size) || !rl_orbis_write(tls_base, tmp, g_tls_init_size)) {
            free(tmp);
            rl_orbis_release(a, len);
            return false;
        }
        free(tmp);
    }
    uint64_t dtv = tp + 0x40;
    uint64_t words[2] = { tp, dtv };
    uint64_t dtv_words[3] = { 1, tls_base, 0 };
    if (!rl_orbis_write(tp, words, sizeof words) || !rl_orbis_write(tp + RL_ORBIS_TCB_SELF2, &tp, 8) ||
        !rl_orbis_write(dtv, dtv_words, sizeof dtv_words))
        return false;
    t->ctx->fs_base = tp;
    return true;
}

rl_orbis_thread *rl_orbis_thread_main(struct rl_thread *rt, uint64_t stack_size)
{
    rl_orbis_thread *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->rt = rt;
    t->ctx = rt->ctx;
    t->is_main = true;
    t->stack_len = stack_size ? stack_size : RL_ORBIS_MAIN_STACK;
    t->stack = rl_orbis_stack_alloc(t->stack_len);
    if (!t->stack || !rl_orbis_thread_block(t)) {
        free(t);
        return NULL;
    }
    t->ctx->r[RL_X64_RSP] = t->stack + t->stack_len;
    pthread_mutex_lock(&g_lock);
    t->next = g_threads;
    g_threads = t;
    pthread_mutex_unlock(&g_lock);
    t_self = t;
    return t;
}

rl_orbis_thread *rl_orbis_main_thread(uint64_t stack_size)
{
    struct rl_thread *rt = rl_thread_alloc();
    if (!rt)
        return NULL;
    rl_thread_bind(rt);
    rl_orbis_thread *t = rl_orbis_thread_main(rt, stack_size);
    if (!t) {
        rl_thread_free(rt);
        return NULL;
    }
    return t;
}

void rl_orbis_threads_reset(void)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = g_threads;
    g_threads = NULL;
    pthread_mutex_unlock(&g_lock);
    while (t) {
        rl_orbis_thread *n = t->next;
        free(t);
        t = n;
    }
    t_self = NULL;
}

static rl_orbis_thread *find(uint64_t handle)
{
    for (rl_orbis_thread *t = g_threads; t; t = t->next)
        if (t->tp == handle)
            return t;
    return NULL;
}

uint64_t h_pthread_join(rl_orbis_call *k)
{
    rl_orbis_thread *me = rl_orbis_self();
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(k->a[0]);
    int rc = 0;
    if (!t)
        rc = RL_ORBIS_ESRCH;
    else if (t == me)
        rc = RL_ORBIS_EDEADLK;
    else if (t->detached || t->is_main)
        rc = RL_ORBIS_EINVAL;
    else {
        while (!t->finished)
            pthread_cond_wait(&g_ended, &g_lock);
        if (k->a[1]) {
            uint64_t r = t->result;
            if (!rl_orbis_write(k->a[1], &r, 8))
                rc = RL_ORBIS_EFAULT;
        }
        t->detached = true;
    }
    pthread_mutex_unlock(&g_lock);
    return (uint64_t)rc;
}

uint64_t h_pthread_detach(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(k->a[0]);
    int rc = !t ? RL_ORBIS_ESRCH : t->detached ? RL_ORBIS_EINVAL : 0;
    if (!rc)
        t->detached = true;
    pthread_mutex_unlock(&g_lock);
    return (uint64_t)rc;
}
