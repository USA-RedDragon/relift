/**
 * @file sys_mq.c
 * @brief POSIX message queues (mq_open, mq_unlink, mq_timedsend,
 * mq_timedreceive, mq_notify, mq_getsetattr) in the shared IPC namespace, as
 * the kernel's mqueue file system keeps them: names checked as its lookup
 * checks them, the msg_max and msgsize_max limits, RLIMIT_MSGQUEUE and
 * queues_max, priority order, absolute CLOCK_REALTIME timeouts and
 * notification by signal with an LX_SI_MESGQ siginfo. A descriptor is a real
 * guest descriptor over a host object per open description (a named pipe on
 * POSIX hosts) that the queue keeps readable while a message waits and
 * writable while there is room, so poll, select and epoll see what the
 * kernel's mqueue_poll_file reports; close, dup, fork and exec treat it as
 * any descriptor, and the calls find the description by the object's device
 * and inode. A notification for a process other than the sender goes through
 * the namespace to that process's watcher thread.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostmisc.h"
#include "ipcns.h"
#include "lxmisc.h"
#include "mips/mips_signals.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    LX_MQ_PRIO_MAX = 32768,
    MQ_MSG_MAX = 10,
    MQ_MSGSIZE_MAX = 8192,
    LX_HARD_MSGMAX = 65536,
    LX_HARD_MSGSIZEMAX = 16 << 20,
    LX_SIGEV_SIGNAL = 0,
    LX_SIGEV_NONE = 1,
    LX_SIGEV_THREAD = 2,
    LX_SI_MESGQ = -3,
    MIPS_SI_MESGQ = -4,
    CAP_DAC_OVERRIDE = 1,
    CAP_DAC_READ_SEARCH = 2,
    CAP_FOWNER = 3,
    CAP_SYS_RESOURCE = 24,
    KMSG_BYTES = 48,
};

/** @brief A queued message: a heap block of this header and the text. */
typedef struct mq_node {
    uint32_t next;
    uint32_t prio;
    uint64_t len;
} mq_node;

static mq_node *mnode(uint32_t off) { return ns_ptr(off); }

static uint8_t *mtext(uint32_t off) { return (uint8_t *)ns_ptr(off) + sizeof(mq_node); }

/** @brief The host path of description d's object. */
static void obj_path(ipc_ns *ns, uint32_t d, char *out, size_t cap) { snprintf(out, cap, "%s/mqd-%u", ns_dir(), ns->mqd[d].serial); }

/** @brief Makes every description of queue q show the queue's state; under the lock. */
static void levels(ipc_ns *ns, uint32_t q)
{
    const ns_mq *m = &ns->mq[q];
    uint8_t lv = m->curmsgs == 0 ? 0 : m->curmsgs >= m->maxmsg ? 2 : 1;
    for (uint32_t d = 0; d < NS_MQDMAX; d++) {
        ns_mqd *x = &ns->mqd[d];
        if (!x->used || x->mq != q || x->level == lv)
            continue;
        char path[4200];
        obj_path(ns, d, path, sizeof path);
        hmx_mq_obj_level(path, lv);
        x->level = lv;
    }
}

void ns_mq_maybe_destroy(uint32_t idx)
{
    ipc_ns *ns = ns_lock_held();
    ns_mq *q = &ns->mq[idx];
    if (!q->used || !q->unlinked)
        return;
    for (uint32_t d = 0; d < NS_MQDMAX; d++)
        if (ns->mqd[d].used && ns->mqd[d].mq == idx)
            return;
    for (uint32_t m = q->head; m;) {
        uint32_t next = mnode(m)->next;
        ns_free(m);
        m = next;
    }
    memset(q, 0, sizeof *q);
}

void ns_mqd_collect(int32_t mq)
{
    ipc_ns *ns = ns_lock_held();
    for (uint32_t d = 0; d < NS_MQDMAX; d++) {
        ns_mqd *x = &ns->mqd[d];
        if (!x->used || (mq >= 0 && x->mq != (uint32_t)mq))
            continue;
        char path[4200];
        obj_path(ns, d, path, sizeof path);
        if (hmx_mq_obj_alive(path))
            continue;
        hio_unlink(HIO_CWD, path, false);
        uint32_t q = x->mq;
        memset(x, 0, sizeof *x);
        ns_mq_maybe_destroy(q);
    }
}

/** @brief Reads and checks a queue name as getname and the mqueue lookup do: its length, or -errno. */
static int64_t get_name(uint64_t addr, char name[4096])
{
    int64_t n = lx_cstr(addr, name, 4096);
    if (n < 0)
        return n;
    if (n == 0)
        return -L_ENOENT;
    if ((n == 1 && name[0] == '.') || (n == 2 && name[0] == '.' && name[1] == '.'))
        return -L_EACCES;
    if (strchr(name, '/'))
        return -L_EACCES;
    if (n > 255)
        return -L_ENAMETOOLONG;
    return n;
}

static int32_t find_name(ipc_ns *ns, const char *name)
{
    for (uint32_t i = 0; i < NS_MQMAX; i++)
        if (ns->mq[i].used && !ns->mq[i].unlinked && strcmp(ns->mq[i].name, name) == 0)
            return (int32_t)i;
    return -1;
}

/** @brief inode_permission for a queue: may the caller open it for acc (O_ACCMODE)? */
static bool may_open(const ns_mq *q, uint32_t acc)
{
    const lx_cred *cr = lx_cred_cur();
    uint32_t want = acc == 0 ? 4 : acc == 1 ? 2 : 6;
    uint32_t m = q->mode;
    if (cr->fsuid == q->uid)
        m >>= 6;
    else if (ns_in_group(q->gid))
        m >>= 3;
    if ((want & ~m & 7) == 0)
        return true;
    if (lx_cred_capable(CAP_DAC_OVERRIDE))
        return true;
    return want == 4 && lx_cred_capable(CAP_DAC_READ_SEARCH);
}

/** @brief What a queue of these attributes charges to RLIMIT_MSGQUEUE, as mqueue_get_inode counts it. */
static uint64_t mq_bytes(int64_t maxmsg, int64_t msgsize)
{
    uint64_t tree = (uint64_t)maxmsg * KMSG_BYTES + (uint64_t)(maxmsg < LX_MQ_PRIO_MAX ? maxmsg : LX_MQ_PRIO_MAX) * KMSG_BYTES;
    return tree + (uint64_t)maxmsg * (uint64_t)msgsize;
}

/** @brief Makes a new description of queue q for access acc: its slot and the host descriptor in *host, or -errno. */
static int64_t new_desc(ipc_ns *ns, uint32_t q, uint32_t acc, bool nonblock, int *host)
{
    int32_t d = -1;
    for (uint32_t i = 0; i < NS_MQDMAX && d < 0; i++)
        if (!ns->mqd[i].used)
            d = (int32_t)i;
    if (d < 0) {
        ns_mqd_collect(-1);
        for (uint32_t i = 0; i < NS_MQDMAX && d < 0; i++)
            if (!ns->mqd[i].used)
                d = (int32_t)i;
    }
    if (d < 0)
        return -L_ENFILE;
    ns_mqd *x = &ns->mqd[d];
    memset(x, 0, sizeof *x);
    x->serial = ++ns->serial;
    char path[4200];
    obj_path(ns, (uint32_t)d, path, sizeof path);
    hio_unlink(HIO_CWD, path, false);
    int64_t r = hmx_mq_obj_make(path);
    if (r < 0)
        return r;
    int64_t h = hmx_mq_obj_open(path, nonblock);
    if (h < 0) {
        hio_unlink(HIO_CWD, path, false);
        return h;
    }
    l_stat st;
    if (hio_fstat((int)h, &st) < 0) {
        hio_close((int)h);
        hio_unlink(HIO_CWD, path, false);
        return -L_ENFILE;
    }
    x->used = 1;
    x->mq = (uint16_t)q;
    x->acc = acc;
    x->dev = st.st_dev;
    x->ino = st.st_ino;
    x->level = 0;
    x->nonblock = 0;
    if (nonblock && hio_set_status_flags((int)h, L_O_NONBLOCK) < 0)
        x->nonblock = 1;
    const ns_mq *m = &ns->mq[q];
    uint8_t lv = m->curmsgs == 0 ? 0 : m->curmsgs >= m->maxmsg ? 2 : 1;
    if (lv) {
        hmx_mq_obj_level(path, lv);
        x->level = lv;
    }
    *host = (int)h;
    return d;
}

static int64_t sys_mq_open(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t attr[8] = { 0 };
    bool has_attr = a[3] != 0;
    if (has_attr && !lx_get_longs(a[3], attr, 8))
        return -L_EFAULT;
    char name[4096];
    int64_t n = get_name(a[0], name);
    if (n < 0)
        return n;
    uint32_t oflag = (uint32_t)a[1];
    uint32_t acc = oflag & L_O_ACCMODE;
    WITH_LOCK(ns, e);
    int32_t q = find_name(ns, name);
    bool made = false;
    int64_t r = 0;
    if (q >= 0) {
        if ((oflag & (L_O_CREAT | L_O_EXCL)) == (L_O_CREAT | L_O_EXCL))
            r = -L_EEXIST;
        else if (acc == 3)
            r = -L_EINVAL;
        else if (!may_open(&ns->mq[q], acc))
            r = -L_EACCES;
    } else if (!(oflag & L_O_CREAT)) {
        r = -L_ENOENT;
    } else {
        ns_mqd_collect(-1);
        uint32_t used = 0;
        for (uint32_t i = 0; i < NS_MQMAX; i++)
            used += ns->mq[i].used;
        int64_t maxmsg = has_attr ? attr[1] : MQ_MSG_MAX, msgsize = has_attr ? attr[2] : MQ_MSGSIZE_MAX;
        bool cap = lx_cred_capable(CAP_SYS_RESOURCE);
        const lx_cred *cr = lx_cred_cur();
        uint64_t limit = lx.rlim[LX_RLIMIT_MSGQUEUE][0];
        uint64_t charged = 0;
        for (uint32_t i = 0; i < NS_MQMAX; i++) {
            const ns_mq *queue = &ns->mq[i];
            if (queue->used && (queue->has_charge_uid ? ns->mq_charge_uid[i] : queue->uid) == cr->uid)
                charged += queue->charge;
        }
        uint64_t bytes = maxmsg > 0 && msgsize > 0 ? mq_bytes(maxmsg, msgsize) : 0;
        if (used >= NS_MQMAX && !cap)
            r = -L_ENOSPC;
        else if (used >= NS_MQMAX)
            r = -L_ENOMEM;
        else if (maxmsg <= 0 || msgsize <= 0)
            r = -L_EINVAL;
        else if (cap ? (maxmsg > LX_HARD_MSGMAX || msgsize > LX_HARD_MSGSIZEMAX) : (maxmsg > MQ_MSG_MAX || msgsize > MQ_MSGSIZE_MAX))
            r = -L_EINVAL;
        else if ((uint64_t)msgsize > UINT64_MAX / (uint64_t)maxmsg)
            r = -L_EOVERFLOW;
        else if (limit != L_RLIM_INFINITY && charged + bytes > limit)
            r = -L_EMFILE;
        else {
            for (uint32_t i = 0; i < NS_MQMAX && q < 0; i++)
                if (!ns->mq[i].used)
                    q = (int32_t)i;
            ns_mq *m = &ns->mq[q];
            memset(m, 0, sizeof *m);
            m->used = 1;
            memcpy(m->name, name, (size_t)n + 1);
            m->mode = (uint32_t)a[2] & 07777 & ~lx.umask;
            m->uid = cr->fsuid;
            m->gid = cr->fsgid;
            m->maxmsg = maxmsg;
            m->msgsize = msgsize;
            m->charge = bytes;
            ns->mq_charge_uid[q] = cr->uid;
            m->has_charge_uid = 1;
            made = true;
        }
    }
    int host = -1;
    int64_t d = -1;
    if (r == 0) {
        d = new_desc(ns, (uint32_t)q, acc, (oflag & L_O_NONBLOCK) != 0, &host);
        if (d < 0) {
            r = d;
            if (made)
                memset(&ns->mq[q], 0, sizeof ns->mq[q]);
        }
    }
    ns_unlock();
    if (r < 0)
        return r;
    lx_mutex_lock(&lx_big);
    r = lx_fd_install_records_locked(host, true, LX_RECORDS_MQ);
    lx_mutex_unlock(&lx_big);
    if (r < 0) {
        ns = ns_lock(&e);
        if (ns) {
            ns_mqd_collect(q);
            if (made && !ns->mq[q].unlinked) {
                ns->mq[q].unlinked = 1;
                ns_mq_maybe_destroy((uint32_t)q);
            }
            ns_unlock();
        }
    }
    return r;
}

static int64_t sys_mq_unlink(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    char name[4096];
    int64_t n = get_name(a[0], name);
    if (n < 0)
        return n;
    WITH_LOCK(ns, e);
    int32_t q = find_name(ns, name);
    int64_t r = 0;
    if (q < 0)
        r = -L_ENOENT;
    else if (lx_cred_cur()->fsuid != ns->mq[q].uid && lx_cred_cur()->fsuid != 0 && !lx_cred_capable(CAP_FOWNER))
        r = -L_EPERM;
    else {
        ns->mq[q].unlinked = 1;
        ns->mq[q].name[0] = 0;
        ns_mqd_collect(q);
        ns_mq_maybe_destroy((uint32_t)q);
    }
    ns_unlock();
    return r;
}

/** @brief The guest descriptor's host descriptor and object identity: 0, or -EBADF. */
static int64_t desc_id(int32_t fd, int *host, uint64_t *dev, uint64_t *ino)
{
    lx_fd *f = lx_io_fd(fd);
    if (!f || f->host < 0)
        return -L_EBADF;
    l_stat st;
    if (hio_fstat(f->host, &st) < 0)
        return -L_EBADF;
    *host = f->host;
    *dev = st.st_dev;
    *ino = st.st_ino;
    return 0;
}

/** @brief Under the lock: the description with this identity, or -EBADF. */
static int64_t find_desc(ipc_ns *ns, uint64_t dev, uint64_t ino)
{
    for (uint32_t d = 0; d < NS_MQDMAX; d++)
        if (ns->mqd[d].used && ns->mqd[d].dev == dev && ns->mqd[d].ino == ino)
            return d;
    return -L_EBADF;
}

int64_t lx_mq_close(int host, lx_mq_drop phase)
{
    l_stat st;
    int64_t e;
    ipc_ns *ns = hio_fstat(host, &st) == 0 ? ns_lock(&e) : NULL;
    int64_t d = ns ? find_desc(ns, st.st_dev, st.st_ino) : -1;
    int64_t result = phase == LX_MQ_FLUSH ? 0 : hio_close(host);
    if (d >= 0) {
        uint32_t q = ns->mqd[d].mq;
        ns_mq *m = &ns->mq[q];
        if (phase != LX_MQ_RELEASE && m->notify_pid == ns_pid() && m->notify_token == ns_token()) {
            m->notify_pid = 0;
            ns_changed();
        }
        if (phase != LX_MQ_FLUSH)
            ns_mqd_collect((int32_t)q);
    }
    if (ns)
        ns_unlock();
    return result;
}

static bool desc_nonblock(const ns_mqd *x, int host)
{
    int64_t fl = hio_get_status_flags(host);
    return x->nonblock || (fl >= 0 && (fl & L_O_NONBLOCK));
}

/** @brief Reads an absolute timeout: 0 and *deadline (nanoseconds, -1 for none), or -EFAULT or -EINVAL. */
static int64_t get_deadline(uint64_t addr, int64_t *deadline)
{
    *deadline = -1;
    if (!addr)
        return 0;
    l_timespec ts;
    if (!lx_get_timespec(addr, &ts))
        return -L_EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
        return -L_EINVAL;
    *deadline = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : ts.sec * 1000000000 + ts.nsec;
    return 0;
}

/** @brief A notification the sender posts to itself once the lock is released. */
typedef struct self_post {
    int signo;
    uint64_t value;
    int32_t pid;
    uint32_t uid;
} self_post;

/** @brief Builds the LX_SI_MESGQ siginfo. */
static void mesgq_info(uint8_t info[L_SIGINFO_BYTES], int signo, int32_t pid, uint32_t uid, uint64_t value)
{
    memset(info, 0, L_SIGINFO_BYTES);
    int32_t head[3] = { signo, 0, !strncmp(lx_arch_name, "mips", 4) ? MIPS_SI_MESGQ : LX_SI_MESGQ };
    lx_fill_siginfo(info, head, (uint32_t)pid, uid);
    uint32_t u = lx_siginfo_union_offset();
    if (lx_arch_word == 8) {
        uint64_t v = lx_g64(value);
        memcpy(info + u + 8, &v, 8);
    } else {
        uint32_t v = lx_g32((uint32_t)value);
        memcpy(info + u + 8, &v, 4);
    }
}

/** @brief __do_notify: the queue went from empty to one message with no receiver waiting; under the lock. */
static void do_notify(ipc_ns *ns, uint32_t q, self_post *self)
{
    ns_mq *m = &ns->mq[q];
    if (!m->notify_pid || m->curmsgs != 1)
        return;
    for (int i = 0; i < NS_WAITMAX; i++)
        if (ns->wait[i].pid && ns->wait[i].kind == NS_W_MQRECV && ns->wait[i].idx == q)
            return;
    if (m->notify_kind == LX_SIGEV_SIGNAL && m->notify_signo) {
        int32_t pid = ns_pid();
        uint32_t uid = lx_cred_cur()->uid;
        if (m->notify_pid == pid && m->notify_token == ns_token()) {
            *self = (self_post){ m->notify_signo, m->notify_value, pid, uid };
        } else {
            for (int i = 0; i < NS_OUTMAX; i++)
                if (!ns->out[i].pid) {
                    ns->out[i] = (ns_out){ m->notify_pid, m->notify_signo, m->notify_token, pid, uid, m->notify_value };
                    break;
                }
        }
    }
    m->notify_pid = 0;
    ns_changed();
}

static int64_t sys_mq_timedsend(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t deadline;
    int64_t r = get_deadline(a[4], &deadline);
    if (r < 0)
        return r;
    uint32_t prio = (uint32_t)a[3];
    if (prio >= LX_MQ_PRIO_MAX)
        return -L_EINVAL;
    int host;
    uint64_t dev, ino;
    r = desc_id((int32_t)a[0], &host, &dev, &ino);
    if (r < 0)
        return r;
    uint64_t len = lx_arch_word == 4 ? (uint32_t)a[2] : a[2];
    WITH_LOCK(ns, e);
    int64_t d = find_desc(ns, dev, ino);
    uint8_t *buf = NULL;
    self_post self = { 0, 0, 0, 0 };
    if (d < 0) {
        r = d;
        goto out;
    }
    if (ns->mqd[d].acc != 1 && ns->mqd[d].acc != 2) {
        r = -L_EBADF;
        goto out;
    }
    if ((int64_t)len > ns->mq[ns->mqd[d].mq].msgsize) {
        r = -L_EMSGSIZE;
        goto out;
    }
    buf = malloc(len ? (size_t)len : 1);
    if (!buf) {
        r = -L_ENOMEM;
        goto out;
    }
    ns_unlock();
    if (len && !lx_get(buf, a[1], len)) {
        free(buf);
        return -L_EFAULT;
    }
    ns = ns_lock(&e);
    if (!ns) {
        free(buf);
        return e;
    }
    for (;;) {
        d = find_desc(ns, dev, ino);
        if (d < 0) {
            r = d;
            goto out;
        }
        uint32_t q = ns->mqd[d].mq;
        ns_mq *m = &ns->mq[q];
        if (m->curmsgs < m->maxmsg) {
            uint32_t off = ns_alloc(sizeof(mq_node) + len);
            if (!off) {
                r = -L_ENOMEM;
                goto out;
            }
            mnode(off)->prio = prio;
            mnode(off)->len = len;
            memcpy(mtext(off), buf, (size_t)len);
            uint32_t prev = 0, at = m->head;
            while (at && mnode(at)->prio >= prio) {
                prev = at;
                at = mnode(at)->next;
            }
            mnode(off)->next = at;
            if (prev)
                mnode(prev)->next = off;
            else
                m->head = off;
            m->curmsgs++;
            do_notify(ns, q, &self);
            levels(ns, q);
            ns_changed();
            r = 0;
            goto out;
        }
        if (desc_nonblock(&ns->mqd[d], host)) {
            r = -L_EAGAIN;
            goto out;
        }
        uint32_t seen = ns_change_now();
        ns_unlock();
        int64_t w = ns_wait(seen, deadline, true);
        ns = ns_lock(&e);
        if (!ns) {
            free(buf);
            return e;
        }
        if (w == -L_EINTR) {
            r = -L_ERESTARTSYS;
            goto out;
        }
        if (w == -L_ETIMEDOUT) {
            d = find_desc(ns, dev, ino);
            if (d >= 0 && ns->mq[ns->mqd[d].mq].curmsgs < ns->mq[ns->mqd[d].mq].maxmsg)
                continue;
            r = -L_ETIMEDOUT;
            goto out;
        }
    }
out:
    ns_unlock();
    free(buf);
    if (self.signo) {
        uint8_t info[L_SIGINFO_BYTES];
        mesgq_info(info, self.signo, self.pid, self.uid, self.value);
        lx_signal_post_info(NULL, self.signo, info);
    }
    return r;
}

static int64_t sys_mq_timedreceive(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t deadline;
    int64_t r = get_deadline(a[4], &deadline);
    if (r < 0)
        return r;
    int host;
    uint64_t dev, ino;
    r = desc_id((int32_t)a[0], &host, &dev, &ino);
    if (r < 0)
        return r;
    uint64_t len = lx_arch_word == 4 ? (uint32_t)a[2] : a[2];
    WITH_LOCK(ns, e);
    uint8_t *buf = NULL;
    uint32_t prio = 0;
    int32_t w = -1;
    for (;;) {
        int64_t d = find_desc(ns, dev, ino);
        if (d < 0) {
            r = d;
            goto out;
        }
        if (ns->mqd[d].acc != 0 && ns->mqd[d].acc != 2) {
            r = -L_EBADF;
            goto out;
        }
        uint32_t q = ns->mqd[d].mq;
        ns_mq *m = &ns->mq[q];
        if ((int64_t)len < m->msgsize) {
            r = -L_EMSGSIZE;
            goto out;
        }
        if (m->curmsgs) {
            uint32_t off = m->head;
            m->head = mnode(off)->next;
            m->curmsgs--;
            r = (int64_t)mnode(off)->len;
            prio = mnode(off)->prio;
            buf = malloc(r ? (size_t)r : 1);
            if (buf)
                memcpy(buf, mtext(off), (size_t)r);
            else
                r = -L_ENOMEM;
            ns_free(off);
            levels(ns, q);
            ns_changed();
            goto out;
        }
        if (desc_nonblock(&ns->mqd[d], host)) {
            r = -L_EAGAIN;
            goto out;
        }
        if (w < 0)
            w = ns_waiter_add(NS_W_MQRECV, q, 0);
        uint32_t seen = ns_change_now();
        ns_unlock();
        int64_t wr = ns_wait(seen, deadline, true);
        ns = ns_lock(&e);
        if (!ns)
            return e;
        if (wr == -L_EINTR) {
            r = -L_ERESTARTSYS;
            goto out;
        }
        if (wr == -L_ETIMEDOUT) {
            d = find_desc(ns, dev, ino);
            if (d >= 0 && ns->mq[ns->mqd[d].mq].curmsgs)
                continue;
            r = -L_ETIMEDOUT;
            goto out;
        }
    }
out:
    ns_waiter_del(w);
    ns_unlock();
    if (buf) {
        if ((a[3] && !lx_put_u32(a[3], prio)) || (r && !lx_put(a[1], buf, (uint64_t)r)))
            r = -L_EFAULT;
        free(buf);
    }
    return r;
}

/** @brief The guest's struct sigevent: value, signo and notify. */
static bool get_sigevent(uint64_t addr, uint64_t *value, int32_t *signo, int32_t *notify)
{
    uint8_t b[64];
    if (!lx_get(b, addr, sizeof b))
        return false;
    uint32_t w = lx_arch_word;
    if (w == 8) {
        uint64_t v;
        memcpy(&v, b, 8);
        *value = lx_g64(v);
    } else {
        uint32_t v;
        memcpy(&v, b, 4);
        *value = lx_g32(v);
    }
    uint32_t f[2];
    memcpy(f, b + w, 8);
    *signo = (int32_t)lx_g32(f[0]);
    *notify = (int32_t)lx_g32(f[1]);
    return true;
}

static int g_watch_pid;

/** @brief The watcher thread: delivers the notifications other processes queue for this process image, and ends when none can come. */
static void watch_body(struct rl_thread *rt)
{
    (void)rt;
    for (;;) {
        int64_t e;
        ipc_ns *ns = ns_lock(&e);
        if (!ns)
            return;
        int32_t me = ns_pid();
        uint64_t tok = ns_token();
        ns_out got[16];
        int n = 0;
        bool more = false;
        for (int i = 0; i < NS_OUTMAX; i++) {
            ns_out *o = &ns->out[i];
            if (o->pid != me || o->token != tok)
                continue;
            if (n < 16) {
                got[n++] = *o;
                memset(o, 0, sizeof *o);
            } else {
                more = true;
            }
        }
        for (uint32_t i = 0; i < NS_MQMAX && !more; i++)
            more = ns->mq[i].used && ns->mq[i].notify_pid == me && ns->mq[i].notify_token == tok;
        if (!more && !n)
            g_watch_pid = 0;
        uint32_t seen = ns_change_now();
        ns_unlock();
        for (int i = 0; i < n; i++) {
            uint8_t info[L_SIGINFO_BYTES];
            mesgq_info(info, got[i].signo, got[i].from_pid, got[i].from_uid, got[i].value);
            lx_signal_post_info(NULL, got[i].signo, info);
        }
        if (!more && !n)
            return;
        ns_sleep(seen, 50000000);
    }
}

/** @brief Under the lock: starts the watcher thread unless it runs in this process. */
static void watch_start(void)
{
    if (g_watch_pid == hio_pid())
        return;
    struct rl_thread *rt = rl_thread_alloc();
    if (!rt || rl_thread_spawn(rt, watch_body) != 0)
        return;
    rl_thread_detach(rt);
    g_watch_pid = hio_pid();
}

void ns_mq_fork_child(void) { g_watch_pid = 0; }

static int64_t sys_mq_notify(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t value = 0;
    int32_t signo = 0, notify = 0;
    bool given = a[1] != 0;
    if (given) {
        if (!get_sigevent(a[1], &value, &signo, &notify))
            return -L_EFAULT;
        if (notify != LX_SIGEV_NONE && notify != LX_SIGEV_SIGNAL && notify != LX_SIGEV_THREAD)
            return -L_EINVAL;
        if (notify == LX_SIGEV_SIGNAL && !strncmp(lx_arch_name, "mips", 4))
            signo = mips_signal_number((uint32_t)signo);
        if (notify == LX_SIGEV_SIGNAL && (signo < 0 || signo > L_NSIG))
            return -L_EINVAL;
        if (notify == LX_SIGEV_THREAD) {
            uint8_t cookie[32];
            if (!lx_get(cookie, value, sizeof cookie))
                return -L_EFAULT;
            int h = lx_host_fd(signo);
            if (h < 0)
                return -L_EBADF;
            l_stat st;
            if (hio_fstat(h, &st) < 0)
                return -L_EBADF;
            if ((st.st_mode & 0170000) != L_S_IFSOCK)
                return -L_ENOTSOCK;
            return -L_EINVAL;
        }
    }
    int host;
    uint64_t dev, ino;
    int64_t r = desc_id((int32_t)a[0], &host, &dev, &ino);
    if (r < 0)
        return r;
    WITH_LOCK(ns, e);
    int64_t d = find_desc(ns, dev, ino);
    if (d < 0) {
        ns_unlock();
        return d;
    }
    ns_mq *m = &ns->mq[ns->mqd[d].mq];
    r = 0;
    if (!given) {
        if (m->notify_pid == ns_pid())
            m->notify_pid = 0;
    } else if (m->notify_pid) {
        r = -L_EBUSY;
    } else {
        m->notify_pid = ns_pid();
        m->notify_token = ns_token();
        m->notify_kind = notify;
        m->notify_signo = signo;
        m->notify_value = value;
        watch_start();
    }
    ns_unlock();
    return r;
}

int64_t lx_mq_getsetattr(const uint64_t a[6], uint32_t nonblock)
{
    int64_t nw[8] = { 0 };
    if (a[1]) {
        if (!lx_get_longs(a[1], nw, 8))
            return -L_EFAULT;
        if (nw[0] & ~(int64_t)nonblock)
            return -L_EINVAL;
    }
    int host;
    uint64_t dev, ino;
    int64_t r = desc_id((int32_t)a[0], &host, &dev, &ino);
    if (r < 0)
        return r;
    WITH_LOCK(ns, e);
    int64_t d = find_desc(ns, dev, ino);
    if (d < 0) {
        ns_unlock();
        return d;
    }
    ns_mqd *x = &ns->mqd[d];
    const ns_mq *m = &ns->mq[x->mq];
    int64_t old[8] = { desc_nonblock(x, host) ? nonblock : 0, m->maxmsg, m->msgsize, m->curmsgs, 0, 0, 0, 0 };
    if (a[1]) {
        int64_t fl = hio_get_status_flags(host);
        uint32_t keep = fl >= 0 ? ((uint32_t)fl & L_O_APPEND) : 0;
        bool nb = (nw[0] & nonblock) != 0;
        if (hio_set_status_flags(host, keep | (nb ? L_O_NONBLOCK : 0)) < 0)
            x->nonblock = nb;
        else
            x->nonblock = 0;
    }
    ns_unlock();
    if (a[2] && !lx_put_longs(a[2], old, 8))
        return -L_EFAULT;
    return 0;
}

static int64_t sys_mq_getsetattr(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return lx_mq_getsetattr(a, L_O_NONBLOCK);
}

lx_sys_fn *lx_mq_io_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_mq_timedsend: return sys_mq_timedsend;
    case NR_mq_timedreceive: return sys_mq_timedreceive;
    case NR_mq_notify: return sys_mq_notify;
    case NR_mq_getsetattr: return sys_mq_getsetattr;
    default: return NULL;
    }
    /// coverage:end
}

lx_sys_fn *lx_mq_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_mq_open: return sys_mq_open;
    case NR_mq_unlink: return sys_mq_unlink;
    default: return NULL;
    }
    /// coverage:end
}