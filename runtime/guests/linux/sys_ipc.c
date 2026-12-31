/**
 * @file sys_ipc.c
 * @brief System V IPC: message queues (msgget, msgsnd, msgrcv, msgctl),
 * semaphore sets (semget, semop, semtimedop, semctl) and shared memory
 * (shmget, shmat, shmdt, shmctl) over the shared namespace of ipcns.c, with
 * the kernel's checks, error order, id and sequence scheme, IPC_INFO limits,
 * SEM_UNDO and attach counts that survive a guest killed by any signal.
 * One handler serves every ABI: the ds layouts (asm-generic on aarch64, the
 * x86-64 semid64_ds, i386's IPC_64 and old compat forms) are chosen by the
 * guest's word size and name, and i386's ipc(2) multiplexer and its direct
 * calls reach the same code with the compat rules of ipc/compat.c. A shared
 * memory segment is a host file mapped shared into guest memory, so writes
 * reach every process that attached it.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostmisc.h"
#include "ipcns.h"
#include "lxmisc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    IPC_CREAT = 01000,
    IPC_EXCL = 02000,
    IPC_NOWAIT = 04000,
    IPC_RMID = 0,
    IPC_SET = 1,
    IPC_STAT = 2,
    IPC_INFO = 3,
    IPC_64 = 0x100,
    MSG_STAT = 11,
    MSG_INFO = 12,
    MSG_STAT_ANY = 13,
    MSG_NOERROR = 010000,
    MSG_EXCEPT = 020000,
    MSG_COPY = 040000,
    GETPID = 11,
    GETVAL = 12,
    GETALL = 13,
    GETNCNT = 14,
    GETZCNT = 15,
    SETVAL = 16,
    SETALL = 17,
    SEM_STAT = 18,
    SEM_INFO = 19,
    SEM_STAT_ANY = 20,
    SEM_UNDO = 0x1000,
    SHM_RDONLY = 010000,
    SHM_RND = 020000,
    SHM_REMAP = 040000,
    SHM_EXEC = 0100000,
    SHM_LOCK = 11,
    SHM_UNLOCK = 12,
    SHM_STAT = 13,
    SHM_INFO = 14,
    SHM_STAT_ANY = 15,
    SHM_DEST = 01000,
    SHM_LOCKED = 02000,
    S_IRUGO = 0444,
    S_IWUGO = 0222,
    S_IXUGO = 0111,
    CAP_IPC_LOCK = 14,
    CAP_SYS_RESOURCE = 24,
};

/** @brief The kernel's default shmmax and shmall (ULONG_MAX - 2^24), and SHMMIN. */
#define SHMMAX_64 0xfffffffffeffffffull
#define SHMLBA L_PAGE

/** @brief The ds layout of the current call: asm-generic 64-bit, x86-64, i386 IPC_64, i386 old. */
enum { LAY_64, LAY_X64, LAY_32, LAY_PPC, LAY_OLD, LAY_MIPS_OLD };

/** @brief How a *ctl call treats IPC_64 in cmd: the 64-bit calls refuse it, i386's direct calls keep it in the command the inner code sees, ipc(2) strips it. */
enum { CTL_NATIVE, CTL_I386, CTL_MUX };

static bool mips_compat(void)
{
    return lx_arch_word == 4 && strncmp(lx_arch_name, "mips", 4) == 0;
}

static bool mips_versioned_ctl(void)
{
    return strncmp(lx_arch_name, "mips64", 6) == 0 || strncmp(lx_arch_name, "mipsn32", 7) == 0;
}

static int layout(bool v64)
{
    if (!v64 && strncmp(lx_arch_name, "mips", 4) == 0)
        return LAY_MIPS_OLD;
    if (v64 && strcmp(lx_arch_name, "ppc") == 0)
        return LAY_PPC;
    if (lx_arch_word == 4)
        return v64 ? LAY_32 : LAY_OLD;
    return lx_arch_name[0] == 'x' ? LAY_X64 : LAY_64;
}

/** @brief A guest `long` argument, sign-extended from the guest's width. */
static int64_t glong(uint64_t v) { return lx_arch_word == 4 ? (int64_t)(int32_t)(uint32_t)v : (int64_t)v; }

static void w16(uint8_t *b, size_t at, uint32_t v)
{
    uint16_t x = lx_g16((uint16_t)v);
    memcpy(b + at, &x, 2);
}

static void w32(uint8_t *b, size_t at, uint32_t v)
{
    uint32_t x = lx_g32(v);
    memcpy(b + at, &x, 4);
}

static void w64(uint8_t *b, size_t at, uint64_t v)
{
    uint64_t x = lx_g64(v);
    memcpy(b + at, &x, 8);
}

static uint32_t r16(const uint8_t *b, size_t at)
{
    uint16_t x;
    memcpy(&x, b + at, 2);
    return lx_g16(x);
}

static uint32_t r32(const uint8_t *b, size_t at)
{
    uint32_t x;
    memcpy(&x, b + at, 4);
    return lx_g32(x);
}

static uint64_t r64(const uint8_t *b, size_t at)
{
    uint64_t x;
    memcpy(&x, b + at, 8);
    return lx_g64(x);
}

/** @brief Writes struct ipc64_perm (or compat_ipc64_perm, or the old compat_ipc_perm) of p at b: the bytes it takes. */
static size_t put_perm(uint8_t *b, int lay, const ns_perm *p)
{
    if (lay == LAY_OLD) {
        w32(b, 0, (uint32_t)p->key);
        w16(b, 4, p->uid > 0xffff ? 65534 : p->uid);
        w16(b, 6, p->gid > 0xffff ? 65534 : p->gid);
        w16(b, 8, p->cuid > 0xffff ? 65534 : p->cuid);
        w16(b, 10, p->cgid > 0xffff ? 65534 : p->cgid);
        w16(b, 12, p->mode);
        w16(b, 14, p->seq);
        return 16;
    }
    w32(b, 0, (uint32_t)p->key);
    w32(b, 4, p->uid);
    w32(b, 8, p->gid);
    w32(b, 12, p->cuid);
    w32(b, 16, p->cgid);
    if (lay == LAY_32 && !mips_compat())
        w16(b, 20, p->mode);
    else
        w32(b, 20, p->mode);
    if (lay == LAY_PPC)
        w32(b, 24, p->seq);
    else
        w16(b, 24, p->seq);
    return lay == LAY_32 ? 36 : 48;
}

/** @brief The uid, gid and mode IPC_SET reads from the guest's ds at addr (with the message queue's qbytes when qbytes is given): 0 or -EFAULT. */
static int64_t get_set(uint64_t addr, int lay, uint32_t out[3], uint64_t *qbytes)
{
    uint8_t b[128];
    size_t n = lay == LAY_OLD ? 56 : lay == LAY_32 ? 88 : lay == LAY_PPC ? 104 : 120;
    if (lay == LAY_MIPS_OLD)
        n = lx_arch_word == 4 ? 62 : 104;
    if (!lx_get(b, addr, qbytes ? n : (lay == LAY_OLD ? 16 : lay == LAY_32 ? 36 : 48)))
        return -L_EFAULT;
    if (lay == LAY_OLD) {
        out[0] = r16(b, 4);
        out[1] = r16(b, 6);
        out[2] = r16(b, 12);
        if (qbytes)
            *qbytes = r16(b, 48);
    } else {
        out[0] = r32(b, 4);
        out[1] = r32(b, 8);
        out[2] = lay == LAY_32 && !mips_compat() ? r16(b, 20) : r32(b, 20);
        if (qbytes && lay == LAY_MIPS_OLD) {
            *qbytes = r16(b, lx_arch_word == 4 ? 60 : 92);
            if (!*qbytes)
                *qbytes = lx_arch_word == 4 ? r32(b, 52) : r64(b, 80);
        } else if (qbytes) {
            *qbytes = lay == LAY_32 ? r32(b, 68) : lay == LAY_PPC ? r32(b, 80) : r64(b, 88);
        }
    }
    return 0;
}

/** @brief ipc_update_perm: the new owner and permission bits; -EINVAL for an id the kernel cannot map. */
static int64_t update_perm(ns_perm *p, const uint32_t s[3])
{
    if (s[0] == 0xffffffffu || s[1] == 0xffffffffu)
        return -L_EINVAL;
    p->uid = s[0];
    p->gid = s[1];
    p->mode = (p->mode & ~0777u) | (s[2] & 0777u);
    return 0;
}

/** @brief Waits for a namespace change after unlocking: 0, -ETIMEDOUT or -EINTR. */
static int64_t wait_change(uint32_t seen, int64_t deadline, bool realtime)
{
    ns_unlock();
    int64_t r = ns_wait(seen, deadline, realtime);
    return r;
}

/** @brief ipcget: the id of the object of kind with key (made when IPC_CREAT allows), or -errno; more is the kind's extra check of an existing object. */
static int64_t ipcget(ipc_ns *ns, int kind, int32_t key, int flg, int64_t (*more)(ipc_ns *, uint32_t, uint64_t), uint64_t arg,
                      int64_t (*create)(ipc_ns *, int32_t, int, uint64_t))
{
    if (key == 0)
        return create(ns, key, flg, arg);
    int32_t idx = ns_find_key(kind, key);
    if (idx < 0) {
        if (!(flg & IPC_CREAT))
            return -L_ENOENT;
        return create(ns, key, flg, arg);
    }
    if ((flg & IPC_CREAT) && (flg & IPC_EXCL))
        return -L_EEXIST;
    if (more) {
        int64_t r = more(ns, (uint32_t)idx, arg);
        if (r < 0)
            return r;
    }
    if (!ns_perms_ok(ns_perm_at(kind, (uint32_t)idx), (uint32_t)flg & 0777))
        return -L_EACCES;
    return ns_id(kind, (uint32_t)idx);
}

static int64_t msq_create(ipc_ns *ns, int32_t key, int flg, uint64_t arg)
{
    (void)arg;
    int64_t idx = ns_add(NS_MSG, key, (uint32_t)flg & 0777);
    if (idx < 0)
        return idx;
    ns_msq *q = ns_msg_at(ns, (uint32_t)idx);
    q->stime = q->rtime = 0;
    q->ctime = ns_now();
    q->cbytes = q->qnum = 0;
    q->qbytes = NS_MSGMNB;
    q->lspid = q->lrpid = 0;
    q->head = q->tail = 0;
    return ns_id(NS_MSG, (uint32_t)idx);
}

static int64_t do_msgget(int32_t key, int flg)
{
    WITH_LOCK(ns, e);
    int64_t r = ipcget(ns, NS_MSG, key, flg, NULL, 0, msq_create);
    ns_unlock();
    return r;
}

/** @brief A queued message: a heap block holding this header and the text. */
typedef struct msg_node {
    uint32_t next;
    uint32_t pad;
    int64_t type;
    uint64_t len;
} msg_node;

static msg_node *node(uint32_t off) { return ns_ptr(off); }

static uint8_t *node_text(uint32_t off) { return (uint8_t *)ns_ptr(off) + sizeof(msg_node); }

static int64_t do_msgsnd(int32_t id, uint64_t msgp, int64_t sz, int flg)
{
    int64_t mtype;
    uint64_t t;
    if (!lx_get_ptr(msgp, &t))
        return -L_EFAULT;
    mtype = glong(t);
    if (sz > NS_MSGMAX || sz < 0 || id < 0)
        return -L_EINVAL;
    if (mtype < 1)
        return -L_EINVAL;
    uint8_t *text = malloc(sz ? (size_t)sz : 1);
    if (!text)
        return -L_ENOMEM;
    if (sz && !lx_get(text, msgp + lx_arch_word, (uint64_t)sz)) {
        free(text);
        return -L_EFAULT;
    }
    WITH_LOCK(ns, e);
    int64_t idx = ns_obtain(NS_MSG, id);
    int64_t r = 0;
    if (idx < 0) {
        r = idx;
        goto out;
    }
    for (;;) {
        ns_msq *q = ns_msg_at(ns, (uint32_t)idx);
        if (!ns_perms_ok(&q->p, S_IWUGO)) {
            r = -L_EACCES;
            goto out;
        }
        if ((uint64_t)sz + q->cbytes <= q->qbytes && 1 + q->qnum <= q->qbytes)
            break;
        if (flg & IPC_NOWAIT) {
            r = -L_EAGAIN;
            goto out;
        }
        int64_t w = wait_change(ns_change_now(), -1, false);
        ns = ns_lock(&e);
        if (!ns) {
            free(text);
            return e;
        }
        if (ns_obtain(NS_MSG, id) != idx) {
            r = -L_EIDRM;
            goto out;
        }
        if (w == -L_EINTR) {
            r = -L_ERESTARTNOHAND;
            goto out;
        }
    }
    uint32_t off = ns_alloc(sizeof(msg_node) + (uint64_t)sz);
    if (!off) {
        r = -L_ENOMEM;
        goto out;
    }
    ns_msq *q = ns_msg_at(ns, (uint32_t)idx);
    msg_node *m = node(off);
    m->type = mtype;
    m->len = (uint64_t)sz;
    m->next = 0;
    memcpy(node_text(off), text, (size_t)sz);
    if (q->tail)
        node(q->tail)->next = off;
    else
        q->head = off;
    q->tail = off;
    q->cbytes += (uint64_t)sz;
    q->qnum++;
    q->lspid = ns_pid();
    q->stime = ns_now();
    ns_changed();
out:
    ns_unlock();
    free(text);
    return r;
}

/** @brief find_msg: the message msgrcv takes under mode (0 any, 1 equal, 2 not equal, 3 lowest at or below, 4 by number), and the one before it. */
static uint32_t find_msg(const ns_msq *q, int64_t typ, int mode, uint32_t *prev)
{
    uint32_t found = 0, found_prev = 0, p = 0;
    int64_t count = 0;
    for (uint32_t m = q->head; m; p = m, m = node(m)->next) {
        int64_t t = node(m)->type;
        bool ok = mode == 0 || mode == 4 || (mode == 1 && t == typ) || (mode == 2 && t != typ) || (mode == 3 && t <= typ);
        if (!ok)
            continue;
        if (mode == 3 && t != 1) {
            typ = t - 1;
            found = m;
            found_prev = p;
        } else if (mode == 4) {
            if (typ == count) {
                *prev = p;
                return m;
            }
        } else {
            *prev = p;
            return m;
        }
        count++;
    }
    *prev = found_prev;
    return found;
}

static int64_t do_msgrcv(int32_t id, uint64_t msgp, int64_t bufsz, int64_t typ, int flg)
{
    if (id < 0 || bufsz < 0)
        return -L_EINVAL;
    if (flg & MSG_COPY) {
        if ((flg & MSG_EXCEPT) || !(flg & IPC_NOWAIT))
            return -L_EINVAL;
        uint64_t n = (uint64_t)(bufsz < NS_MSGMAX ? bufsz : NS_MSGMAX);
        if (n && !lx_ok(msgp, n, RL_VM_R))
            return -L_EFAULT;
    }
    int mode;
    if (flg & MSG_COPY)
        mode = 4;
    else if (typ == 0)
        mode = 0;
    else if (typ < 0) {
        typ = typ == INT64_MIN ? INT64_MAX : -typ;
        mode = 3;
    } else
        mode = (flg & MSG_EXCEPT) ? 2 : 1;
    WITH_LOCK(ns, e);
    int64_t idx = ns_obtain(NS_MSG, id);
    int64_t r;
    uint8_t *text = NULL;
    int64_t mtype = 0;
    if (idx < 0) {
        ns_unlock();
        return idx;
    }
    for (;;) {
        ns_msq *q = ns_msg_at(ns, (uint32_t)idx);
        if (!ns_perms_ok(&q->p, S_IRUGO)) {
            r = -L_EACCES;
            goto out;
        }
        uint32_t prev;
        uint32_t m = find_msg(q, typ, mode, &prev);
        if (m) {
            msg_node *n = node(m);
            if ((uint64_t)bufsz < n->len && !(flg & MSG_NOERROR)) {
                r = -L_E2BIG;
                goto out;
            }
            r = (int64_t)((uint64_t)bufsz < n->len ? (uint64_t)bufsz : n->len);
            mtype = n->type;
            text = malloc(r ? (size_t)r : 1);
            if (!text) {
                r = -L_ENOMEM;
                goto out;
            }
            memcpy(text, node_text(m), (size_t)r);
            if (flg & MSG_COPY)
                goto out;
            if (prev)
                node(prev)->next = n->next;
            else
                q->head = n->next;
            if (q->tail == m)
                q->tail = prev;
            q->qnum--;
            q->cbytes -= n->len;
            q->rtime = ns_now();
            q->lrpid = ns_pid();
            ns_free(m);
            ns_changed();
            goto out;
        }
        if (flg & IPC_NOWAIT) {
            r = -L_ENOMSG;
            goto out;
        }
        int64_t w = wait_change(ns_change_now(), -1, false);
        ns = ns_lock(&e);
        if (!ns)
            return e;
        if (ns_obtain(NS_MSG, id) != idx) {
            r = -L_EIDRM;
            goto out;
        }
        if (w == -L_EINTR) {
            r = -L_ERESTARTNOHAND;
            goto out;
        }
    }
out:
    ns_unlock();
    if (text) {
        if (!lx_put_ptr(msgp, (uint64_t)mtype) || (r && !lx_put(msgp + lx_arch_word, text, (uint64_t)r)))
            r = -L_EFAULT;
        free(text);
    }
    return r;
}

/** @brief Frees a message queue's messages and the queue. */
static void freeque(ipc_ns *ns, uint32_t idx)
{
    ns_msq *q = ns_msg_at(ns, idx);
    for (uint32_t m = q->head; m;) {
        uint32_t next = node(m)->next;
        ns_free(m);
        m = next;
    }
    q->head = q->tail = 0;
    ns_remove(NS_MSG, idx);
}

/** @brief Writes msqid64_ds (or a compat form) of queue q to addr. */
static bool put_msqid(uint64_t addr, int lay, const ns_msq *q)
{
    uint8_t b[128];
    memset(b, 0, sizeof b);
    size_t o = put_perm(b, lay, &q->p);
    size_t n;
    if (lay == LAY_MIPS_OLD) {
        if (lx_arch_word == 4) {
            w32(b, 36, (uint32_t)q->stime);
            w32(b, 40, (uint32_t)q->rtime);
            w32(b, 44, (uint32_t)q->ctime);
            w32(b, 48, (uint32_t)q->cbytes);
            w32(b, 52, (uint32_t)q->qbytes);
            o = 56;
        } else {
            w64(b, 48, (uint64_t)q->stime);
            w64(b, 56, (uint64_t)q->rtime);
            w64(b, 64, (uint64_t)q->ctime);
            w64(b, 72, q->cbytes);
            w64(b, 80, q->qbytes);
            o = 88;
        }
        w16(b, o, (uint32_t)(q->cbytes > 0xffff ? 0xffff : q->cbytes));
        w16(b, o + 2, (uint32_t)(q->qnum > 0xffff ? 0xffff : q->qnum));
        w16(b, o + 4, (uint32_t)(q->qbytes > 0xffff ? 0xffff : q->qbytes));
        w32(b, o + 8, (uint32_t)q->lspid);
        w32(b, o + 12, (uint32_t)q->lrpid);
        n = o + 16;
    } else if (lay == LAY_OLD) {
        w32(b, 24, (uint32_t)q->stime);
        w32(b, 28, (uint32_t)q->rtime);
        w32(b, 32, (uint32_t)q->ctime);
        w16(b, 44, (uint32_t)(q->cbytes > 0xffff ? 0xffff : q->cbytes));
        w16(b, 46, (uint32_t)(q->qnum > 0xffff ? 0xffff : q->qnum));
        w16(b, 48, (uint32_t)(q->qbytes > 0xffff ? 0xffff : q->qbytes));
        w16(b, 50, (uint32_t)q->lspid);
        w16(b, 52, (uint32_t)q->lrpid);
        n = 56;
    } else if (lay == LAY_PPC || lay == LAY_32) {
        if (lay == LAY_PPC || mips_compat()) {
            w64(b, o, (uint64_t)q->stime);
            w64(b, o + 8, (uint64_t)q->rtime);
            w64(b, o + 16, (uint64_t)q->ctime);
        } else {
            w32(b, o, (uint32_t)q->stime);
            w32(b, o + 4, (uint32_t)((uint64_t)q->stime >> 32));
            w32(b, o + 8, (uint32_t)q->rtime);
            w32(b, o + 12, (uint32_t)((uint64_t)q->rtime >> 32));
            w32(b, o + 16, (uint32_t)q->ctime);
            w32(b, o + 20, (uint32_t)((uint64_t)q->ctime >> 32));
        }
        w32(b, o + 24, (uint32_t)q->cbytes);
        w32(b, o + 28, (uint32_t)q->qnum);
        w32(b, o + 32, (uint32_t)q->qbytes);
        w32(b, o + 36, (uint32_t)q->lspid);
        w32(b, o + 40, (uint32_t)q->lrpid);
        n = lay == LAY_PPC ? 104 : 88;
    } else {
        w64(b, o, (uint64_t)q->stime);
        w64(b, o + 8, (uint64_t)q->rtime);
        w64(b, o + 16, (uint64_t)q->ctime);
        w64(b, o + 24, q->cbytes);
        w64(b, o + 32, q->qnum);
        w64(b, o + 40, q->qbytes);
        w32(b, o + 48, (uint32_t)q->lspid);
        w32(b, o + 52, (uint32_t)q->lrpid);
        n = 120;
    }
    return lx_put(addr, b, n);
}

/**
 * @brief The *ctl STAT commands' lookup: by index (any is the _STAT_ANY
 * form, which skips the read check) or by id. The index, or -errno.
 */
static int64_t stat_obtain(int kind, int32_t id, bool by_index, bool any)
{
    int64_t idx;
    if (by_index) {
        ns_perm *p = id >= 0 ? ns_perm_at(kind, (uint32_t)id) : NULL;
        if (!p || !p->used)
            return -L_EINVAL;
        idx = id;
    } else {
        idx = ns_obtain(kind, id);
        if (idx < 0)
            return idx;
    }
    if (!any && !ns_perms_ok(ns_perm_at(kind, (uint32_t)idx), S_IRUGO))
        return -L_EACCES;
    return idx;
}

/** @brief msgctl with the IPC_64 rule of ctl (see CTL_*) and layout version v64. */
static int64_t do_msgctl(int32_t id, int32_t cmd, uint64_t buf, int ctl, bool v64)
{
    if (id < 0 || cmd < 0)
        return -L_EINVAL;
    int32_t exact = cmd;
    int32_t sw = ctl == CTL_I386 ? (cmd & ~IPC_64) : cmd;
    int lay = layout(v64);
    switch (sw) {
    case IPC_INFO:
    case MSG_INFO: {
        WITH_LOCK(ns, e);
        int32_t info[8];
        bool full = exact == MSG_INFO;
        uint64_t hdrs = 0, bytes = 0;
        for (uint32_t i = 0; i < NS_MSGMNI; i++) {
            const ns_msq *q = ns_msg_at(ns, i);
            if (q->p.used) {
                hdrs += q->qnum;
                bytes += q->cbytes;
            }
        }
        info[0] = full ? (int32_t)ns->ids[NS_MSG].in_use : 512000;
        info[1] = full ? (int32_t)(hdrs > 0x7fffffff ? 0x7fffffff : hdrs) : NS_MSGMNB;
        info[2] = NS_MSGMAX;
        info[3] = NS_MSGMNB;
        info[4] = NS_MSGMNI;
        info[5] = 16;
        info[6] = full ? (int32_t)(bytes > 0x7fffffff ? 0x7fffffff : bytes) : NS_MSGMNB;
        info[7] = 0;
        int32_t mx = ns_max_idx(NS_MSG);
        ns_unlock();
        uint8_t b[32];
        for (int i = 0; i < 8; i++)
            w32(b, (size_t)i * 4, (uint32_t)info[i]);
        w16(b, 28, 0xffff);
        if (!lx_put(buf, b, sizeof b))
            return -L_EFAULT;
        return mx < 0 ? 0 : mx;
    }
    case IPC_STAT:
    case MSG_STAT:
    case MSG_STAT_ANY: {
        WITH_LOCK(ns, e);
        int64_t idx = stat_obtain(NS_MSG, id, exact == MSG_STAT || exact == MSG_STAT_ANY, exact == MSG_STAT_ANY);
        if (idx < 0) {
            ns_unlock();
            return idx;
        }
        ns_msq q = *ns_msg_at(ns, (uint32_t)idx);
        int64_t r = exact == IPC_STAT ? 0 : ns_id(NS_MSG, (uint32_t)idx);
        ns_unlock();
        return put_msqid(buf, lay, &q) ? r : -L_EFAULT;
    }
    case IPC_SET:
    case IPC_RMID: {
        uint32_t s[3] = { 0, 0, 0 };
        uint64_t qbytes = 0;
        if (sw == IPC_SET) {
            int64_t g = get_set(buf, lay, s, &qbytes);
            if (g < 0)
                return g;
        }
        WITH_LOCK(ns, e);
        int64_t idx = ns_obtain(NS_MSG, id);
        ns_msq *q = idx < 0 ? NULL : ns_msg_at(ns, (uint32_t)idx);
        int64_t r = 0;
        if (idx < 0)
            r = idx;
        else if (!ns_owner_ok(&q->p))
            r = -L_EPERM;
        else if (exact == IPC_RMID)
            freeque(ns, (uint32_t)idx);
        else if (exact != IPC_SET)
            r = -L_EINVAL;
        else if (qbytes > NS_MSGMNB && !lx_cred_capable(CAP_SYS_RESOURCE))
            r = -L_EPERM;
        else if ((r = update_perm(&q->p, s)) == 0) {
            q->qbytes = lay == LAY_OLD || lay == LAY_32 || lay == LAY_PPC ? (uint32_t)qbytes : qbytes;
            q->ctime = ns_now();
            ns_changed();
        }
        ns_unlock();
        return r;
    }
    default: return -L_EINVAL;
    }
}

static int64_t sem_more(ipc_ns *ns, uint32_t idx, uint64_t nsems) { return nsems > ns->sem[idx].nsems ? -L_EINVAL : 0; }

static int64_t sem_create(ipc_ns *ns, int32_t key, int flg, uint64_t nsems)
{
    if (!nsems)
        return -L_EINVAL;
    uint64_t used = 0;
    for (uint32_t i = 0; i < NS_SEMMNI; i++)
        if (ns->sem[i].p.used)
            used += ns->sem[i].nsems;
    if (used + nsems > NS_SEMMNS)
        return -L_ENOSPC;
    uint32_t vals = ns_alloc(nsems * sizeof(ns_semval));
    if (!vals)
        return -L_ENOMEM;
    int64_t idx = ns_add(NS_SEM, key, (uint32_t)flg & 0777);
    if (idx < 0) {
        ns_free(vals);
        return idx;
    }
    ns_sema *s = &ns->sem[idx];
    s->nsems = (uint32_t)nsems;
    s->vals = vals;
    s->otime = 0;
    s->ctime = ns_now();
    return ns_id(NS_SEM, (uint32_t)idx);
}

static int64_t do_semget(int32_t key, int32_t nsems, int flg)
{
    if (nsems < 0 || nsems > NS_SEMMSL)
        return -L_EINVAL;
    WITH_LOCK(ns, e);
    int64_t r = ipcget(ns, NS_SEM, key, flg, sem_more, (uint64_t)nsems, sem_create);
    ns_unlock();
    return r;
}

/** @brief The undo record of the caller for set semid, made when make is set: its slot, -1 for none, or -ENOMEM. */
static int64_t find_undo(ipc_ns *ns, int32_t semid, uint32_t nsems, bool make)
{
    int32_t me = ns_pid();
    int free_slot = -1;
    for (int i = 0; i < NS_UNDOMAX; i++) {
        if (ns->undo[i].pid == me && ns->undo[i].semid == semid)
            return i;
        if (!ns->undo[i].pid && free_slot < 0)
            free_slot = i;
    }
    if (!make)
        return -1;
    if (free_slot < 0)
        return -L_ENOMEM;
    uint32_t adj = ns_alloc((uint64_t)nsems * 2);
    if (!adj)
        return -L_ENOMEM;
    ns->undo[free_slot].pid = me;
    ns->undo[free_slot].semid = semid;
    ns->undo[free_slot].nsems = nsems;
    ns->undo[free_slot].adj = adj;
    return free_slot;
}

/** @brief One struct sembuf. */
typedef struct sop {
    uint16_t num;
    int16_t op;
    int16_t flg;
} sop;

/**
 * @brief perform_atomic_semop: applies the operations when all can run now:
 * 0, -EAGAIN or -ERANGE, or 1 with the operation that must wait in *blk.
 */
static int64_t try_semop(ipc_ns *ns, uint32_t idx, const sop *ops, size_t n, int64_t undo, size_t *blk)
{
    ns_sema *s = &ns->sem[idx];
    ns_semval *v = ns_ptr(s->vals);
    int32_t tmp[64];
    int32_t *t = s->nsems <= 64 ? tmp : malloc(s->nsems * sizeof *t);
    if (!t)
        return -L_ENOMEM;
    for (uint32_t i = 0; i < s->nsems; i++)
        t[i] = v[i].val;
    const int16_t *adj = undo >= 0 ? ns_ptr(ns->undo[undo].adj) : NULL;
    int64_t r = 0;
    for (size_t i = 0; i < n; i++) {
        int32_t res = t[ops[i].num];
        if (!ops[i].op && res) {
            *blk = i;
            r = (ops[i].flg & IPC_NOWAIT) ? -L_EAGAIN : 1;
            goto done;
        }
        res += ops[i].op;
        if (res < 0) {
            *blk = i;
            r = (ops[i].flg & IPC_NOWAIT) ? -L_EAGAIN : 1;
            goto done;
        }
        if (res > NS_SEMVMX) {
            r = -L_ERANGE;
            goto done;
        }
        if ((ops[i].flg & SEM_UNDO) && adj) {
            int32_t u = adj[ops[i].num] - ops[i].op;
            if (u < -NS_SEMAEM - 1 || u > NS_SEMAEM) {
                r = -L_ERANGE;
                goto done;
            }
        }
        t[ops[i].num] = res;
    }
    int16_t *wadj = undo >= 0 ? ns_ptr(ns->undo[undo].adj) : NULL;
    for (size_t i = 0; i < n; i++) {
        if ((ops[i].flg & SEM_UNDO) && wadj)
            wadj[ops[i].num] = (int16_t)(wadj[ops[i].num] - ops[i].op);
        v[ops[i].num].pid = ns_pid();
    }
    for (uint32_t i = 0; i < s->nsems; i++)
        v[i].val = t[i];
    s->otime = ns_now();
    ns_changed();
done:
    if (t != tmp)
        free(t);
    return r;
}

static int64_t do_semtimedop(int32_t id, uint64_t tsops, int64_t nsops, uint64_t timeout)
{
    l_timespec ts = { 0, 0 };
    if (timeout && !lx_get_timespec(timeout, &ts))
        return -L_EFAULT;
    if (nsops < 1 || id < 0)
        return -L_EINVAL;
    if (nsops > NS_SEMOPM)
        return -L_E2BIG;
    sop ops[NS_SEMOPM];
    uint8_t raw[NS_SEMOPM * 6];
    if (!lx_get(raw, tsops, (uint64_t)nsops * 6))
        return -L_EFAULT;
    int64_t deadline = -1;
    if (timeout) {
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
            return -L_EINVAL;
        int64_t ns = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX / 2 : ts.sec * 1000000000 + ts.nsec;
        deadline = (int64_t)rl_clock_ns() + ns;
    }
    uint32_t max = 0;
    bool undos = false, alter = false;
    for (int64_t i = 0; i < nsops; i++) {
        ops[i].num = (uint16_t)r16(raw, (size_t)i * 6);
        ops[i].op = (int16_t)r16(raw, (size_t)i * 6 + 2);
        ops[i].flg = (int16_t)r16(raw, (size_t)i * 6 + 4);
        if (ops[i].num > max)
            max = ops[i].num;
        if (ops[i].flg & SEM_UNDO)
            undos = true;
        if (ops[i].op)
            alter = true;
    }
    WITH_LOCK(ns, e);
    int64_t idx = ns_obtain(NS_SEM, id);
    int64_t r;
    int32_t w = -1;
    if (idx < 0) {
        r = idx;
        goto out;
    }
    if (max >= ns->sem[idx].nsems) {
        r = -L_EFBIG;
        goto out;
    }
    if (!ns_perms_ok(&ns->sem[idx].p, alter ? S_IWUGO : S_IRUGO)) {
        r = -L_EACCES;
        goto out;
    }
    for (;;) {
        int64_t undo = -1;
        if (undos) {
            undo = find_undo(ns, id, ns->sem[idx].nsems, true);
            if (undo < 0) {
                r = undo;
                goto out;
            }
        }
        size_t blk = 0;
        r = try_semop(ns, (uint32_t)idx, ops, (size_t)nsops, undo, &blk);
        if (r != 1)
            goto out;
        if (w < 0)
            w = ns_waiter_add(ops[blk].op ? NS_W_SEMN : NS_W_SEMZ, (uint32_t)idx, ops[blk].num);
        else
            ns_waiter_set(w, ops[blk].op ? NS_W_SEMN : NS_W_SEMZ, ops[blk].num);
        int64_t wr = wait_change(ns_change_now(), deadline, false);
        ns = ns_lock(&e);
        if (!ns)
            return e;
        if (ns_obtain(NS_SEM, id) != idx) {
            r = -L_EIDRM;
            goto out;
        }
        if (wr == -L_EINTR) {
            r = -L_EINTR;
            goto out;
        }
        if (wr == -L_ETIMEDOUT) {
            size_t b2;
            r = try_semop(ns, (uint32_t)idx, ops, (size_t)nsops, undos ? find_undo(ns, id, ns->sem[idx].nsems, true) : -1, &b2);
            if (r == 1)
                r = -L_EAGAIN;
            goto out;
        }
    }
out:
    ns_waiter_del(w);
    ns_unlock();
    return r;
}

/** @brief Clears every process's undo adjustment of semaphore num of set semid (all of them when num is -1). */
static void clear_adj(ipc_ns *ns, int32_t semid, int32_t num)
{
    for (int i = 0; i < NS_UNDOMAX; i++) {
        ns_undo *u = &ns->undo[i];
        if (!u->pid || u->semid != semid)
            continue;
        int16_t *adj = ns_ptr(u->adj);
        if (num < 0)
            memset(adj, 0, (size_t)u->nsems * 2);
        else if ((uint32_t)num < u->nsems)
            adj[num] = 0;
    }
}

/** @brief Writes semid64_ds (or a compat form) of set s to addr. */
static bool put_semid(uint64_t addr, int lay, const ns_sema *s)
{
    uint8_t b[128];
    memset(b, 0, sizeof b);
    size_t o = put_perm(b, lay, &s->p);
    size_t n;
    if (lay == LAY_MIPS_OLD) {
        if (lx_arch_word == 4) {
            w32(b, 28, (uint32_t)s->otime);
            w32(b, 32, (uint32_t)s->ctime);
            w16(b, 52, s->nsems);
            n = 56;
        } else {
            w64(b, 32, (uint64_t)s->otime);
            w64(b, 40, (uint64_t)s->ctime);
            w16(b, 80, s->nsems);
            n = 88;
        }
    } else if (mips_compat()) {
        w32(b, o, (uint32_t)s->otime);
        w32(b, o + 4, (uint32_t)s->ctime);
        w32(b, o + 8, s->nsems);
        w32(b, o + 12, (uint32_t)((uint64_t)s->otime >> 32));
        w32(b, o + 16, (uint32_t)((uint64_t)s->ctime >> 32));
        n = 56;
    } else if (lay == LAY_OLD) {
        w32(b, 16, (uint32_t)s->otime);
        w32(b, 20, (uint32_t)s->ctime);
        w16(b, 40, s->nsems);
        n = 44;
    } else if (lay == LAY_PPC) {
        w64(b, o, (uint64_t)s->otime);
        w64(b, o + 8, (uint64_t)s->ctime);
        w32(b, o + 16, s->nsems);
        n = 80;
    } else if (lay == LAY_32) {
        w32(b, o, (uint32_t)s->otime);
        w32(b, o + 4, (uint32_t)((uint64_t)s->otime >> 32));
        w32(b, o + 8, (uint32_t)s->ctime);
        w32(b, o + 12, (uint32_t)((uint64_t)s->ctime >> 32));
        w32(b, o + 16, s->nsems);
        n = 64;
    } else if (lay == LAY_X64) {
        w64(b, o, (uint64_t)s->otime);
        w64(b, o + 16, (uint64_t)s->ctime);
        w64(b, o + 32, s->nsems);
        n = 104;
    } else {
        w64(b, o, (uint64_t)s->otime);
        w64(b, o + 8, (uint64_t)s->ctime);
        w64(b, o + 16, s->nsems);
        n = 88;
    }
    return lx_put(addr, b, n);
}

/** @brief How many tasks wait on semaphore num of set idx for a decrease (zero false) or for zero. */
static int64_t count_waiters(ipc_ns *ns, uint32_t idx, uint32_t num, bool zero)
{
    int64_t n = 0;
    for (int i = 0; i < NS_WAITMAX; i++) {
        const ns_waiter *w = &ns->wait[i];
        if (w->pid && w->idx == idx && w->num == num && w->kind == (zero ? NS_W_SEMZ : NS_W_SEMN))
            n++;
    }
    return n;
}

/** @brief semctl with the IPC_64 rule of ctl, layout version v64 and arg the call's last argument. */
static int64_t do_semctl(int32_t id, int32_t num, int32_t cmd, uint64_t arg, int ctl, bool v64)
{
    if (id < 0)
        return -L_EINVAL;
    int32_t exact = cmd;
    int32_t sw = ctl == CTL_I386 ? (cmd & ~IPC_64) : cmd;
    int lay = layout(v64);
    uint64_t p = arg;
    switch (sw) {
    case IPC_INFO:
    case SEM_INFO: {
        WITH_LOCK(ns, e);
        bool full = exact == SEM_INFO;
        uint64_t used = 0;
        for (uint32_t i = 0; i < NS_SEMMNI; i++)
            if (ns->sem[i].p.used)
                used += ns->sem[i].nsems;
        int32_t info[10] = { NS_SEMMNS, NS_SEMMNI, NS_SEMMNS, NS_SEMMNS, NS_SEMMSL, NS_SEMOPM, NS_SEMOPM,
                             full ? (int32_t)ns->ids[NS_SEM].in_use : 20, NS_SEMVMX, full ? (int32_t)used : NS_SEMAEM };
        int32_t mx = ns_max_idx(NS_SEM);
        ns_unlock();
        uint8_t b[40];
        for (int i = 0; i < 10; i++)
            w32(b, (size_t)i * 4, (uint32_t)info[i]);
        if (!lx_put(p, b, sizeof b))
            return -L_EFAULT;
        return mx < 0 ? 0 : mx;
    }
    case IPC_STAT:
    case SEM_STAT:
    case SEM_STAT_ANY: {
        WITH_LOCK(ns, e);
        int64_t idx = stat_obtain(NS_SEM, id, exact == SEM_STAT || exact == SEM_STAT_ANY, exact == SEM_STAT_ANY);
        if (idx < 0) {
            ns_unlock();
            return idx;
        }
        ns_sema s = ns->sem[idx];
        int64_t r = exact == IPC_STAT ? 0 : ns_id(NS_SEM, (uint32_t)idx);
        ns_unlock();
        return put_semid(p, lay, &s) ? r : -L_EFAULT;
    }
    case GETALL:
    case GETVAL:
    case GETPID:
    case GETNCNT:
    case GETZCNT:
    case SETALL: {
        WITH_LOCK(ns, e);
        int64_t idx = ns_obtain(NS_SEM, id);
        int64_t r = 0;
        if (idx < 0) {
            ns_unlock();
            return idx;
        }
        ns_sema *s = &ns->sem[idx];
        uint32_t n = s->nsems;
        if (!ns_perms_ok(&s->p, exact == SETALL ? S_IWUGO : S_IRUGO)) {
            ns_unlock();
            return -L_EACCES;
        }
        ns_semval *v = ns_ptr(s->vals);
        if (exact == GETALL || exact == SETALL) {
            uint16_t *vals = malloc((size_t)n * 2);
            if (!vals) {
                ns_unlock();
                return -L_ENOMEM;
            }
            if (exact == GETALL) {
                for (uint32_t i = 0; i < n; i++)
                    vals[i] = lx_g16((uint16_t)v[i].val);
                ns_unlock();
                r = lx_put(p, vals, (uint64_t)n * 2) ? 0 : -L_EFAULT;
                free(vals);
                return r;
            }
            ns_unlock();
            if (!lx_get(vals, p, (uint64_t)n * 2)) {
                free(vals);
                return -L_EFAULT;
            }
            for (uint32_t i = 0; i < n; i++)
                if (lx_g16(vals[i]) > NS_SEMVMX) {
                    free(vals);
                    return -L_ERANGE;
                }
            ns = ns_lock(&e);
            if (!ns) {
                free(vals);
                return e;
            }
            if (ns_obtain(NS_SEM, id) != idx) {
                r = -L_EIDRM;
            } else {
                v = ns_ptr(ns->sem[idx].vals);
                for (uint32_t i = 0; i < n; i++) {
                    v[i].val = lx_g16(vals[i]);
                    v[i].pid = ns_pid();
                }
                clear_adj(ns, id, -1);
                ns->sem[idx].ctime = ns_now();
                ns_changed();
            }
            ns_unlock();
            free(vals);
            return r;
        }
        if (num < 0 || (uint32_t)num >= n)
            r = -L_EINVAL;
        else if (exact == GETVAL)
            r = v[num].val;
        else if (exact == GETPID)
            r = v[num].pid;
        else if (exact == GETNCNT)
            r = count_waiters(ns, (uint32_t)idx, (uint32_t)num, false);
        else if (exact == GETZCNT)
            r = count_waiters(ns, (uint32_t)idx, (uint32_t)num, true);
        else
            r = -L_EINVAL;
        ns_unlock();
        return r;
    }
    case SETVAL: {
        int32_t val = (int32_t)(uint32_t)arg;
        if (val > NS_SEMVMX || val < 0)
            return -L_ERANGE;
        WITH_LOCK(ns, e);
        int64_t idx = ns_obtain(NS_SEM, id);
        int64_t r = 0;
        if (idx < 0)
            r = idx;
        else if (num < 0 || (uint32_t)num >= ns->sem[idx].nsems)
            r = -L_EINVAL;
        else if (!ns_perms_ok(&ns->sem[idx].p, S_IWUGO))
            r = -L_EACCES;
        else {
            ns_semval *v = ns_ptr(ns->sem[idx].vals);
            v[num].val = val;
            v[num].pid = ns_pid();
            clear_adj(ns, id, num);
            ns->sem[idx].ctime = ns_now();
            ns_changed();
        }
        ns_unlock();
        return r;
    }
    case IPC_SET:
    case IPC_RMID: {
        uint32_t s[3] = { 0, 0, 0 };
        if (sw == IPC_SET) {
            int64_t g = get_set(p, lay, s, NULL);
            if (g < 0)
                return g;
        }
        WITH_LOCK(ns, e);
        int64_t idx = ns_obtain(NS_SEM, id);
        int64_t r = 0;
        if (idx < 0)
            r = idx;
        else if (!ns_owner_ok(&ns->sem[idx].p))
            r = -L_EPERM;
        else if (exact == IPC_RMID) {
            ns_undo_drop_set(id);
            ns_free(ns->sem[idx].vals);
            ns->sem[idx].vals = 0;
            ns_remove(NS_SEM, (uint32_t)idx);
        } else if (exact != IPC_SET)
            r = -L_EINVAL;
        else if ((r = update_perm(&ns->sem[idx].p, s)) == 0)
            ns->sem[idx].ctime = ns_now();
        ns_unlock();
        return r;
    }
    default: return -L_EINVAL;
    }
}

/** @brief The host path of segment idx's file. */
static void shm_path(ipc_ns *ns, uint32_t idx, char *out, size_t cap) { snprintf(out, cap, "%s/shm-%u", ns_dir(), ns->shm[idx].serial); }

/** @brief The size the host maps of a segment: whole host pages. */
static uint64_t host_size(uint64_t segsz)
{
    uint64_t hp = lx.vm.host_page ? lx.vm.host_page : L_PAGE;
    return (segsz + hp - 1) / hp * hp;
}

static int64_t shm_more(ipc_ns *ns, uint32_t idx, uint64_t size) { return ns->shm[idx].segsz < size ? -L_EINVAL : 0; }

static int64_t shm_create(ipc_ns *ns, int32_t key, int flg, uint64_t size)
{
    if (size < 1 || size > SHMMAX_64)
        return -L_EINVAL;
    uint64_t pages = 0;
    for (uint32_t i = 0; i < NS_SHMMNI; i++)
        if (ns->shm[i].p.used)
            pages += (ns->shm[i].segsz + L_PAGE - 1) / L_PAGE;
    if (pages + (size + L_PAGE - 1) / L_PAGE > SHMMAX_64)
        return -L_ENOSPC;
    int64_t idx = ns_add(NS_SHM, key, (uint32_t)flg & 0777);
    if (idx < 0)
        return idx;
    ns_shm *s = &ns->shm[idx];
    s->serial = ++ns->serial;
    char path[4200];
    shm_path(ns, (uint32_t)idx, path, sizeof path);
    int64_t fd = hio_open(HIO_CWD, path, L_O_RDWR | L_O_CREAT | L_O_TRUNC, 0600);
    if (fd < 0 || hio_ftruncate((int)fd, host_size(size)) < 0) {
        if (fd >= 0) {
            hio_close((int)fd);
            hio_unlink(HIO_CWD, path, false);
        }
        ns_remove(NS_SHM, (uint32_t)idx);
        return -L_ENOMEM;
    }
    hio_close((int)fd);
    s->segsz = size;
    s->atime = s->dtime = 0;
    s->ctime = ns_now();
    s->cpid = ns_pid();
    s->lpid = 0;
    s->nattch = 0;
    return ns_id(NS_SHM, (uint32_t)idx);
}

static int64_t do_shmget(int32_t key, uint64_t size, int flg)
{
    WITH_LOCK(ns, e);
    int64_t r = ipcget(ns, NS_SHM, key, flg, shm_more, size, shm_create);
    ns_unlock();
    return r;
}

enum { ATT_PAGE = 1, ATT_PADDING = 2 };

/** @brief One of this process's attaches: the guest range, the segment and which of its guest pages are still mapped. */
typedef struct attach {
    uint64_t lo, hi;
    int32_t shmid;
    uint8_t *live;
} attach;

static attach *g_att;
static size_t g_natt;

uint64_t lx_ipc_unmap_size(uint64_t addr, uint64_t size)
{
    const uint64_t end = addr + size, mask = lx.vm.host_page - 1;
    if (!(end & mask) || addr > (end & ~mask))
        return size;
    for (size_t i = 0; i < g_natt; i++) {
        const attach *a = &g_att[i];
        if (end <= a->lo || end >= a->hi || a->live[(end - a->lo) / L_PAGE - 1] != ATT_PAGE)
            continue;
        for (uint64_t p = end; p < a->hi; p += L_PAGE)
            if (a->live[(p - a->lo) / L_PAGE] != ATT_PADDING)
                return size;
        return a->hi - addr;
    }
    return size;
}

/** @brief Counts an attach of segment idx (id shmid) by this process image; under the lock. */
static void att_add(ipc_ns *ns, uint32_t idx, int32_t shmid, int32_t pid, uint64_t token)
{
    int free_slot = -1;
    for (int i = 0; i < NS_ATTMAX; i++) {
        ns_att *a = &ns->att[i];
        if (a->pid == pid && a->token == token && a->shmid == shmid) {
            a->count++;
            ns->shm[idx].nattch++;
            return;
        }
        if (!a->pid && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        return;
    ns->att[free_slot] = (ns_att){ .pid = pid, .count = 1, .token = token, .shmid = shmid };
    ns->shm[idx].nattch++;
}

/** @brief Drops one attach of segment shmid by this process image; under the lock. */
static void att_del(ipc_ns *ns, int32_t shmid)
{
    int32_t me = ns_pid();
    uint64_t tok = ns_token();
    for (int i = 0; i < NS_ATTMAX; i++) {
        ns_att *a = &ns->att[i];
        if (a->pid != me || a->token != tok || a->shmid != shmid)
            continue;
        if (--a->count == 0)
            memset(a, 0, sizeof *a);
        int64_t idx = ns_obtain(NS_SHM, shmid);
        if (idx >= 0) {
            ns_shm *s = &ns->shm[idx];
            if (s->nattch)
                s->nattch--;
            s->dtime = ns_now();
            s->lpid = me;
            ns_shm_maybe_destroy((uint32_t)idx);
        }
        ns_changed();
        return;
    }
}

/** @brief Forgets local attach i (its namespace count was dropped). */
static void local_del(size_t i)
{
    free(g_att[i].live);
    g_att[i] = g_att[--g_natt];
}

/** @brief Under lx_big: the pages of [addr, addr + size) were unmapped; attaches with no page left are detached. */
void lx_ipc_vma_unmapped(uint64_t addr, uint64_t size)
{
    uint64_t end = addr + size;
    bool any = false;
    for (size_t i = 0; i < g_natt; i++)
        if (g_att[i].lo < end && addr < g_att[i].hi)
            any = true;
    if (!any)
        return;
    int64_t e;
    ipc_ns *ns = ns_lock(&e);
    for (size_t i = 0; i < g_natt;) {
        attach *a = &g_att[i];
        if (a->lo >= end || addr >= a->hi) {
            i++;
            continue;
        }
        uint64_t lo = addr > a->lo ? addr : a->lo, hi = end < a->hi ? end : a->hi;
        for (uint64_t p = lo; p < hi; p += L_PAGE)
            a->live[(p - a->lo) / L_PAGE] = 0;
        bool left = false;
        for (uint64_t p = 0; p < (a->hi - a->lo) / L_PAGE && !left; p++)
            left = a->live[p] == ATT_PAGE;
        if (left) {
            i++;
            continue;
        }
        if (ns)
            att_del(ns, a->shmid);
        local_del(i);
    }
    if (ns)
        ns_unlock();
}

/** @brief Under lx_big: mremap moved [old, old + size) to at: attaches move with it. */
void lx_ipc_vma_moved(uint64_t old, uint64_t at, uint64_t size)
{
    for (size_t i = 0; i < g_natt; i++)
        if (g_att[i].lo >= old && g_att[i].hi <= old + size) {
            g_att[i].lo = g_att[i].lo - old + at;
            g_att[i].hi = g_att[i].hi - old + at;
        }
}

/** @brief Whether [addr, addr + size) holds no mapping. */
static bool range_free(uint64_t addr, uint64_t size)
{
    if (!rl_vm_contains(&lx.vm, addr, size))
        return false;
    for (uint64_t a = addr; a < addr + size;) {
        rl_vm_block b = rl_vm_query(&lx.vm, a);
        if (b.tag != 0)
            return false;
        a = b.addr + b.size;
    }
    return true;
}

/** @brief A free range of size bytes in the mmap area aligned to the host page, or 0. */
static uint64_t find_aligned(uint64_t size)
{
    uint64_t hp = lx.vm.host_page ? lx.vm.host_page : L_PAGE;
    if (hp <= L_PAGE)
        return lx_find_free(size);
    uint64_t top = lx.mmap_top & ~(hp - 1);
    while (top >= lx.mmap_floor + size) {
        uint64_t at = (top - size) & ~(hp - 1);
        if (at < lx.mmap_floor)
            return 0;
        if (range_free(at, size))
            return at;
        rl_vm_block b = rl_vm_query(&lx.vm, at + size - 1);
        top = b.tag ? b.addr & ~(hp - 1) : top - hp;
    }
    return 0;
}

static int64_t do_shmat(rl_ctx *c, int32_t id, uint64_t addr, int flg, uint64_t *raddr)
{
    if (id < 0)
        return -L_EINVAL;
    if (addr) {
        if (addr & (SHMLBA - 1)) {
            if (flg & SHM_RND) {
                addr &= ~(uint64_t)(SHMLBA - 1);
                if (!addr && (flg & SHM_REMAP))
                    return -L_EINVAL;
            } else
                return -L_EINVAL;
        }
    } else if (flg & SHM_REMAP) {
        return -L_EINVAL;
    }
    uint32_t prot = L_PROT_READ, acc = S_IRUGO;
    if (!(flg & SHM_RDONLY)) {
        prot |= L_PROT_WRITE;
        acc |= S_IWUGO;
    }
    if (flg & SHM_EXEC) {
        prot |= L_PROT_EXEC;
        acc |= S_IXUGO;
    }
    lx_mutex_lock(&lx_big);
    int64_t e = 0;
    ipc_ns *ns = ns_lock(&e);
    if (!ns) {
        lx_mutex_unlock(&lx_big);
        return e;
    }
    int64_t idx = ns_obtain(NS_SHM, id);
    int64_t r = 0;
    int fd = -1;
    uint64_t size = 0, hsize = 0;
    if (idx < 0) {
        r = idx;
        goto out;
    }
    if (!ns_perms_ok(&ns->shm[idx].p, acc)) {
        r = -L_EACCES;
        goto out;
    }
    if ((prot & L_PROT_EXEC) && !lx_arch_trampoline() && !rl_rtcode_engine()) {
        ns_unlock();
        lx_mutex_unlock(&lx_big);
        rl_guest_fatal(c, "linux", "the program attaches shared memory executable (SHM_EXEC), which a build with direct returns does not take: "
                                   "rebuild with emit.trampoline = true");
        return LX_PENDING;
    }
    size = lx_page_up(ns->shm[idx].segsz);
    hsize = host_size(ns->shm[idx].segsz);
    if (hsize < size)
        hsize = size;
    if (addr) {
        if (!rl_vm_contains(&lx.vm, addr, hsize) || addr < lx.mmap_floor || addr + hsize > lx.stack_lo) {
            r = -L_EINVAL;
            goto out;
        }
        if (!(flg & SHM_REMAP) && !range_free(addr, hsize)) {
            r = -L_EINVAL;
            goto out;
        }
        if (lx_vma_check_sealed(addr, hsize) < 0) {
            r = -L_EPERM;
            goto out;
        }
    } else {
        addr = find_aligned(hsize);
        if (!addr) {
            r = -L_ENOMEM;
            goto out;
        }
    }
    char path[4200];
    shm_path(ns, (uint32_t)idx, path, sizeof path);
    int64_t h = hio_open(HIO_CWD, path, L_O_RDWR, 0);
    if (h < 0) {
        r = -L_ENOMEM;
        goto out;
    }
    fd = (int)h;
    ns_unlock();
    ns = NULL;
    r = lx_vma_shm(addr, hsize, fd);
    if (r < 0)
        goto out;
    if (!range_free(addr, hsize)) {
        rl_vm_set(&lx.vm, addr, hsize, RL_VM_NONE, 0, RL_VM_DISCARD);
        lx_code_unmapped(addr, hsize);
        lx_ipc_vma_unmapped(addr, hsize);
    }
    if (hmx_shm_map(addr, hsize, fd) != 0) {
        lx_vma_unmapped(addr, hsize);
        r = -L_EINVAL;
        goto out;
    }
    uint32_t perm = RL_VM_R | ((prot & L_PROT_WRITE) ? RL_VM_W : 0) | ((prot & L_PROT_EXEC) ? RL_VM_X : 0);
    rl_vm_set(&lx.vm, addr, size, perm, 1, RL_VM_KEEP);
    if (hsize > size)
        rl_vm_set(&lx.vm, addr + size, hsize - size, RL_VM_NONE, 1, RL_VM_KEEP);
    lx_code_mapped(addr, size, prot, NULL, 0);
    lx_vma_locked_refresh(addr, hsize);
    attach *g = realloc(g_att, (g_natt + 1) * sizeof *g);
    uint8_t *live = calloc((size_t)(hsize / L_PAGE), 1);
    if (g)
        g_att = g;
    if (g && live) {
        memset(live, ATT_PAGE, (size_t)(size / L_PAGE));
        memset(live + size / L_PAGE, ATT_PADDING, (size_t)((hsize - size) / L_PAGE));
        g_att[g_natt++] = (attach){ addr, addr + hsize, id, live };
    } else {
        free(live);
    }
    ns = ns_lock(&e);
    if (ns) {
        int64_t i2 = ns_obtain(NS_SHM, id);
        if (i2 >= 0) {
            att_add(ns, (uint32_t)i2, id, ns_pid(), ns_token());
            ns->shm[i2].atime = ns_now();
            ns->shm[i2].lpid = ns_pid();
        }
    }
    *raddr = addr;
out:
    if (ns)
        ns_unlock();
    if (fd >= 0)
        hio_close(fd);
    lx_mutex_unlock(&lx_big);
    return r;
}

static int64_t do_shmdt(uint64_t addr)
{
    if (addr & (L_PAGE - 1))
        return -L_EINVAL;
    lx_mutex_lock(&lx_big);
    int64_t r = -L_EINVAL;
    for (size_t i = 0; i < g_natt; i++) {
        if (g_att[i].lo != addr)
            continue;
        uint64_t hi = g_att[i].hi;
        size_t count = g_natt;
        const uint8_t *live = g_att[i].live;
        for (uint64_t lo = addr; lo < hi && g_natt == count;) {
            if (live[(lo - addr) / L_PAGE] != ATT_PAGE || lx_vma_check_sealed(lo, L_PAGE) < 0) {
                lo += L_PAGE;
                continue;
            }
            uint64_t end = lo + L_PAGE;
            while (end < hi && live[(end - addr) / L_PAGE] == ATT_PAGE && lx_vma_check_sealed(end, L_PAGE) == 0)
                end += L_PAGE;
            uint64_t args[6] = { lo, end - lo };
            lx_sys_munmap(NULL, NULL, args);
            lo = end;
        }
        r = 0;
        break;
    }
    lx_mutex_unlock(&lx_big);
    return r;
}

/** @brief Writes shmid64_ds (or a compat form) of segment s to addr. */
static bool put_shmid(uint64_t addr, int lay, const ns_shm *s)
{
    uint8_t b[128];
    memset(b, 0, sizeof b);
    size_t o = put_perm(b, lay, &s->p);
    size_t n;
    if (lay == LAY_MIPS_OLD) {
        w32(b, 28, (uint32_t)s->segsz);
        if (lx_arch_word == 4) {
            w32(b, 32, (uint32_t)s->atime);
            w32(b, 36, (uint32_t)s->dtime);
            w32(b, 40, (uint32_t)s->ctime);
            o = 44;
            n = 64;
        } else {
            w64(b, 32, (uint64_t)s->atime);
            w64(b, 40, (uint64_t)s->dtime);
            w64(b, 48, (uint64_t)s->ctime);
            o = 56;
            n = 88;
        }
        w32(b, o, (uint32_t)s->cpid);
        w32(b, o + 4, (uint32_t)s->lpid);
        w16(b, o + 8, (uint32_t)s->nattch);
    } else if (mips_compat()) {
        w32(b, o, (uint32_t)s->segsz);
        w32(b, o + 4, (uint32_t)s->atime);
        w32(b, o + 8, (uint32_t)s->dtime);
        w32(b, o + 12, (uint32_t)s->ctime);
        w32(b, o + 16, (uint32_t)s->cpid);
        w32(b, o + 20, (uint32_t)s->lpid);
        w32(b, o + 24, s->nattch);
        w16(b, o + 28, (uint32_t)((uint64_t)s->atime >> 32));
        w16(b, o + 30, (uint32_t)((uint64_t)s->dtime >> 32));
        w16(b, o + 32, (uint32_t)((uint64_t)s->ctime >> 32));
        n = 72;
    } else if (lay == LAY_OLD) {
        w32(b, 16, (uint32_t)s->segsz);
        w32(b, 20, (uint32_t)s->atime);
        w32(b, 24, (uint32_t)s->dtime);
        w32(b, 28, (uint32_t)s->ctime);
        w16(b, 32, (uint32_t)s->cpid);
        w16(b, 34, (uint32_t)s->lpid);
        w16(b, 36, (uint32_t)(s->nattch > 0xffff ? 0xffff : s->nattch));
        n = 48;
    } else if (lay == LAY_PPC) {
        w64(b, o, (uint64_t)s->atime);
        w64(b, o + 8, (uint64_t)s->dtime);
        w64(b, o + 16, (uint64_t)s->ctime);
        w32(b, o + 28, (uint32_t)s->segsz);
        w32(b, o + 32, (uint32_t)s->cpid);
        w32(b, o + 36, (uint32_t)s->lpid);
        w32(b, o + 40, (uint32_t)s->nattch);
        n = 104;
    } else if (lay == LAY_32) {
        w32(b, o, (uint32_t)s->segsz);
        w32(b, o + 4, (uint32_t)s->atime);
        w32(b, o + 8, (uint32_t)((uint64_t)s->atime >> 32));
        w32(b, o + 12, (uint32_t)s->dtime);
        w32(b, o + 16, (uint32_t)((uint64_t)s->dtime >> 32));
        w32(b, o + 20, (uint32_t)s->ctime);
        w32(b, o + 24, (uint32_t)((uint64_t)s->ctime >> 32));
        w32(b, o + 28, (uint32_t)s->cpid);
        w32(b, o + 32, (uint32_t)s->lpid);
        w32(b, o + 36, (uint32_t)s->nattch);
        n = 84;
    } else {
        w64(b, o, s->segsz);
        w64(b, o + 8, (uint64_t)s->atime);
        w64(b, o + 16, (uint64_t)s->dtime);
        w64(b, o + 24, (uint64_t)s->ctime);
        w32(b, o + 32, (uint32_t)s->cpid);
        w32(b, o + 36, (uint32_t)s->lpid);
        w64(b, o + 40, s->nattch);
        n = 112;
    }
    return lx_put(addr, b, n);
}

/** @brief shmctl with the IPC_64 rule of ctl and layout version v64. */
static int64_t do_shmctl(int32_t id, int32_t cmd, uint64_t buf, bool v64)
{
    if (cmd < 0 || id < 0)
        return -L_EINVAL;
    int lay = layout(v64);
    switch (cmd) {
    case IPC_INFO: {
        WITH_LOCK(ns, e);
        int32_t mx = ns_max_idx(NS_SHM);
        ns_unlock();
        uint8_t b[72];
        memset(b, 0, sizeof b);
        uint64_t f[5] = { SHMMAX_64, 1, NS_SHMMNI, NS_SHMMNI, SHMMAX_64 };
        size_t n;
        if (lay == LAY_64 || lay == LAY_X64) {
            for (int i = 0; i < 5; i++)
                w64(b, (size_t)i * 8, f[i]);
            n = 72;
        } else {
            f[0] = 0x7fffffff;
            for (int i = 0; i < 5; i++)
                w32(b, (size_t)i * 4, (uint32_t)f[i]);
            n = lay == LAY_OLD || lay == LAY_MIPS_OLD ? 20 : 36;
        }
        if (!lx_put(buf, b, n))
            return -L_EFAULT;
        return mx < 0 ? 0 : mx;
    }
    case SHM_INFO: {
        WITH_LOCK(ns, e);
        uint64_t tot = 0;
        for (uint32_t i = 0; i < NS_SHMMNI; i++)
            if (ns->shm[i].p.used)
                tot += (ns->shm[i].segsz + L_PAGE - 1) / L_PAGE;
        uint32_t used = ns->ids[NS_SHM].in_use;
        int32_t mx = ns_max_idx(NS_SHM);
        ns_unlock();
        uint8_t b[48];
        memset(b, 0, sizeof b);
        w32(b, 0, used);
        size_t n;
        if (lx_arch_word == 8) {
            w64(b, 8, tot);
            w64(b, 16, tot);
            n = 48;
        } else {
            w32(b, 4, (uint32_t)tot);
            w32(b, 8, (uint32_t)tot);
            n = 24;
        }
        if (!lx_put(buf, b, n))
            return -L_EFAULT;
        return mx < 0 ? 0 : mx;
    }
    case SHM_STAT:
    case SHM_STAT_ANY:
    case IPC_STAT: {
        WITH_LOCK(ns, e);
        int64_t idx = stat_obtain(NS_SHM, id, cmd != IPC_STAT, cmd == SHM_STAT_ANY);
        if (idx < 0) {
            ns_unlock();
            return idx;
        }
        ns_shm s = ns->shm[idx];
        int64_t r = cmd == IPC_STAT ? 0 : ns_id(NS_SHM, (uint32_t)idx);
        ns_unlock();
        return put_shmid(buf, lay, &s) ? r : -L_EFAULT;
    }
    case IPC_SET:
    case IPC_RMID: {
        uint32_t s[3] = { 0, 0, 0 };
        if (cmd == IPC_SET) {
            int64_t g = get_set(buf, lay, s, NULL);
            if (g < 0)
                return g;
        }
        WITH_LOCK(ns, e);
        int64_t idx = ns_obtain(NS_SHM, id);
        int64_t r = 0;
        if (idx < 0)
            r = idx;
        else if (!ns_owner_ok(&ns->shm[idx].p))
            r = -L_EPERM;
        else if (cmd == IPC_RMID) {
            ns_shm *sh = &ns->shm[idx];
            if (sh->nattch) {
                sh->p.mode |= SHM_DEST;
                sh->p.key = 0;
            } else {
                ns_shm_destroy((uint32_t)idx);
            }
        } else if ((r = update_perm(&ns->shm[idx].p, s)) == 0)
            ns->shm[idx].ctime = ns_now();
        ns_unlock();
        return r;
    }
    case SHM_LOCK:
    case SHM_UNLOCK: {
        WITH_LOCK(ns, e);
        int64_t idx = ns_obtain(NS_SHM, id);
        int64_t r = 0;
        if (idx < 0) {
            r = idx;
        } else if (!lx_cred_capable(CAP_IPC_LOCK)) {
            const lx_cred *cr = lx_cred_cur();
            ns_shm *sh = &ns->shm[idx];
            if (cr->euid != sh->p.uid && cr->euid != sh->p.cuid)
                r = -L_EPERM;
            else if (cmd == SHM_LOCK && lx.rlim[L_RLIMIT_MEMLOCK][0] == 0)
                r = -L_EPERM;
        }
        if (r == 0) {
            ns_shm *sh = &ns->shm[idx];
            if (cmd == SHM_LOCK) {
                if (!(sh->p.mode & SHM_LOCKED) && !lx_cred_capable(CAP_IPC_LOCK) && lx.rlim[L_RLIMIT_MEMLOCK][0] != L_RLIM_INFINITY &&
                    lx_page_up(sh->segsz) > lx.rlim[L_RLIMIT_MEMLOCK][0])
                    r = -L_ENOMEM;
                else
                    sh->p.mode |= SHM_LOCKED;
            } else {
                sh->p.mode &= ~(uint32_t)SHM_LOCKED;
            }
        }
        ns_unlock();
        return r;
    }
    default: return -L_EINVAL;
    }
}

static int64_t sys_msgget(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_msgget((int32_t)a[0], (int)a[1]);
}

static int64_t sys_msgsnd(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_msgsnd((int32_t)a[0], a[1], glong(a[2]), (int)a[3]);
}

static int64_t sys_msgrcv(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_msgrcv((int32_t)a[0], a[1], glong(a[2]), glong(a[3]), (int)a[4]);
}

static int64_t sys_msgctl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t cmd = (int32_t)a[1];
    if (mips_versioned_ctl())
        return do_msgctl((int32_t)a[0], cmd & ~IPC_64, a[2], CTL_MUX, (cmd & IPC_64) != 0);
    return do_msgctl((int32_t)a[0], cmd, a[2], lx_arch_word == 4 && !mips_compat() ? CTL_I386 : CTL_NATIVE, true);
}

static int64_t sys_semget(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_semget((int32_t)a[0], (int32_t)a[1], (int)a[2]);
}

static int64_t sys_semctl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t cmd = (int32_t)a[2];
    if (mips_versioned_ctl()) {
        uint64_t arg = a[3];
        if ((cmd & ~IPC_64) == SETVAL && lx_arch_word == 8 && lx_arch_big)
            arg >>= 32;
        return do_semctl((int32_t)a[0], (int32_t)a[1], cmd & ~IPC_64, arg, CTL_MUX, (cmd & IPC_64) != 0);
    }
    int ctl = lx_arch_word == 4 && !mips_compat() ? CTL_I386 : CTL_NATIVE;
    return do_semctl((int32_t)a[0], (int32_t)a[1], cmd, a[3], ctl, true);
}

static int64_t sys_semtimedop(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_semtimedop((int32_t)a[0], a[1], (uint32_t)a[2], a[3]);
}

static int64_t sys_semop(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_semtimedop((int32_t)a[0], a[1], (uint32_t)a[2], 0);
}

static int64_t sys_shmget(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_shmget((int32_t)a[0], lx_arch_word == 4 ? (uint32_t)a[1] : a[1], (int)a[2]);
}

static int64_t sys_shmat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    uint64_t at = 0;
    int64_t r = do_shmat(c, (int32_t)a[0], a[1], (int)a[2], &at);
    return r < 0 ? r : (int64_t)at;
}

static int64_t sys_shmdt(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_shmdt(a[0]);
}

static int64_t sys_shmctl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t cmd = (int32_t)a[1];
    if (mips_versioned_ctl())
        return do_shmctl((int32_t)a[0], cmd & ~IPC_64, a[2], (cmd & IPC_64) != 0);
    return do_shmctl((int32_t)a[0], cmd, a[2], true);
}

int64_t lx_i386_ipc(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    uint32_t call = (uint32_t)a[0] & 0xffff, version = (uint32_t)a[0] >> 16;
    int32_t first = (int32_t)a[1], second = (int32_t)a[2];
    uint32_t third = (uint32_t)a[3], ptr = (uint32_t)a[4], fifth = (uint32_t)a[5];
    switch (call) {
    case 1: return do_semtimedop(first, ptr, second, 0);
    case 4:
        lx_ts32 = true;
        return do_semtimedop(first, ptr, second, fifth);
    case 2: return do_semget(first, second, (int)third);
    case 3: {
        if (!ptr)
            return -L_EINVAL;
        uint32_t pad;
        if (!lx_get_u32(ptr, &pad))
            return -L_EFAULT;
        int32_t cmd = (int32_t)third;
        return do_semctl(first, second, cmd & ~IPC_64, pad, CTL_MUX, (cmd & IPC_64) != 0);
    }
    case 11: return do_msgsnd(first, ptr, second, (int)third);
    case 12: {
        if (first < 0 || second < 0)
            return -L_EINVAL;
        if (!version) {
            if (!ptr)
                return -L_EINVAL;
            uint32_t k[2];
            if (!lx_get_u32s(ptr, k, 2))
                return -L_EFAULT;
            return do_msgrcv(first, k[0], second, (int32_t)k[1], (int)third);
        }
        return do_msgrcv(first, ptr, second, (int32_t)fifth, (int)third);
    }
    case 13: return do_msgget(first, second);
    case 14: return do_msgctl(first, second & ~IPC_64, ptr, CTL_MUX, (second & IPC_64) != 0);
    case 21: {
        if (version == 1)
            return -L_EINVAL;
        uint64_t at = 0;
        int64_t r = do_shmat(c, first, ptr, second, &at);
        if (r < 0)
            return r;
        return lx_put_u32(third, (uint32_t)at) ? 0 : -L_EFAULT;
    }
    case 22: return do_shmdt(ptr);
    case 23: return do_shmget(first, (uint32_t)second, (int)third);
    case 24: return do_shmctl(first, second & ~IPC_64, ptr, (second & IPC_64) != 0);
    default: return -L_ENOSYS;
    }
}

void lx_ipc_exit(void)
{
    if (!ns_opened())
        return;
    int64_t e;
    ipc_ns *ns = ns_lock(&e);
    if (!ns)
        return;
    ns_undo_apply_pid(ns_pid());
    ns_att_drop_pid(ns_pid(), true, 0);
    ns_unlock();
}

void lx_ipc_exec(void)
{
    if (!ns_opened())
        return;
    int64_t e;
    ipc_ns *ns = ns_lock(&e);
    if (!ns)
        return;
    ns_att_drop_pid(ns_pid(), true, 0);
    ns_unlock();
    lx_mutex_lock(&lx_big);
    while (g_natt)
        local_del(g_natt - 1);
    lx_mutex_unlock(&lx_big);
}

void lx_ipc_fork_child(void)
{
    ns_fork_child();
    ns_mq_fork_child();
    if (!g_natt)
        return;
    int64_t e;
    ipc_ns *ns = ns_lock(&e);
    if (!ns)
        return;
    for (size_t i = 0; i < g_natt; i++) {
        int64_t idx = ns_obtain(NS_SHM, g_att[i].shmid);
        if (idx >= 0)
            att_add(ns, (uint32_t)idx, g_att[i].shmid, ns_pid(), ns_token());
    }
    ns_unlock();
}

lx_sys_fn *lx_sysv_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_msgget: return sys_msgget;
    case NR_msgsnd: return sys_msgsnd;
    case NR_msgrcv: return sys_msgrcv;
    case NR_msgctl: return sys_msgctl;
    case NR_semget: return sys_semget;
    case NR_semctl: return sys_semctl;
    case NR_semtimedop: return sys_semtimedop;
    case NR_semop: return sys_semop;
    case NR_shmget: return sys_shmget;
    case NR_shmat: return sys_shmat;
    case NR_shmdt: return sys_shmdt;
    case NR_shmctl: return sys_shmctl;
    default: return NULL;
    }
    /// coverage:end
}
