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

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
static SRWLOCK g_lock = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&g_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&g_lock); }
#else
#include <pthread.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&g_lock); }
static void unlock(void) { pthread_mutex_unlock(&g_lock); }
#endif

enum {
    TYPE_MASK = 0x1f0000,
    TYPE_SEND_RIGHTS = MAC_TYPE_SEND | MAC_TYPE_SEND_ONCE,
    TYPE_PORT_RIGHTS = TYPE_SEND_RIGHTS | MAC_TYPE_RECEIVE,
    QLIMIT_DEFAULT = 5,
    QLIMIT_MAX = 1024,
    NOTIFY_SEND_ONCE = 71,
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
};

/** @brief A message queued on a port: the header as the receiver sees it, the rights it carries. */
typedef struct kmsg {
    struct kmsg *next;
    uint32_t dest;
    uint32_t dest_type;
    uint32_t size;
    bool kernel;
    uint8_t *bytes;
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
} port;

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

static void free_entry(uint32_t i)
{
    entry *e = &g_e[i];
    uint32_t obj = e->obj;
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

static void enqueue(uint32_t pi, kmsg *m)
{
    port *p = &g_p[pi];
    m->next = NULL;
    if (p->tail)
        p->tail->next = m;
    else
        p->head = m;
    p->tail = m;
    p->msgcount++;
}

static void port_destroy(uint32_t pi);

static void release_send_once(uint32_t pi)
{
    port *p = &g_p[pi];
    if (p->active && p->in_space && p->ko == MAC_KO_NONE) {
        kmsg *m = calloc(1, sizeof *m);
        uint8_t *b = calloc(1, 24);
        if (m && b) {
            uint32_t h[6] = { MSGT_PORT_SEND_ONCE << 8, 24, 0, 0, 0, NOTIFY_SEND_ONCE };
            memcpy(b, h, sizeof h);
            m->dest = pi;
            m->dest_type = MSGT_PORT_SEND_ONCE;
            m->size = 24;
            m->kernel = true;
            m->bytes = b;
            enqueue(pi, m);
            return;
        }
        free(m);
        free(b);
    }
    if (p->sorights)
        p->sorights--;
    port_release(pi);
}

static void kmsg_destroy(kmsg *m)
{
    if (m->dest_type == MSGT_PORT_SEND_ONCE)
        release_send_once(m->dest);
    else {
        if (g_p[m->dest].srights)
            g_p[m->dest].srights--;
        port_release(m->dest);
    }
    free(m->bytes);
    free(m);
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

static void port_destroy(uint32_t pi)
{
    port *p = &g_p[pi];
    p->active = false;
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
    port_release(pi);
}

static void pset_destroy(uint32_t pi)
{
    unlink_where(0, pi, 0);
    g_p[pi].active = false;
    check_free(pi);
}

static void release_send(uint32_t pi)
{
    port *p = &g_p[pi];
    if (p->srights)
        p->srights--;
    port_release(pi);
}

static uint32_t g_fatal;

static void guard_fatal(void) { g_fatal = 1; }

static int32_t finish(int32_t kr)
{
    bool die = g_fatal != 0;
    g_fatal = 0;
    unlock();
    if (die)
        mac_die_by_signal(MAC_SIGKILL);
    return kr;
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
            if (g_p[pi].srights)
                g_p[pi].srights--;
            e->bits = MAC_TYPE_RECEIVE;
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
            guard_fatal();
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
                if (g_p[pi].srights)
                    g_p[pi].srights--;
                e->bits = MAC_TYPE_RECEIVE;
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
            free(m->bytes);
            free(m);
            m = n;
        }
    }
    free(g_e);
    free(g_p);
    free(g_links);
    g_e = NULL;
    g_p = NULL;
    g_links = NULL;
    g_ne = g_efree = g_np = g_pfree = g_nlinks = g_caplinks = g_special_reply = 0;
}

void mac_ipc_reset(void)
{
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
        guard_fatal();
        return finish(MAC_KERN_INVALID_RIGHT);
    }
    if (e->pinned && g_p[pi].active)
        return finish(MAC_KERN_INVALID_CAPABILITY);
    if (type & MAC_TYPE_SEND) {
        g_p[pi].sname = 0;
        if (g_p[pi].srights)
            g_p[pi].srights--;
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
            guard_fatal();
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
        guard_fatal();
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
        guard_fatal();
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
        guard_fatal();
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
        guard_fatal();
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
        guard_fatal();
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
    int32_t id = 0;
    memcpy(&id, m->bytes + 20, 4);
    *seqno = want;
    out->size = m->size;
    out->id = id;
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
    *ko = g_p[e->obj - 1].ko;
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

uint32_t mac_ipc_copyout(mac_right r)
{
    if (r.port == 0 || r.port == PORT_DEAD)
        return r.port;
    lock();
    port *p = &g_p[r.port];
    uint32_t name = r.type == MSGT_PORT_SEND_ONCE ? 0 : (p->in_space ? p->rname : p->sname);
    if (!name && !new_entry(&name))
        name = 0;
    if (!name || copyout_name_locked(r.port, r.type, name)) {
        right_destroy(r.port, r.type);
        name = PORT_DEAD;
    }
    unlock();
    return name;
}
