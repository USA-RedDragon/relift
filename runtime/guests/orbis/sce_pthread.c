#include "orbis_int.h"
#include "hle_handlers.h"
#include <relift/mutex.h>
#include <stdlib.h>

enum { THREAD_PRIORITY_DEFAULT = 700, THREAD_PRIORITY_MIN = 256, THREAD_PRIORITY_MAX = 767 };

typedef struct thread_attr {
    struct thread_attr *next;
    uint64_t handle;
    uint64_t stack;
    int32_t priority;
    uint32_t inherit;
} thread_attr;

static rl_mutex g_attrs_lock = RL_MUTEX_INIT;
static uint64_t g_next_attr = UINT64_C(0x544100000000);
static thread_attr *g_attrs;

static thread_attr **attr_slot(uint64_t addr)
{
    uint64_t key;
    if (!rl_orbis_read(addr, &key, sizeof key))
        return NULL;
    thread_attr **p = &g_attrs;
    while (*p && (*p)->handle != key)
        p = &(*p)->next;
    return *p ? p : NULL;
}

uint64_t h_scePthreadAttrInit(rl_orbis_call *k)
{
    if (!k->a[0])
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    thread_attr *a = malloc(sizeof *a);
    if (!a)
        return rl_orbis_sce_error(RL_ORBIS_ENOMEM);
    rl_mutex_lock(&g_attrs_lock);
    *a = (thread_attr){ .handle = ++g_next_attr, .stack = 2u << 20, .priority = THREAD_PRIORITY_DEFAULT, .inherit = 4 };
    bool ok = rl_orbis_write(k->a[0], &a->handle, sizeof a->handle);
    if (ok) {
        a->next = g_attrs;
        g_attrs = a;
    }
    rl_mutex_unlock(&g_attrs_lock);
    if (!ok)
        free(a);
    return rl_orbis_sce_error(ok ? 0 : RL_ORBIS_EFAULT);
}

uint64_t h_scePthreadAttrDestroy(rl_orbis_call *k)
{
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    int rc = RL_ORBIS_EINVAL;
    if (p) {
        const uint64_t zero = 0;
        if (rl_orbis_write(k->a[0], &zero, sizeof zero)) {
            thread_attr *a = *p;
            *p = a->next;
            free(a);
            rc = 0;
        } else {
            rc = RL_ORBIS_EFAULT;
        }
    }
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(rc);
}

uint64_t h_scePthreadAttrSetstacksize(rl_orbis_call *k)
{
    uint64_t n = k->a[1];
    if (n < RL_ORBIS_PAGE || n > rl_orbis_mmap_hi() - rl_orbis_mmap_lo() - RL_ORBIS_PAGE)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->stack = n;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
}

uint64_t h_scePthreadAttrSetschedparam(rl_orbis_call *k)
{
    int32_t priority;
    if (!k->a[1])
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    if (!rl_orbis_read(k->a[1], &priority, sizeof priority))
        return rl_orbis_sce_error(RL_ORBIS_EFAULT);
    if (priority < THREAD_PRIORITY_MIN || priority > THREAD_PRIORITY_MAX)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->priority = priority;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
}

uint64_t h_scePthreadAttrGetschedparam(rl_orbis_call *k)
{
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    int rc = !p || !k->a[1] ? RL_ORBIS_EINVAL : rl_orbis_write(k->a[1], &(*p)->priority, sizeof (*p)->priority) ? 0 : RL_ORBIS_EFAULT;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(rc);
}

uint64_t h_scePthreadAttrSetinheritsched(rl_orbis_call *k)
{
    uint32_t inherit = (uint32_t)k->a[1];
    if (inherit != 0 && inherit != 4)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->inherit = inherit;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
}

static int thread_name(uint64_t addr, char name[RL_ORBIS_THREAD_NAME])
{
    if (!addr) {
        name[0] = '\0';
        return 0;
    }
    for (size_t i = 0; i < RL_ORBIS_THREAD_NAME; i++) {
        if (!rl_orbis_read(addr + i, &name[i], 1))
            return RL_ORBIS_EFAULT;
        if (!name[i])
            return 0;
    }
    return RL_ORBIS_ENAMETOOLONG;
}

uint64_t h_scePthreadCreate(rl_orbis_call *k)
{
    char name[RL_ORBIS_THREAD_NAME];
    int rc = thread_name(k->a[4], name);
    if (rc) {
        if (rc == RL_ORBIS_ENAMETOOLONG) {
            const uint64_t zero = 0;
            (void)rl_orbis_write(k->a[0], &zero, sizeof zero);
        }
        return rl_orbis_sce_error(rc);
    }
    uint64_t stack = 2u << 20;
    if (k->a[1]) {
        rl_mutex_lock(&g_attrs_lock);
        thread_attr **p = attr_slot(k->a[1]);
        bool ok = p != NULL;
        uint32_t inherit = ok ? (*p)->inherit : 0;
        if (ok)
            stack = (*p)->stack;
        rl_mutex_unlock(&g_attrs_lock);
        if (!ok)
            return rl_orbis_sce_error(RL_ORBIS_EINVAL);
        if (inherit == 0)
            rl_orbis_stop("orbis-pthread", "scePthreadCreate: explicit scheduling attributes are not implemented");
    }
    return rl_orbis_sce_error(rl_orbis_thread_spawn(k, stack, name));
}

uint64_t h_scePthreadSelf(rl_orbis_call *k) { return h_pthread_self(k); }
uint64_t h_scePthreadJoin(rl_orbis_call *k) { return rl_orbis_sce_error(k->a[0] ? (int)h_pthread_join(k) : RL_ORBIS_EINVAL); }
uint64_t h_scePthreadDetach(rl_orbis_call *k) { return rl_orbis_sce_error(k->a[0] ? (int)h_pthread_detach(k) : RL_ORBIS_EINVAL); }
uint64_t h_scePthreadGetname(rl_orbis_call *k) { return rl_orbis_sce_error(rl_orbis_thread_getname(k->a[0], k->a[1])); }
uint64_t h_scePthreadYield(rl_orbis_call *k) { return h_sched_yield(k); }

uint64_t h_scePthreadCondInit(rl_orbis_call *k)
{
    if (k->a[1])
        rl_orbis_stop("orbis-pthread", "scePthreadCondInit: non-default attributes are not implemented");
    return rl_orbis_sce_error(k->a[0] ? rl_orbis_cond_init(k->a[0]) : RL_ORBIS_EINVAL);
}

uint64_t h_scePthreadCondTimedwait(rl_orbis_call *k) { return rl_orbis_sce_error(rl_orbis_cond_timedwait(k)); }

#define SCE_PTHREAD(name, posix) \
    uint64_t h_scePthread##name(rl_orbis_call *k) { return rl_orbis_sce_error((int)h_pthread_##posix(k)); }

SCE_PTHREAD(MutexattrInit, mutexattr_init)
SCE_PTHREAD(MutexattrSettype, mutexattr_settype)
SCE_PTHREAD(MutexattrDestroy, mutexattr_destroy)
SCE_PTHREAD(MutexInit, mutex_init)
SCE_PTHREAD(MutexDestroy, mutex_destroy)
SCE_PTHREAD(MutexLock, mutex_lock)
SCE_PTHREAD(MutexTrylock, mutex_trylock)
SCE_PTHREAD(MutexUnlock, mutex_unlock)
SCE_PTHREAD(CondDestroy, cond_destroy)
SCE_PTHREAD(CondWait, cond_wait)
SCE_PTHREAD(CondBroadcast, cond_broadcast)
SCE_PTHREAD(CondSignal, cond_signal)
SCE_PTHREAD(RwlockRdlock, rwlock_rdlock)
SCE_PTHREAD(RwlockWrlock, rwlock_wrlock)
SCE_PTHREAD(RwlockUnlock, rwlock_unlock)
