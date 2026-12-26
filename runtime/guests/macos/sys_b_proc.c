/**
 * @file sys_b_proc.c
 * @brief The BSD calls of a thread's override identity (settid, gettid, settid_with_pid), the group-set calls xnu
 * leaves unimplemented (ENOTSUP), the resolver registration only an entitled daemon may make (identitysvc: EPERM),
 * getsid, a thread's cancellation and signal state (__disable_threadsignal, __pthread_markcancel,
 * __pthread_canceled), the memory level, a thread's CPU time and the clock discipline (ntp_gettime, ntp_adjtime), as
 * xnu's kern_prot.c, kern_credential.c, kern_sig.c, kern_memorystatus.c, kern_resource.c and kern_ntptime.c answer
 * them (tests/bsd_b_cases.h, checked on the Mac by tests/oracle/bsd_b_oracle.c).
 *
 * Each guest thread is a host thread, so a thread's state is a record the thread finds through thread-local storage
 * and other threads find by its Mach thread object (mac_ipc_kobject). memorystatus_available_memory answers 0, which
 * xnu answers on macOS for every process without a jetsam memory limit (an app the system has not limited, and every
 * command-line program). mlockall and munlockall answer ENOSYS: xnu's kern_mman.c implements neither and returns
 * ENOSYS from both.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "mhost.h"

#include <stdbool.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
typedef SRWLOCK bt_lock_t;
#define BT_LOCK_INIT SRWLOCK_INIT
static void bt_lock(bt_lock_t *m) { AcquireSRWLockExclusive(m); }
static void bt_unlock(bt_lock_t *m) { ReleaseSRWLockExclusive(m); }
#else
#include <pthread.h>
typedef pthread_mutex_t bt_lock_t;
#define BT_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static void bt_lock(bt_lock_t *m) { pthread_mutex_lock(m); }
static void bt_unlock(bt_lock_t *m) { pthread_mutex_unlock(m); }
#endif

enum {
    E_PERM = 1,
    E_SRCH = 3,
    E_FAULT = 14,
    E_INVAL = 22,
    E_NOTSUP = 45,
    D_UT_CANCEL = 0x1,
    D_UT_CANCELED = 0x2,
    D_UT_CANCELDISABLE = 0x4,
    D_UT_NO_SIGMASK = 0x8,
    D_UT_NOTCANCELPT = 0x10,
    D_STA_UNSYNC = 0x40,
    D_STA_CLOCKERR = 0x1000,
    D_STA_NANO = 0x2000,
    D_TIME_ERROR = 5,
    TIMEX_SIZE = 136,
    NTPTIMEVAL_SIZE = 48,
    THREADS = 512,
};

#define KAUTH_UID_NONE (0xffffffffu - 100)
#define KAUTH_GID_NONE (0xffffffffu - 100)

static bt_lock_t g_lock = BT_LOCK_INIT;
static mac_bthread g_threads[THREADS];
static _Thread_local mac_bthread *t_self;

mac_bthread *mac_bthread_find(uint64_t object)
{
    mac_bthread *found = NULL;
    bt_lock(&g_lock);
    for (int i = 0; i < THREADS; i++)
        if (g_threads[i].used && g_threads[i].object == object) {
            found = &g_threads[i];
            break;
        }
    bt_unlock(&g_lock);
    return found;
}

mac_bthread *mac_bthread_add(uint64_t object)
{
    mac_bthread *t = NULL;
    bt_lock(&g_lock);
    for (int i = 0; i < THREADS; i++)
        if (!g_threads[i].used) {
            t = &g_threads[i];
            memset(t, 0, sizeof *t);
            t->used = true;
            t->object = object;
            break;
        }
    bt_unlock(&g_lock);
    return t;
}

void mac_bthread_bind(mac_bthread *t) { t_self = t; }

void mac_bthread_remove(mac_bthread *t)
{
    bt_lock(&g_lock);
    t->used = false;
    bt_unlock(&g_lock);
    if (t_self == t)
        t_self = NULL;
}

void mac_bthread_reset(void)
{
    bt_lock(&g_lock);
    memset(g_threads, 0, sizeof g_threads);
    bt_unlock(&g_lock);
    t_self = NULL;
}

void mac_bthread_wait_for(uint64_t object, bool waits, uint64_t owner)
{
    bt_lock(&g_lock);
    for (int i = 0; i < THREADS; i++)
        if (g_threads[i].used && g_threads[i].object == object) {
            g_threads[i].waits = waits && owner != object;
            g_threads[i].waits_for = owner;
            break;
        }
    bt_unlock(&g_lock);
}

/**
 * @brief The scheduler priority the Mac gives a thread of QoS class qos in an ordinary process (oracle vsched1.c to
 * vsched6.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta): 4 for maintenance and background, 20 for
 * utility, 31 for default or none, 37 for user initiated and user interactive (a process that is no foreground app).
 * Vouchers change none of it, adopted or carried in messages, and a message gives its receiver no boost.
 */
static uint32_t qos_pri(uint32_t qos)
{
    static const uint8_t pri[7] = { 31, 4, 4, 20, 31, 37, 37 };
    return qos < 7 ? pri[qos] : 31;
}

/** @brief mac_bthread_pri with the table's lock held and hops links of the chain still allowed. */
static uint32_t pri_locked(uint64_t object, int hops)
{
    uint32_t best = 31;
    for (int i = 0; i < THREADS; i++)
        if (g_threads[i].used && g_threads[i].object == object) {
            best = qos_pri(g_threads[i].qos);
            break;
        }
    if (hops == 0)
        return best;
    for (int i = 0; i < THREADS; i++) {
        const mac_bthread *w = &g_threads[i];
        if (!w->used || !w->waits || w->waits_for != object || w->object == object)
            continue;
        uint32_t p = pri_locked(w->object, hops - 1);
        if (p > best)
            best = p;
    }
    return best;
}

uint32_t mac_bthread_pri(uint64_t object)
{
    bt_lock(&g_lock);
    uint32_t p = pri_locked(object, 10);
    bt_unlock(&g_lock);
    return p;
}

mac_bthread *mac_bthread_self(void)
{
    if (!t_self) {
        mac_bthread *t = mac_bthread_find(0);
        t_self = t ? t : mac_bthread_add(0);
    }
    return t_self;
}

static bool is_root(void)
{
    mh_identity id;
    return mh_ids(&id) == 0 && id.euid == 0;
}

static int settid(mac_bthread *t, uint32_t uid, uint32_t gid)
{
    if (!is_root())
        return E_PERM;
    bt_lock(&g_lock);
    int err = 0;
    if (uid == KAUTH_UID_NONE) {
        if (!t->assumed)
            err = E_PERM;
        else
            t->assumed = false;
    } else if (t->assumed) {
        err = E_PERM;
    } else {
        t->assumed = true;
        t->uid = uid;
        t->gid = gid;
    }
    bt_unlock(&g_lock);
    return err;
}

static int gettid(mac_bthread *t, uint64_t uidp, uint64_t gidp)
{
    bt_lock(&g_lock);
    bool assumed = t->assumed;
    uint32_t uid = t->uid, gid = t->gid;
    bt_unlock(&g_lock);
    if (!assumed)
        return E_SRCH;
    if (!mac_copyout(uidp, &uid, 4) || !mac_copyout(gidp, &gid, 4))
        return E_FAULT;
    return 0;
}

static int settid_with_pid(mac_bthread *t, uint32_t pid, uint32_t assume)
{
    if (!assume)
        return settid(t, KAUTH_UID_NONE, KAUTH_GID_NONE);
    if (pid == 0)
        return E_SRCH;
    uint32_t uid, gid;
    if (mh_pid_ids(pid, &uid, &gid) != 0)
        return E_SRCH;
    return settid(t, uid, gid);
}

static int markcancel(uint32_t port)
{
    uint64_t object = 0;
    if (mac_ipc_kobject(port, &object) != MAC_KO_THREAD)
        return E_SRCH;
    mac_bthread *t = mac_bthread_find(object);
    if (!t && object == 0)
        t = mac_bthread_self();
    if (!t)
        return E_SRCH;
    bool abort = false;
    bt_lock(&g_lock);
    if (!(t->flags & (D_UT_CANCEL | D_UT_CANCELED))) {
        t->flags |= D_UT_CANCEL | D_UT_NO_SIGMASK;
        if (!(t->flags & (D_UT_NOTCANCELPT | D_UT_CANCELDISABLE)))
            abort = t->abort_pending = true;
    }
    bt_unlock(&g_lock);
    if (abort)
        mac_psynch_abort(t->object);
    return 0;
}

static int canceled(mac_bthread *t, int32_t action)
{
    int err = 0;
    bt_lock(&g_lock);
    if (action == 1) {
        t->flags &= ~(uint32_t)D_UT_CANCELDISABLE;
    } else if (action == 2) {
        t->flags |= D_UT_CANCELDISABLE;
    } else if ((t->flags & (D_UT_CANCELDISABLE | D_UT_CANCEL | D_UT_CANCELED)) == D_UT_CANCEL) {
        t->flags &= ~(uint32_t)D_UT_CANCEL;
        t->flags |= D_UT_CANCELED | D_UT_NO_SIGMASK;
    } else {
        err = E_INVAL;
    }
    bt_unlock(&g_lock);
    return err;
}

static void put64(uint8_t *b, unsigned at, int64_t v) { memcpy(b + at, &v, 8); }

static int state_of(int64_t state, int32_t status) { return (status & (D_STA_UNSYNC | D_STA_CLOCKERR)) ? D_TIME_ERROR : (int)state; }

static int ntp_gettime(uint64_t at, uint64_t r[2])
{
    mh_ntp n;
    int64_t state = mh_ntp_read(&n);
    if (state < 0)
        return (int)-state;
    uint8_t b[NTPTIMEVAL_SIZE];
    memset(b, 0, sizeof b);
    put64(b, 0, n.sec);
    put64(b, 8, n.nsec);
    put64(b, 16, n.maxerror);
    put64(b, 24, n.esterror);
    put64(b, 32, n.tai);
    int32_t s = state_of(state, n.status);
    memcpy(b + 40, &s, 4);
    if (!mac_copyout(at, b, sizeof b))
        return E_FAULT;
    r[0] = (uint64_t)(int64_t)s;
    return 0;
}

static int ntp_adjtime(uint64_t at, uint64_t r[2])
{
    uint8_t b[TIMEX_SIZE];
    if (!mac_copyin(b, at, sizeof b))
        return E_FAULT;
    uint32_t modes;
    memcpy(&modes, b, 4);
    if (modes && !is_root())
        return E_PERM;
    if (modes)
        return (int)-mh_unsupported("ntp_adjtime that changes the host's clock discipline");
    mh_ntp n;
    int64_t state = mh_ntp_read(&n);
    if (state < 0)
        return (int)-state;
    memset(b, 0, sizeof b);
    put64(b, 8, n.offset);
    put64(b, 16, n.freq);
    put64(b, 24, n.maxerror);
    put64(b, 32, n.esterror);
    memcpy(b + 40, &n.status, 4);
    put64(b, 48, n.constant);
    put64(b, 56, n.precision);
    put64(b, 64, n.tolerance);
    if (!mac_copyout(at, b, sizeof b))
        return E_FAULT;
    r[0] = (uint64_t)(int64_t)state_of(state, n.status);
    return 0;
}

int mac_sys_b_proc(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    /// coverage:region macos/bsd-syscalls
    switch (nr) {
    case 285:
        return settid(mac_bthread_self(), (uint32_t)a[0], (uint32_t)a[1]);
    case 286:
        return gettid(mac_bthread_self(), a[0], a[1]);
    case 311:
        return settid_with_pid(mac_bthread_self(), (uint32_t)a[0], (uint32_t)a[1]);
    case 287:
    case 288:
    case 289:
    case 290:
        return E_NOTSUP;
    case 293:
        return E_PERM;
    case 310: {
        int64_t s = mh_getsid((uint32_t)a[0]);
        if (s < 0)
            return (int)-s;
        r[0] = (uint64_t)s;
        return 0;
    }
    case 331: {
        mac_bthread *t = mac_bthread_self();
        bt_lock(&g_lock);
        t->flags |= D_UT_NO_SIGMASK | D_UT_CANCELDISABLE;
        bt_unlock(&g_lock);
        return 0;
    }
    case 332:
        return markcancel((uint32_t)a[0]);
    case 333:
        return canceled(mac_bthread_self(), (int32_t)a[0]);
    case 453: {
        int64_t level = mh_memory_level();
        if (level < 0)
            return (int)-level;
        int32_t v = (int32_t)level;
        return mac_copyout(a[0], &v, 4) ? 0 : E_FAULT;
    }
    case 482: {
        int64_t ns = mh_thread_cpu_ns();
        if (ns < 0)
            return (int)-ns;
        r[0] = (uint64_t)ns;
        return 0;
    }
    case 527:
        return ntp_adjtime(a[0], r);
    case 528:
        return ntp_gettime(a[0], r);
    case 534:
        return 0;
    case 324:
    case 325:
        return 78;
    default:
        return 78;
    }
    /// coverage:end
}
