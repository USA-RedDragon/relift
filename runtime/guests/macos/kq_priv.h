/**
 * @file kq_priv.h
 * @brief The kqueue layer's own types and steps shared by sys_b_kevent.c (descriptor kqueues and the filters) and
 * sys_b_kworkloop.c (the workqueue's kqueue, workloops and kevent delivery to workqueue threads). Every call here
 * expects the layer's lock held (kq_lock) unless it says otherwise.
 */
#ifndef RL_MACOS_KQ_PRIV_H
#define RL_MACOS_KQ_PRIV_H

#include "mac_priv.h"
#include "mhost.h"

enum {
    D_EPERM = 1,
    D_ENOENT = 2,
    D_ESRCH = 3,
    D_EINTR = 4,
    D_EBADF = 9,
    D_ENOMEM = 12,
    D_EFAULT = 14,
    D_EINVAL = 22,
    D_EMFILE = 24,
    D_ERANGE = 34,
    D_EINPROGRESS = 36,
    D_ENOTSUP = 45,
    D_ENOSYS = 78,
    D_EV_ADD = 0x1,
    D_EV_DELETE = 0x2,
    D_EV_ENABLE = 0x4,
    D_EV_DISABLE = 0x8,
    D_EV_ONESHOT = 0x10,
    D_EV_CLEAR = 0x20,
    D_EV_RECEIPT = 0x40,
    D_EV_DISPATCH = 0x80,
    D_EV_UDATA_SPECIFIC = 0x100,
    D_EV_DISPATCH2 = 0x180,
    D_EV_VANISHED = 0x200,
    D_EV_SYSFLAGS = 0xf000,
    D_EV_ERROR = 0x4000,
    D_EV_EOF = 0x8000,
    D_EVFILT_READ = -1,
    D_EVFILT_WRITE = -2,
    D_EVFILT_AIO = -3,
    D_EVFILT_VNODE = -4,
    D_EVFILT_PROC = -5,
    D_EVFILT_SIGNAL = -6,
    D_EVFILT_TIMER = -7,
    D_EVFILT_MACHPORT = -8,
    D_EVFILT_FS = -9,
    D_EVFILT_USER = -10,
    D_EVFILT_UNUSED_11 = -11,
    D_EVFILT_VM = -12,
    D_EVFILT_SOCK = -13,
    D_EVFILT_MEMORYSTATUS = -14,
    D_EVFILT_EXCEPT = -15,
    D_EVFILT_NW_CHANNEL = -16,
    D_EVFILT_WORKLOOP = -17,
    D_EVFILT_EXCLAVES = -18,
    D_EVFILT_SYSCOUNT = 18,
    D_NOTE_TRIGGER = 0x01000000,
    D_NOTE_FFCTRLMASK = (int)0xc0000000,
    D_NOTE_FFLAGSMASK = 0x00ffffff,
    D_NOTE_FFAND = 0x40000000,
    D_NOTE_LOWAT = 0x1,
    D_NOTE_SECONDS = 0x1,
    D_NOTE_USECONDS = 0x2,
    D_NOTE_NSECONDS = 0x4,
    D_NOTE_ABSOLUTE = 0x8,
    D_NOTE_LEEWAY = 0x10,
    D_NOTE_MACHTIME = 0x100,
    D_NOTE_TRACK = 0x1,
    D_NOTE_TRACKERR = 0x2,
    D_NOTE_CHILD = 0x4,
    D_NOTE_REAP = 0x10000000,
    D_NOTE_EXITSTATUS = 0x04000000,
    D_NOTE_EXIT_DETAIL = 0x02000000,
    D_NOTE_PDATAMASK = 0x000fffff,
    D_MACH_RCV_MSG = 0x2,
    D_MACH_RCV_SYNC_PEEK = 0x8000,
    D_KEVENT_FLAG_IMMEDIATE = 0x1,
    D_KEVENT_FLAG_ERROR_EVENTS = 0x2,
    D_KEVENT_FLAG_STACK_DATA = 0x8,
    D_KEVENT_FLAG_WORKQ = 0x20,
    D_KEVENT_FLAG_LEGACY32 = 0x40,
    D_KEVENT_FLAG_LEGACY64 = 0x80,
    D_KEVENT_FLAG_WORKLOOP = 0x400,
    D_KEVENT_FLAG_MUST_EXIST = 0x20000,
    D_KEVENT_FLAG_MUST_NOT_EXIST = 0x40000,
    D_KEVENT_ID_FLAG_USER = D_KEVENT_FLAG_WORKLOOP | D_KEVENT_FLAG_MUST_EXIST | D_KEVENT_FLAG_MUST_NOT_EXIST,
    D_KEVENT_FLAG_USER = D_KEVENT_FLAG_IMMEDIATE | D_KEVENT_FLAG_ERROR_EVENTS | D_KEVENT_FLAG_STACK_DATA |
                         D_KEVENT_FLAG_WORKQ | D_KEVENT_ID_FLAG_USER,
    D_GUARD_CLOSE = 0x1,
    D_GUARD_DUP = 0x2,
    D_GUARD_ALL = 0xf,
    D_MAX_NESTED_KQ = 10,
    KN_ACTIVE = 0x1,
    KN_QUEUED = 0x2,
    KN_DISABLED = 0x4,
    KN_SUPPRESSED = 0x8,
    KN_DEFERDELETE = 0x10,
    KN_REQVANISH = 0x20,
    KN_VANISHED = 0x40,
    MODE_KEV32 = 1,
    MODE_KEV64 = 2,
    MODE_QOS = 3,
    POLL_SYNC = 1,
    POLL_ASYNC = 2,
    NSIG_MAC = 32,
    D_EEXIST = 17,
    D_EXDEV = 18,
    D_EALREADY = 37,
    D_ESTALE = 70,
    D_EOWNERDEAD = 105,
    D_KEVENT_FLAG_PARKING = 0x10000,
    KQ_FILE = 0,
    KQ_WQ = 1,
    KQ_WL = 2,
    KQWQ_MANAGER = 7,
    KQWQ_BUCKETS = 7,
    KR_IDLE = 0,
    KR_REQUESTED = 1,
    KR_BOUND = 2,
    KQ_LIST_LEN = 16,
};

#define D_NOTE_EXIT 0x80000000u
#define NSEC_PER_SEC 1000000000ull

/** @brief struct kevent_qos_s (72 bytes), the form every change and event takes inside the layer. */
typedef struct kev {
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    int32_t qos;
    uint64_t udata;
    uint32_t fflags;
    uint32_t xflags;
    int64_t data;
    uint64_t ext[4];
} kev;

typedef struct knote knote;
typedef struct kq kq;

/** @brief A filter: whether its ident is a descriptor, and its steps as xnu's filterops name them; poll checks a
 * knote that is not queued (POLL_ASYNC filters also from the poller thread), host takes a host change. */
typedef struct filt {
    bool isfd;
    int async;
    int (*attach)(knote *kn, kev *k);
    void (*detach)(knote *kn);
    int (*touch)(knote *kn, kev *k);
    int (*process)(knote *kn, kev *k);
    bool (*poll)(knote *kn);
    void (*host)(knote *kn, const mh_kev *e);
    bool (*allow_drop)(knote *kn, kev *k);
} filt;

/** @brief A thread blocked in a NOTE_WL_SYNC_WAIT registration until its knote is woken or dropped. */
typedef struct kq_wait {
    bool woken;
} kq_wait;

struct knote {
    knote *next, *prev;
    knote *qnext, *qprev;
    kq *q;
    const filt *f;
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    uint64_t udata;
    uint32_t sfflags;
    uint32_t fflags;
    int64_t sdata;
    uint64_t ext[4];
    uint32_t status;
    uint64_t key;
    int hkind;
    int64_t htarget;
    kq *child;
    uint64_t hook;
    int64_t seen;
    bool seen_ready;
    bool armed;
    bool fired;
    uint64_t deadline;
    int32_t qos;
    uint8_t qidx;
    kq_wait *wait;
    uint64_t wthread;
};

struct kq {
    kq *next;
    knote *head, *tail;
    knote *qhead, *qtail;
    knote *shead, *stail;
    uint32_t count;
    uint32_t mode;
    uint32_t users;
    bool draining;
    uint16_t level;
    uint64_t guard;
    uint32_t guardflags;
    uint8_t type;
    uint8_t tr_qos;
    bool overcommit;
    uint32_t refs;
    uint32_t trp;
    uint64_t id;
    uint64_t owner;
    mac_kreq req[KQWQ_BUCKETS + 1];
};

#define D_NOTE_EXIT 0x80000000u
#define NSEC_PER_SEC 1000000000ull

/** @brief Every kqueue: descriptor ones, the workqueue's and the workloops. */
extern kq *kq_list;

/** @brief Takes the layer's lock and starts its poller thread the first time. */
void kq_lock(void);
/** @brief Frees the workloops nothing holds any more, drops the lock, then lets the workqueue serve the thread
 * requests posted meanwhile. */
void kq_unlock(void);
/** @brief Waits on the layer's condition (the lock held) at most ns nanoseconds, negative for ever. */
void kq_wait_ns(int64_t ns);
/** @brief Wakes every waiter on the layer's condition. */
void kq_wake_all(void);
/** @brief Marks that a thread request was posted, so kq_unlock asks the workqueue to serve it. */
void kq_redrive(void);
/** @brief Queues an active knote once, in firing order (not when disabled, suppressed or queued). */
void kq_enqueue(knote *kn);
/** @brief Marks a knote active and queues it. */
void kq_activate(knote *kn);
/** @brief Takes a knote off its suppressed list and queues it again when active. */
void kq_unsuppress(knote *kn);
/** @brief Fills event k from knote kn with data (fflags cleared after for EV_CLEAR). */
void kq_fill(knote *kn, kev *k, int64_t data);
/** @brief kevent_register: applies change k to q; an error comes back in k as EV_ERROR with the errno in data. */
void kq_reg(kq *q, kev *k);
/** @brief The size of one event in mode (MODE_KEV32, MODE_KEV64 or MODE_QOS). */
size_t kq_kev_size(uint32_t mode);
/** @brief Reads one change in mode from guest address at; 0 or EFAULT. */
int kq_copyin(uint32_t mode, uint64_t at, kev *k);
/** @brief Writes one event in mode to guest address at; 0 or EFAULT. */
int kq_copyout(uint32_t mode, uint64_t at, const kev *k);
/** @brief kqueue_process: takes the queued knotes of q that bucket selects (0 all in order, a workqueue bucket, or
 * -1 a workloop's highest QoS first) into the event list at out (room for max), counting in *n; delivered knotes
 * stay suppressed when keep is set. 0 or EFAULT. */
int kq_process(kq *q, uint32_t mode, uint64_t out, int max, int *n, int bucket, bool keep);

/** @brief The workqueue's kqueue or a workloop gained a queued knote kn: asks for a thread when none serves it. */
void kq_wakeup(knote *kn);
/** @brief Sets the QoS of new knote kn on q from pthread priority pp as xnu's knote_reset_priority does. */
void kq_knote_qos(kq *q, knote *kn, int32_t pp);
/** @brief The QoS an event of knote kn carries out (0 on a descriptor kqueue). */
int32_t kq_out_qos(const knote *kn);
/** @brief Whether change k on q needs a valid QoS it lacks (ERANGE): an enabled change on a workloop. */
bool kq_bad_qos(const kq *q, const knote *kn, const kev *k);
/** @brief EVFILT_WORKLOOP's filter. */
extern const filt kq_f_workloop;
/** @brief The knote a NOTE_WL_SYNC_WAIT registration on this thread wants to wait on, or NULL. */
knote *kq_take_wait(void);
/** @brief Wakes the thread waiting on knote kn, if one waits. */
void kq_wake_waiter(knote *kn);
/** @brief The knotes of a workloop take or drop a hold on it; kq_unlock frees one nothing holds. */
void kq_hold(kq *q, int delta);
/** @brief kevent and kevent64 on the workqueue's kqueue (KEVENT_FLAG_WORKQ): changes only. */
int kq_workq_call(uint32_t mode, uint64_t changes, int nchanges, uint64_t events, int nevents, uint32_t flags,
                  uint64_t r[2]);

#endif
