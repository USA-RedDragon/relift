/**
 * @file mig_eventlink.c
 * @brief The mach_eventlink MIG subsystem (716200 to 716203) as xnu-12377's ipc_eventlink.c answers an ordinary
 * process (oracle eventlink1.c and eventlink2.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta). An eventlink
 * is a pair of kernel ports (mach_port_kobject 43) made together by mach_eventlink_create on the task's own port, which
 * takes only MELC_OPTION_NO_COPYIN. Each side can be associated with one thread (or, with MELA_OPTION_ASSOCIATE_ON_WAIT
 * and no thread, with whichever thread waits first) and disassociated again. Destroying a side ends its port (the
 * routine consumes the destination right) and leaves the other side's port standing but terminated, so every routine
 * on it answers KERN_TERMINATED; so does the loss of a side's last send right. A port that is no eventlink converts to
 * none: KERN_TERMINATED, but KERN_SUCCESS for destroy, as on the Mac. The signal and wait calls are BSD system calls
 * (496 to 498), outside this subsystem.
 */
#include "mig_req.h"

#include <stdlib.h>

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
    KERN_INVALID_ARGUMENT = 4,
    KERN_RESOURCE_SHORTAGE = 6,
    KERN_NAME_EXISTS = 13,
    KERN_TERMINATED = 37,
    MELC_OPTION_NO_COPYIN = 1,
    MELA_OPTION_ASSOCIATE_ON_WAIT = 1,
    ID_CREATE = 716200,
    ID_DESTROY = 716201,
    ID_ASSOCIATE = 716202,
    ID_DISASSOCIATE = 716203,
};

/** @brief One side of an eventlink: whether a thread is associated, and which (wild: whichever waits first). */
typedef struct side {
    bool assoc;
    bool wild;
    uint64_t thread;
} side;

/** @brief An eventlink pair: live until a side is destroyed or loses its last sender. */
typedef struct link {
    bool used;
    bool active;
    uint32_t gen;
    uint32_t ports;
    side s[2];
} link;

static link *g_l;
static uint32_t g_nl;

static uint64_t kobj(uint32_t i, uint32_t side) { return (uint64_t)(i << 1 | side) | (uint64_t)g_l[i].gen << 32; }

static link *by_kobj(uint64_t id, uint32_t *side)
{
    uint32_t i = (uint32_t)id >> 1;
    *side = (uint32_t)id & 1;
    return i < g_nl && g_l[i].used && g_l[i].gen == (uint32_t)(id >> 32) ? &g_l[i] : NULL;
}

void mac_eventlink_forget(void)
{
    lock();
    free(g_l);
    g_l = NULL;
    g_nl = 0;
    unlock();
}

/** @brief A side lost its port (destroyed, or no senders left): the pair ends; it is forgotten with its second port. */
static void side_gone_locked(link *l)
{
    l->active = false;
    memset(l->s, 0, sizeof l->s);
    if (l->ports && --l->ports == 0) {
        l->used = false;
        l->gen++;
    }
}

void mac_eventlink_gone(uint64_t id)
{
    lock();
    uint32_t side;
    link *l = by_kobj(id, &side);
    if (l)
        side_gone_locked(l);
    unlock();
}

static uint32_t new_link(void)
{
    lock();
    uint32_t i = 0;
    while (i < g_nl && g_l[i].used)
        i++;
    if (i == g_nl) {
        uint32_t n = g_nl ? g_nl * 2 : 16;
        link *t = realloc(g_l, n * sizeof *t);
        if (!t) {
            unlock();
            return UINT32_MAX;
        }
        memset(t + g_nl, 0, (n - g_nl) * sizeof *t);
        g_l = t;
        g_nl = n;
    }
    uint32_t gen = g_l[i].gen;
    memset(&g_l[i], 0, sizeof g_l[i]);
    g_l[i].gen = gen;
    g_l[i].used = true;
    g_l[i].active = true;
    g_l[i].ports = 2;
    unlock();
    return i;
}

/** @brief mach_eventlink_create (716200; option at 32): the pair's two send rights in port descriptors. */
/// coverage: macos/mig 716200
static uint32_t create(req *q, mac_ko ko)
{
    if (!simple_ok(q, 36))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (ko != MAC_KO_TASK || rd32(q, BODY) != MELC_OPTION_NO_COPYIN)
        return ret_only(q, KERN_INVALID_ARGUMENT);
    uint32_t i = new_link();
    if (i == UINT32_MAX)
        return ret_only(q, KERN_RESOURCE_SHORTAGE);
    uint32_t name[2] = { 0, 0 };
    for (uint32_t s = 0; s < 2; s++) {
        lock();
        uint64_t id = kobj(i, s);
        unlock();
        name[s] = mac_ipc_kernel_send(MAC_KO_EVENTLINK, id);
    }
    if (!name[0] || !name[1]) {
        for (uint32_t s = 0; s < 2; s++)
            if (name[s])
                mac_ipc_kernel_end(name[s], true);
        lock();
        g_l[i].used = false;
        g_l[i].gen++;
        unlock();
        return ret_only(q, KERN_RESOURCE_SHORTAGE);
    }
    if (!fits(q, 52)) {
        for (uint32_t s = 0; s < 2; s++)
            mac_ipc_deallocate(name[s]);
        name[0] = name[1] = 0;
    }
    head(q, 52, true);
    wr32(q, HDR, 2);
    for (uint32_t s = 0; s < 2; s++) {
        uint32_t d[3] = { name[s], 0, (uint32_t)MAC_MSGT_MOVE_SEND << 16 };
        memcpy(q->b + 28 + 12 * s, d, sizeof d);
    }
    return 52;
}

/** @brief mach_eventlink_destroy (716201): an eventlink's destination right is consumed (a move-send loses its
 * reference, as consume_ref does) and a live eventlink ends, its port with it; KERN_SUCCESS whatever the port is. */
/// coverage: macos/mig 716201
static uint32_t destroy(req *q, mac_ko ko, uint64_t kid, uint32_t remote, bool move)
{
    if (!simple_ok(q, 24))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (ko != MAC_KO_EVENTLINK)
        return ret_only(q, 0);
    lock();
    uint32_t side;
    link *l = by_kobj(kid, &side);
    bool live = l && l->active;
    if (live) {
        l->active = false;
        memset(l->s, 0, sizeof l->s);
    }
    unlock();
    if (live) {
        mac_ipc_kernel_end(remote, move);
        mac_eventlink_gone(kid);
    } else if (move) {
        mac_ipc_deallocate(remote);
    }
    return ret_only(q, 0);
}

/** @brief The live eventlink side the port of kind ko stands for, the lock held; NULL for none or a terminated one. */
static side *live_side(mac_ko ko, uint64_t kid)
{
    if (ko != MAC_KO_EVENTLINK)
        return NULL;
    uint32_t s;
    link *l = by_kobj(kid, &s);
    return l && l->active ? &l->s[s] : NULL;
}

/**
 * @brief mach_eventlink_associate (716202): a thread port descriptor, then the copy-in wait and signal addresses and
 * masks (each must be 0: only MELC_OPTION_NO_COPYIN eventlinks exist) and the option. A thread needs option NONE, no
 * thread needs ASSOCIATE_ON_WAIT; a side that has one is KERN_NAME_EXISTS.
 */
/// coverage: macos/mig 716202
static uint32_t associate(req *q, mac_ko ko, uint64_t kid)
{
    if (!complex_ok(q, 84))
        return fail(q, MIG_BAD_ARGUMENTS);
    if (q->b[39] != DESC_PORT)
        return fail(q, MIG_TYPE_ERROR);
    uint64_t tid = 0;
    bool thread = mac_ipc_right_kobject(q->r[0], &tid) == MAC_KO_THREAD;
    drop_rights(q);
    uint32_t option = rd32(q, 80);
    lock();
    side *s = live_side(ko, kid);
    int32_t kr = 0;
    if (!s)
        kr = KERN_TERMINATED;
    else if (rd64(q, 48) || rd64(q, 56) || rd64(q, 64) || rd64(q, 72))
        kr = KERN_INVALID_ARGUMENT;
    else if ((!thread && option == 0) || (thread && option == MELA_OPTION_ASSOCIATE_ON_WAIT))
        kr = KERN_INVALID_ARGUMENT;
    else if (s->assoc)
        kr = KERN_NAME_EXISTS;
    else
        *s = (side){ true, option == MELA_OPTION_ASSOCIATE_ON_WAIT, tid };
    unlock();
    return ret_only(q, kr);
}

/** @brief mach_eventlink_disassociate (716203; option at 32, which must be 0): the side's thread goes. */
/// coverage: macos/mig 716203
static uint32_t disassociate(req *q, mac_ko ko, uint64_t kid)
{
    if (!simple_ok(q, 36))
        return fail(q, MIG_BAD_ARGUMENTS);
    lock();
    side *s = live_side(ko, kid);
    int32_t kr = 0;
    if (!s)
        kr = KERN_TERMINATED;
    else if (rd32(q, BODY))
        kr = KERN_INVALID_ARGUMENT;
    else if (!s->assoc)
        kr = KERN_INVALID_ARGUMENT;
    else
        memset(s, 0, sizeof *s);
    unlock();
    return ret_only(q, kr);
}

uint32_t mac_mig_eventlink(rl_ctx *c, uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t bits,
                           uint32_t remote, mac_ko ko, uint64_t kid, uint32_t *mr)
{
    (void)c;
    req q;
    if ((*mr = req_begin(&q, buf, len, local, id, rcv)) != 0)
        return 0;
    switch (id) {
    case ID_CREATE: return create(&q, ko);
    case ID_DESTROY: return destroy(&q, ko, kid, remote, (bits & 0x1f) == MAC_MSGT_MOVE_SEND);
    case ID_ASSOCIATE: return associate(&q, ko, kid);
    case ID_DISASSOCIATE: return disassociate(&q, ko, kid);
    default: return fail(&q, MIG_BAD_ID);
    }
}
