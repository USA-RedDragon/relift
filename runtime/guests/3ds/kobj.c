/**
 * @file kobj.c
 * @brief Kernel objects and the handle table: references, what makes each
 * kind of object ready for a waiting thread and what taking it does, and the
 * wake-up of waiting threads when an object becomes ready (in priority
 * order, the way the Switch layer's kobj.c satisfies its waiters).
 *
 * A handle is gen << 15 | index, with index 1 to 0x7FFF and a generation
 * that changes when a slot is reused, so a closed handle names nothing.
 */
#include "ctr.h"

#include <stdlib.h>

const char *ctr_kind_name(ctr_kind k)
{
    switch (k) {
    case CTR_K_PROCESS:
        return "process";
    case CTR_K_THREAD:
        return "thread";
    case CTR_K_MUTEX:
        return "mutex";
    case CTR_K_SEMAPHORE:
        return "semaphore";
    case CTR_K_EVENT:
        return "event";
    case CTR_K_TIMER:
        return "timer";
    case CTR_K_ARBITER:
        return "address arbiter";
    case CTR_K_MEMBLOCK:
        return "memory block";
    case CTR_K_SESSION:
    case CTR_K_GUEST_CLIENT:
        return "session";
    case CTR_K_GUEST_SERVER:
        return "server session";
    case CTR_K_PORT_CLIENT:
        return "client port";
    case CTR_K_PORT_SERVER:
        return "server port";
    case CTR_K_RESLIMIT:
        return "resource limit";
    }
    return "object";
}

void *ctr_obj_new(ctr_kind kind, size_t size)
{
    ctr_obj *o = calloc(1, size);
    if (!o)
        return NULL;
    o->kind = kind;
    o->refs = 1;
    return o;
}

void ctr_obj_ref(ctr_obj *o) { o->refs++; }

static void mutex_disown(ctr_mutex *m)
{
    ctr_mutex **link = &m->owner->owned_mutexes;
    while (*link != m)
        link = &(*link)->owned_next;
    *link = m->owned_next;
    m->owned_next = NULL;
    m->owner = NULL;
    m->count = 0;
    ctr_mutex_priorities();
}

void ctr_obj_unref(ctr_obj *o)
{
    if (!o || --o->refs)
        return;
    if (o->kind == CTR_K_MUTEX && ((ctr_mutex *)o)->owner)
        mutex_disown((ctr_mutex *)o);
    if (o->drop)
        o->drop(o);
    if (o != &ctr_p.o && o != &ctr_p.reslimit)
        free(o);
}

#define HANDLE_INDEX_MAX 0x7FFFu

uint32_t ctr_handle_add(ctr_obj *o, uint32_t *out)
{
    for (uint32_t i = 1; i < ctr_p.handle_cap; i++) {
        if (!ctr_p.handles[i]) {
            ctr_p.handles[i] = o;
            if (++ctr_p.handle_count > ctr_p.handle_peak)
                ctr_p.handle_peak = ctr_p.handle_count;
            ctr_obj_ref(o);
            *out = (uint32_t)ctr_p.gens[i] << 15 | i;
            return CTR_OK;
        }
    }
    uint32_t cap = ctr_p.handle_cap ? ctr_p.handle_cap * 2u : 64u;
    if (cap > HANDLE_INDEX_MAX + 1u)
        return CTR_OUT_OF_HANDLES;
    ctr_obj **h = realloc(ctr_p.handles, cap * sizeof *h);
    if (!h)
        return CTR_OUT_OF_MEMORY;
    ctr_p.handles = h;
    uint16_t *g = realloc(ctr_p.gens, cap * sizeof *g);
    if (!g)
        return CTR_OUT_OF_MEMORY;
    ctr_p.gens = g;
    for (uint32_t i = ctr_p.handle_cap; i < cap; i++) {
        h[i] = NULL;
        g[i] = 1;
    }
    ctr_p.handle_cap = cap;
    return ctr_handle_add(o, out);
}

ctr_obj *ctr_handle_get(ctr_thread *t, uint32_t h)
{
    if (h == CTR_CUR_THREAD)
        return t ? &t->o : NULL;
    if (h == CTR_CUR_PROCESS)
        return &ctr_p.o;
    uint32_t i = h & HANDLE_INDEX_MAX;
    if (i == 0 || i >= ctr_p.handle_cap || !ctr_p.handles[i] || ctr_p.gens[i] != (h >> 15))
        return NULL;
    return ctr_p.handles[i];
}

void *ctr_handle_kind(ctr_thread *t, uint32_t h, ctr_kind kind)
{
    ctr_obj *o = ctr_handle_get(t, h);
    return o && o->kind == kind ? o : NULL;
}

uint32_t ctr_handle_close(uint32_t h)
{
    if (h == CTR_CUR_THREAD || h == CTR_CUR_PROCESS)
        return CTR_OK;
    uint32_t i = h & HANDLE_INDEX_MAX;
    if (i == 0 || i >= ctr_p.handle_cap || !ctr_p.handles[i] || ctr_p.gens[i] != (h >> 15))
        return CTR_INVALID_HANDLE;
    ctr_obj *o = ctr_p.handles[i];
    if (o->kind == CTR_K_GUEST_CLIENT || o->kind == CTR_K_GUEST_SERVER || o->kind == CTR_K_PORT_SERVER) {
        uint32_t j = 1;
        while (j < ctr_p.handle_cap && (j == i || ctr_p.handles[j] != o))
            j++;
        if (j == ctr_p.handle_cap) {
            if (o->kind == CTR_K_PORT_SERVER)
                ctr_guest_port_close(o);
            else if (!ctr_guest_session_disconnect(o))
                return CTR_INVALID_ADDRESS_STATE;
        }
    }
    ctr_p.handles[i] = NULL;
    ctr_p.handle_count--;
    ctr_p.gens[i] = (uint16_t)(ctr_p.gens[i] + 1u);
    if (!(ctr_p.gens[i] & 0xFFFF))
        ctr_p.gens[i] = 1;
    ctr_obj_unref(o);
    return CTR_OK;
}

bool ctr_release_handles(void)
{
    for (uint32_t i = 1; i < ctr_p.handle_cap; i++) {
        ctr_obj *o = ctr_p.handles[i];
        if (o && (o->kind == CTR_K_GUEST_CLIENT || o->kind == CTR_K_GUEST_SERVER) &&
            !ctr_guest_session_disconnect(o))
            return false;
    }
    for (uint32_t i = 1; i < ctr_p.handle_cap; i++) {
        ctr_obj *o = ctr_p.handles[i];
        if (o && o->kind == CTR_K_PORT_SERVER)
            ctr_guest_port_close(o);
    }
    for (uint32_t i = 1; i < ctr_p.handle_cap; i++)
        ctr_obj_unref(ctr_p.handles[i]);
    free(ctr_p.handles);
    free(ctr_p.gens);
    ctr_p.handles = NULL;
    ctr_p.gens = NULL;
    ctr_p.handle_cap = 0;
    ctr_p.handle_count = 0;
    return true;
}

void ctr_release_wait_refs(ctr_thread *t)
{
    while (t->wait_refs)
        ctr_obj_unref(t->wobj[--t->wait_refs]);
    ctr_obj_unref(t->arb_ref);
    t->arb_ref = NULL;
}

bool ctr_obj_ready(const ctr_obj *o, const ctr_thread *t)
{
    switch (o->kind) {
    case CTR_K_MUTEX: {
        const ctr_mutex *m = (const ctr_mutex *)o;
        return !m->owner || m->owner == t;
    }
    case CTR_K_SEMAPHORE:
        return ((const ctr_semaphore *)o)->count > 0;
    case CTR_K_EVENT:
    case CTR_K_TIMER:
        return ((const ctr_event *)o)->signaled;
    case CTR_K_THREAD:
        return ((const ctr_thread *)o)->state == CTR_TS_DEAD;
    case CTR_K_PROCESS:
        return ctr_p.exited;
    case CTR_K_PORT_SERVER: {
        const ctr_guest_port *p = (const ctr_guest_port *)o;
        return p->pending || !p->peer;
    }
    case CTR_K_GUEST_SERVER: {
        const ctr_guest_session *s = (const ctr_guest_session *)o;
        return !s->peer || (s->request && !s->receiver);
    }
    default:
        return false;
    }
}

void ctr_obj_acquire(ctr_obj *o, ctr_thread *t)
{
    switch (o->kind) {
    case CTR_K_MUTEX: {
        ctr_mutex *m = (ctr_mutex *)o;
        if (!m->owner) {
            m->owner = t;
            m->owned_next = t->owned_mutexes;
            t->owned_mutexes = m;
            ctr_mutex_priorities();
        }
        m->count++;
        break;
    }
    case CTR_K_SEMAPHORE:
        ((ctr_semaphore *)o)->count--;
        break;
    case CTR_K_EVENT:
    case CTR_K_TIMER: {
        ctr_event *e = (ctr_event *)o;
        if (e->reset == CTR_RESET_ONESHOT || (o->kind == CTR_K_TIMER && e->reset == CTR_RESET_PULSE))
            e->signaled = false;
        break;
    }
    default:
        break;
    }
}

static void mutex_unlock(ctr_mutex *m)
{
    mutex_disown(m);
    ctr_obj_signaled(&m->o);
}

void ctr_mutex_release(ctr_mutex *m)
{
    if (m->count > 1)
        m->count--;
    else
        mutex_unlock(m);
}

void ctr_mutex_release_owned(ctr_thread *t)
{
    while (t->owned_mutexes)
        mutex_unlock(t->owned_mutexes);
}

static bool waits_on(const ctr_thread *t, const ctr_obj *o)
{
    for (int32_t i = 0; i < t->wn; i++)
        if (t->wobj[i] == o)
            return true;
    return false;
}

/** @brief Satisfies t's wait when it can now end; true when it did. */
static bool try_satisfy(ctr_thread *t)
{
    if (t->wall) {
        for (int32_t i = 0; i < t->wn; i++)
            if (!ctr_obj_ready(t->wobj[i], t))
                return false;
        for (int32_t i = 0; i < t->wn; i++)
            ctr_obj_acquire(t->wobj[i], t);
        ctr_wake(t, CTR_OK, 0);
        return true;
    }
    for (int32_t i = 0; i < t->wn; i++) {
        if (ctr_obj_ready(t->wobj[i], t)) {
            ctr_obj_acquire(t->wobj[i], t);
            ctr_wake(t, CTR_OK, i);
            return true;
        }
    }
    return false;
}

void ctr_obj_signaled(ctr_obj *o)
{
    for (;;) {
        ctr_thread *best = NULL;
        for (ctr_thread *t = ctr_p.threads; t; t = t->next) {
            if (t->state != CTR_TS_WAITING || t->wdone || !waits_on(t, o))
                continue;
            if (!best || t->prio < best->prio || (t->prio == best->prio && t->seq < best->seq)) {
                bool ready = true;
                if (t->wall)
                    for (int32_t i = 0; i < t->wn && ready; i++)
                        ready = ctr_obj_ready(t->wobj[i], t);
                else
                    ready = ctr_obj_ready(o, t);
                if (ready)
                    best = t;
            }
        }
        if (!best || !try_satisfy(best))
            break;
    }
    if (o->kind == CTR_K_EVENT || o->kind == CTR_K_TIMER) {
        ctr_event *e = (ctr_event *)o;
        if (e->reset == CTR_RESET_PULSE)
            e->signaled = false;
    }
}
