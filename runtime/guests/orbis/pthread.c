/**
 * @file pthread.c
 * @brief libkernel's pthread functions over host threads and host locks.
 *
 * A guest mutex, condition variable or read-write lock is one 8-byte word
 * in guest memory (a pointer in libthr). Here the word holds a handle to a
 * host object: zero is a static initializer and makes the object on first
 * use, 1 is libthr's adaptive initializer (a plain mutex), and 2 marks a
 * destroyed object. The functions return the errno value directly, as
 * pthread does, with FreeBSD's numbers (types: ERRORCHECK 1, RECURSIVE 2,
 * NORMAL 3, ADAPTIVE 4; the default is ERRORCHECK).
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <errno.h>
#include <stdlib.h>
#include <time.h>

enum { KIND_MUTEX = 0x4d, KIND_COND = 0x43, KIND_RWLOCK = 0x52, KIND_ATTR = 0x41, HANDLE_DESTROYED = 2 };
enum { TYPE_ERRORCHECK = 1, TYPE_RECURSIVE = 2, TYPE_NORMAL = 3, TYPE_ADAPTIVE = 4 };

typedef struct cond_waiter {
    struct cond_waiter *next;
    pthread_cond_t cv;
    bool notified;
} cond_waiter;

typedef struct object {
    unsigned kind;
    pthread_mutex_t m;
    pthread_cond_t cv;
    int type;
    uint64_t owner;
    uint32_t count;
    cond_waiter *conditions;
    int32_t readers;
    uint32_t waiters;
} object;

static pthread_mutex_t g_reg = PTHREAD_MUTEX_INITIALIZER;
static object **g_objs;
static size_t g_nobjs;
static struct { bool used; uint64_t destructor, generation; } g_keys[RL_ORBIS_KEYS];

static uint64_t handle_of(unsigned kind, size_t idx) { return ((uint64_t)kind << 40) | (idx + 1); }

static object *lookup(uint64_t h, unsigned kind)
{
    if ((h >> 40) != kind || (h & 0xffffffffffull) == 0 || (h & 0xffffffffffull) > g_nobjs)
        return NULL;
    object *o = g_objs[(h & 0xffffffffffull) - 1];
    return o && o->kind == kind ? o : NULL;
}

static object *make(unsigned kind, uint64_t *handle)
{
    object *o = calloc(1, sizeof *o);
    if (!o)
        return NULL;
    o->kind = kind;
    pthread_mutex_init(&o->m, NULL);
    pthread_cond_init(&o->cv, NULL);
    size_t idx = 0;
    while (idx < g_nobjs && g_objs[idx])
        idx++;
    if (idx == g_nobjs) {
        object **n = realloc(g_objs, (g_nobjs + 16) * sizeof *n);
        if (!n) {
            free(o);
            return NULL;
        }
        memset(n + g_nobjs, 0, 16 * sizeof *n);
        g_objs = n;
        g_nobjs += 16;
    }
    g_objs[idx] = o;
    *handle = handle_of(kind, idx);
    return o;
}

static void drop(uint64_t h)
{
    size_t idx = (size_t)(h & 0xffffffffffull) - 1;
    object *o = g_objs[idx];
    g_objs[idx] = NULL;
    pthread_mutex_destroy(&o->m);
    pthread_cond_destroy(&o->cv);
    free(o);
}

/** @brief The object a guest word names, made on first use; *err is an errno value when it is none. */
static object *resolve(uint64_t addr, unsigned kind, int default_type, int *err)
{
    uint64_t h;
    pthread_mutex_lock(&g_reg);
    if (!rl_orbis_read(addr, &h, 8)) {
        pthread_mutex_unlock(&g_reg);
        *err = RL_ORBIS_EFAULT;
        return NULL;
    }
    object *o = NULL;
    if (h == 0 || (h == 1 && kind == KIND_MUTEX)) {
        int type = h == 1 ? TYPE_ADAPTIVE : default_type;
        o = make(kind, &h);
        if (!o) {
            *err = RL_ORBIS_ENOMEM;
        } else if (!rl_orbis_write(addr, &h, 8)) {
            drop(h);
            o = NULL;
            *err = RL_ORBIS_EFAULT;
        } else {
            o->type = type;
        }
    } else {
        o = lookup(h, kind);
        if (!o)
            *err = RL_ORBIS_EINVAL;
    }
    if (o && kind == KIND_RWLOCK)
        pthread_mutex_lock(&o->m);
    pthread_mutex_unlock(&g_reg);
    return o;
}

static uint64_t self_handle(void)
{
    rl_orbis_thread *t = rl_orbis_self();
    return t ? rl_orbis_thread_handle(t) : 0;
}

uint64_t h_pthread_self(rl_orbis_call *k)
{
    (void)k;
    return self_handle();
}

uint64_t h_pthread_equal(rl_orbis_call *k) { return k->a[0] == k->a[1]; }

uint64_t h_pthread_mutexattr_init(rl_orbis_call *k)
{
    uint64_t h;
    pthread_mutex_lock(&g_reg);
    object *o = make(KIND_ATTR, &h);
    if (o)
        o->type = TYPE_ERRORCHECK;
    pthread_mutex_unlock(&g_reg);
    if (!o)
        return RL_ORBIS_ENOMEM;
    return rl_orbis_write(k->a[0], &h, 8) ? 0 : RL_ORBIS_EFAULT;
}

uint64_t h_pthread_mutexattr_destroy(rl_orbis_call *k)
{
    uint64_t h = rl_orbis_ld64(k->a[0]);
    pthread_mutex_lock(&g_reg);
    int rc = 0;
    if (lookup(h, KIND_ATTR)) {
        drop(h);
        uint64_t d = HANDLE_DESTROYED;
        (void)rl_orbis_write(k->a[0], &d, 8);
    } else {
        rc = RL_ORBIS_EINVAL;
    }
    pthread_mutex_unlock(&g_reg);
    return (uint64_t)rc;
}

uint64_t h_pthread_mutexattr_settype(rl_orbis_call *k)
{
    uint64_t h = rl_orbis_ld64(k->a[0]);
    int type = (int)k->a[1];
    pthread_mutex_lock(&g_reg);
    object *o = lookup(h, KIND_ATTR);
    int rc = !o || type < TYPE_ERRORCHECK || type > TYPE_ADAPTIVE ? RL_ORBIS_EINVAL : 0;
    if (!rc)
        o->type = type;
    pthread_mutex_unlock(&g_reg);
    return (uint64_t)rc;
}

uint64_t h_pthread_mutex_init(rl_orbis_call *k)
{
    int type = TYPE_ERRORCHECK;
    if (k->a[1]) {
        uint64_t ah = rl_orbis_ld64(k->a[1]);
        pthread_mutex_lock(&g_reg);
        object *a = lookup(ah, KIND_ATTR);
        if (a)
            type = a->type;
        pthread_mutex_unlock(&g_reg);
        if (!a)
            return RL_ORBIS_EINVAL;
    }
    uint64_t h;
    pthread_mutex_lock(&g_reg);
    object *o = make(KIND_MUTEX, &h);
    if (o)
        o->type = type;
    pthread_mutex_unlock(&g_reg);
    if (!o)
        return RL_ORBIS_ENOMEM;
    return rl_orbis_write(k->a[0], &h, 8) ? 0 : RL_ORBIS_EFAULT;
}

uint64_t h_pthread_mutex_destroy(rl_orbis_call *k)
{
    uint64_t h = rl_orbis_ld64(k->a[0]);
    if (h == 0)
        return 0;
    pthread_mutex_lock(&g_reg);
    object *o = lookup(h, KIND_MUTEX);
    int rc = 0;
    if (!o)
        rc = RL_ORBIS_EINVAL;
    else {
        pthread_mutex_lock(&o->m);
        if (o->owner || o->waiters)
            rc = RL_ORBIS_EBUSY;
        pthread_mutex_unlock(&o->m);
        if (!rc) {
            drop(h);
            uint64_t d = HANDLE_DESTROYED;
            (void)rl_orbis_write(k->a[0], &d, 8);
        }
    }
    pthread_mutex_unlock(&g_reg);
    return (uint64_t)rc;
}

static bool relative_deadline(uint32_t us, struct timespec *until)
{
    if (!timespec_get(until, TIME_UTC))
        return false;
    uint64_t nsec = (uint64_t)until->tv_nsec + (uint64_t)us * 1000;
    until->tv_sec += (time_t)(nsec / 1000000000);
    until->tv_nsec = (long)(nsec % 1000000000);
    return true;
}

static int lock_wait(object *o, const struct timespec *until)
{
    o->waiters++;
    int rc = until ? pthread_cond_timedwait(&o->cv, &o->m, until) : pthread_cond_wait(&o->cv, &o->m);
    o->waiters--;
    return rc == ETIMEDOUT ? RL_ORBIS_ETIMEDOUT : rc ? RL_ORBIS_EINVAL : 0;
}

static int mutex_lock(object *o, uint64_t addr, bool wait, const struct timespec *until)
{
    uint64_t me = self_handle();
    pthread_mutex_lock(&o->m);
    int rc = 0;
    if (o->owner == me) {
        if (o->type == TYPE_RECURSIVE)
            o->count++;
        else if (o->type == TYPE_ERRORCHECK)
            rc = RL_ORBIS_EDEADLK;
        else if (!wait)
            rc = RL_ORBIS_EBUSY;
    }
    if (rc == 0 && !(o->owner == me && o->type == TYPE_RECURSIVE)) {
        bool blocked = wait && o->owner;
        if (blocked)
            rl_orbis_wait_begin("mutex", addr);
        while (o->owner) {
            if (!wait) {
                rc = RL_ORBIS_EBUSY;
                break;
            }
            rc = lock_wait(o, until);
            if (rc && o->owner)
                break;
            rc = 0;
        }
        if (blocked)
            rl_orbis_wait_end();
        if (rc == 0) {
            o->owner = me;
            o->count = 1;
        }
    }
    pthread_mutex_unlock(&o->m);
    return rc;
}

static int mutex_unlock(object *o, uint32_t *depth)
{
    pthread_mutex_lock(&o->m);
    int rc = 0;
    if (o->owner != self_handle() || !o->owner) {
        rc = RL_ORBIS_EPERM;
    } else if (!depth && o->type == TYPE_RECURSIVE && o->count > 1) {
        o->count--;
    } else {
        if (depth)
            *depth = o->count;
        o->owner = 0;
        o->count = 0;
        pthread_cond_signal(&o->cv);
    }
    pthread_mutex_unlock(&o->m);
    return rc;
}

uint64_t h_pthread_mutex_lock(rl_orbis_call *k)
{
    int err = 0;
    object *o = resolve(k->a[0], KIND_MUTEX, TYPE_ERRORCHECK, &err);
    return o ? (uint64_t)mutex_lock(o, k->a[0], true, NULL) : (uint64_t)err;
}

uint64_t h_pthread_mutex_trylock(rl_orbis_call *k)
{
    int err = 0;
    object *o = resolve(k->a[0], KIND_MUTEX, TYPE_ERRORCHECK, &err);
    return o ? (uint64_t)mutex_lock(o, k->a[0], false, NULL) : (uint64_t)err;
}

int rl_orbis_mutex_timedlock(uint64_t addr, uint32_t us)
{
    struct timespec until;
    if (!relative_deadline(us, &until))
        return RL_ORBIS_EINVAL;
    int err = 0;
    object *o = resolve(addr, KIND_MUTEX, TYPE_ERRORCHECK, &err);
    return o ? mutex_lock(o, addr, true, &until) : err;
}

uint64_t h_pthread_mutex_unlock(rl_orbis_call *k)
{
    int err = 0;
    object *o = resolve(k->a[0], KIND_MUTEX, TYPE_ERRORCHECK, &err);
    return o ? (uint64_t)mutex_unlock(o, NULL) : (uint64_t)err;
}

uint64_t h_pthread_cond_destroy(rl_orbis_call *k)
{
    uint64_t h = rl_orbis_ld64(k->a[0]);
    if (h == 0)
        return 0;
    pthread_mutex_lock(&g_reg);
    object *o = lookup(h, KIND_COND);
    int rc = 0;
    if (!o)
        rc = RL_ORBIS_EINVAL;
    else {
        pthread_mutex_lock(&o->m);
        if (o->conditions)
            rc = RL_ORBIS_EBUSY;
        pthread_mutex_unlock(&o->m);
        if (!rc) {
            drop(h);
            uint64_t d = HANDLE_DESTROYED;
            (void)rl_orbis_write(k->a[0], &d, 8);
        }
    }
    pthread_mutex_unlock(&g_reg);
    return (uint64_t)rc;
}

static uint64_t cond_wake(uint64_t addr, bool all)
{
    int err = 0;
    object *o = resolve(addr, KIND_COND, 0, &err);
    if (!o)
        return (uint64_t)err;
    pthread_mutex_lock(&o->m);
    for (cond_waiter *w = o->conditions; w; w = w->next) {
        if (w->notified)
            continue;
        w->notified = true;
        pthread_cond_signal(&w->cv);
        if (!all)
            break;
    }
    pthread_mutex_unlock(&o->m);
    return 0;
}

uint64_t h_pthread_cond_signal(rl_orbis_call *k) { return cond_wake(k->a[0], false); }

uint64_t h_pthread_cond_broadcast(rl_orbis_call *k) { return cond_wake(k->a[0], true); }

int rl_orbis_cond_init(uint64_t addr)
{
    uint64_t h;
    pthread_mutex_lock(&g_reg);
    object *o = make(KIND_COND, &h);
    int err = o ? 0 : RL_ORBIS_ENOMEM;
    if (o && !rl_orbis_write(addr, &h, sizeof h)) {
        drop(h);
        err = RL_ORBIS_EFAULT;
    }
    pthread_mutex_unlock(&g_reg);
    return err;
}

static uint64_t cond_wait(rl_orbis_call *k, bool timed, bool relative)
{
    int err = 0;
    object *c = resolve(k->a[0], KIND_COND, 0, &err);
    if (!c)
        return (uint64_t)err;
    object *m = resolve(k->a[1], KIND_MUTEX, TYPE_ERRORCHECK, &err);
    if (!m)
        return (uint64_t)err;
    struct timespec until = { 0, 0 };
    if (relative) {
        if (!relative_deadline((uint32_t)k->a[2], &until))
            rl_orbis_stop("orbis-pthread", "scePthreadCondTimedwait: no host realtime clock");
    } else if (timed) {
        int64_t ts[2];
        if (!rl_orbis_read(k->a[2], ts, sizeof ts))
            return RL_ORBIS_EFAULT;
        if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
            return RL_ORBIS_EINVAL;
        until.tv_sec = (time_t)ts[0];
        until.tv_nsec = (long)ts[1];
    }
    pthread_mutex_lock(&m->m);
    bool mine = m->owner == self_handle() && m->owner;
    pthread_mutex_unlock(&m->m);
    if (!mine)
        return RL_ORBIS_EPERM;
    cond_waiter waiter = {0};
    if (pthread_cond_init(&waiter.cv, NULL))
        return RL_ORBIS_ENOMEM;
    pthread_mutex_lock(&c->m);
    cond_waiter **slot = &c->conditions;
    while (*slot)
        slot = &(*slot)->next;
    *slot = &waiter;
    uint32_t depth = 1;
    (void)mutex_unlock(m, &depth);
    int rc = 0;
    rl_orbis_wait_begin("condition", k->a[0]);
    while (!waiter.notified && !rc) {
        int r = timed ? pthread_cond_timedwait(&waiter.cv, &c->m, &until) : pthread_cond_wait(&waiter.cv, &c->m);
        if (r && !waiter.notified)
            rc = r == ETIMEDOUT ? RL_ORBIS_ETIMEDOUT : RL_ORBIS_EINVAL;
    }
    rl_orbis_wait_end();
    slot = &c->conditions;
    while (*slot != &waiter)
        slot = &(*slot)->next;
    *slot = waiter.next;
    pthread_mutex_unlock(&c->m);
    pthread_cond_destroy(&waiter.cv);
    (void)mutex_lock(m, k->a[1], true, NULL);
    if (depth > 1) {
        pthread_mutex_lock(&m->m);
        m->count = depth;
        pthread_mutex_unlock(&m->m);
    }
    return (uint64_t)rc;
}

uint64_t h_pthread_cond_wait(rl_orbis_call *k) { return cond_wait(k, false, false); }

uint64_t h_pthread_cond_timedwait(rl_orbis_call *k) { return cond_wait(k, true, false); }

int rl_orbis_cond_timedwait(rl_orbis_call *k) { return (int)cond_wait(k, true, true); }

int rl_orbis_rwlock_init(uint64_t addr)
{
    uint64_t old, h;
    pthread_mutex_lock(&g_reg);
    int rc = 0;
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof old, RL_VM_RW) || !rl_orbis_read(addr, &old, sizeof old))
        rc = RL_ORBIS_EFAULT;
    else if (lookup(old, KIND_RWLOCK))
        rc = RL_ORBIS_EBUSY;
    else if (!make(KIND_RWLOCK, &h))
        rc = RL_ORBIS_ENOMEM;
    else if (!rl_orbis_write(addr, &h, sizeof h)) {
        drop(h);
        rc = RL_ORBIS_EFAULT;
    }
    pthread_mutex_unlock(&g_reg);
    return rc;
}

int rl_orbis_rwlock_destroy(uint64_t addr)
{
    uint64_t h;
    pthread_mutex_lock(&g_reg);
    int rc = 0;
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof h, RL_VM_RW) || !rl_orbis_read(addr, &h, sizeof h)) {
        rc = RL_ORBIS_EFAULT;
    } else if (h) {
        object *o = lookup(h, KIND_RWLOCK);
        if (!o) {
            rc = RL_ORBIS_EINVAL;
        } else {
            pthread_mutex_lock(&o->m);
            if (o->owner || o->readers || o->waiters)
                rc = RL_ORBIS_EBUSY;
            else {
                uint64_t dead = HANDLE_DESTROYED;
                if (!rl_orbis_write(addr, &dead, sizeof dead))
                    rc = RL_ORBIS_EFAULT;
            }
            pthread_mutex_unlock(&o->m);
            if (!rc)
                drop(h);
        }
    }
    pthread_mutex_unlock(&g_reg);
    return rc;
}

static bool rw_busy(const object *o, bool write)
{
    return o->owner || (write && o->readers);
}

static int rw_acquire(uint64_t addr, bool write, bool nonblock, const struct timespec *until)
{
    int rc = 0;
    object *o = resolve(addr, KIND_RWLOCK, 0, &rc);
    if (!o)
        return rc;
    uint64_t me = self_handle();
    if (nonblock && rw_busy(o, write)) {
        rc = RL_ORBIS_EBUSY;
    } else if (o->owner && o->owner == me) {
        rc = RL_ORBIS_EDEADLK;
    } else {
        while (rw_busy(o, write)) {
            rc = lock_wait(o, until);
            if (rc && rw_busy(o, write))
                break;
            rc = 0;
        }
        if (!rc) {
            if (write)
                o->owner = me;
            else if (o->readers == INT32_MAX)
                rc = RL_ORBIS_EAGAIN;
            else
                o->readers++;
        }
    }
    pthread_mutex_unlock(&o->m);
    return rc;
}

int rl_orbis_rwlock_try(uint64_t addr, bool write) { return rw_acquire(addr, write, true, NULL); }

int rl_orbis_rwlock_timedlock(uint64_t addr, bool write, uint32_t us)
{
    struct timespec until;
    if (!relative_deadline(us, &until))
        return RL_ORBIS_EINVAL;
    return rw_acquire(addr, write, false, &until);
}

uint64_t h_pthread_rwlock_rdlock(rl_orbis_call *k) { return (uint64_t)rw_acquire(k->a[0], false, false, NULL); }

uint64_t h_pthread_rwlock_wrlock(rl_orbis_call *k) { return (uint64_t)rw_acquire(k->a[0], true, false, NULL); }

uint64_t h_pthread_rwlock_unlock(rl_orbis_call *k)
{
    int err = 0;
    object *o = resolve(k->a[0], KIND_RWLOCK, 0, &err);
    if (!o)
        return (uint64_t)err;
    int rc = 0;
    if (o->owner && o->owner == self_handle())
        o->owner = 0;
    else if (o->readers > 0 && !o->owner)
        o->readers--;
    else
        rc = RL_ORBIS_EPERM;
    if (rc == 0)
        pthread_cond_broadcast(&o->cv);
    pthread_mutex_unlock(&o->m);
    return (uint64_t)rc;
}

static int key_create(uint64_t out, uint64_t destructor)
{
    pthread_mutex_lock(&g_reg);
    int rc = RL_ORBIS_EAGAIN;
    for (uint32_t i = 0; i < RL_ORBIS_KEYS; i++)
        if (!g_keys[i].used) {
            rc = RL_ORBIS_EFAULT;
            if (rl_orbis_write(out, &i, sizeof i)) {
                g_keys[i].generation++;
                g_keys[i].used = true;
                g_keys[i].destructor = destructor;
                rc = 0;
            }
            break;
        }
    pthread_mutex_unlock(&g_reg);
    return rc;
}

static int key_delete(uint32_t key)
{
    if (key >= RL_ORBIS_KEYS)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_reg);
    bool used = g_keys[key].used;
    g_keys[key].used = false;
    g_keys[key].destructor = 0;
    pthread_mutex_unlock(&g_reg);
    return used ? 0 : RL_ORBIS_EINVAL;
}

static int key_set(uint32_t key, uint64_t value)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t || key >= RL_ORBIS_KEYS)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_reg);
    bool used = g_keys[key].used;
    if (used) {
        t->keys[key].value = value;
        t->keys[key].generation = g_keys[key].generation;
    }
    pthread_mutex_unlock(&g_reg);
    return used ? 0 : RL_ORBIS_EINVAL;
}

static uint64_t key_get(uint32_t key)
{
    rl_orbis_thread *t = rl_orbis_self();
    if (!t || key >= RL_ORBIS_KEYS)
        return 0;
    pthread_mutex_lock(&g_reg);
    uint64_t v = g_keys[key].used && g_keys[key].generation == t->keys[key].generation ? t->keys[key].value : 0;
    pthread_mutex_unlock(&g_reg);
    return v;
}

uint64_t h_pthread_key_create(rl_orbis_call *k) { return (uint64_t)key_create(k->a[0], k->a[1]); }
uint64_t h_pthread_setspecific(rl_orbis_call *k) { return (uint64_t)key_set((uint32_t)k->a[0], k->a[1]); }
uint64_t h_pthread_getspecific(rl_orbis_call *k) { return key_get((uint32_t)k->a[0]); }

uint64_t h_scePthreadKeyCreate(rl_orbis_call *k)
{
    if (!rl_orbis_guest_accessible(k->a[0], sizeof(uint32_t), RL_VM_W))
        return rl_orbis_sce_error(RL_ORBIS_EFAULT);
    return rl_orbis_sce_error(key_create(k->a[0], k->a[1]));
}

uint64_t h_scePthreadKeyDelete(rl_orbis_call *k) { return rl_orbis_sce_error(key_delete((uint32_t)k->a[0])); }
uint64_t h_scePthreadSetspecific(rl_orbis_call *k) { return rl_orbis_sce_error(key_set((uint32_t)k->a[0], k->a[1])); }
uint64_t h_scePthreadGetspecific(rl_orbis_call *k) { return key_get((uint32_t)k->a[0]); }

void rl_orbis_run_key_destructors(rl_ctx *c, rl_orbis_thread *t)
{
    for (int round = 0; round < 4; round++) {
        bool any = false;
        for (uint32_t i = 0; i < RL_ORBIS_KEYS; i++) {
            uint64_t v = t->keys[i].value;
            if (!v)
                continue;
            t->keys[i].value = 0;
            pthread_mutex_lock(&g_reg);
            uint64_t d = g_keys[i].used && g_keys[i].generation == t->keys[i].generation ? g_keys[i].destructor : 0;
            pthread_mutex_unlock(&g_reg);
            if (d) {
                any = true;
                (void)rl_orbis_call_guest(c, d, v, 0, 0);
            }
        }
        if (!any)
            break;
    }
}

static pthread_mutex_t g_once_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_once_cv = PTHREAD_COND_INITIALIZER;

static int once(rl_orbis_call *k, bool ps5)
{
    if (!k->a[1])
        return RL_ORBIS_EINVAL;
    const uint32_t busy = ps5 ? 2 : 1, done = ps5 ? 1 : 2;
    uint32_t state;
    pthread_mutex_lock(&g_once_lock);
    for (;;) {
        if (!rl_orbis_guest_accessible(k->a[0], sizeof state, RL_VM_R) || !rl_orbis_read(k->a[0], &state, sizeof state)) {
            pthread_mutex_unlock(&g_once_lock);
            return RL_ORBIS_EINVAL;
        }
        if (state == done) {
            pthread_mutex_unlock(&g_once_lock);
            return 0;
        }
        if (!state)
            break;
        if (state != busy && (!ps5 || state != 3)) {
            pthread_mutex_unlock(&g_once_lock);
            return RL_ORBIS_EINVAL;
        }
        pthread_cond_wait(&g_once_cv, &g_once_lock);
    }
    if (!rl_orbis_guest_accessible(k->a[0], sizeof state, RL_VM_W) || !rl_orbis_write(k->a[0], &busy, sizeof busy)) {
        pthread_mutex_unlock(&g_once_lock);
        return RL_ORBIS_EINVAL;
    }
    pthread_mutex_unlock(&g_once_lock);
    (void)rl_orbis_call_guest(k->c, k->a[1], 0, 0, 0);
    k->leave = rl_orbis_pending(k->c);
    state = k->leave && ps5 ? 0 : done;
    pthread_mutex_lock(&g_once_lock);
    bool stored = rl_orbis_guest_accessible(k->a[0], sizeof state, RL_VM_W) && rl_orbis_write(k->a[0], &state, sizeof state);
    pthread_cond_broadcast(&g_once_cv);
    pthread_mutex_unlock(&g_once_lock);
    return stored ? 0 : RL_ORBIS_EINVAL;
}

uint64_t h_pthread_once(rl_orbis_call *k) { return (uint64_t)once(k, false); }
uint64_t h_scePthreadOnce(rl_orbis_call *k) { return rl_orbis_sce_error(once(k, true)); }
