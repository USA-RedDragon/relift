/** @file equeue.c
 * @brief Orbis libkernel queues and notifications from runtime event producers.
 * The fixed-width guest record follows the Orbis SDK ABI and FreeBSD 9 kevent layout.
 */
#include "equeue.h"
#include "hle_handlers.h"
#include "orbis_int.h"
#include "relift/mutex.h"

#include <stdlib.h>

enum { EQUEUE_EVENT_SIZE = 32, AGC_FILTER = -14 };

typedef struct equeue_event {
    uint64_t ident, userdata;
    int64_t data;
    uint32_t fflags;
    int16_t filter;
    uint16_t flags;
    bool ready;
    struct equeue_event *next, *ready_next;
} equeue_event;

typedef struct equeue {
    uint64_t handle;
    char name[256];
    equeue_event *events, *ready_head, *ready_tail;
    struct equeue *next;
} equeue;

static rl_mutex g_lock = RL_MUTEX_INIT;
static rl_cond g_changed = RL_COND_INIT;
static equeue *g_queues;
static uint64_t g_next_handle = 1;

static equeue **queue_link(uint64_t handle)
{
    equeue **q = &g_queues;
    while (*q && (*q)->handle != handle)
        q = &(*q)->next;
    return q;
}

static equeue_event **event_link(equeue *q, int16_t filter, uint64_t ident)
{
    equeue_event **e = &q->events;
    while (*e && ((*e)->filter != filter || (*e)->ident != ident))
        e = &(*e)->next;
    return e;
}

static void queue_free(equeue *q)
{
    while (q->events) {
        equeue_event *e = q->events;
        q->events = e->next;
        free(e);
    }
    free(q);
}

void rl_orbis_equeue_reset(void)
{
    rl_mutex_lock(&g_lock);
    while (g_queues) {
        equeue *q = g_queues;
        g_queues = q->next;
        queue_free(q);
    }
    rl_cond_broadcast(&g_changed);
    rl_mutex_unlock(&g_lock);
}

int rl_orbis_equeue_register(uint64_t queue, int16_t filter, uint64_t ident, uint64_t userdata)
{
    return rl_orbis_equeue_register_flags(queue, filter, ident, 0, userdata);
}

int rl_orbis_equeue_register_flags(uint64_t queue, int16_t filter, uint64_t ident, uint16_t flags, uint64_t userdata)
{
    int error = RL_ORBIS_EBADF;
    rl_mutex_lock(&g_lock);
    equeue *q = *queue_link(queue);
    if (q) {
        equeue_event **slot = event_link(q, filter, ident);
        if (!*slot)
            *slot = calloc(1, sizeof **slot);
        if (*slot) {
            (*slot)->ident = ident;
            (*slot)->filter = filter;
            (*slot)->flags = flags;
            (*slot)->userdata = userdata;
            error = 0;
        } else {
            error = RL_ORBIS_ENOMEM;
        }
    }
    rl_mutex_unlock(&g_lock);
    return error;
}

int rl_orbis_equeue_unregister(uint64_t queue, int16_t filter, uint64_t ident)
{
    int error = RL_ORBIS_EBADF;
    rl_mutex_lock(&g_lock);
    equeue *q = *queue_link(queue);
    if (q) {
        equeue_event **slot = event_link(q, filter, ident), *e = *slot;
        error = RL_ORBIS_ENOENT;
        if (e) {
            if (e->ready) {
                equeue_event **ready = &q->ready_head, *prev = NULL;
                while (*ready != e) {
                    prev = *ready;
                    ready = &prev->ready_next;
                }
                *ready = e->ready_next;
                if (q->ready_tail == e)
                    q->ready_tail = prev;
            }
            *slot = e->next;
            free(e);
            error = 0;
        }
    }
    rl_mutex_unlock(&g_lock);
    return error;
}

bool rl_orbis_equeue_trigger(uint64_t queue, int16_t filter, uint64_t ident, uint32_t fflags, int64_t data)
{
    rl_mutex_lock(&g_lock);
    equeue *q = *queue_link(queue);
    equeue_event *e = q ? *event_link(q, filter, ident) : NULL;
    bool found = e != NULL;
    if (e) {
        e->fflags = fflags;
        e->data = data;
        if (!e->ready) {
            e->ready = true;
            if (q->ready_tail)
                q->ready_tail->ready_next = e;
            else
                q->ready_head = e;
            q->ready_tail = e;
            rl_cond_broadcast(&g_changed);
        }
    }
    rl_mutex_unlock(&g_lock);
    return found;
}

static equeue *agc_queue_locked(void)
{
    for (equeue *q = g_queues; q; q = q->next)
        if (*event_link(q, AGC_FILTER, 0))
            return q;
    return NULL;
}

uint64_t h_sceAgcDriverAddEqEvent(rl_orbis_call *k)
{
    const char *name = "sceAgcDriverAddEqEvent";
    if (!rl_orbis_local_control(name))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unverified event registration ABI");
    if (k->a[1] || k->a[2] > UINT32_MAX)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported event id or userdata width");
    rl_mutex_lock(&g_lock);
    equeue *q = *queue_link(k->a[0]);
    const char *why = NULL;
    if (!q)
        why = "unknown event queue";
    else if (agc_queue_locked())
        why = "event already registered";
    else {
        equeue_event *e = calloc(1, sizeof *e);
        if (!e)
            why = "cannot allocate event registration";
        else {
            e->filter = AGC_FILTER;
            e->flags = 0x20;
            e->userdata = k->a[2];
            e->next = q->events;
            q->events = e;
        }
    }
    rl_mutex_unlock(&g_lock);
    if (why)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, why);
    return 0;
}

bool rl_orbis_agc_eop_event(void)
{
    rl_mutex_lock(&g_lock);
    equeue *q = agc_queue_locked();
    uint64_t queue = q ? q->handle : 0;
    rl_mutex_unlock(&g_lock);
    return queue && rl_orbis_equeue_trigger(queue, AGC_FILTER, 0, 0, 0xff00);
}

uint64_t h_sceKernelCreateEqueue(rl_orbis_call *k)
{
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], 8, RL_VM_W))
        return rl_orbis_sce_error(RL_ORBIS_EFAULT);
    equeue *q = calloc(1, sizeof *q);
    if (!q)
        return rl_orbis_sce_error(RL_ORBIS_ENOMEM);
    for (size_t i = 0; ; ++i) {
        if (i == sizeof q->name) {
            free(q);
            return rl_orbis_sce_error(RL_ORBIS_ENAMETOOLONG);
        }
        uint64_t addr = k->a[1] + i;
        if (!k->a[1] || addr < k->a[1] || !rl_orbis_guest_accessible(addr, 1, RL_VM_R) || !rl_orbis_read(addr, &q->name[i], 1)) {
            free(q);
            return rl_orbis_sce_error(RL_ORBIS_EFAULT);
        }
        if (!q->name[i])
            break;
    }
    rl_mutex_lock(&g_lock);
    int error = 0;
    if (!g_next_handle) {
        error = RL_ORBIS_EMFILE;
    } else {
        q->handle = g_next_handle++;
        uint8_t handle[8];
        rl_st64(handle, 0, q->handle);
        if (rl_orbis_write(k->a[0], handle, sizeof handle)) {
            q->next = g_queues;
            g_queues = q;
        } else {
            error = RL_ORBIS_EFAULT;
        }
    }
    rl_mutex_unlock(&g_lock);
    if (error)
        free(q);
    return rl_orbis_sce_error(error);
}

uint64_t h_sceKernelDeleteEqueue(rl_orbis_call *k)
{
    rl_mutex_lock(&g_lock);
    equeue **slot = queue_link(k->a[0]), *q = *slot;
    bool found = q != NULL;
    if (q) {
        *slot = q->next;
        queue_free(q);
        rl_cond_broadcast(&g_changed);
    }
    rl_mutex_unlock(&g_lock);
    return rl_orbis_sce_error(found ? 0 : RL_ORBIS_EBADF);
}

static int copy_ready(equeue *q, uint64_t addr, unsigned limit, uint64_t out)
{
    uint32_t count = 0;
    equeue_event *e = q->ready_head;
    while (e && count < limit) {
        uint8_t record[EQUEUE_EVENT_SIZE];
        rl_st64(record, 0, e->ident);
        rl_st16(record, 8, (uint16_t)e->filter);
        rl_st16(record, 10, e->flags);
        rl_st32(record, 12, e->fflags);
        rl_st64(record, 16, (uint64_t)e->data);
        rl_st64(record, 24, e->userdata);
        if (!rl_orbis_write(addr + (uint64_t)count * sizeof record, record, sizeof record))
            return RL_ORBIS_EFAULT;
        ++count;
        e = e->ready_next;
    }
    uint8_t n[4];
    rl_st32(n, 0, count);
    if (!rl_orbis_write(out, n, sizeof n))
        return RL_ORBIS_EFAULT;
    while (q->ready_head != e) {
        equeue_event *done = q->ready_head;
        q->ready_head = done->ready_next;
        done->ready_next = NULL;
        done->ready = false;
    }
    if (!e)
        q->ready_tail = NULL;
    return count ? 0 : RL_ORBIS_ETIMEDOUT;
}

uint64_t h_sceKernelWaitEqueue(rl_orbis_call *k)
{
    uint64_t queue = k->a[0], events = k->a[1], out = k->a[3], timeout = k->a[4];
    uint32_t count = (uint32_t)k->a[2];
    if (!count || count > INT32_MAX)
        return rl_orbis_sce_error(RL_ORBIS_EINVAL);
    uint64_t bytes = (uint64_t)count * EQUEUE_EVENT_SIZE;
    if (!events || !out || !rl_orbis_guest_accessible(events, bytes, RL_VM_W) || !rl_orbis_guest_accessible(out, 4, RL_VM_W))
        return rl_orbis_sce_error(RL_ORBIS_EFAULT);
    uint64_t deadline = 0;
    if (timeout) {
        uint8_t n[4];
        if (!rl_orbis_guest_accessible(timeout, sizeof n, RL_VM_R) || !rl_orbis_read(timeout, n, sizeof n))
            return rl_orbis_sce_error(RL_ORBIS_EFAULT);
        deadline = rl_clock_ns() + (uint64_t)rl_ld32(n, 0) * 1000;
    }

    int error;
    bool blocked = false;
    rl_mutex_lock(&g_lock);
    for (;;) {
        equeue *q = *queue_link(queue);
        if (!q) {
            error = RL_ORBIS_EBADF;
            break;
        }
        uint64_t now = timeout ? rl_clock_ns() : 0;
        if (q->ready_head || (timeout && now >= deadline)) {
            error = rl_orbis_guest_accessible(events, bytes, RL_VM_W) && rl_orbis_guest_accessible(out, 4, RL_VM_W)
                ? copy_ready(q, events, count, out) : RL_ORBIS_EFAULT;
            break;
        }
        if (!blocked) {
            rl_orbis_wait_begin("event-queue", queue);
            blocked = true;
        }
        rl_cond_wait(&g_changed, &g_lock, timeout ? (int64_t)(deadline - now) : -1);
    }
    if (blocked)
        rl_orbis_wait_end();
    rl_mutex_unlock(&g_lock);
    return rl_orbis_sce_error(error);
}
