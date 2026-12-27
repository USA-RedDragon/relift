#include "orbis_int.h"
#include "hle_handlers.h"
#include <relift/mutex.h>
#include <stdlib.h>

enum { SCHED_EXPLICIT = 0, SCHED_OTHER_GUEST = 2, SCHED_RR_GUEST = 3 };

typedef struct thread_attr {
    struct thread_attr *next;
    uint64_t handle;
    uint64_t stack, stack_addr, guard;
    uint32_t detached;
    rl_orbis_sched sched;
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
    *a = (thread_attr){ .handle = ++g_next_attr, .stack = 2u << 20, .guard = RL_ORBIS_PAGE,
        .sched = { RL_ORBIS_PRIO_DEFAULT, RL_ORBIS_SCHED_FIFO, 0 }, .inherit = RL_ORBIS_SCHED_INHERIT };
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

uint64_t h_scePthreadAttrSetguardsize(rl_orbis_call *k)
{
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->guard = k->a[1];
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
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
    if (priority < RL_ORBIS_PRIO_MIN || priority > RL_ORBIS_PRIO_MAX)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->sched.priority = priority;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
}

uint64_t h_scePthreadAttrGetschedparam(rl_orbis_call *k)
{
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    int rc = !p || !k->a[1] ? RL_ORBIS_EINVAL : rl_orbis_write(k->a[1], &(*p)->sched.priority, sizeof (*p)->sched.priority) ? 0 : RL_ORBIS_EFAULT;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(rc);
}

uint64_t h_scePthreadAttrSetinheritsched(rl_orbis_call *k)
{
    uint32_t inherit = (uint32_t)k->a[1];
    if (inherit != SCHED_EXPLICIT && inherit != RL_ORBIS_SCHED_INHERIT)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->inherit = inherit;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
}

uint64_t h_scePthreadAttrGet(rl_orbis_call *k)
{
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[1]);
    rl_orbis_thread_attrs info;
    int e = p ? rl_orbis_thread_attrs_get(k->a[0], &info) : RL_ORBIS_EINVAL;
    if (!e) {
        (*p)->sched = info.sched;
        (*p)->stack = info.stack_size;
        (*p)->guard = info.guard_size;
        (*p)->stack_addr = info.stack_addr;
        (*p)->inherit = info.inherit;
        (*p)->detached = info.detached;
    }
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(e);
}

enum attr_field { ATTR_INHERIT, ATTR_POLICY, ATTR_MASK, ATTR_STACK_ADDR, ATTR_STACK_SIZE, ATTR_DETACHED };

static uint64_t get_attr_field(rl_orbis_call *k, enum attr_field field)
{
    uint32_t scalar = 0;
    uint64_t mask = 0;
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    bool valid = p && k->a[1];
    if (valid) {
        scalar = field == ATTR_POLICY ? (*p)->sched.policy : (*p)->inherit;
        if (field == ATTR_DETACHED)
            scalar = (*p)->detached;
        mask = (*p)->sched.affinity ? (*p)->sched.affinity : RL_ORBIS_CPUMASK;
        if (field == ATTR_STACK_ADDR)
            mask = (*p)->stack_addr;
        if (field == ATTR_STACK_SIZE)
            mask = (*p)->stack;
    }
    rl_mutex_unlock(&g_attrs_lock);
    if (!valid)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    bool wide = field == ATTR_MASK || field == ATTR_STACK_ADDR || field == ATTR_STACK_SIZE;
    size_t n = wide ? sizeof mask : sizeof scalar;
    const void *value = wide ? (const void *)&mask : (const void *)&scalar;
    bool written = rl_orbis_guest_accessible(k->a[1], n, RL_VM_W) && rl_orbis_write(k->a[1], value, n);
    return rl_orbis_sce_error(written ? 0 : RL_ORBIS_EFAULT);
}

uint64_t h_scePthreadAttrGetinheritsched(rl_orbis_call *k) { return get_attr_field(k, ATTR_INHERIT); }
uint64_t h_scePthreadAttrGetschedpolicy(rl_orbis_call *k) { return get_attr_field(k, ATTR_POLICY); }
uint64_t h_scePthreadAttrGetaffinity(rl_orbis_call *k) { return get_attr_field(k, ATTR_MASK); }
uint64_t h_scePthreadAttrGetstackaddr(rl_orbis_call *k) { return get_attr_field(k, ATTR_STACK_ADDR); }
uint64_t h_scePthreadAttrGetdetachstate(rl_orbis_call *k) { return get_attr_field(k, ATTR_DETACHED); }
uint64_t h_scePthreadAttrGetstacksize(rl_orbis_call *k) { return get_attr_field(k, ATTR_STACK_SIZE); }

uint64_t h_scePthreadAttrSetdetachstate(rl_orbis_call *k)
{
    uint32_t state = (uint32_t)k->a[1];
    if (state > 1)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    bool found = p != NULL;
    if (found)
        (*p)->detached = state;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(found ? 0 : RL_ORBIS_EINVAL);
}

static bool sched_policy_valid(uint32_t policy)
{
    return policy == RL_ORBIS_SCHED_FIFO || policy == SCHED_OTHER_GUEST || policy == SCHED_RR_GUEST;
}

uint64_t h_scePthreadAttrSetschedpolicy(rl_orbis_call *k)
{
    uint32_t policy = (uint32_t)k->a[1];
    if (!sched_policy_valid(policy))
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->sched.policy = policy;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
}

uint64_t h_scePthreadAttrSetaffinity(rl_orbis_call *k)
{
    uint64_t mask = k->a[1];
    if (!mask || (mask & ~RL_ORBIS_CPUMASK))
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    rl_mutex_lock(&g_attrs_lock);
    thread_attr **p = attr_slot(k->a[0]);
    if (p)
        (*p)->sched.affinity = mask;
    rl_mutex_unlock(&g_attrs_lock);
    return rl_orbis_sce_error(p ? 0 : RL_ORBIS_EINVAL);
}

static uint64_t get_thread_sched(rl_orbis_call *k, bool affinity)
{
    rl_orbis_sched sched;
    int error = rl_orbis_thread_sched_get(k->a[0], &sched);
    if (error)
        return rl_orbis_sce_error(error);
    if (!k->a[1])
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    bool ok = affinity ? rl_orbis_write(k->a[1], &sched.affinity, sizeof sched.affinity) :
        rl_orbis_write(k->a[1], &sched.priority, sizeof sched.priority);
    return rl_orbis_sce_error(ok ? 0 : RL_ORBIS_EFAULT);
}

uint64_t h_scePthreadGetprio(rl_orbis_call *k) { return get_thread_sched(k, false); }
uint64_t h_scePthreadGetaffinity(rl_orbis_call *k) { return get_thread_sched(k, true); }
uint64_t h_scePthreadSetprio(rl_orbis_call *k) { return rl_orbis_sce_error(rl_orbis_thread_sched_setprio(k->a[0], (int32_t)k->a[1])); }
uint64_t h_scePthreadSetaffinity(rl_orbis_call *k) { return rl_orbis_sce_error(rl_orbis_thread_sched_setaffinity(k->a[0], k->a[1])); }

uint64_t h_pthread_getschedparam(rl_orbis_call *k)
{
    uint64_t policy_out = k->a[1], param_out = k->a[2];
    if (!policy_out || !param_out)
        return RL_ORBIS_EINVAL;
    if (!k->a[0])
        return RL_ORBIS_ESRCH;
    rl_orbis_thread_attrs info;
    int error = rl_orbis_thread_attrs_get(k->a[0], &info);
    if (error)
        return error;
    if (!rl_orbis_guest_accessible(policy_out, sizeof info.sched.policy, RL_VM_W) ||
        !rl_orbis_guest_accessible(param_out, sizeof info.sched.priority, RL_VM_W) ||
        !rl_orbis_write(policy_out, &info.sched.policy, sizeof info.sched.policy) ||
        !rl_orbis_write(param_out, &info.sched.priority, sizeof info.sched.priority))
        return RL_ORBIS_EFAULT;
    return 0;
}

uint64_t h_pthread_setschedparam(rl_orbis_call *k)
{
    uint32_t policy = (uint32_t)k->a[1];
    uint64_t param_in = k->a[2];
    if (!param_in || !sched_policy_valid(policy))
        return RL_ORBIS_EINVAL;
    int32_t priority;
    if (!rl_orbis_guest_accessible(param_in, sizeof priority, RL_VM_R) ||
        !rl_orbis_read(param_in, &priority, sizeof priority))
        return RL_ORBIS_EFAULT;
    return rl_orbis_thread_sched_set(k->a[0], policy, priority);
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
    thread_attr attr = { .stack = 2u << 20, .guard = RL_ORBIS_PAGE, .inherit = RL_ORBIS_SCHED_INHERIT };
    if (k->a[1]) {
        rl_mutex_lock(&g_attrs_lock);
        thread_attr **p = attr_slot(k->a[1]);
        bool ok = p != NULL;
        if (ok)
            attr = **p;
        rl_mutex_unlock(&g_attrs_lock);
        if (!ok)
            return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    }
    rl_orbis_sched parent = { RL_ORBIS_PRIO_DEFAULT, RL_ORBIS_SCHED_FIFO, RL_ORBIS_CPUMASK };
    rl_orbis_thread *self = rl_orbis_self();
    if (self)
        (void)rl_orbis_thread_sched_get(rl_orbis_thread_handle(self), &parent);
    rl_orbis_sched sched = attr.inherit == RL_ORBIS_SCHED_INHERIT ? parent : attr.sched;
    if (attr.sched.affinity)
        sched.affinity = attr.sched.affinity;
    else
        sched.affinity = parent.affinity;
    if (attr.stack_addr)
        rl_orbis_stop("orbis-pthread", "scePthreadCreate: cannot reuse a running thread's stack");
    rl_orbis_thread_attrs launch = { .sched = sched, .stack_size = attr.stack, .guard_size = attr.guard,
                                   .inherit = attr.inherit, .detached = attr.detached };
    return rl_orbis_sce_error(rl_orbis_thread_spawn(k, launch, name));
}

uint64_t h_scePthreadExit(rl_orbis_call *k)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t || t->is_main)
        rl_orbis_stop("orbis-pthread", "scePthreadExit: main-thread exit is not supported");
    k->c->r[RL_X64_RAX] = k->a[0];
    (void)rl_pend_exit_thread(k->c);
    k->leave = true;
    return 0;
}

uint64_t h_scePthreadSelf(rl_orbis_call *k) { return h_pthread_self(k); }
uint64_t h_scePthreadEqual(rl_orbis_call *k) { return h_pthread_equal(k); }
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

uint64_t h_scePthreadMutexTimedlock(rl_orbis_call *k)
{
    return rl_orbis_sce_error(rl_orbis_mutex_timedlock(k->a[0], (uint32_t)k->a[1]));
}

uint64_t h_scePthreadRwlockTimedrdlock(rl_orbis_call *k)
{
    return rl_orbis_sce_error(rl_orbis_rwlock_timedlock(k->a[0], false, (uint32_t)k->a[1]));
}

uint64_t h_scePthreadRwlockTimedwrlock(rl_orbis_call *k)
{
    return rl_orbis_sce_error(rl_orbis_rwlock_timedlock(k->a[0], true, (uint32_t)k->a[1]));
}

uint64_t h_scePthreadRwlockInit(rl_orbis_call *k)
{
    if (k->a[1])
        rl_orbis_stop_import_args(k->a, "orbis-pthread", "scePthreadRwlockInit", "non-default attributes are not verified");
    return rl_orbis_sce_error(rl_orbis_rwlock_init(k->a[0]));
}

uint64_t h_scePthreadRwlockDestroy(rl_orbis_call *k) { return rl_orbis_sce_error(rl_orbis_rwlock_destroy(k->a[0])); }
uint64_t h_scePthreadRwlockTryrdlock(rl_orbis_call *k) { return rl_orbis_sce_error(rl_orbis_rwlock_try(k->a[0], false)); }
uint64_t h_scePthreadRwlockTrywrlock(rl_orbis_call *k) { return rl_orbis_sce_error(rl_orbis_rwlock_try(k->a[0], true)); }
