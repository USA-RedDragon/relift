/**
 * @file kernel_sync.c
 * @brief Private Orbis event flags and counting semaphores, served by libkernel.
 *
 * PS5 FW 13.60 console observations: orezraey gists 4b6fd7fe96808654dae5037e64ccadcd
 * (flag waits, FIFO clears, errors), fd624af14b7bcba87244e5463da6c578 (flag names and
 * attributes), and 5eca7020f92d8444b26fe6f6b94762ea (semaphore ABI and count checks).
 * Private objects do not publish their names. Priority and shared objects need
 * separate guest scheduler and namespace support; they are not emulated as FIFO.
 */
#include "hle_handlers.h"
#include "orbis_int.h"
#include <relift/mutex.h>

#include <stdlib.h>

enum sync_type { EVENT_FLAG, SEMAPHORE };
enum {
    ATTR_FIFO = 1, ATTR_PRIORITY = 2, ATTR_SINGLE = 0x10, ATTR_MULTI = 0x20, ATTR_SHARED = 0x100,
    WAIT_AND = 1, WAIT_OR = 2, CLEAR_ALL = 0x10, CLEAR_PATTERN = 0x20,
    WAIT_PENDING = -1
};

typedef struct sync_waiter {
    struct sync_waiter *next;
    rl_cond ready;
    uint64_t need, snapshot;
    uint32_t mode;
    int error;
    bool retired;
} sync_waiter;

typedef struct sync_object {
    struct sync_object *next;
    sync_waiter *head, **end;
    enum sync_type type;
    uint64_t id, value, max;
    bool multi;
} sync_object;

static rl_mutex g_lock = RL_MUTEX_INIT;
static sync_object *g_objects;
static uint64_t g_next_id = 8;

static bool write_user(uint64_t addr, const void *src, size_t n)
{
    return addr && rl_orbis_guest_accessible(addr, n, RL_VM_W) && rl_orbis_write(addr, src, n);
}

static int validate_name(uint64_t name)
{
    if (!name)
        return RL_ORBIS_EINVAL;
    for (unsigned i = 0; i < 32; ++i) {
        uint8_t c;
        if (!rl_orbis_guest_accessible(name + i, 1, RL_VM_R) || !rl_orbis_read(name + i, &c, 1))
            return RL_ORBIS_EFAULT;
        if (!c)
            return 0;
    }
    return RL_ORBIS_ENAMETOOLONG;
}

static uint64_t create(rl_orbis_call *k, enum sync_type type, uint64_t initial, uint64_t max)
{
    const char *api = type == EVENT_FLAG ? "sceKernelCreateEventFlag" : "sceKernelCreateSema";
    uint32_t attr = (uint32_t)k->a[2];
    uint32_t policy = attr & (ATTR_FIFO | ATTR_PRIORITY);
    uint32_t sharing = attr & (ATTR_SINGLE | ATTR_MULTI);
    uint32_t allowed = ATTR_FIFO | ATTR_PRIORITY | ATTR_SHARED;
    if (type == EVENT_FLAG)
        allowed |= ATTR_SINGLE | ATTR_MULTI;
    if ((attr & ~allowed) || policy == (ATTR_FIFO | ATTR_PRIORITY) || sharing == (ATTR_SINGLE | ATTR_MULTI))
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    if (policy == ATTR_PRIORITY || (attr & ATTR_SHARED))
        rl_orbis_stop("orbis-sync", "%s: unsupported attribute %#x (priority or shared)", api, attr);
    if (k->a[type == EVENT_FLAG ? 4 : 5])
        rl_orbis_stop("orbis-sync", "%s: unsupported non-null option record", api);
    int error = validate_name(k->a[1]);
    if (error)
        return rl_orbis_sce_error(error);
    sync_object *o = calloc(1, sizeof *o);
    if (!o)
        return rl_orbis_sce_error(RL_ORBIS_ENOMEM);
    o->type = type;
    o->value = initial;
    o->max = max;
    o->end = &o->head;
    o->multi = sharing == ATTR_MULTI;
    rl_mutex_lock(&g_lock);
    if (g_next_id > UINT64_MAX - 8)
        error = RL_ORBIS_ENOMEM;
    else if (!write_user(k->a[0], &g_next_id, sizeof g_next_id))
        error = RL_ORBIS_EFAULT;
    else {
        o->id = g_next_id;
        g_next_id += 8;
        o->next = g_objects;
        g_objects = o;
    }
    rl_mutex_unlock(&g_lock);
    if (error)
        free(o);
    return rl_orbis_sce_error(error);
}

/** All object and waiter list operations hold g_lock. An opaque guest ID is
 * neither a host pointer nor a recycled slot: stale and cross-kind calls miss. */
static sync_object **find(enum sync_type type, uint64_t id)
{
    sync_object **p = &g_objects;
    while (*p && ((*p)->id != id || (*p)->type != type))
        p = &(*p)->next;
    return p;
}

static bool matches(const sync_object *o, const sync_waiter *w)
{
    if (o->type == SEMAPHORE)
        return o->value >= w->need;
    uint64_t bits = o->value & w->need;
    return (w->mode & WAIT_AND) ? bits == w->need : bits != 0;
}

static void consume(sync_object *o, const sync_waiter *w)
{
    if (o->type == SEMAPHORE)
        o->value -= w->need;
    else if (w->mode & CLEAR_ALL)
        o->value = 0;
    else if (w->mode & CLEAR_PATTERN)
        o->value &= ~w->need;
}

static void unlink_waiter(sync_object *o, sync_waiter **p)
{
    *p = (*p)->next;
    if (!*p)
        o->end = p;
}

/** A producer reserves each successful result before waking its thread.
 * A subsequent Poll cannot steal a permit or see bits already cleared. */
static void ready_waiters(sync_object *o)
{
    for (sync_waiter **p = &o->head; *p;) {
        sync_waiter *w = *p;
        if (!matches(o, w)) {
            if (o->type == SEMAPHORE)
                break;
            p = &w->next;
            continue;
        }
        w->snapshot = o->value;
        consume(o, w);
        unlink_waiter(o, p);
        w->error = 0;
        rl_cond_signal(&w->ready);
    }
}

static void destroy(sync_object *o, bool retired)
{
    while (o->head) {
        sync_waiter *w = o->head;
        unlink_waiter(o, &o->head);
        w->retired = retired;
        w->error = RL_ORBIS_EACCES;
        rl_cond_signal(&w->ready);
    }
    free(o);
}

void rl_orbis_kernel_sync_reset(void)
{
    rl_mutex_lock(&g_lock);
    while (g_objects) {
        sync_object *o = g_objects;
        g_objects = o->next;
        destroy(o, true);
    }
    rl_mutex_unlock(&g_lock);
}

static uint64_t delete(enum sync_type type, uint64_t id)
{
    rl_mutex_lock(&g_lock);
    sync_object **p = find(type, id);
    sync_object *o = *p;
    if (!o) {
        rl_mutex_unlock(&g_lock);
        return rl_orbis_sce_error(RL_ORBIS_ESRCH);
    }
    *p = o->next;
    destroy(o, false);
    rl_mutex_unlock(&g_lock);
    return 0;
}

static void park(sync_object *o, sync_waiter *w, bool timed, uint32_t *us)
{
    uint64_t start = timed ? rl_clock_ns() : 0;
    uint64_t budget = (uint64_t)*us * 1000;
    rl_cond_init(&w->ready);
    *o->end = w;
    o->end = &w->next;
    w->error = WAIT_PENDING;
    while (w->error == WAIT_PENDING) {
        uint64_t elapsed = timed ? rl_clock_ns() - start : 0;
        if (timed && elapsed >= budget) {
            sync_waiter **p = &o->head;
            while (*p != w)
                p = &(*p)->next;
            unlink_waiter(o, p);
            w->snapshot = o->value;
            w->error = RL_ORBIS_ETIMEDOUT;
            if (o->type == SEMAPHORE)
                ready_waiters(o);
        } else {
            (void)rl_cond_wait(&w->ready, &g_lock, timed ? (int64_t)(budget - elapsed) : -1);
        }
    }
    if (timed) {
        uint64_t elapsed_us = (rl_clock_ns() - start) / 1000;
        *us = elapsed_us < *us ? *us - (uint32_t)elapsed_us : 0;
    }
    rl_cond_destroy(&w->ready);
}

static uint64_t sync_wait(enum sync_type type, uint64_t id, sync_waiter w, uint64_t out, uint64_t timeout, bool poll)
{
    rl_mutex_lock(&g_lock);
    sync_object *o = *find(type, id);
    int error = 0;
    uint32_t us = 0;
    bool update_time = false;
    if (!o)
        error = RL_ORBIS_ESRCH;
    else if (!w.need || (type == SEMAPHORE && w.need > o->max) ||
             (type == EVENT_FLAG && ((w.mode & (WAIT_AND | WAIT_OR)) == 0 ||
                                    (w.mode & (WAIT_AND | WAIT_OR)) == (WAIT_AND | WAIT_OR) ||
                                    (w.mode & (CLEAR_ALL | CLEAR_PATTERN)) == (CLEAR_ALL | CLEAR_PATTERN))))
        error = RL_ORBIS_EINVAL;
    else if ((out && !rl_orbis_guest_accessible(out, sizeof w.snapshot, RL_VM_W)) ||
             (timeout && (!rl_orbis_guest_accessible(timeout, sizeof us, RL_VM_R | RL_VM_W) || !rl_orbis_read(timeout, &us, sizeof us))))
        error = RL_ORBIS_EFAULT;
    else if (o->head && type == EVENT_FLAG && !o->multi)
        error = RL_ORBIS_EPERM;
    else if ((type == EVENT_FLAG || !o->head) && matches(o, &w)) {
        w.snapshot = o->value;
        consume(o, &w);
    } else if (poll || (timeout && us == 0)) {
        w.snapshot = o->value;
        error = poll ? RL_ORBIS_EBUSY : RL_ORBIS_ETIMEDOUT;
    } else {
        rl_orbis_wait_begin(type == SEMAPHORE ? "semaphore" : "event-flag", id);
        park(o, &w, timeout != 0, &us);
        rl_orbis_wait_end();
        error = w.error;
        update_time = timeout != 0;
    }
    if (!w.retired && out && (error == 0 || error == RL_ORBIS_EBUSY || error == RL_ORBIS_EPERM ||
                error == RL_ORBIS_ETIMEDOUT || error == RL_ORBIS_EACCES) &&
        !write_user(out, &w.snapshot, sizeof w.snapshot))
        error = RL_ORBIS_EFAULT;
    if (!w.retired && update_time && !write_user(timeout, &us, sizeof us))
        error = RL_ORBIS_EFAULT;
    rl_mutex_unlock(&g_lock);
    return rl_orbis_sce_error(error);
}

uint64_t h_sceKernelCreateEventFlag(rl_orbis_call *k) { return create(k, EVENT_FLAG, k->a[3], 0); }
uint64_t h_sceKernelDeleteEventFlag(rl_orbis_call *k) { return delete(EVENT_FLAG, k->a[0]); }
uint64_t h_sceKernelSetEventFlag(rl_orbis_call *k)
{
    rl_mutex_lock(&g_lock);
    sync_object *o = *find(EVENT_FLAG, k->a[0]);
    if (!o) {
        rl_mutex_unlock(&g_lock);
        return rl_orbis_sce_error(RL_ORBIS_ESRCH);
    }
    o->value |= k->a[1];
    ready_waiters(o);
    rl_mutex_unlock(&g_lock);
    return 0;
}

uint64_t h_sceKernelWaitEventFlag(rl_orbis_call *k)
{
    sync_waiter w = { .need = k->a[1], .mode = (uint32_t)k->a[2] };
    return sync_wait(EVENT_FLAG, k->a[0], w, k->a[3], k->a[4], false);
}

uint64_t h_sceKernelPollEventFlag(rl_orbis_call *k)
{
    sync_waiter w = { .need = k->a[1], .mode = (uint32_t)k->a[2] };
    return sync_wait(EVENT_FLAG, k->a[0], w, k->a[3], 0, true);
}

uint64_t h_sceKernelCreateSema(rl_orbis_call *k)
{
    int32_t initial = (int32_t)k->a[3], max = (int32_t)k->a[4];
    if (max <= 0 || initial < 0 || initial > max)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    return create(k, SEMAPHORE, (uint64_t)initial, (uint64_t)max);
}

uint64_t h_sceKernelDeleteSema(rl_orbis_call *k) { return delete(SEMAPHORE, k->a[0]); }
uint64_t h_sceKernelSignalSema(rl_orbis_call *k)
{
    int32_t count = (int32_t)k->a[1];
    rl_mutex_lock(&g_lock);
    sync_object *o = *find(SEMAPHORE, k->a[0]);
    int error = 0;
    if (!o)
        error = RL_ORBIS_ESRCH;
    else if (count <= 0 || (uint64_t)count > o->max - o->value)
        error = RL_ORBIS_EINVAL;
    else {
        o->value += (uint64_t)count;
        ready_waiters(o);
    }
    rl_mutex_unlock(&g_lock);
    return rl_orbis_sce_error(error);
}

uint64_t h_sceKernelWaitSema(rl_orbis_call *k)
{
    sync_waiter w = { .need = (uint64_t)(int32_t)k->a[1] };
    return sync_wait(SEMAPHORE, k->a[0], w, 0, k->a[2], false);
}

uint64_t h_sceKernelPollSema(rl_orbis_call *k)
{
    sync_waiter w = { .need = (uint64_t)(int32_t)k->a[1] };
    return sync_wait(SEMAPHORE, k->a[0], w, 0, 0, true);
}
