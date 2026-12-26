/**
 * @file mach_space.c
 * @brief The task's port name space (mach_ipc.h), following xnu's ipc_right.c, ipc_object.c and mach_port.c: user
 * references pegged at 0xffff, dead names, port sets, make-send counts, guards, the send-once notification a
 * destroyed send-once right sends, and the error each call gives. When a port's receive right goes, every send
 * and send-once right to it becomes a dead name at once (xnu does it lazily at the next look, which no call can
 * tell apart). The answers were checked against the Mac (runtime/tools/macos/ports.c, macOS 26.4.1, Mac14,3).
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mach_vm.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
static SRWLOCK g_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_cond = CONDITION_VARIABLE_INIT;
static void lock(void) { AcquireSRWLockExclusive(&g_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&g_lock); }
static void wake_all(void) { WakeAllConditionVariable(&g_cond); }
static int64_t now_ns(void) { return (int64_t)GetTickCount64() * 1000000; }
static void cond_wait(int64_t deadline)
{
    DWORD ms = INFINITE;
    if (deadline >= 0) {
        int64_t left = deadline - now_ns();
        ms = left <= 0 ? 0 : (DWORD)((left + 999999) / 1000000);
    }
    SleepConditionVariableSRW(&g_cond, &g_lock, ms, 0);
}
#else
#include <pthread.h>
#include <time.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&g_lock); }
static void unlock(void) { pthread_mutex_unlock(&g_lock); }
static void wake_all(void) { pthread_cond_broadcast(&g_cond); }
static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
static void cond_wait(int64_t deadline)
{
    if (deadline < 0) {
        pthread_cond_wait(&g_cond, &g_lock);
        return;
    }
    struct timespec t = { (time_t)(deadline / 1000000000), (long)(deadline % 1000000000) };
    pthread_cond_timedwait(&g_cond, &g_lock, &t);
}
#endif

enum {
    TYPE_MASK = 0x1f0000,
    TYPE_SEND_RIGHTS = MAC_TYPE_SEND | MAC_TYPE_SEND_ONCE,
    TYPE_PORT_RIGHTS = TYPE_SEND_RIGHTS | MAC_TYPE_RECEIVE,
    QLIMIT_DEFAULT = 5,
    QLIMIT_MAX = 1024,
    NOTIFY_SEND_POSSIBLE = 66,
    NOTIFY_PORT_DELETED = 65,
    NOTIFY_PORT_DESTROYED = 69,
    NOTIFY_NO_SENDERS = 70,
    NOTIFY_SEND_ONCE = 71,
    NOTIFY_DEAD_NAME = 72,
    SEND_INVALID_DEST = 0x10000003,
    SEND_TIMED_OUT = 0x10000004,
    SEND_INVALID_REPLY = 0x10000009,
    SEND_INVALID_RIGHT = 0x1000000a,
    SEND_INVALID_MEMORY = 0x1000000c,
    SEND_INVALID_OPTIONS = 0x10000013,
    RCV_INVALID_NAME = 0x10004002,
    RCV_TIMED_OUT = 0x10004003,
    RCV_TOO_LARGE = 0x10004004,
    RCV_PORT_CHANGED = 0x10004006,
    OPT_RCV_LARGE = 0x4,
    OPT_RCV_GUARDED_DESC = 0x1000,
    GUARD_IMMOVABLE_RECEIVE = 1,
    GUARD_UNGUARDED_ON_SEND = 2,
    QLIMIT_KERNEL = 65534,
    MSGT_PORT_RECEIVE = 16,
    MSGT_PORT_SEND = 17,
    MSGT_PORT_SEND_ONCE = 18,
    ENTRIES_MAX = 1 << 20,
    FIRST_FREE = 0x10,
    GEN_FIRST = 3,
    EXC_DESTROY = 1,
    EXC_UNGUARDED = 8,
    EXC_INCORRECT_GUARD = 16,
    EXC_IMMOVABLE = 32,
    STATUS_TEMPOWNER = 0x01,
    STATUS_GUARDED = 0x02,
    STATUS_STRICT_GUARD = 0x04,
    STATUS_IMP_DONATION = 0x08,
    STATUS_GUARD_IMMOVABLE = 0x40,
    MPO_CONTEXT_AS_GUARD = 0x01,
    MPO_QLIMIT = 0x02,
    MPO_TEMPOWNER = 0x04,
    MPO_IMPORTANCE_RECEIVER = 0x08,
    MPO_INSERT_SEND_RIGHT = 0x10,
    MPO_STRICT = 0x20,
    MPO_DENAP_RECEIVER = 0x40,
    MPO_IMMOVABLE_RECEIVE = 0x80,
    MPO_TG_BLOCK_TRACKING = 0x200,
    MPO_OPTIONS_MASK = 0x23ff,
    MPO_TYPE_MASK = 0x1dc00,
    MPO_SERVICE_PORT = 0x400,
    MPO_CONNECTION_PORT = 0x800,
    MPO_REPLY_PORT = 0x1000,
    MPO_WEAK_REPLY_PORT = 0x4000,
    MPO_NOTIFICATION_PORT = 0x4400,
    MPO_EXCEPTION_PORT = 0x8000,
    MPO_CONNECTION_PORT_WITH_PORT_ARRAY = 0x10000,
    MPG_STRICT = 0x01,
    MPG_IMMOVABLE_RECEIVE = 0x02,
    FLAVOR_LIMITS = 1,
    FLAVOR_RECEIVE_STATUS = 2,
    FLAVOR_DNREQUESTS_SIZE = 3,
    FLAVOR_TEMPOWNER = 4,
    FLAVOR_IMPORTANCE_RECEIVER = 5,
    FLAVOR_DENAP_RECEIVER = 6,
    FLAVOR_INFO_EXT = 7,
    FLAVOR_GUARD_INFO = 8,
    COUNT_GUARD_INFO = 2,
    FLAVOR_SERVICE_THROTTLED = 9,
    COUNT_STATUS = 10,
    COUNT_INFO_EXT = 17,
    MIG_REPLY_MISMATCH = -301,
    MIG_SERVER_DIED = -308,
};

/** @brief A message queued on a port: the destination right it came with (the port and 17 or 18), the message and the
 * rights it carries (mach_ipc.h), whether the kernel sent it, and its place in the order every message was queued in
 * (a port set hands out the oldest first). */
typedef struct kmsg {
    struct kmsg *next;
    uint64_t stamp;
    uint32_t dest;
    uint32_t dest_type;
    bool kernel;
    bool timer;
    mac_msg m;
} kmsg;

typedef struct port {
    bool used;
    bool active;
    bool in_space;
    bool guarded;
    bool strict;
    bool immovable;
    bool impdonation;
    bool tempowner;
    bool special_reply;
    mac_ko ko;
    uint64_t kobj;
    uint32_t rname;
    uint32_t sname;
    uint32_t srights;
    uint32_t sorights;
    uint32_t mscount;
    uint32_t seqno;
    uint32_t qlimit;
    uint32_t msgcount;
    uint32_t refs;
    uint64_t context;
    kmsg *head;
    kmsg *tail;
    uint32_t next_free;
    uint32_t pdrequest;
    uint32_t nsrequest;
    uint64_t timer;
} port;

/** @brief A dead-name or send-possible request: the name it is on, the port the name denotes, the port the send-once
 * right it holds goes to, and for a send-possible one whether it was asked and is armed. */
typedef struct request {
    uint32_t port;
    uint32_t name;
    uint32_t notify;
    bool sp;
    bool armed;
} request;

typedef struct entry {
    uint32_t bits;
    uint8_t gen;
    bool pinned;
    bool ex_receive;
    uint32_t obj;
    uint32_t next_free;
} entry;

typedef struct link {
    uint32_t port;
    uint32_t pset;
} link;

static entry *g_e;
static uint32_t g_ne, g_efree;
static port *g_p;
static uint32_t g_np, g_pfree;
static link *g_links;
static uint32_t g_nlinks, g_caplinks;
static uint32_t g_special_reply;
static request *g_req;
static uint32_t g_nreq, g_capreq;
static uint64_t g_stamp;
static uint32_t g_waiters;
static uint64_t g_timer_serial;

#define UREFS(b) ((b) & 0xffffu)
#define TYPE(b) ((b) & TYPE_MASK)
#define NAME(i, g) (((uint32_t)(i) << 8) | (g))
#define VALID(n) ((n) != 0 && (n) != 0xffffffffu)

static bool grow_entries(uint32_t need)
{
    if (need <= g_ne)
        return true;
    if (need > ENTRIES_MAX)
        return false;
    uint32_t n = g_ne ? g_ne : 64;
    while (n < need)
        n *= 2;
    entry *e = realloc(g_e, n * sizeof *e);
    if (!e)
        return false;
    memset(e + g_ne, 0, (n - g_ne) * sizeof *e);
    for (uint32_t i = n; i-- > g_ne;) {
        e[i].gen = GEN_FIRST;
        if (i >= FIRST_FREE) {
            e[i].next_free = g_efree;
            g_efree = i;
        }
    }
    g_e = e;
    g_ne = n;
    return true;
}

static void unfree_entry(uint32_t i)
{
    uint32_t *at = &g_efree;
    while (*at && *at != i)
        at = &g_e[*at].next_free;
    if (*at == i)
        *at = g_e[i].next_free;
}

static uint32_t new_entry(uint32_t *name)
{
    if (!g_efree && !grow_entries(g_ne ? g_ne * 2 : 64))
        return 0;
    uint32_t i = g_efree;
    g_efree = g_e[i].next_free;
    g_e[i].next_free = 0;
    *name = NAME(i, g_e[i].gen);
    return i;
}

static int32_t entry_at_name(uint32_t name, uint32_t *idx)
{
    uint32_t i = name >> 8;
    if (!i || !grow_entries(i + 1))
        return MAC_KERN_NO_SPACE;
    entry *e = &g_e[i];
    if (TYPE(e->bits)) {
        if (e->gen != (name & 0xff))
            return MAC_KERN_FAILURE;
    } else {
        if (i >= FIRST_FREE)
            unfree_entry(i);
        e->gen = (uint8_t)(name & 0xff);
    }
    *idx = i;
    return MAC_KERN_SUCCESS;
}

static void port_release(uint32_t i);
static void port_deleted(uint32_t pi, uint32_t name);

static void free_entry(uint32_t i)
{
    entry *e = &g_e[i];
    uint32_t obj = e->obj;
    if (obj && (e->bits & TYPE_PORT_RIGHTS))
        port_deleted(obj - 1, NAME(i, e->gen));
    e->bits = 0;
    e->obj = 0;
    e->pinned = false;
    e->ex_receive = false;
    e->gen = e->gen + 4 > 0xff ? GEN_FIRST : (uint8_t)(e->gen + 4);
    if (i >= FIRST_FREE) {
        e->next_free = g_efree;
        g_efree = i;
    }
    if (obj)
        port_release(obj - 1);
}

static uint32_t take_naked(uint32_t idx)
{
    uint32_t pi = g_e[idx].obj - 1;
    g_p[pi].refs++;
    free_entry(idx);
    return pi;
}

static entry *lookup(uint32_t name, uint32_t *idx)
{
    uint32_t i = name >> 8;
    if (!i || i >= g_ne)
        return NULL;
    entry *e = &g_e[i];
    if (!TYPE(e->bits) || e->gen != (name & 0xff))
        return NULL;
    if (idx)
        *idx = i;
    return e;
}

static uint32_t new_port(void)
{
    if (!g_pfree) {
        uint32_t n = g_np ? g_np * 2 : 64;
        port *p = realloc(g_p, n * sizeof *p);
        if (!p)
            return 0;
        memset(p + g_np, 0, (n - g_np) * sizeof *p);
        for (uint32_t i = n; i-- > (g_np ? g_np : 1);) {
            p[i].next_free = g_pfree;
            g_pfree = i;
        }
        g_p = p;
        g_np = n;
    }
    uint32_t i = g_pfree;
    port *p = &g_p[i];
    g_pfree = p->next_free;
    memset(p, 0, sizeof *p);
    p->used = true;
    p->active = true;
    p->qlimit = QLIMIT_DEFAULT;
    return i;
}

static void check_free(uint32_t i)
{
    port *p = &g_p[i];
    if (p->refs || p->active || p->in_space)
        return;
    memset(p, 0, sizeof *p);
    p->next_free = g_pfree;
    g_pfree = i;
}

static void port_release(uint32_t i)
{
    g_p[i].refs--;
    check_free(i);
}

static bool in_any_set(uint32_t p)
{
    for (uint32_t i = 0; i < g_nlinks; i++)
        if (g_links[i].port == p)
            return true;
    return false;
}

static bool linked(uint32_t p, uint32_t s)
{
    for (uint32_t i = 0; i < g_nlinks; i++)
        if (g_links[i].port == p && g_links[i].pset == s)
            return true;
    return false;
}

static int32_t link_add(uint32_t p, uint32_t s)
{
    if (linked(p, s))
        return MAC_KERN_ALREADY_IN_SET;
    if (g_nlinks == g_caplinks) {
        uint32_t n = g_caplinks ? g_caplinks * 2 : 16;
        link *l = realloc(g_links, n * sizeof *l);
        if (!l)
            return MAC_KERN_RESOURCE_SHORTAGE;
        g_links = l;
        g_caplinks = n;
    }
    g_links[g_nlinks++] = (link){ p, s };
    return MAC_KERN_SUCCESS;
}

static uint32_t unlink_where(uint32_t p, uint32_t s, uint32_t keep)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_nlinks;) {
        link l = g_links[i];
        if ((p == 0 || l.port == p) && (s == 0 || l.pset == s) && (keep == 0 || l.pset != keep)) {
            g_links[i] = g_links[--g_nlinks];
            n++;
        } else {
            i++;
        }
    }
    return n;
}

static void enqueue(uint32_t pi, kmsg *k)
{
    port *p = &g_p[pi];
    k->next = NULL;
    k->stamp = ++g_stamp;
    if (p->tail)
        p->tail->next = k;
    else
        p->head = k;
    p->tail = k;
    p->msgcount++;
    wake_all();
    mac_kevent_port();
}

static void port_destroy(uint32_t pi);
static void right_destroy(uint32_t pi, uint32_t type);

static void msg_free(mac_msg *m)
{
    for (uint32_t i = 0; m->desc && i < m->ndesc; i++) {
        free(m->desc[i].data);
        free(m->desc[i].names);
        free(m->desc[i].rights);
    }
    free(m->desc);
    free(m->body);
    memset(m, 0, sizeof *m);
}

void mac_msg_release(mac_msg *m) { msg_free(m); }

/** @brief Destroys the rights a message carries besides its destination: the reply right and every descriptor's. */
static void msg_drop_rights(mac_msg *m)
{
    right_destroy(m->reply.port, m->reply.type);
    m->reply.port = 0;
    right_destroy(m->vright.port, m->vright.type);
    m->vright.port = 0;
    for (uint32_t i = 0; m->desc && i < m->ndesc; i++) {
        mac_kdesc *d = &m->desc[i];
        if (d->type == MAC_DESC_PORT || d->type == MAC_DESC_GUARDED) {
            right_destroy(d->right.port, d->right.type);
            d->right.port = 0;
        } else if (d->type == MAC_DESC_OOL_PORTS && d->rights) {
            for (uint32_t j = 0; j < d->count; j++)
                right_destroy(d->rights[j].port, d->rights[j].type);
            free(d->rights);
            d->rights = NULL;
        }
    }
}

/** @brief Gives up a send-once right without a message, as ipc_port_release_sonce does. */
static void sonce_drop(uint32_t pi)
{
    if (g_p[pi].sorights)
        g_p[pi].sorights--;
    port_release(pi);
}

/** @brief A kernel message to the send-once right so (which it consumes): id, and a word after the NDR record when
 * one is given, as mach_notify_* builds them; to a dead port it goes nowhere. */
static void notify_send(uint32_t so, int32_t id, bool has_word, uint32_t word)
{
    if (!g_p[so].active) {
        sonce_drop(so);
        return;
    }
    kmsg *k = calloc(1, sizeof *k);
    uint8_t *body = has_word ? malloc(12) : NULL;
    if (!k || (has_word && !body)) {
        free(k);
        free(body);
        sonce_drop(so);
        return;
    }
    if (has_word) {
        uint32_t w[3] = { 0, 1, word };
        memcpy(body, w, sizeof w);
    }
    k->dest = so;
    k->dest_type = MSGT_PORT_SEND_ONCE;
    k->kernel = true;
    k->m.size = has_word ? 36 : 24;
    k->m.id = id;
    k->m.body = body;
    k->m.blen = has_word ? 12 : 0;
    enqueue(so, k);
}

/** @brief Destroys a send-once right: its port gets a send-once notification (71) unless it is dead or the
 * kernel's. */
static void release_send_once(uint32_t pi)
{
    port *p = &g_p[pi];
    if (p->active && p->ko == MAC_KO_NONE && p->msgcount < QLIMIT_KERNEL)
        notify_send(pi, NOTIFY_SEND_ONCE, false, 0);
    else
        sonce_drop(pi);
}

/** @brief One send right to pi fewer: when it was the last, an armed no-senders request fires with the make-send
 * count, and a memory entry's port goes with its entry, as the kernel's no-senders handling ends a named entry. */
static void srights_drop(uint32_t pi)
{
    port *p = &g_p[pi];
    if (p->srights == 1 && p->ko == MAC_KO_MEMENTRY && p->active) {
        mac_vm_entry_gone(p->kobj);
        p->active = false;
    }
    if (p->srights == 1 && (p->ko == MAC_KO_VOUCHER || p->ko == MAC_KO_EVENTLINK) && p->active) {
        if (p->ko == MAC_KO_VOUCHER)
            mac_voucher_gone(p->kobj);
        else
            mac_eventlink_gone(p->kobj);
        p->active = false;
    }
    if (p->srights && --p->srights == 0 && p->nsrequest && p->active) {
        uint32_t n = p->nsrequest;
        p->nsrequest = 0;
        notify_send(n, NOTIFY_NO_SENDERS, true, p->mscount);
    }
}

static void release_send(uint32_t pi)
{
    srights_drop(pi);
    port_release(pi);
}

static void kmsg_destroy(kmsg *k)
{
    if (k->dest_type == MSGT_PORT_SEND_ONCE)
        release_send_once(k->dest);
    else
        release_send(k->dest);
    msg_drop_rights(&k->m);
    msg_free(&k->m);
    free(k);
}

static bool req_take(uint32_t pi, uint32_t name, request *out)
{
    for (uint32_t i = 0; i < g_nreq; i++) {
        if (g_req[i].port != pi || g_req[i].name != name)
            continue;
        *out = g_req[i];
        memmove(&g_req[i], &g_req[i + 1], (g_nreq - i - 1) * sizeof *g_req);
        g_nreq--;
        return true;
    }
    return false;
}

static void port_deleted(uint32_t pi, uint32_t name)
{
    request r;
    if (req_take(pi, name, &r))
        notify_send(r.notify, NOTIFY_PORT_DELETED, true, name);
}

/** @brief The dead-name notifications of a port that died (ipc_port_dnnotify): every request on it adds a user
 * reference to its name, now a dead name, and tells its port the name. */
static void dnnotify(uint32_t pi)
{
    for (uint32_t i = 0; i < g_nreq;) {
        if (g_req[i].port != pi) {
            i++;
            continue;
        }
        request r = g_req[i];
        memmove(&g_req[i], &g_req[i + 1], (g_nreq - i - 1) * sizeof *g_req);
        g_nreq--;
        uint32_t idx = r.name >> 8;
        if (idx && idx < g_ne && g_e[idx].gen == (r.name & 0xff) && (g_e[idx].bits & MAC_TYPE_DEAD_NAME) &&
            UREFS(g_e[idx].bits) < MAC_UREFS_MAX)
            g_e[idx].bits++;
        notify_send(r.notify, NOTIFY_DEAD_NAME, true, r.name);
    }
}

/** @brief Fires the armed send-possible requests on pi, as a receive from it does (ipc_port_spnotify). */
static void spnotify(uint32_t pi)
{
    for (uint32_t i = 0; i < g_nreq;) {
        if (g_req[i].port != pi || !g_req[i].armed) {
            i++;
            continue;
        }
        request r = g_req[i];
        memmove(&g_req[i], &g_req[i + 1], (g_nreq - i - 1) * sizeof *g_req);
        g_nreq--;
        notify_send(r.notify, NOTIFY_SEND_POSSIBLE, true, r.name);
    }
}

static bool req_add(request r)
{
    if (g_nreq == g_capreq) {
        uint32_t n = g_capreq ? g_capreq * 2 : 16;
        request *q = realloc(g_req, n * sizeof *q);
        if (!q)
            return false;
        g_req = q;
        g_capreq = n;
    }
    g_req[g_nreq++] = r;
    return true;
}

static void kill_rights(uint32_t pi)
{
    for (uint32_t i = 1; i < g_ne; i++) {
        entry *e = &g_e[i];
        if (e->obj != pi + 1 || !(e->bits & TYPE_SEND_RIGHTS) || (e->bits & MAC_TYPE_PORT_SET))
            continue;
        uint32_t urefs = (e->bits & MAC_TYPE_SEND_ONCE) ? 1 : UREFS(e->bits);
        e->bits = MAC_TYPE_DEAD_NAME | urefs;
        e->obj = 0;
        e->pinned = false;
        port_release(pi);
    }
    if (g_p[pi].sname && !lookup(g_p[pi].sname, NULL))
        g_p[pi].sname = 0;
}

/** @brief Whether destroying pi's receive right sends it to a port-destroyed request instead. */
static bool pd_pending(uint32_t pi)
{
    port *p = &g_p[pi];
    return p->active && p->pdrequest && !p->special_reply && g_p[p->pdrequest].active;
}

/**
 * @brief A receive right that would be destroyed goes to the port-destroyed request instead (mach_notify_port_destroyed):
 * the port leaves the space as a receive right in flight does, keeping its messages and send rights, and the
 * notification (69) carries it.
 */
static void pd_notify(uint32_t pi)
{
    port *p = &g_p[pi];
    uint32_t n = p->pdrequest;
    p->pdrequest = 0;
    p->in_space = false;
    p->rname = 0;
    p->guarded = false;
    p->strict = false;
    p->context = 0;
    p->mscount = 0;
    unlink_where(pi, 0, 0);
    kmsg *k = calloc(1, sizeof *k);
    mac_kdesc *d = calloc(1, sizeof *d);
    if (!k || !d) {
        free(k);
        free(d);
        sonce_drop(n);
        return;
    }
    p->refs++;
    d->type = MAC_DESC_PORT;
    d->right.port = pi;
    d->right.type = MSGT_PORT_RECEIVE;
    k->dest = n;
    k->dest_type = MSGT_PORT_SEND_ONCE;
    k->kernel = true;
    k->m.bits = 0x80000000u;
    k->m.size = 40;
    k->m.id = NOTIFY_PORT_DESTROYED;
    k->m.ndesc = 1;
    k->m.desc = d;
    enqueue(n, k);
}

static void port_destroy(uint32_t pi)
{
    port *p = &g_p[pi];
    if (!p->active)
        return;
    if (pd_pending(pi)) {
        pd_notify(pi);
        return;
    }
    uint32_t pd = p->pdrequest, ns = p->nsrequest;
    p->pdrequest = p->nsrequest = 0;
    p->active = false;
    mac_kevent_port();
    p->in_space = false;
    p->rname = 0;
    p->guarded = false;
    p->context = 0;
    unlink_where(pi, 0, 0);
    p->refs++;
    while (p->head) {
        kmsg *m = p->head;
        p->head = m->next;
        if (!p->head)
            p->tail = NULL;
        p->msgcount--;
        kmsg_destroy(m);
        p = &g_p[pi];
    }
    kill_rights(pi);
    if (g_p[pi].timer) {
        mac_timer_gone(g_p[pi].timer);
        g_p[pi].timer = 0;
        release_send(pi);
    }
    if (pd)
        sonce_drop(pd);
    if (ns)
        release_send_once(ns);
    dnnotify(pi);
    wake_all();
    port_release(pi);
}

static void pset_destroy(uint32_t pi)
{
    unlink_where(0, pi, 0);
    g_p[pi].active = false;
    check_free(pi);
    wake_all();
}

static uint32_t g_fatal;
static uint64_t g_guard_code, g_guard_sub;

static void guard_fatal(void) { g_fatal = 1; }

enum { GX_DESTROY = 1, GX_INVALID_OPTIONS = 3, GX_SET_CONTEXT = 4, GX_UNGUARDED = 8, GX_INCORRECT = 16, GX_IMMOVABLE = 32 };

/** @brief A guard violation the Mac raises as EXC_GUARD before it kills the task (oracle exc3.c): GUARD_TYPE_MACH_PORT
 * in bits 61 to 63, the flavor in bits 32 to 60, the port's name in the low 32 bits; the subcode is the port's guard
 * (0 for an unguarded or immovable port). */
static void guard_exc(uint32_t flavor, uint32_t name, uint64_t sub)
{
    g_fatal = 1;
    g_guard_code = (UINT64_C(1) << 61) | (uint64_t)flavor << 32 | name;
    g_guard_sub = sub;
}

static int32_t finish(int32_t kr)
{
    bool die = g_fatal != 0;
    uint64_t code = g_guard_code, sub = g_guard_sub;
    g_fatal = 0;
    g_guard_code = g_guard_sub = 0;
    unlock();
    if (die && code)
        mac_exc_guard(code, sub);
    if (die)
        mac_die_by_signal(MAC_SIGKILL);
    return kr;
}

void mac_ipc_guard_options(uint64_t opt)
{
#if !defined(RL_MAC_X64)
    mac_exc_guard((UINT64_C(1) << 61) | (uint64_t)GX_INVALID_OPTIONS << 32,
                  UINT64_C(0x8000010000000000) | (opt & UINT64_C(0xffffffffff)));
#else
    (void)opt;
#endif
    mac_die_by_signal(MAC_SIGKILL);
}

static void set_entry_port(uint32_t idx, uint32_t pi, uint32_t bits)
{
    entry *e = &g_e[idx];
    if (e->obj != pi + 1) {
        e->obj = pi + 1;
        g_p[pi].refs++;
    }
    e->bits = bits;
}

static int32_t dealloc_locked(uint32_t name, uint32_t idx)
{
    entry *e = &g_e[idx];
    uint32_t bits = e->bits, type = TYPE(bits);
    uint32_t pi = e->obj - 1;
    switch (type) {
    case MAC_TYPE_PORT_SET:
        free_entry(idx);
        pset_destroy(pi);
        return MAC_KERN_SUCCESS;
    case MAC_TYPE_DEAD_NAME:
        if (UREFS(bits) == 1)
            free_entry(idx);
        else if (UREFS(bits) < MAC_UREFS_MAX)
            e->bits = bits - 1;
        return MAC_KERN_SUCCESS;
    case MAC_TYPE_SEND_ONCE:
        release_send_once(take_naked(idx));
        return MAC_KERN_SUCCESS;
    case MAC_TYPE_SEND:
        if (UREFS(bits) == 1) {
            if (e->pinned)
                return MAC_KERN_INVALID_CAPABILITY;
            g_p[pi].sname = 0;
            release_send(take_naked(idx));
        } else if (UREFS(bits) < MAC_UREFS_MAX) {
            e->bits = bits - 1;
        }
        return MAC_KERN_SUCCESS;
    case MAC_TYPE_SEND | MAC_TYPE_RECEIVE:
        if (UREFS(bits) == 1) {
            if (e->pinned)
                return MAC_KERN_INVALID_CAPABILITY;
            e->bits = MAC_TYPE_RECEIVE;
            srights_drop(pi);
        } else if (UREFS(bits) < MAC_UREFS_MAX) {
            e->bits = bits - 1;
        }
        return MAC_KERN_SUCCESS;
    default:
        (void)name;
        return MAC_KERN_INVALID_RIGHT;
    }
}

static int32_t receive_gone(uint32_t idx, uint32_t pi)
{
    entry *e = &g_e[idx];
    if ((e->bits & MAC_TYPE_SEND) && pd_pending(pi)) {
        e->bits &= ~(uint32_t)MAC_TYPE_RECEIVE;
        e->ex_receive = true;
        g_p[pi].sname = NAME(idx, e->gen);
        port_destroy(pi);
        return MAC_KERN_SUCCESS;
    }
    if (e->bits & MAC_TYPE_SEND) {
        e->bits = MAC_TYPE_DEAD_NAME | UREFS(e->bits);
        e->ex_receive = true;
        e->pinned = false;
        e->obj = 0;
        g_p[pi].sname = 0;
        port_destroy(pi);
        port_release(pi);
        return MAC_KERN_SUCCESS;
    }
    pi = take_naked(idx);
    port_destroy(pi);
    port_release(pi);
    return MAC_KERN_SUCCESS;
}

static bool uref_underflow(uint32_t urefs, int32_t delta) { return delta < 0 && (uint32_t)-delta > urefs; }

static int32_t delta_locked(uint32_t idx, uint32_t right, int32_t delta)
{
    entry *e = &g_e[idx];
    uint32_t bits = e->bits;
    uint32_t pi = e->obj - 1;
    switch (right) {
    case MAC_RIGHT_PORT_SET:
        if (!(bits & MAC_TYPE_PORT_SET))
            return MAC_KERN_INVALID_RIGHT;
        if (delta == 0)
            return MAC_KERN_SUCCESS;
        if (delta != -1)
            return MAC_KERN_INVALID_VALUE;
        free_entry(idx);
        pset_destroy(pi);
        return MAC_KERN_SUCCESS;
    case MAC_RIGHT_RECEIVE:
        if (!(bits & MAC_TYPE_RECEIVE))
            return MAC_KERN_INVALID_RIGHT;
        if (delta == 0)
            return MAC_KERN_SUCCESS;
        if (delta != -1)
            return MAC_KERN_INVALID_VALUE;
        if (g_p[pi].guarded) {
            guard_exc(GX_DESTROY, NAME(idx, g_e[idx].gen), g_p[pi].context);
            return MAC_KERN_INVALID_RIGHT;
        }
        return receive_gone(idx, pi);
    case MAC_RIGHT_SEND_ONCE:
        if (!(bits & MAC_TYPE_SEND_ONCE))
            return MAC_KERN_INVALID_RIGHT;
        if (delta > 0 || delta < -1)
            return MAC_KERN_INVALID_VALUE;
        if (delta == 0)
            return MAC_KERN_SUCCESS;
        release_send_once(take_naked(idx));
        return MAC_KERN_SUCCESS;
    case MAC_RIGHT_DEAD_NAME: {
        if (bits & TYPE_SEND_RIGHTS)
            return MAC_KERN_INVALID_RIGHT;
        if (!(bits & MAC_TYPE_DEAD_NAME))
            return MAC_KERN_INVALID_RIGHT;
        if (delta > MAC_UREFS_MAX || delta < -MAC_UREFS_MAX)
            return MAC_KERN_INVALID_VALUE;
        uint32_t urefs = UREFS(bits);
        if (urefs == MAC_UREFS_MAX) {
            if (delta != -MAC_UREFS_MAX)
                delta = 0;
        } else {
            if (uref_underflow(urefs, delta))
                return MAC_KERN_INVALID_VALUE;
            if (delta > 0 && urefs + (uint32_t)delta > MAC_UREFS_MAX)
                delta = (int32_t)(MAC_UREFS_MAX - urefs);
        }
        if ((int64_t)urefs + delta == 0)
            free_entry(idx);
        else if (delta)
            e->bits = (uint32_t)((int64_t)bits + delta);
        return MAC_KERN_SUCCESS;
    }
    case MAC_RIGHT_SEND: {
        if (!(bits & MAC_TYPE_SEND))
            return MAC_KERN_INVALID_RIGHT;
        if (delta > MAC_UREFS_MAX || delta < -MAC_UREFS_MAX)
            return MAC_KERN_INVALID_VALUE;
        uint32_t urefs = UREFS(bits);
        if (urefs == MAC_UREFS_MAX) {
            if (delta != -MAC_UREFS_MAX)
                delta = 0;
        } else {
            if (uref_underflow(urefs, delta))
                return MAC_KERN_INVALID_VALUE;
            if (delta > 0 && urefs + (uint32_t)delta > MAC_UREFS_MAX)
                delta = (int32_t)(MAC_UREFS_MAX - urefs);
        }
        if ((int64_t)urefs + delta == 0) {
            if (e->pinned)
                return MAC_KERN_INVALID_CAPABILITY;
            if (bits & MAC_TYPE_RECEIVE) {
                e->bits = MAC_TYPE_RECEIVE;
                srights_drop(pi);
            } else {
                g_p[pi].sname = 0;
                release_send(take_naked(idx));
            }
        } else if (delta) {
            e->bits = (uint32_t)((int64_t)bits + delta);
        }
        return MAC_KERN_SUCCESS;
    }
    default:
        return MAC_KERN_INVALID_RIGHT;
    }
}

static uint32_t kernel_port(mac_ko ko, uint64_t id)
{
    uint32_t pi = new_port();
    if (!pi)
        return 0;
    port *p = &g_p[pi];
    p->ko = ko;
    p->kobj = id;
    p->qlimit = 0;
    return pi;
}

static uint32_t give_send(uint32_t pi, uint32_t name, bool pinned)
{
    uint32_t idx = 0;
    if (name) {
        if (entry_at_name(name, &idx) != MAC_KERN_SUCCESS)
            return 0;
    } else {
        idx = new_entry(&name);
        if (!idx)
            return 0;
    }
    g_p[pi].srights++;
    g_p[pi].mscount++;
    g_p[pi].sname = name;
    set_entry_port(idx, pi, MAC_TYPE_SEND | 1);
    g_e[idx].pinned = pinned;
    return name;
}

static void clear_all(void)
{
    for (uint32_t i = 1; i < g_np; i++) {
        kmsg *m = g_p[i].head;
        while (m) {
            kmsg *n = m->next;
            msg_free(&m->m);
            free(m);
            m = n;
        }
    }
    free(g_e);
    free(g_p);
    free(g_links);
    free(g_req);
    g_e = NULL;
    g_p = NULL;
    g_links = NULL;
    g_req = NULL;
    g_ne = g_efree = g_np = g_pfree = g_nlinks = g_caplinks = g_special_reply = g_nreq = g_capreq = 0;
    g_stamp = 0;
}

void mac_ipc_reset(void)
{
    mac_timer_forget();
    mac_mig_host_forget();
    mac_mig_task_forget();
    mac_mig_thread_forget();
    mac_vm_reset();
    mac_mig_vm_reset();
    mac_voucher_forget();
    mac_eventlink_forget();
    mac_rr_forget();
    lock();
    clear_all();
    grow_entries(64);
    static const struct {
        mac_ko ko;
        uint32_t name;
        uint64_t id;
        bool pinned;
    } fixed[] = {
        { MAC_KO_TASK, MAC_NAME_TASK, 0, true },
        { MAC_KO_THREAD, MAC_NAME_THREAD, 0, true },
        { MAC_KO_HOST, MAC_NAME_HOST, 0, false },
        { MAC_KO_CLOCK, MAC_NAME_SYSTEM_CLOCK, 0, false },
        { MAC_KO_CLOCK, MAC_NAME_CALENDAR_CLOCK, 1, false },
        { MAC_KO_BOOTSTRAP, MAC_NAME_BOOTSTRAP, 0, false },
    };
    for (unsigned i = 0; i < sizeof fixed / sizeof *fixed; i++) {
        uint32_t pi = kernel_port(fixed[i].ko, fixed[i].id);
        if (pi)
            give_send(pi, fixed[i].name, fixed[i].pinned);
    }
    unlock();
}

static bool ready(void)
{
    if (!g_e) {
        unlock();
        mac_ipc_reset();
        lock();
    }
    return g_e != NULL;
}

uint32_t mac_ipc_kernel_send(mac_ko ko, uint64_t id)
{
    lock();
    uint32_t name = 0;
    if (ready()) {
        uint32_t pi = kernel_port(ko, id);
        if (pi && !(name = give_send(pi, 0, false))) {
            g_p[pi].active = false;
            check_free(pi);
        }
    }
    unlock();
    return name;
}

mac_ko mac_ipc_kobject(uint32_t name, uint64_t *id)
{
    lock();
    mac_ko ko = MAC_KO_NONE;
    entry *e = ready() ? lookup(name, NULL) : NULL;
    if (e && (e->bits & TYPE_SEND_RIGHTS) && e->obj) {
        port *p = &g_p[e->obj - 1];
        if (p->active && p->ko != MAC_KO_NONE) {
            ko = p->ko;
            if (id)
                *id = p->kobj;
        }
    }
    unlock();
    return ko;
}

void mac_ipc_kernel_destroy(uint32_t name)
{
    lock();
    uint32_t idx;
    entry *e = ready() ? lookup(name, &idx) : NULL;
    if (e && (e->bits & MAC_TYPE_SEND) && e->obj) {
        uint32_t pi = e->obj - 1;
        if (g_p[pi].ko != MAC_KO_NONE && g_p[pi].active) {
            g_p[pi].refs++;
            if (UREFS(e->bits) == 1) {
                g_p[pi].sname = 0;
                if (g_p[pi].srights)
                    g_p[pi].srights--;
                free_entry(idx);
            } else if (UREFS(e->bits) < MAC_UREFS_MAX) {
                e->bits--;
            }
            port_destroy(pi);
            port_release(pi);
        }
    }
    unlock();
}

mac_right mac_ipc_kernel_find(mac_ko ko, uint64_t id)
{
    lock();
    mac_right r = { 0, 0 };
    for (uint32_t pi = 1; ready() && pi < g_np; pi++) {
        port *p = &g_p[pi];
        if (p->used && p->active && p->ko == ko && p->kobj == id && p->srights) {
            p->srights++;
            p->refs++;
            r = (mac_right){ pi, MSGT_PORT_SEND };
            break;
        }
    }
    unlock();
    return r;
}

void mac_ipc_kernel_end(uint32_t name, bool take)
{
    lock();
    uint32_t idx;
    entry *e = ready() ? lookup(name, &idx) : NULL;
    if (e && (e->bits & MAC_TYPE_SEND) && e->obj) {
        uint32_t pi = e->obj - 1;
        if (g_p[pi].ko != MAC_KO_NONE && g_p[pi].active) {
            g_p[pi].refs++;
            if (take && UREFS(e->bits) == 1) {
                g_p[pi].sname = 0;
                if (g_p[pi].srights)
                    g_p[pi].srights--;
                free_entry(idx);
            } else if (take && UREFS(e->bits) < MAC_UREFS_MAX) {
                e->bits--;
            }
            port_destroy(pi);
            port_release(pi);
        }
    }
    unlock();
}

bool mac_ipc_is_self_task(uint32_t name) { return mac_ipc_kobject(name, NULL) == MAC_KO_TASK; }

uint32_t mac_ipc_copyout_kernel_send(uint32_t name)
{
    lock();
    uint32_t out = 0;
    entry *e = ready() ? lookup(name, NULL) : NULL;
    if (e && (e->bits & MAC_TYPE_SEND) && e->obj && g_p[e->obj - 1].ko != MAC_KO_NONE && g_p[e->obj - 1].active) {
        if (UREFS(e->bits) < MAC_UREFS_MAX)
            e->bits++;
        out = name;
    }
    unlock();
    return out;
}

static int32_t alloc_receive(uint32_t *name, uint32_t want, uint32_t *pip)
{
    uint32_t idx = 0;
    if (want) {
        int32_t kr = entry_at_name(want, &idx);
        if (kr)
            return kr;
        if (TYPE(g_e[idx].bits))
            return MAC_KERN_NAME_EXISTS;
        *name = want;
    } else if (!(idx = new_entry(name))) {
        return MAC_KERN_NO_SPACE;
    }
    uint32_t pi = new_port();
    if (!pi) {
        free_entry(idx);
        return MAC_KERN_RESOURCE_SHORTAGE;
    }
    g_p[pi].in_space = true;
    g_p[pi].rname = *name;
    set_entry_port(idx, pi, MAC_TYPE_RECEIVE);
    if (pip)
        *pip = pi;
    return MAC_KERN_SUCCESS;
}

static int32_t allocate_locked(uint32_t right, uint32_t *name, uint32_t want)
{
    switch (right) {
    case MAC_RIGHT_RECEIVE:
        return alloc_receive(name, want, NULL);
    case MAC_RIGHT_PORT_SET: {
        uint32_t idx = 0;
        if (want) {
            int32_t kr = entry_at_name(want, &idx);
            if (kr)
                return kr;
            if (TYPE(g_e[idx].bits))
                return MAC_KERN_NAME_EXISTS;
            *name = want;
        } else if (!(idx = new_entry(name))) {
            return MAC_KERN_NO_SPACE;
        }
        uint32_t pi = new_port();
        if (!pi) {
            free_entry(idx);
            return MAC_KERN_RESOURCE_SHORTAGE;
        }
        set_entry_port(idx, pi, MAC_TYPE_PORT_SET);
        return MAC_KERN_SUCCESS;
    }
    case MAC_RIGHT_DEAD_NAME: {
        uint32_t idx = new_entry(name);
        if (!idx)
            return MAC_KERN_NO_SPACE;
        g_e[idx].bits = MAC_TYPE_DEAD_NAME | 1;
        return MAC_KERN_SUCCESS;
    }
    default:
        return MAC_KERN_INVALID_VALUE;
    }
}

int32_t mac_ipc_allocate(uint32_t right, uint32_t *name)
{
    lock();
    int32_t kr = ready() ? allocate_locked(right, name, 0) : MAC_KERN_RESOURCE_SHORTAGE;
    return finish(kr);
}

int32_t mac_ipc_allocate_name(uint32_t right, uint32_t name)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_VALUE;
    lock();
    uint32_t got = name;
    int32_t kr = ready() ? allocate_locked(right, &got, right == MAC_RIGHT_DEAD_NAME ? 0 : name) : MAC_KERN_RESOURCE_SHORTAGE;
    return finish(kr);
}

int32_t mac_ipc_deallocate(uint32_t name)
{
    if (!VALID(name))
        return MAC_KERN_SUCCESS;
    lock();
    uint32_t idx;
    if (!ready() || !lookup(name, &idx))
        return finish(MAC_KERN_INVALID_NAME);
    return finish(dealloc_locked(name, idx));
}

int32_t mac_ipc_destroy(uint32_t name)
{
    if (!VALID(name))
        return MAC_KERN_SUCCESS;
    lock();
    uint32_t idx;
    entry *e = ready() ? lookup(name, &idx) : NULL;
    if (!e)
        return finish(MAC_KERN_INVALID_NAME);
    uint32_t type = TYPE(e->bits), pi = e->obj - 1;
    if (type == MAC_TYPE_DEAD_NAME) {
        free_entry(idx);
        return finish(MAC_KERN_SUCCESS);
    }
    if (type == MAC_TYPE_PORT_SET) {
        free_entry(idx);
        pset_destroy(pi);
        return finish(MAC_KERN_SUCCESS);
    }
    if ((type & MAC_TYPE_RECEIVE) && g_p[pi].guarded && g_p[pi].context) {
        guard_exc(GX_DESTROY, name, g_p[pi].context);
        return finish(MAC_KERN_INVALID_RIGHT);
    }
    if (e->pinned && g_p[pi].active)
        return finish(MAC_KERN_INVALID_CAPABILITY);
    if (type & MAC_TYPE_SEND) {
        g_p[pi].sname = 0;
        if (type & MAC_TYPE_RECEIVE) {
            if (g_p[pi].srights)
                g_p[pi].srights--;
        } else {
            srights_drop(pi);
        }
    }
    pi = take_naked(idx);
    if (type & MAC_TYPE_SEND_ONCE) {
        release_send_once(pi);
        return finish(MAC_KERN_SUCCESS);
    }
    if (type & MAC_TYPE_RECEIVE)
        port_destroy(pi);
    port_release(pi);
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_mod_refs(uint32_t name, uint32_t right, int32_t delta)
{
    if (right >= MAC_RIGHT_NUMBER)
        return MAC_KERN_INVALID_VALUE;
    if (!VALID(name))
        return right == MAC_RIGHT_SEND || right == MAC_RIGHT_SEND_ONCE ? MAC_KERN_SUCCESS : MAC_KERN_INVALID_NAME;
    lock();
    uint32_t idx;
    if (!ready() || !lookup(name, &idx))
        return finish(MAC_KERN_INVALID_NAME);
    return finish(delta_locked(idx, right, delta));
}

int32_t mac_ipc_get_refs(uint32_t name, uint32_t right, uint32_t *urefs)
{
    if (right >= MAC_RIGHT_NUMBER)
        return MAC_KERN_INVALID_VALUE;
    if (!VALID(name)) {
        if (right == MAC_RIGHT_SEND || right == MAC_RIGHT_SEND_ONCE) {
            *urefs = 1;
            return MAC_KERN_SUCCESS;
        }
        return MAC_KERN_INVALID_NAME;
    }
    lock();
    entry *e = ready() ? lookup(name, NULL) : NULL;
    if (!e) {
        unlock();
        return MAC_KERN_INVALID_NAME;
    }
    uint32_t bits = e->bits;
    unlock();
    if (!(bits & (1u << (right + 16))))
        *urefs = 0;
    else if (right == MAC_RIGHT_SEND || right == MAC_RIGHT_DEAD_NAME)
        *urefs = UREFS(bits);
    else
        *urefs = 1;
    return MAC_KERN_SUCCESS;
}

int32_t mac_ipc_type(uint32_t name, uint32_t *type)
{
    if (name == 0)
        return MAC_KERN_INVALID_NAME;
    if (name == 0xffffffffu) {
        *type = MAC_TYPE_DEAD_NAME;
        return MAC_KERN_SUCCESS;
    }
    lock();
    entry *e = ready() ? lookup(name, NULL) : NULL;
    if (!e) {
        unlock();
        return MAC_KERN_INVALID_NAME;
    }
    *type = TYPE(e->bits);
    unlock();
    return MAC_KERN_SUCCESS;
}

#define PORT_DEAD 0xffffffffu

static int32_t copyin_locked(uint32_t name, uint32_t msgt, uint32_t *pip)
{
    uint32_t idx;
    entry *e = lookup(name, &idx);
    if (!e)
        return MAC_KERN_INVALID_NAME;
    uint32_t bits = e->bits, pi = e->obj - 1;
    switch (msgt) {
    case MAC_MSGT_MAKE_SEND:
        if (!(bits & MAC_TYPE_RECEIVE))
            return MAC_KERN_INVALID_RIGHT;
        g_p[pi].mscount++;
        g_p[pi].srights++;
        g_p[pi].refs++;
        *pip = pi;
        return MAC_KERN_SUCCESS;
    case MAC_MSGT_MAKE_SEND_ONCE:
        if (!(bits & MAC_TYPE_RECEIVE))
            return MAC_KERN_INVALID_RIGHT;
        g_p[pi].sorights++;
        g_p[pi].refs++;
        *pip = pi;
        return MAC_KERN_SUCCESS;
    case MAC_MSGT_MOVE_RECEIVE:
        if (!(bits & MAC_TYPE_RECEIVE))
            return MAC_KERN_INVALID_RIGHT;
        if (g_p[pi].immovable) {
            guard_exc(GX_IMMOVABLE, name, 0);
            return MAC_KERN_INVALID_CAPABILITY;
        }
        if (bits & MAC_TYPE_SEND) {
            g_p[pi].refs++;
            e->bits = bits & ~(uint32_t)MAC_TYPE_RECEIVE;
            e->ex_receive = true;
            g_p[pi].sname = name;
        } else {
            take_naked(idx);
        }
        g_p[pi].in_space = false;
        g_p[pi].rname = 0;
        g_p[pi].mscount = 0;
        g_p[pi].seqno = 0;
        g_p[pi].guarded = false;
        g_p[pi].strict = false;
        g_p[pi].context = 0;
        unlink_where(pi, 0, 0);
        *pip = pi;
        return MAC_KERN_SUCCESS;
    case MAC_MSGT_COPY_SEND:
        if (bits & MAC_TYPE_DEAD_NAME) {
            *pip = PORT_DEAD;
            return MAC_KERN_SUCCESS;
        }
        if (!(bits & MAC_TYPE_SEND))
            return MAC_KERN_INVALID_RIGHT;
        g_p[pi].srights++;
        g_p[pi].refs++;
        *pip = pi;
        return MAC_KERN_SUCCESS;
    case MAC_MSGT_MOVE_SEND:
    case MAC_MSGT_MOVE_SEND_ONCE:
        if (bits & MAC_TYPE_DEAD_NAME) {
            if (UREFS(bits) == 1)
                free_entry(idx);
            else if (UREFS(bits) < MAC_UREFS_MAX)
                e->bits = bits - 1;
            *pip = PORT_DEAD;
            return MAC_KERN_SUCCESS;
        }
        if (msgt == MAC_MSGT_MOVE_SEND_ONCE) {
            if (!(bits & MAC_TYPE_SEND_ONCE))
                return MAC_KERN_INVALID_RIGHT;
            *pip = take_naked(idx);
            return MAC_KERN_SUCCESS;
        }
        if (!(bits & MAC_TYPE_SEND))
            return MAC_KERN_INVALID_RIGHT;
        if (UREFS(bits) == 1) {
            if (e->pinned)
                return MAC_KERN_INVALID_CAPABILITY;
            if (bits & MAC_TYPE_RECEIVE) {
                e->bits = MAC_TYPE_RECEIVE;
                g_p[pi].refs++;
            } else {
                g_p[pi].sname = 0;
                take_naked(idx);
            }
        } else {
            g_p[pi].srights++;
            g_p[pi].refs++;
            if (UREFS(bits) < MAC_UREFS_MAX)
                e->bits = bits - 1;
        }
        *pip = pi;
        return MAC_KERN_SUCCESS;
    default:
        return MAC_KERN_INVALID_RIGHT;
    }
}

static uint32_t copyin_type(uint32_t msgt)
{
    switch (msgt) {
    case MAC_MSGT_MOVE_RECEIVE:
        return MSGT_PORT_RECEIVE;
    case MAC_MSGT_MOVE_SEND_ONCE:
    case MAC_MSGT_MAKE_SEND_ONCE:
        return MSGT_PORT_SEND_ONCE;
    default:
        return MSGT_PORT_SEND;
    }
}

static void right_destroy(uint32_t pi, uint32_t type)
{
    if (pi == PORT_DEAD || pi == 0)
        return;
    if (type == MSGT_PORT_SEND)
        release_send(pi);
    else if (type == MSGT_PORT_SEND_ONCE)
        release_send_once(pi);
    else {
        port_destroy(pi);
        port_release(pi);
    }
}

static int32_t copyout_name_locked(uint32_t pi, uint32_t type, uint32_t name)
{
    uint32_t idx;
    int32_t kr = entry_at_name(name, &idx);
    if (kr)
        return kr;
    entry *e = &g_e[idx];
    port *p = &g_p[pi];
    bool inuse = TYPE(e->bits) != 0;
    if (!p->active) {
        if (!inuse)
            free_entry(idx);
        return MAC_KERN_INVALID_CAPABILITY;
    }
    uint32_t oname = p->in_space ? p->rname : p->sname;
    if (type != MSGT_PORT_SEND_ONCE && oname) {
        if (oname != name) {
            if (!inuse)
                free_entry(idx);
            return MAC_KERN_RIGHT_EXISTS;
        }
    } else if (inuse) {
        return MAC_KERN_NAME_EXISTS;
    }
    uint32_t bits = e->bits;
    if (type == MSGT_PORT_RECEIVE) {
        p->in_space = true;
        p->rname = name;
        set_entry_port(idx, pi, bits | MAC_TYPE_RECEIVE);
        g_e[idx].ex_receive = false;
        port_release(pi);
    } else if (type == MSGT_PORT_SEND_ONCE) {
        set_entry_port(idx, pi, MAC_TYPE_SEND_ONCE | 1);
        port_release(pi);
    } else {
        if (bits & MAC_TYPE_SEND) {
            if (p->srights)
                p->srights--;
            port_release(pi);
        } else if (bits & MAC_TYPE_RECEIVE) {
            port_release(pi);
        } else {
            p->sname = name;
            set_entry_port(idx, pi, 0);
            port_release(pi);
        }
        bits = g_e[idx].bits;
        if (UREFS(bits) != MAC_UREFS_MAX)
            bits = (bits | MAC_TYPE_SEND) + 1;
        g_e[idx].bits = bits;
    }
    return MAC_KERN_SUCCESS;
}

static int32_t insert_send_fast(uint32_t name, uint32_t msgt)
{
    entry *e = lookup(name, NULL);
    if (!e)
        return MAC_KERN_INVALID_NAME;
    if (!e->obj)
        return MAC_KERN_INVALID_CAPABILITY;
    uint32_t bits = e->bits;
    if (!(bits & TYPE_PORT_RIGHTS))
        return MAC_KERN_INVALID_RIGHT;
    port *p = &g_p[e->obj - 1];
    if (!p->active)
        return MAC_KERN_INVALID_CAPABILITY;
    if (msgt == MAC_MSGT_MAKE_SEND) {
        if (!(bits & MAC_TYPE_RECEIVE))
            return MAC_KERN_INVALID_RIGHT;
        p->mscount++;
        if (!(bits & MAC_TYPE_SEND)) {
            p->srights++;
            bits |= MAC_TYPE_SEND;
        }
        if (UREFS(bits) < MAC_UREFS_MAX)
            bits++;
        e->bits = bits;
        return MAC_KERN_SUCCESS;
    }
    if (!(bits & MAC_TYPE_SEND))
        return MAC_KERN_INVALID_RIGHT;
    if (UREFS(bits) < MAC_UREFS_MAX)
        e->bits = bits + 1;
    return MAC_KERN_SUCCESS;
}

int32_t mac_ipc_insert_right(uint32_t name, uint32_t poly, uint32_t disposition)
{
    lock();
    if (!ready())
        return finish(MAC_KERN_RESOURCE_SHORTAGE);
    if (name == poly && (disposition == MAC_MSGT_MAKE_SEND || disposition == MAC_MSGT_COPY_SEND))
        return finish(insert_send_fast(name, disposition));
    uint32_t pi = 0;
    int32_t kr = copyin_locked(poly, disposition, &pi);
    if (kr)
        return finish(kr);
    uint32_t type = copyin_type(disposition);
    if (!VALID(name))
        kr = MAC_KERN_INVALID_VALUE;
    else if (pi == PORT_DEAD)
        kr = MAC_KERN_INVALID_CAPABILITY;
    else
        kr = copyout_name_locked(pi, type, name);
    if (kr)
        right_destroy(pi, type);
    return finish(kr);
}

static int32_t translate_receive(uint32_t name, uint32_t *pip)
{
    entry *e = lookup(name, NULL);
    if (!e || !e->obj)
        return MAC_KERN_INVALID_NAME;
    if (!(e->bits & MAC_TYPE_RECEIVE))
        return MAC_KERN_INVALID_RIGHT;
    *pip = e->obj - 1;
    return MAC_KERN_SUCCESS;
}

static int32_t translate_port_pset(uint32_t pname, uint32_t *pp, uint32_t sname, uint32_t *ps)
{
    entry *pe = lookup(pname, NULL), *se = lookup(sname, NULL);
    if (!pe || !se)
        return MAC_KERN_INVALID_NAME;
    if (!(pe->bits & MAC_TYPE_RECEIVE) || !(se->bits & MAC_TYPE_PORT_SET))
        return MAC_KERN_INVALID_RIGHT;
    *pp = pe->obj - 1;
    *ps = se->obj - 1;
    return MAC_KERN_SUCCESS;
}

int32_t mac_ipc_move_member(uint32_t member, uint32_t after)
{
    if (!VALID(member) || after == 0xffffffffu)
        return MAC_KERN_INVALID_RIGHT;
    lock();
    if (!ready())
        return finish(MAC_KERN_RESOURCE_SHORTAGE);
    uint32_t pi = 0, si = 0;
    int32_t kr = after ? translate_port_pset(member, &pi, after, &si) : translate_receive(member, &pi);
    if (kr)
        return finish(kr);
    if (after) {
        link_add(pi, si);
        unlink_where(pi, 0, si);
        return finish(MAC_KERN_SUCCESS);
    }
    if (!in_any_set(pi))
        return finish(MAC_KERN_NOT_IN_SET);
    unlink_where(pi, 0, 0);
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_insert_member(uint32_t name, uint32_t pset)
{
    if (!VALID(name) || !VALID(pset))
        return MAC_KERN_INVALID_RIGHT;
    lock();
    uint32_t pi = 0, si = 0;
    int32_t kr = ready() ? translate_port_pset(name, &pi, pset, &si) : MAC_KERN_RESOURCE_SHORTAGE;
    return finish(kr ? kr : link_add(pi, si));
}

int32_t mac_ipc_extract_member(uint32_t name, uint32_t pset)
{
    if (!VALID(name) || !VALID(pset))
        return MAC_KERN_INVALID_RIGHT;
    lock();
    uint32_t pi = 0, si = 0;
    int32_t kr = ready() ? translate_port_pset(name, &pi, pset, &si) : MAC_KERN_RESOURCE_SHORTAGE;
    if (kr)
        return finish(kr);
    return finish(unlink_where(pi, si, 0) ? MAC_KERN_SUCCESS : MAC_KERN_NOT_IN_SET);
}

static void guard_port(port *p, uint64_t guard, uint64_t flags)
{
    p->context = guard;
    p->guarded = true;
    p->strict = (flags & MPG_STRICT) != 0;
    if (flags & MPG_IMMOVABLE_RECEIVE)
        p->immovable = true;
}

int32_t mac_ipc_construct(const uint8_t options[24], uint64_t context, uint32_t *name)
{
    uint32_t flags, qlimit, service;
    memcpy(&flags, options, 4);
    memcpy(&qlimit, options + 4, 4);
    memcpy(&service, options + 8, 4);
    if (flags & ~(uint32_t)(MPO_OPTIONS_MASK | MPO_TYPE_MASK))
        return MAC_KERN_INVALID_ARGUMENT;
    switch (flags & MPO_TYPE_MASK) {
    case 0:
    case MPO_REPLY_PORT:
    case MPO_WEAK_REPLY_PORT:
    case MPO_NOTIFICATION_PORT:
    case MPO_EXCEPTION_PORT:
    case MPO_CONNECTION_PORT_WITH_PORT_ARRAY:
        break;
    case MPO_SERVICE_PORT:
        return MAC_KERN_DENIED;
    case MPO_CONNECTION_PORT:
        if (!service)
            return MAC_KERN_INVALID_ARGUMENT;
        break;
    default:
        return MAC_KERN_INVALID_ARGUMENT;
    }
    if ((flags & MPO_QLIMIT) && qlimit > QLIMIT_MAX)
        return MAC_KERN_INVALID_VALUE;
    if (flags & MPO_TG_BLOCK_TRACKING)
        return MAC_KERN_DENIED;
    lock();
    if (!ready())
        return finish(MAC_KERN_RESOURCE_SHORTAGE);
    uint32_t pi = 0;
    int32_t kr = alloc_receive(name, 0, &pi);
    if (kr)
        return finish(kr);
    port *p = &g_p[pi];
    if (flags & MPO_IMMOVABLE_RECEIVE)
        p->immovable = true;
    if (flags & MPO_INSERT_SEND_RIGHT) {
        p->mscount++;
        p->srights++;
        g_e[*name >> 8].bits = MAC_TYPE_SEND | MAC_TYPE_RECEIVE | 1;
    }
    if (flags & MPO_QLIMIT)
        p->qlimit = qlimit;
    if (flags & (MPO_IMPORTANCE_RECEIVER | MPO_DENAP_RECEIVER | MPO_TEMPOWNER)) {
        p->impdonation = true;
        if (flags & MPO_TEMPOWNER)
            p->tempowner = true;
    }
    if (flags & MPO_CONTEXT_AS_GUARD)
        guard_port(p, context, (flags & MPO_STRICT) ? MPG_STRICT : 0);
    else
        p->context = context;
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_destruct(uint32_t name, int32_t srdelta, uint64_t guard)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_NAME;
    lock();
    uint32_t idx;
    entry *e = ready() ? lookup(name, &idx) : NULL;
    if (!e)
        return finish(MAC_KERN_INVALID_NAME);
    uint32_t bits = e->bits, pi = e->obj - 1;
    if (!(bits & MAC_TYPE_RECEIVE))
        return finish(MAC_KERN_INVALID_RIGHT);
    if (srdelta && !(bits & MAC_TYPE_SEND))
        return finish(MAC_KERN_INVALID_RIGHT);
    if (srdelta > 0)
        return finish(MAC_KERN_INVALID_VALUE);
    if (g_p[pi].guarded && guard != g_p[pi].context) {
        guard_exc(GX_DESTROY, name, g_p[pi].context);
        return finish(MAC_KERN_INVALID_ARGUMENT);
    }
    if (srdelta) {
        uint32_t urefs = UREFS(bits);
        if (uref_underflow(urefs, srdelta))
            return finish(MAC_KERN_INVALID_VALUE);
        if (urefs == MAC_UREFS_MAX && srdelta != -MAC_UREFS_MAX)
            srdelta = 0;
        if ((int64_t)urefs + srdelta == 0) {
            if (g_p[pi].srights)
                g_p[pi].srights--;
            e->bits = MAC_TYPE_RECEIVE;
        } else {
            e->bits = (uint32_t)((int64_t)bits + srdelta);
        }
    }
    return finish(receive_gone(idx, pi));
}

int32_t mac_ipc_guard(uint32_t name, uint64_t guard, uint64_t flags)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_NAME;
    lock();
    uint32_t pi = 0;
    int32_t kr = ready() ? translate_receive(name, &pi) : MAC_KERN_RESOURCE_SHORTAGE;
    if (kr)
        return finish(kr);
    if (g_p[pi].context)
        return finish(MAC_KERN_INVALID_ARGUMENT);
    guard_port(&g_p[pi], guard, flags);
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_unguard(uint32_t name, uint64_t guard)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_NAME;
    lock();
    uint32_t pi = 0;
    int32_t kr = ready() ? translate_receive(name, &pi) : MAC_KERN_RESOURCE_SHORTAGE;
    if (kr)
        return finish(kr);
    port *p = &g_p[pi];
    if (!p->guarded || p->context != guard) {
        guard_exc(p->guarded ? GX_INCORRECT : GX_UNGUARDED, name, p->guarded ? p->context : 0);
        return finish(MAC_KERN_INVALID_ARGUMENT);
    }
    p->context = 0;
    p->guarded = p->strict = false;
    return finish(MAC_KERN_SUCCESS);
}

static void status(const port *p, mac_port_status *s)
{
    memset(s, 0, sizeof *s);
    s->pset = in_any_set((uint32_t)(p - g_p));
    s->seqno = p->seqno;
    s->qlimit = p->qlimit;
    s->msgcount = p->msgcount;
    s->mscount = p->mscount;
    s->sorights = p->sorights;
    s->srights = p->srights > 0;
    s->pdrequest = p->pdrequest != 0;
    s->nsrequest = p->nsrequest != 0;
    if (p->impdonation) {
        s->flags |= STATUS_IMP_DONATION;
        if (p->tempowner)
            s->flags |= STATUS_TEMPOWNER;
    }
    if (p->guarded) {
        s->flags |= STATUS_GUARDED;
        if (p->strict)
            s->flags |= STATUS_STRICT_GUARD;
        if (p->immovable)
            s->flags |= STATUS_GUARD_IMMOVABLE;
    }
}

int32_t mac_ipc_get_attributes(uint32_t name, int32_t flavor, uint32_t *info, uint32_t *count)
{
    uint32_t pi = 0;
    int32_t kr;
    lock();
    if (!ready())
        return finish(MAC_KERN_RESOURCE_SHORTAGE);
    switch (flavor) {
    case FLAVOR_LIMITS:
        if (*count < 1)
            return finish(MAC_KERN_FAILURE);
        if (!VALID(name)) {
            *count = 0;
            return finish(MAC_KERN_SUCCESS);
        }
        if ((kr = translate_receive(name, &pi)))
            return finish(kr);
        info[0] = g_p[pi].qlimit;
        *count = 1;
        return finish(MAC_KERN_SUCCESS);
    case FLAVOR_RECEIVE_STATUS:
    case FLAVOR_INFO_EXT: {
        uint32_t need = flavor == FLAVOR_RECEIVE_STATUS ? COUNT_STATUS : COUNT_INFO_EXT;
        if (*count < need)
            return finish(MAC_KERN_FAILURE);
        if (!VALID(name))
            return finish(MAC_KERN_INVALID_RIGHT);
        if ((kr = translate_receive(name, &pi)))
            return finish(kr);
        mac_port_status s;
        status(&g_p[pi], &s);
        memset(info, 0, need * 4);
        memcpy(info, &s, sizeof s);
        *count = need;
        return finish(MAC_KERN_SUCCESS);
    }
    case FLAVOR_DNREQUESTS_SIZE:
        if (*count < 1)
            return finish(MAC_KERN_FAILURE);
        info[0] = 0;
        if (!VALID(name))
            return finish(MAC_KERN_SUCCESS);
        if ((kr = translate_receive(name, &pi)))
            return finish(kr);
        *count = 1;
        return finish(MAC_KERN_SUCCESS);
    case FLAVOR_SERVICE_THROTTLED:
        if (!VALID(name))
            return finish(MAC_KERN_INVALID_RIGHT);
        if ((kr = translate_receive(name, &pi)))
            return finish(kr);
        return finish(MAC_KERN_INVALID_CAPABILITY);
    default:
        return finish(MAC_KERN_INVALID_ARGUMENT);
    }
}

uint32_t mac_ipc_reply_port(void)
{
    lock();
    uint32_t name = 0;
    if (!ready() || alloc_receive(&name, 0, NULL))
        name = 0;
    unlock();
    return name;
}

uint32_t mac_ipc_special_reply_port(void)
{
    lock();
    uint32_t name = 0, pi = 0;
    if (!ready() || alloc_receive(&name, 0, &pi)) {
        unlock();
        return 0;
    }
    if (g_special_reply && g_special_reply < g_np)
        g_p[g_special_reply].special_reply = false;
    g_special_reply = pi;
    port *p = &g_p[pi];
    p->special_reply = true;
    p->mscount++;
    p->srights++;
    g_e[name >> 8].bits = MAC_TYPE_SEND | MAC_TYPE_RECEIVE | 1;
    unlock();
    return name;
}
uint32_t mac_ipc_names(uint32_t *names, uint32_t *types, uint32_t max)
{
    lock();
    uint32_t n = 0;
    for (uint32_t i = 1; ready() && i < g_ne; i++) {
        uint32_t t = TYPE(g_e[i].bits);
        if (!t)
            continue;
        if (n < max) {
            names[n] = NAME(i, g_e[i].gen);
            types[n] = t;
        }
        n++;
    }
    unlock();
    return n;
}

void mac_ipc_space_basic(uint32_t *size, uint32_t *inuse)
{
    lock();
    uint32_t n = 0;
    for (uint32_t i = 1; ready() && i < g_ne; i++)
        n += TYPE(g_e[i].bits) != 0;
    *size = g_ne;
    *inuse = n;
    unlock();
}

static uint32_t object_hash(uint32_t obj) { return obj ? (obj * 0x9e3779b1u) | 1u : 0; }

uint32_t mac_ipc_space_table(mac_ipc_name_info *out, uint32_t max)
{
    lock();
    uint32_t n = ready() ? g_ne : 0;
    for (uint32_t i = 0; i < n && i < max; i++) {
        const entry *e = &g_e[i];
        mac_ipc_name_info *o = &out[i];
        memset(o, 0, sizeof *o);
        o->name = i ? NAME(i, e->gen) : 0xffu;
        o->type = i ? TYPE(e->bits) : 0;
        o->urefs = i ? UREFS(e->bits) : 0;
        o->object = i ? object_hash(e->obj) : 0;
        o->next = i ? (TYPE(e->bits) ? 0 : e->next_free) : g_efree;
    }
    unlock();
    return n;
}

static int name_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static int32_t translate_pset(uint32_t name, uint32_t *ps)
{
    entry *e = lookup(name, NULL);
    if (!e || !e->obj)
        return MAC_KERN_INVALID_NAME;
    if (!(e->bits & MAC_TYPE_PORT_SET))
        return MAC_KERN_INVALID_RIGHT;
    *ps = e->obj - 1;
    return MAC_KERN_SUCCESS;
}

int32_t mac_ipc_set_members(uint32_t pset, uint32_t *names, uint32_t max, uint32_t *count)
{
    if (!VALID(pset))
        return MAC_KERN_INVALID_RIGHT;
    lock();
    uint32_t si = 0;
    int32_t kr = ready() ? translate_pset(pset, &si) : MAC_KERN_RESOURCE_SHORTAGE;
    if (kr)
        return finish(kr);
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_nlinks; i++) {
        if (g_links[i].pset != si)
            continue;
        if (n < max)
            names[n] = g_p[g_links[i].port].rname;
        n++;
    }
    if (names && n)
        qsort(names, n < max ? n : max, sizeof *names, name_cmp);
    *count = n;
    return finish(MAC_KERN_SUCCESS);
}

static int32_t receive_port(uint32_t name, uint32_t *pi)
{
    lock();
    return ready() ? translate_receive(name, pi) : MAC_KERN_RESOURCE_SHORTAGE;
}

int32_t mac_ipc_set_mscount(uint32_t name, uint32_t mscount)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_RIGHT;
    uint32_t pi = 0;
    int32_t kr = receive_port(name, &pi);
    if (!kr)
        g_p[pi].mscount = mscount;
    return finish(kr);
}

int32_t mac_ipc_set_seqno(uint32_t name, uint32_t seqno)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_RIGHT;
    uint32_t pi = 0;
    int32_t kr = receive_port(name, &pi);
    if (!kr)
        g_p[pi].seqno = seqno;
    return finish(kr);
}

int32_t mac_ipc_get_context(uint32_t name, uint64_t *context)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_RIGHT;
    uint32_t pi = 0;
    int32_t kr = receive_port(name, &pi);
    if (!kr)
        *context = g_p[pi].strict ? 0 : g_p[pi].context;
    return finish(kr);
}

int32_t mac_ipc_set_context(uint32_t name, uint64_t context)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_RIGHT;
    uint32_t pi = 0;
    int32_t kr = receive_port(name, &pi);
    if (kr)
        return finish(kr);
    if (g_p[pi].strict) {
        guard_exc(GX_SET_CONTEXT, name, g_p[pi].context);
        return finish(MAC_KERN_INVALID_ARGUMENT);
    }
    g_p[pi].context = context;
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_swap_guard(uint32_t name, uint64_t old_guard, uint64_t new_guard)
{
    if (!VALID(name))
        return MAC_KERN_INVALID_NAME;
    lock();
    uint32_t pi = 0;
    int32_t kr = ready() ? translate_receive(name, &pi) : MAC_KERN_RESOURCE_SHORTAGE;
    if (kr)
        return finish(kr);
    port *p = &g_p[pi];
    if (!p->guarded || p->strict || p->context != old_guard) {
        guard_exc(!p->guarded ? GX_UNGUARDED : p->strict ? GX_SET_CONTEXT : GX_INCORRECT, name, p->guarded ? p->context : 0);
        return finish(MAC_KERN_INVALID_ARGUMENT);
    }
    p->context = new_guard;
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_get_srights(uint32_t name, uint32_t *srights)
{
    lock();
    uint32_t pi = 0;
    int32_t kr = ready() ? translate_receive(name, &pi) : MAC_KERN_RESOURCE_SHORTAGE;
    if (!kr)
        *srights = g_p[pi].srights;
    return finish(kr);
}

int32_t mac_ipc_receive_kr(uint32_t name)
{
    lock();
    uint32_t pi = 0;
    return finish(ready() ? translate_receive(name, &pi) : MAC_KERN_RESOURCE_SHORTAGE);
}

static int32_t donation(port *p, bool tempowner)
{
    if (p->ko != MAC_KO_NONE || p->special_reply)
        return MAC_KERN_INVALID_ARGUMENT;
    p->impdonation = true;
    if (tempowner)
        p->tempowner = true;
    return MAC_KERN_SUCCESS;
}

static int32_t set_attr_locked(uint32_t pi, int32_t flavor, const uint32_t *info)
{
    switch (flavor) {
    case FLAVOR_LIMITS:
        g_p[pi].qlimit = info[0];
        return MAC_KERN_SUCCESS;
    case FLAVOR_DNREQUESTS_SIZE:
        return MAC_KERN_SUCCESS;
    case FLAVOR_TEMPOWNER:
        return donation(&g_p[pi], true);
    case FLAVOR_IMPORTANCE_RECEIVER:
    case FLAVOR_DENAP_RECEIVER:
        return donation(&g_p[pi], false);
    default:
        return MAC_KERN_INVALID_CAPABILITY;
    }
}

int32_t mac_ipc_set_attributes(uint32_t name, int32_t flavor, const uint32_t *info, uint32_t count)
{
    switch (flavor) {
    case FLAVOR_LIMITS:
        if (count < 1)
            return MAC_KERN_FAILURE;
        if (info[0] > QLIMIT_MAX)
            return MAC_KERN_INVALID_VALUE;
        break;
    case FLAVOR_DNREQUESTS_SIZE:
        if (count < 1)
            return MAC_KERN_FAILURE;
        break;
    case FLAVOR_TEMPOWNER:
    case FLAVOR_IMPORTANCE_RECEIVER:
    case FLAVOR_DENAP_RECEIVER:
    case FLAVOR_SERVICE_THROTTLED:
        break;
    default:
        return MAC_KERN_INVALID_ARGUMENT;
    }
    if (!VALID(name))
        return MAC_KERN_INVALID_RIGHT;
    uint32_t pi = 0;
    int32_t kr = receive_port(name, &pi);
    return finish(kr ? kr : set_attr_locked(pi, flavor, info));
}

int32_t mac_ipc_assert_attributes(uint32_t name, int32_t flavor, const uint32_t *info, uint32_t count)
{
    if (flavor != FLAVOR_GUARD_INFO)
        return MAC_KERN_INVALID_ARGUMENT;
    if (count < COUNT_GUARD_INFO)
        return MAC_KERN_FAILURE;
    if (!VALID(name))
        return MAC_KERN_INVALID_RIGHT;
    uint32_t pi = 0;
    int32_t kr = receive_port(name, &pi);
    if (kr)
        return finish(kr);
    uint64_t guard = (uint64_t)info[0] | (uint64_t)info[1] << 32;
    port *p = &g_p[pi];
    if (!p->guarded || !p->strict || p->context != guard) {
        guard_exc(p->guarded ? GX_INCORRECT : GX_UNGUARDED, name, p->guarded ? p->context : 0);
        return finish(MAC_KERN_INVALID_ARGUMENT);
    }
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_peek(uint32_t name, uint32_t *seqno, mac_ipc_peeked *out)
{
    lock();
    uint32_t pi = 0;
    int32_t kr = ready() ? translate_receive(name, &pi) : MAC_KERN_RESOURCE_SHORTAGE;
    if (kr)
        return finish(kr);
    port *p = &g_p[pi];
    uint32_t want = *seqno ? *seqno : p->seqno;
    if (want < p->seqno || want - p->seqno >= p->msgcount)
        return finish(MAC_KERN_FAILURE);
    const kmsg *m = p->head;
    for (uint32_t k = want - p->seqno; k; k--)
        m = m->next;
    uint32_t inflate = 0;
    for (uint32_t i = 0; i < m->m.ndesc; i++)
        inflate += m->m.desc[i].type == MAC_DESC_PORT ? 4 : 0;
    *seqno = want;
    out->size = m->m.size + inflate;
    out->id = m->m.id;
    out->kernel = m->kernel;
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_kobject_kind(uint32_t name, mac_ko *ko)
{
    lock();
    entry *e = ready() ? lookup(name, NULL) : NULL;
    if (!e || !e->obj)
        return finish(MAC_KERN_INVALID_NAME);
    if (!(e->bits & (MAC_TYPE_SEND | MAC_TYPE_RECEIVE)))
        return finish(MAC_KERN_INVALID_RIGHT);
    *ko = g_p[e->obj - 1].timer ? MAC_KO_TIMER : g_p[e->obj - 1].ko;
    return finish(MAC_KERN_SUCCESS);
}

int32_t mac_ipc_copyin(uint32_t name, uint32_t msgt, mac_right *r)
{
    r->type = copyin_type(msgt);
    r->port = 0;
    if (msgt < MAC_MSGT_MOVE_RECEIVE || msgt > MAC_MSGT_MAKE_SEND_ONCE)
        return MAC_KERN_INVALID_VALUE;
    if (name == 0 || name == PORT_DEAD) {
        r->port = name;
        return MAC_KERN_SUCCESS;
    }
    lock();
    uint32_t pi = 0;
    int32_t kr = ready() ? copyin_locked(name, msgt, &pi) : MAC_KERN_RESOURCE_SHORTAGE;
    r->port = kr ? 0 : pi;
    return finish(kr);
}

void mac_ipc_right_drop(mac_right r)
{
    lock();
    right_destroy(r.port, r.type);
    unlock();
}

int32_t mac_ipc_copyout_name(mac_right r, uint32_t name)
{
    if (r.port == 0 || r.port == PORT_DEAD)
        return MAC_KERN_INVALID_CAPABILITY;
    lock();
    int32_t kr = copyout_name_locked(r.port, r.type, name);
    if (kr)
        right_destroy(r.port, r.type);
    return finish(kr);
}

static uint32_t copyout_locked(uint32_t pi, uint32_t type)
{
    if (pi == 0 || pi == PORT_DEAD)
        return pi;
    port *p = &g_p[pi];
    uint32_t name = type == MSGT_PORT_SEND_ONCE ? 0 : (p->in_space ? p->rname : p->sname);
    if (!name && !new_entry(&name))
        name = 0;
    if (!name || copyout_name_locked(pi, type, name)) {
        right_destroy(pi, type);
        name = PORT_DEAD;
    }
    return name;
}

uint32_t mac_ipc_copyout(mac_right r)
{
    if (r.port == 0 || r.port == PORT_DEAD)
        return r.port;
    lock();
    uint32_t name = copyout_locked(r.port, r.type);
    unlock();
    return name;
}

/** @brief Whether the entry bits hold the right a reply disposition takes (ipc_right_copyin_check_reply). */
static bool reply_ok(uint32_t bits, uint32_t disp)
{
    switch (disp) {
    case MAC_MSGT_MAKE_SEND:
    case MAC_MSGT_MAKE_SEND_ONCE:
        return (bits & MAC_TYPE_RECEIVE) != 0;
    case MAC_MSGT_MOVE_SEND_ONCE:
        return (bits & MAC_TYPE_SEND_ONCE) != 0;
    default:
        return (bits & MAC_TYPE_SEND) != 0;
    }
}

static void desc_rights_drop(mac_msg *m, uint32_t upto)
{
    for (uint32_t i = 0; i < upto; i++) {
        mac_kdesc *d = &m->desc[i];
        if (d->type == MAC_DESC_PORT || d->type == MAC_DESC_GUARDED) {
            right_destroy(d->right.port, d->right.type);
            d->right.port = 0;
        } else if (d->type == MAC_DESC_OOL_PORTS && d->rights) {
            for (uint32_t j = 0; j < d->count; j++)
                right_destroy(d->rights[j].port, d->rights[j].type);
            free(d->rights);
            d->rights = NULL;
        }
    }
}

static void dest_drop(uint32_t pi, uint32_t type)
{
    if (type == MSGT_PORT_SEND_ONCE)
        release_send_once(pi);
    else
        release_send(pi);
}

/** @brief A descriptor port right taken for the message: 0 or the mach_msg error. */
static uint32_t desc_copyin(uint32_t name, uint32_t disp, mac_right *r)
{
    r->type = copyin_type(disp);
    if (!VALID(name)) {
        r->port = name;
        return 0;
    }
    uint32_t pi = 0;
    if (disp < MAC_MSGT_MOVE_RECEIVE || disp > MAC_MSGT_MAKE_SEND_ONCE || copyin_locked(name, disp, &pi))
        return SEND_INVALID_RIGHT;
    r->port = pi;
    return 0;
}

/** @brief A guarded port descriptor's receive right: the guard must be what the sender says it is, else the Mac's
 * kGUARD_EXC_INCORRECT_GUARD ends the process. */
static uint32_t guarded_copyin(mac_kdesc *d)
{
    d->right.type = MSGT_PORT_RECEIVE;
    if (!VALID(d->name)) {
        d->right.port = d->name;
        return 0;
    }
    entry *e = lookup(d->name, NULL);
    if (!e || !(e->bits & MAC_TYPE_RECEIVE))
        return SEND_INVALID_RIGHT;
    port *p = &g_p[e->obj - 1];
    bool ok = ((d->flags & GUARD_UNGUARDED_ON_SEND) && !p->guarded && !d->context) || (p->guarded && p->context == d->context);
    if (!ok) {
        guard_exc(GX_INCORRECT, d->name, p->context);
        return SEND_INVALID_RIGHT;
    }
    uint32_t pi = 0;
    if (copyin_locked(d->name, MAC_MSGT_MOVE_RECEIVE, &pi))
        return SEND_INVALID_RIGHT;
    d->right.port = pi;
    d->flags |= GUARD_UNGUARDED_ON_SEND;
    return 0;
}

static uint32_t body_copyin(mac_msg *m, uint32_t dest, bool *circular)
{
    for (uint32_t i = 0; i < m->ndesc; i++) {
        mac_kdesc *d = &m->desc[i];
        uint32_t mr = 0;
        switch (d->type) {
        case MAC_DESC_PORT:
            mr = desc_copyin(d->name, d->disp, &d->right);
            if (!mr && d->right.type == MSGT_PORT_RECEIVE && d->right.port == dest)
                *circular = true;
            break;
        case MAC_DESC_GUARDED:
            mr = guarded_copyin(d);
            if (!mr && d->right.port == dest)
                *circular = true;
            break;
        case MAC_DESC_OOL_PORTS:
            if (d->bad) {
                mr = SEND_INVALID_MEMORY;
                break;
            }
            d->rights = calloc(d->count ? d->count : 1, sizeof *d->rights);
            if (!d->rights) {
                mr = SEND_INVALID_MEMORY;
                break;
            }
            for (uint32_t j = 0; j < d->count && !mr; j++) {
                mr = desc_copyin(d->names[j], d->disp, &d->rights[j]);
                if (mr) {
                    for (uint32_t k = 0; k < j; k++)
                        right_destroy(d->rights[k].port, d->rights[k].type);
                    free(d->rights);
                    d->rights = NULL;
                } else if (d->rights[j].type == MSGT_PORT_RECEIVE && d->rights[j].port == dest) {
                    *circular = true;
                }
            }
            break;
        default:
            if (d->bad)
                mr = SEND_INVALID_MEMORY;
            break;
        }
        if (mr) {
            desc_rights_drop(m, i);
            return mr;
        }
    }
    return 0;
}

/** @brief The rights of a message whose send failed go back into the space as a pseudo-receive puts them
 * (ipc_kmsg_copyout_pseudo): the destination as a port, not turned round. */
static void pseudo_locked(mac_msg *m, uint32_t dest, uint32_t dtype)
{
    uint32_t rtype = m->reply.type;
    m->remote = copyout_locked(dest, dtype);
    m->local = copyout_locked(m->reply.port, rtype);
    m->reply.port = 0;
    m->bits = (m->bits & ~0x1f1fu) | dtype | (m->bits >> 8 & 0x1f ? rtype << 8 : 0);
    for (uint32_t i = 0; i < m->ndesc; i++) {
        mac_kdesc *d = &m->desc[i];
        if (d->type == MAC_DESC_PORT || d->type == MAC_DESC_GUARDED) {
            d->name = copyout_locked(d->right.port, d->right.type);
            d->disp = (uint8_t)d->right.type;
            d->right.port = 0;
            if (d->type == MAC_DESC_GUARDED)
                d->flags &= (uint16_t)~GUARD_UNGUARDED_ON_SEND;
        } else if (d->type == MAC_DESC_OOL_PORTS && d->rights) {
            for (uint32_t j = 0; j < d->count; j++)
                d->names[j] = copyout_locked(d->rights[j].port, d->rights[j].type);
            d->disp = (uint8_t)copyin_type(d->disp);
            free(d->rights);
            d->rights = NULL;
        }
    }
}

static bool full(const port *p, uint32_t dtype)
{
    return dtype == MSGT_PORT_SEND_ONCE ? p->msgcount >= QLIMIT_KERNEL : p->msgcount >= p->qlimit;
}

static void sp_arm(uint32_t pi, uint32_t name)
{
    for (uint32_t i = 0; i < g_nreq; i++)
        if (g_req[i].port == pi && g_req[i].name == name && g_req[i].sp)
            g_req[i].armed = true;
}

uint32_t mac_ipc_msg_send(mac_msg *m, uint32_t flags, int64_t timeout_ns)
{
    lock();
    if (!ready())
        return finish(SEND_INVALID_DEST);
    uint32_t ddisp = m->bits & 0x1f, rdisp = m->bits >> 8 & 0x1f;
    entry *de = lookup(m->remote, NULL);
    if (!de || !(de->bits & TYPE_PORT_RIGHTS))
        return finish(SEND_INVALID_DEST);
    bool rvalid = VALID(m->local), same = rvalid && m->local == m->remote;
    if (rvalid) {
        entry *re = lookup(m->local, NULL);
        if (!re || !(re->bits & TYPE_PORT_RIGHTS) || !reply_ok(re->bits, rdisp))
            return finish(SEND_INVALID_REPLY);
    }
    m->reply.port = rvalid ? 0 : m->local;
    m->reply.type = rdisp ? copyin_type(rdisp) : 0;
    uint32_t dest = 0, rpi = 0;
    bool joint = same && ddisp != MAC_MSGT_MAKE_SEND && ddisp != MAC_MSGT_MAKE_SEND_ONCE && rdisp != MAC_MSGT_MAKE_SEND &&
                 rdisp != MAC_MSGT_MAKE_SEND_ONCE;
    if (joint && copyin_locked(m->local, MAC_MSGT_COPY_SEND, &rpi))
        return finish(SEND_INVALID_REPLY);
    if (copyin_locked(m->remote, ddisp, &dest)) {
        if (joint)
            right_destroy(rpi, MSGT_PORT_SEND);
        return finish(SEND_INVALID_DEST);
    }
    uint32_t dtype = copyin_type(ddisp);
    if (rvalid) {
        if (!joint && copyin_locked(m->local, rdisp, &rpi))
            rpi = PORT_DEAD;
        m->reply.port = rpi;
    }
    if (flags & MAC_SEND_FLAG_KOBJECT_CALL) {
        dest_drop(dest, dtype);
        right_destroy(m->reply.port, m->reply.type);
        guard_fatal();
        return finish(SEND_INVALID_OPTIONS);
    }
    bool circular = false;
    uint32_t mr = body_copyin(m, dest, &circular);
    if (mr) {
        dest_drop(dest, dtype);
        right_destroy(m->reply.port, m->reply.type);
        m->reply.port = 0;
        return finish(mr);
    }
    if (circular) {
        dest_drop(dest, dtype);
        msg_drop_rights(m);
        return finish(0);
    }
    int64_t deadline = timeout_ns < 0 ? -1 : now_ns() + timeout_ns;
    for (;;) {
        port *p = &g_p[dest];
        if (!p->active || !full(p, dtype))
            break;
        if (flags & MAC_SEND_FLAG_NOTIFY)
            sp_arm(dest, m->remote);
        if ((flags & MAC_SEND_FLAG_TIMEOUT) && (timeout_ns == 0 || now_ns() >= deadline)) {
            pseudo_locked(m, dest, dtype);
            return finish(SEND_TIMED_OUT);
        }
        g_waiters++;
        cond_wait((flags & MAC_SEND_FLAG_TIMEOUT) ? deadline : -1);
        g_waiters--;
    }
    if (!g_p[dest].active) {
        dest_drop(dest, dtype);
        msg_drop_rights(m);
        return finish(0);
    }
    kmsg *k = calloc(1, sizeof *k);
    if (!k) {
        pseudo_locked(m, dest, dtype);
        return finish(SEND_TIMED_OUT);
    }
    k->dest = dest;
    k->dest_type = dtype;
    k->m = *m;
    memset(m, 0, sizeof *m);
    enqueue(dest, k);
    return finish(0);
}

/** @brief The oldest message on port pi, or on any member of port set pi; *from is the port it is on. */
static kmsg *pick(bool set, uint32_t obj, uint32_t *from)
{
    if (!set) {
        *from = obj;
        return g_p[obj].head;
    }
    kmsg *best = NULL;
    for (uint32_t i = 0; i < g_nlinks; i++) {
        if (g_links[i].pset != obj)
            continue;
        kmsg *k = g_p[g_links[i].port].head;
        if (k && (!best || k->stamp < best->stamp)) {
            best = k;
            *from = g_links[i].port;
        }
    }
    return best;
}

static void dequeue(uint32_t pi)
{
    port *p = &g_p[pi];
    kmsg *k = p->head;
    p->head = k->next;
    if (!p->head)
        p->tail = NULL;
    p->msgcount--;
    wake_all();
}

/** @brief Consumes the destination right of a received message and returns the name the receiver knows the port by
 * (ipc_object_copyout_dest): its receive right's, none when the receive right is elsewhere, dead when the port is. */
static uint32_t dest_copyout(uint32_t pi, uint32_t type)
{
    port *p = &g_p[pi];
    uint32_t name = p->active ? (p->in_space ? p->rname : 0) : PORT_DEAD;
    if (type == MSGT_PORT_SEND_ONCE)
        sonce_drop(pi);
    else
        release_send(pi);
    return name;
}

static void desc_copyout(mac_kdesc *d, const mac_rcv *r)
{
    switch (d->type) {
    case MAC_DESC_PORT:
        d->name = copyout_locked(d->right.port, d->right.type);
        d->disp = (uint8_t)d->right.type;
        break;
    case MAC_DESC_GUARDED:
        d->disp = MSGT_PORT_RECEIVE;
        if (!(r->opt & OPT_RCV_GUARDED_DESC)) {
            right_destroy(d->right.port, d->right.type);
            d->name = 0;
            d->context = 0;
            break;
        }
        d->name = copyout_locked(d->right.port, d->right.type);
        if (VALID(d->name) && (d->flags & GUARD_IMMOVABLE_RECEIVE)) {
            port *p = &g_p[d->right.port];
            p->guarded = true;
            p->strict = false;
            p->immovable = true;
            p->context = r->buf;
            d->context = r->buf;
            d->flags &= (uint16_t)~GUARD_UNGUARDED_ON_SEND;
        }
        break;
    case MAC_DESC_OOL_PORTS:
        for (uint32_t j = 0; d->rights && j < d->count; j++)
            d->names[j] = copyout_locked(d->rights[j].port, d->rights[j].type);
        d->disp = (uint8_t)copyin_type(d->disp);
        free(d->rights);
        d->rights = NULL;
        break;
    default:
        break;
    }
    d->right.port = 0;
}

static bool still_there(uint32_t name, bool set, uint32_t obj)
{
    entry *e = lookup(name, NULL);
    if (!e || e->obj != obj + 1 || !(e->bits & (set ? MAC_TYPE_PORT_SET : MAC_TYPE_RECEIVE)))
        return false;
    return set || (g_p[obj].active && g_p[obj].in_space && g_p[obj].rname == name);
}

uint32_t mac_ipc_msg_receive(mac_rcv *r, mac_msg *out)
{
    memset(out, 0, sizeof *out);
    lock();
    if (!ready())
        return finish(RCV_INVALID_NAME);
    entry *e = lookup(r->name, NULL);
    if (!e || !e->obj || !(e->bits & (MAC_TYPE_RECEIVE | MAC_TYPE_PORT_SET)))
        return finish(RCV_INVALID_NAME);
    bool set = (e->bits & MAC_TYPE_PORT_SET) != 0;
    uint32_t obj = e->obj - 1, pi = 0;
    int64_t deadline = r->timeout_ns < 0 ? -1 : now_ns() + r->timeout_ns;
    kmsg *k;
    for (;;) {
        k = pick(set, obj, &pi);
        if (k)
            break;
        if (r->timeout_ns == 0 || (deadline >= 0 && now_ns() >= deadline))
            return finish(RCV_TIMED_OUT);
        g_waiters++;
        cond_wait(deadline);
        g_waiters--;
        if (!still_there(r->name, set, obj))
            return finish(RCV_PORT_CHANGED);
    }
    port *p = &g_p[pi];
    if ((uint64_t)k->m.size + r->trailer > r->size && (r->opt & OPT_RCV_LARGE)) {
        r->need = k->m.size;
        r->recv_name = p->rname;
        return finish(RCV_TOO_LARGE);
    }
    dequeue(pi);
    r->seqno = p->seqno++;
    r->context = p->context;
    r->kernel = k->kernel;
    uint32_t rtype = k->m.reply.type;
    if ((uint64_t)k->m.size + r->trailer > r->size) {
        uint32_t reply = VALID(k->m.reply.port) ? 0 : k->m.reply.port;
        msg_drop_rights(&k->m);
        out->bits = (k->m.bits & ~0x801f1f1fu) | rtype | k->dest_type << 8;
        out->size = 24;
        out->remote = reply;
        out->local = dest_copyout(pi, k->dest_type);
        out->voucher = k->m.voucher;
        out->id = k->m.id;
        r->kernel = true;
        msg_free(&k->m);
        free(k);
        return finish(RCV_TOO_LARGE);
    }
    spnotify(pi);
    *out = k->m;
    out->remote = copyout_locked(k->m.reply.port, rtype);
    out->reply.port = 0;
    out->local = dest_copyout(pi, k->dest_type);
    out->bits = (k->m.bits & ~0x1f1f1fu) | rtype | k->dest_type << 8;
    for (uint32_t i = 0; i < out->ndesc; i++)
        desc_copyout(&out->desc[i], r);
    free(k);
    return finish(0);
}

static int32_t request_alloc(uint32_t name, bool sp, uint32_t sync, uint32_t n, mac_right *prev)
{
    entry *e = lookup(name, NULL);
    if (!e)
        return MAC_KERN_INVALID_NAME;
    if (e->bits & TYPE_PORT_RIGHTS) {
        uint32_t pi = e->obj - 1;
        request old;
        if (req_take(pi, name, &old))
            prev->port = old.notify;
        if (!n)
            return MAC_KERN_SUCCESS;
        port *p = &g_p[pi];
        if (sp && sync && ((e->bits & MAC_TYPE_SEND_ONCE) || p->ko != MAC_KO_NONE || !full(p, MSGT_PORT_SEND))) {
            notify_send(n, NOTIFY_SEND_POSSIBLE, true, name);
            return MAC_KERN_SUCCESS;
        }
        request r = { pi, name, n, sp, sp && sync };
        if (!req_add(r)) {
            if (prev->port) {
                req_add((request){ pi, name, prev->port, false, false });
                prev->port = 0;
            }
            return MAC_KERN_RESOURCE_SHORTAGE;
        }
        return MAC_KERN_SUCCESS;
    }
    if (!n)
        return MAC_KERN_SUCCESS;
    if (sp && (e->bits & MAC_TYPE_DEAD_NAME)) {
        if (UREFS(e->bits) < MAC_UREFS_MAX)
            e->bits++;
        notify_send(n, NOTIFY_DEAD_NAME, true, name);
        return MAC_KERN_SUCCESS;
    }
    return (e->bits & (TYPE_PORT_RIGHTS | MAC_TYPE_DEAD_NAME)) ? MAC_KERN_INVALID_ARGUMENT : MAC_KERN_INVALID_RIGHT;
}

int32_t mac_ipc_request_notification(uint32_t name, int32_t id, uint32_t sync, mac_right notify, mac_right *previous)
{
    previous->port = 0;
    previous->type = MSGT_PORT_SEND_ONCE;
    if (notify.port == PORT_DEAD)
        return MAC_KERN_INVALID_CAPABILITY;
    if (!VALID(name))
        return MAC_KERN_INVALID_ARGUMENT;
    lock();
    if (!ready())
        return finish(MAC_KERN_RESOURCE_SHORTAGE);
    uint32_t n = notify.port, pi = 0;
    int32_t kr;
    switch (id) {
    case NOTIFY_PORT_DESTROYED:
        if (sync)
            return finish(MAC_KERN_INVALID_VALUE);
        if ((kr = translate_receive(name, &pi)))
            return finish(kr);
        if (g_p[pi].immovable || g_p[pi].special_reply || g_p[pi].ko != MAC_KO_NONE)
            return finish(MAC_KERN_INVALID_RIGHT);
        if (g_p[pi].pdrequest)
            return finish(MAC_KERN_FAILURE);
        g_p[pi].pdrequest = n;
        return finish(MAC_KERN_SUCCESS);
    case NOTIFY_NO_SENDERS: {
        if ((kr = translate_receive(name, &pi)))
            return finish(kr);
        port *p = &g_p[pi];
        if (p->ko != MAC_KO_NONE)
            return finish(MAC_KERN_INVALID_RIGHT);
        previous->port = p->nsrequest;
        if (p->srights == 0 && sync <= p->mscount && n) {
            p->nsrequest = 0;
            notify_send(n, NOTIFY_NO_SENDERS, true, p->mscount);
        } else {
            p->nsrequest = n;
        }
        return finish(MAC_KERN_SUCCESS);
    }
    case NOTIFY_SEND_POSSIBLE:
    case NOTIFY_DEAD_NAME:
        return finish(request_alloc(name, id == NOTIFY_SEND_POSSIBLE, sync, n, previous));
    default:
        return finish(MAC_KERN_INVALID_VALUE);
    }
}

uint32_t mac_msg_waiters(void)
{
    lock();
    uint32_t n = g_waiters;
    unlock();
    return n;
}

mac_right mac_ipc_right_copy(mac_right r)
{
    if (r.port == 0 || r.port == PORT_DEAD || r.type != MSGT_PORT_SEND)
        return r.port == PORT_DEAD ? r : (mac_right){ 0, 0 };
    lock();
    g_p[r.port].srights++;
    g_p[r.port].refs++;
    unlock();
    return r;
}

mac_ko mac_ipc_right_kobject(mac_right r, uint64_t *id)
{
    if (r.port == 0 || r.port == PORT_DEAD)
        return MAC_KO_NONE;
    lock();
    mac_ko ko = g_p[r.port].active ? g_p[r.port].ko : MAC_KO_NONE;
    if (id)
        *id = g_p[r.port].kobj;
    unlock();
    return ko;
}

bool mac_ipc_right_live(mac_right r)
{
    if (r.port == 0 || r.port == PORT_DEAD)
        return false;
    lock();
    bool live = g_p[r.port].active;
    unlock();
    return live;
}

uint32_t mac_ipc_right_tag(mac_right r)
{
    return r.port == 0 || r.port == PORT_DEAD ? 0 : object_hash(r.port + 1);
}

void mac_ipc_right_kill(mac_right r)
{
    if (r.port == 0 || r.port == PORT_DEAD)
        return;
    lock();
    uint32_t pi = r.port;
    g_p[pi].refs++;
    if (g_p[pi].active)
        port_destroy(pi);
    port_release(pi);
    right_destroy(pi, r.type);
    unlock();
}

uint32_t mac_ipc_timer_create(uint64_t *serial)
{
    lock();
    uint32_t name = 0, pi = 0;
    if (ready() && alloc_receive(&name, 0, &pi) == MAC_KERN_SUCCESS) {
        port *p = &g_p[pi];
        p->timer = *serial = ++g_timer_serial;
        p->srights++;
        p->mscount++;
        p->refs++;
    }
    unlock();
    return name;
}

int32_t mac_ipc_timer_lookup(uint32_t name, uint64_t *serial)
{
    lock();
    uint32_t pi = 0;
    int32_t kr = ready() ? translate_receive(name, &pi) : MAC_KERN_INVALID_NAME;
    if (!kr && !g_p[pi].timer)
        kr = MAC_KERN_INVALID_ARGUMENT;
    if (!kr)
        *serial = g_p[pi].timer;
    return finish(kr);
}

/** @brief The port of the timer serial, or 0. */
static uint32_t timer_port(uint64_t serial)
{
    for (uint32_t i = 1; i < g_np; i++)
        if (g_p[i].used && g_p[i].active && g_p[i].timer == serial)
            return i;
    return 0;
}

bool mac_ipc_timer_fire(uint64_t serial)
{
    lock();
    uint32_t pi = g_p ? timer_port(serial) : 0;
    if (!pi) {
        unlock();
        return false;
    }
    port *p = &g_p[pi];
    bool queued = false;
    for (kmsg *k = p->head; k; k = k->next)
        queued |= k->timer;
    kmsg *k = queued ? NULL : calloc(1, sizeof *k);
    uint8_t *body = k ? calloc(1, 24) : NULL;
    if (k && body) {
        p->srights++;
        p->refs++;
        k->dest = pi;
        k->dest_type = MSGT_PORT_SEND;
        k->kernel = true;
        k->timer = true;
        k->m.size = 48;
        k->m.body = body;
        k->m.blen = 24;
        enqueue(pi, k);
    } else {
        free(k);
    }
    unlock();
    return true;
}

void mac_ipc_kernel_msg(mac_right r, int32_t id, const void *body, uint32_t blen)
{
    if (r.port == 0 || r.port == PORT_DEAD)
        return;
    lock();
    kmsg *k = g_p[r.port].active ? calloc(1, sizeof *k) : NULL;
    uint8_t *b = k && blen ? malloc(blen) : NULL;
    if (!k || (blen && !b)) {
        free(k);
        right_destroy(r.port, r.type);
        unlock();
        return;
    }
    if (blen)
        memcpy(b, body, blen);
    k->dest = r.port;
    k->dest_type = r.type;
    k->kernel = true;
    k->m.size = 24 + blen;
    k->m.id = id;
    k->m.body = b;
    k->m.blen = blen;
    enqueue(r.port, k);
    unlock();
}

bool mac_ipc_right_same(mac_right a, mac_right b) { return a.port && a.port != PORT_DEAD && a.port == b.port; }

int32_t mac_ipc_kernel_rpc(mac_right dest, int32_t id, const mac_right *ports, uint32_t nports, const void *body,
                           uint32_t blen, uint8_t *reply, uint32_t cap, uint32_t *rlen)
{
    *rlen = 0;
    lock();
    bool live = g_p && dest.port && dest.port != PORT_DEAD && g_p[dest.port].active && g_p[dest.port].ko == MAC_KO_NONE;
    kmsg *k = live ? calloc(1, sizeof *k) : NULL;
    mac_kdesc *d = k && nports ? calloc(nports, sizeof *d) : NULL;
    uint8_t *b = k && blen ? malloc(blen) : NULL;
    uint32_t rp = k && (!nports || d) && (!blen || b) ? new_port() : 0;
    if (!rp) {
        free(k);
        free(d);
        free(b);
        right_destroy(dest.port, dest.type);
        for (uint32_t i = 0; i < nports; i++)
            right_destroy(ports[i].port, ports[i].type);
        unlock();
        return MAC_KERN_FAILURE;
    }
    g_p[rp].refs = 2;
    g_p[rp].sorights = 1;
    for (uint32_t i = 0; i < nports; i++) {
        d[i].type = MAC_DESC_PORT;
        d[i].right = ports[i];
    }
    if (blen)
        memcpy(b, body, blen);
    k->dest = dest.port;
    k->dest_type = dest.type;
    k->kernel = true;
    k->m.bits = nports ? 0x80000000u : 0;
    k->m.size = 24 + (nports ? 4 + 12 * nports : 0) + blen;
    k->m.id = id;
    k->m.reply = (mac_right){ rp, MSGT_PORT_SEND_ONCE };
    k->m.ndesc = nports;
    k->m.desc = d;
    k->m.body = b;
    k->m.blen = blen;
    enqueue(dest.port, k);
    while (!g_p[rp].head) {
        g_waiters++;
        cond_wait(-1);
        g_waiters--;
    }
    kmsg *r = g_p[rp].head;
    dequeue(rp);
    int32_t kr = 0;
    if (r->kernel && r->m.id == NOTIFY_SEND_ONCE)
        kr = MIG_SERVER_DIED;
    else if (r->m.id != id + 100)
        kr = MIG_REPLY_MISMATCH;
    else {
        *rlen = r->m.blen;
        memcpy(reply, r->m.body, r->m.blen < cap ? r->m.blen : cap);
    }
    sonce_drop(rp);
    msg_drop_rights(&r->m);
    msg_free(&r->m);
    free(r);
    port_destroy(rp);
    port_release(rp);
    unlock();
    return kr;
}
