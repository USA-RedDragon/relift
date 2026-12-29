/**
 * @file ipcns.h
 * @brief The IPC namespace that sys_ipc.c (System V message queues,
 * semaphores and shared memory) and sys_mq.c (POSIX message queues) share:
 * one file mapped shared by every relift process of the user, as the
 * kernel's namespace is system wide. It holds the object tables, the
 * SEM_UNDO and shared memory attach records of each process, the waiting
 * tasks, and a heap for messages and semaphore arrays. A process-local
 * mutex and a host file lock on the file serialize changes across threads
 * and processes; waiters sleep on a change counter in the file.
 */
#ifndef RL_LINUX_IPCNS_H
#define RL_LINUX_IPCNS_H

#include "linux_priv.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The capacities of the namespace: the most objects of each kind, records and waiters. */
enum {
    NS_MSG_INLINE = 256,
    NS_MSGMNI = 32000,
    NS_SEMMNI = 256,
    NS_SHMMNI = 256,
    NS_MQMAX = 256,
    NS_MQDMAX = 1024,
    NS_UNDOMAX = 2048,
    NS_ATTMAX = 2048,
    NS_WAITMAX = 1024,
    NS_OUTMAX = 256,
    NS_PROCMAX = 1024,
};

/** @brief The limits the System V calls enforce and IPC_INFO reports. */
enum {
    NS_MSGMAX = 8192,
    NS_MSGMNB = 16384,
    NS_SEMMSL = 32000,
    NS_SEMMNS = 65536,
    NS_SEMOPM = 500,
    NS_SEMVMX = 32767,
    NS_SEMAEM = 32767,
};

/** @brief The errors and limit abi.h does not name. */
enum { LX_RLIMIT_MSGQUEUE = 12 };

/** @brief An object id is its sequence number times this plus its index (IPCMNI). */
#define NS_SEQ_MULT 32768
/** @brief The highest sequence number before it wraps to 0 (INT_MAX / NS_SEQ_MULT). */
#define NS_SEQ_MAX 65535
/** @brief Bytes of the heap at the end of the namespace. */
#define NS_HEAP_BYTES (32u << 20)

/** @brief The kinds of System V object, indexes of ipc_ns.ids. */
enum { NS_MSG = 0, NS_SEM = 1, NS_SHM = 2 };

/** @brief struct kern_ipc_perm: who owns an object and may use it. */
typedef struct ns_perm {
    int32_t key;
    uint32_t uid, gid, cuid, cgid;
    /** @brief The permission bits and SHM_DEST, SHM_LOCKED. */
    uint32_t mode;
    uint32_t seq;
    uint8_t used;
} ns_perm;

/** @brief struct ipc_ids: index allocation state of one kind. */
typedef struct ns_ids {
    uint32_t seq;
    int32_t last_idx;
    uint32_t next;
    uint32_t in_use;
} ns_ids;

/** @brief A System V message queue; its messages are a list of heap blocks. */
typedef struct ns_msq {
    ns_perm p;
    int64_t stime, rtime, ctime;
    uint64_t cbytes, qnum, qbytes;
    int32_t lspid, lrpid;
    uint32_t head, tail;
} ns_msq;

/** @brief A semaphore set; its values are a heap array of ns_semval. */
typedef struct ns_sema {
    ns_perm p;
    int64_t otime, ctime;
    uint32_t nsems;
    uint32_t vals;
} ns_sema;

/** @brief One semaphore: value and the pid of the last operation. */
typedef struct ns_semval {
    int32_t val;
    int32_t pid;
} ns_semval;

/** @brief A shared memory segment, backed by host file shm-<serial> in the namespace directory. */
typedef struct ns_shm {
    ns_perm p;
    uint64_t segsz;
    int64_t atime, dtime, ctime;
    int32_t cpid, lpid;
    uint64_t nattch;
    uint32_t serial;
} ns_shm;

/** @brief A process's SEM_UNDO adjustments for one set: a heap array of nsems int16 values. */
typedef struct ns_undo {
    int32_t pid;
    int32_t semid;
    uint32_t nsems;
    uint32_t adj;
} ns_undo;

/** @brief Attaches of one segment by one process image (pid and token). */
typedef struct ns_att {
    int32_t pid;
    uint32_t count;
    uint64_t token;
    int32_t shmid;
} ns_att;

/** @brief What a waiting task waits for (GETNCNT, GETZCNT, a blocked mq receiver). */
enum { NS_W_SEMN = 1, NS_W_SEMZ = 2, NS_W_MQRECV = 3 };

/** @brief A task blocked in an IPC call. */
typedef struct ns_waiter {
    int32_t pid;
    int32_t tid;
    uint32_t kind;
    uint32_t idx;
    uint32_t num;
} ns_waiter;

/** @brief A POSIX message queue. Its messages are a heap list, highest priority first and in send order within one. */
typedef struct ns_mq {
    uint8_t used;
    uint8_t unlinked;
    char name[256];
    /** @brief In former padding: old queues without a recorded creator fall back to their inode owner. */
    uint8_t has_charge_uid;
    uint32_t mode, uid, gid;
    int64_t maxmsg, msgsize, curmsgs;
    /** @brief The bytes charged to the creator's RLIMIT_MSGQUEUE. */
    uint64_t charge;
    uint32_t head;
    /** @brief mq_notify's registration: owner pid (0 none), its image token, sigev_notify, signal and value. */
    int32_t notify_pid;
    uint64_t notify_token;
    int32_t notify_kind;
    int32_t notify_signo;
    uint64_t notify_value;
} ns_mq;

/** @brief An open description of a POSIX queue: a host object mqd-<serial> whose readiness follows the queue. */
typedef struct ns_mqd {
    uint8_t used;
    /** @brief The level the object shows: 0 empty, 1 messages and room, 2 full. */
    uint8_t level;
    uint16_t mq;
    uint32_t serial;
    uint32_t acc;
    /** @brief O_NONBLOCK kept here where the host object has no such flag. */
    uint32_t nonblock;
    uint64_t dev, ino;
} ns_mqd;

/** @brief A notification for a process other than the sender, which its watcher thread delivers. */
typedef struct ns_out {
    int32_t pid;
    int32_t signo;
    uint64_t token;
    int32_t from_pid;
    uint32_t from_uid;
    uint64_t value;
} ns_out;

/** @brief A process image using the namespace: its pid and token (an execve makes a new token). */
typedef struct ns_proc {
    int32_t pid;
    uint64_t token;
} ns_proc;

/** @brief The namespace file's layout; the heap follows it. */
typedef struct ipc_ns {
    uint32_t magic;
    uint32_t size;
    /** @brief The change counter waiters sleep on. */
    uint32_t change;
    uint32_t ready;
    uint32_t heap_free;
    uint32_t serial;
    ns_ids ids[3];
    ns_msq msq[NS_MSG_INLINE];
    ns_sema sem[NS_SEMMNI];
    ns_shm shm[NS_SHMMNI];
    ns_mq mq[NS_MQMAX];
    ns_mqd mqd[NS_MQDMAX];
    ns_undo undo[NS_UNDOMAX];
    ns_att att[NS_ATTMAX];
    ns_waiter wait[NS_WAITMAX];
    ns_out out[NS_OUTMAX];
    ns_proc proc[NS_PROCMAX];
    /** @brief Real UIDs at creation, stored in the gap before the page-aligned heap. */
    uint32_t mq_charge_uid[NS_MQMAX];
} ipc_ns;

_Static_assert(offsetof(ns_mq, mode) == 260, "keep existing queue fields in place");
_Static_assert((offsetof(ipc_ns, mq_charge_uid) + 4095) / 4096 == (sizeof(ipc_ns) + 4095) / 4096, "keep the namespace heap in place");

/** @brief Locks the namespace (opening it on first use) and drops what dead processes left: the namespace, or NULL with *err set. */
ipc_ns *ns_lock(int64_t *err);
/** @brief Unlocks it; wakes the waiters when ns_changed was called meanwhile. */
void ns_unlock(void);
/** @brief Under the lock: something waiters may wait for changed. */
void ns_changed(void);
/**
 * @brief Unlocked: waits until the change counter is no longer seen, the
 * deadline passes (realtime: on the wall clock, else monotonic; negative: no
 * deadline) or a signal is ready. 0, -ETIMEDOUT or -EINTR.
 */
int64_t ns_wait(uint32_t seen, int64_t deadline, bool realtime);
/** @brief Under the lock: n bytes from the heap, 0 when it is full. */
uint32_t ns_alloc(uint64_t n);
/** @brief Under the lock: returns a heap block. */
void ns_free(uint32_t off);
/** @brief The address of heap block off. */
void *ns_ptr(uint32_t off);
/** @brief The namespace directory's host path (valid after ns_lock succeeded). */
const char *ns_dir(void);
/** @brief This process image's token. */
uint64_t ns_token(void);
/** @brief The process's pid as the guest sees it. */
int32_t ns_pid(void);

/** @brief Under the lock: the permission record of object idx of kind, NULL when idx is out of range. */
ns_perm *ns_perm_at(int kind, uint32_t idx);
/** @brief Under the lock: a validated queue index in the original table or the extension after the heap. */
ns_msq *ns_msg_at(ipc_ns *ns, uint32_t idx);
/** @brief The capacity of kind. */
uint32_t ns_cap(int kind);
/** @brief Under the lock: the index of the live object of kind with key, -1 for none. */
int32_t ns_find_key(int kind, int32_t key);
/** @brief Under the lock: the index of the live object id names, or -EINVAL. */
int64_t ns_obtain(int kind, int32_t id);
/** @brief Under the lock: allocates an index of kind and fills its perm for the caller: the index, or -ENOSPC. */
int64_t ns_add(int kind, int32_t key, uint32_t mode);
/** @brief Under the lock: frees object idx of kind. */
void ns_remove(int kind, uint32_t idx);
/** @brief The id of object idx of kind. */
int32_t ns_id(int kind, uint32_t idx);
/** @brief ipcperms: whether the caller may use p for the S_IRUGO / S_IWUGO / S_IXUGO bits in flag. */
bool ns_perms_ok(const ns_perm *p, uint32_t flag);
/** @brief ipcctl_obtain_check's owner test: the caller is the creator, the owner or has CAP_SYS_ADMIN. */
bool ns_owner_ok(const ns_perm *p);
/** @brief Under the lock: the highest index of kind in use, -1 for none. */
int32_t ns_max_idx(int kind);
/** @brief Under the lock: frees the undo records of set semid. */
void ns_undo_drop_set(int32_t semid);
/** @brief Under the lock: adds a waiter record for the calling thread; its slot or -1. */
int32_t ns_waiter_add(uint32_t kind, uint32_t idx, uint32_t num);
/** @brief Under the lock: what waiter slot w waits for now. */
void ns_waiter_set(int32_t w, uint32_t kind, uint32_t num);
/** @brief Under the lock: removes waiter slot w (nothing for -1). */
void ns_waiter_del(int32_t w);
/** @brief Under the lock: destroys segment idx: its file goes. */
void ns_shm_destroy(uint32_t idx);
/** @brief Under the lock: a segment's attach count fell: destroys it when removed and unattached. */
void ns_shm_maybe_destroy(uint32_t idx);
/** @brief Under the lock: destroys queue idx when unlinked and no description is open. */
void ns_mq_maybe_destroy(uint32_t idx);
/** @brief Under the lock: drops the descriptions nobody holds open any more (all queues when mq is -1). */
void ns_mqd_collect(int32_t mq);
/** @brief Under the lock: the guest time in seconds (CLOCK_REALTIME). */
int64_t ns_now(void);

/** @brief Whether this process has opened the namespace. */
bool ns_opened(void);
/** @brief In a forked child: the process-local lock is made new (another thread may have held it at the fork). */
void ns_fork_child(void);
/** @brief The change counter now, for a wait after the lock is released. */
uint32_t ns_change_now(void);
/** @brief In a forked child: no watcher thread runs (sys_mq.c). */
void ns_mq_fork_child(void);
/** @brief Under the lock: the SEM_UNDO adjustments of process pid applied as exit_sem applies them, and its records freed. */
void ns_undo_apply_pid(int32_t pid);
/** @brief Under the lock: the shared memory attaches of pid (any token when all) dropped. */
void ns_att_drop_pid(int32_t pid, bool all, uint64_t token);
/** @brief Under the lock: the namespace. */
ipc_ns *ns_lock_held(void);
/** @brief Whether gid is the caller's file system group or a supplementary group. */
bool ns_in_group(uint32_t gid);
/** @brief Sleeps while the change counter is seen, at most ns nanoseconds; for threads that are not guest threads. */
void ns_sleep(uint32_t seen, int64_t ns);

/** @brief Declares ns as the locked namespace, returning the lock's error from the calling function when it cannot be had. */
#define WITH_LOCK(ns, err)        \
    int64_t err = 0;              \
    ipc_ns *ns = ns_lock(&err);   \
    if (!ns)                      \
    return err

#endif
