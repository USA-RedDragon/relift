/**
 * @file sys_signalfd.c
 * @brief signalfd(2) and signalfd4(2) for every architecture, over the
 * signal layer's queue and thread waker. A signalfd is a host pipe whose
 * read end the guest holds. The pipe holds one byte while a signal in the mask is
 * pending for the thread that looks, so host poll, select and epoll see it
 * readable. Waits that may cover a signalfd look again at least every
 * millisecond (lx_signalfd_sync), because a blocked signal does not end a
 * host wait.
 */
#include "sys_fs.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostfs2.h"
#include "linux_priv.h"

#include <string.h>

enum {
    SFD_MAX = 64,
    SFD_ENDS = 16,
    SFD_CLOEXEC_ = 02000000,
    SFD_NONBLOCK_ = 04000,
    SSI_BYTES = 128,
    SIGCHLD_ = 17,
    SIGPOLL_ = 29,
    SIGSYS_ = 31,
    SI_TIMER_ = -2,
    SI_SIGIO_ = -5,
    POLL_CODE_MAX = 6,
    SYS_CODE_MAX = 2,
};

/** @brief SIGKILL and SIGSTOP, which a signalfd never takes. */
static const uint64_t UNTAKEABLE = (1ull << 8) | (1ull << 18);

/** @brief One signalfd: its pipe, found by the read end's file identity, and its mask. */
typedef struct sfd {
    bool used;
    uint64_t dev, ino;
    int r, w;
    /** @brief Every host descriptor of the read end the guest holds (r and its dups), for hosts where fstat cannot tell a pipe's identity (Windows). */
    int ends[SFD_ENDS];
    int nends;
    uint64_t mask;
    /** @brief The host pipe takes no O_NONBLOCK (Windows): the signalfd keeps it in nonblock itself. */
    bool emul;
    /** @brief O_NONBLOCK when emul: reads of this signalfd never wait. */
    bool nonblock;
} sfd;

static sfd sfds[SFD_MAX];
static int sfd_count;
static lx_mutex sfd_lock = LX_MUTEX_INIT;

/** @brief The signalfd whose pipe host descriptor h is an end of, or NULL. Under sfd_lock. */
static sfd *find(int h)
{
    for (int i = 0; i < SFD_MAX; i++) {
        if (!sfds[i].used)
            continue;
        if (sfds[i].r == h || sfds[i].w == h)
            return &sfds[i];
        for (int k = 0; k < sfds[i].nends; k++)
            if (sfds[i].ends[k] == h)
                return &sfds[i];
    }
    l_stat st;
    if (hio_fstat(h, &st) < 0 || (!st.st_dev && !st.st_ino))
        return NULL;
    for (int i = 0; i < SFD_MAX; i++)
        if (sfds[i].used && sfds[i].dev == st.st_dev && sfds[i].ino == st.st_ino)
            return &sfds[i];
    return NULL;
}

/** @brief Fills or drains s's pipe to match whether a signal in its mask is pending for the calling thread. Under sfd_lock. */
static void level(sfd *s)
{
    bool pending = lx_signal_pending_in(s->mask);
    int64_t r = hio_poll(s->r, L_POLLIN, 0);
    bool has = r > 0 && (r & L_POLLIN);
    if (pending && !has) {
        uint8_t one = 1;
        hio_write(s->w, &one, 1);
    } else if (!pending && has) {
        uint8_t drain[16];
        if (s->emul) {
            while (hio_poll(s->r, L_POLLIN, 0) & L_POLLIN)
                if (hio_read(s->r, drain, 1) <= 0)
                    break;
            return;
        }
        int64_t fl = hio_get_status_flags(s->r);
        if (fl >= 0 && !(fl & L_O_NONBLOCK))
            hio_set_nonblock(s->r, true);
        while (hio_read(s->r, drain, sizeof drain) > 0) {
        }
        if (fl >= 0 && !(fl & L_O_NONBLOCK))
            hio_set_nonblock(s->r, false);
    }
}

bool lx_signalfd_active(void) { return __atomic_load_n(&sfd_count, __ATOMIC_ACQUIRE) > 0; }

void lx_signalfd_sync(void)
{
    if (!lx_signalfd_active())
        return;
    lx_mutex_lock(&sfd_lock);
    for (int i = 0; i < SFD_MAX; i++)
        if (sfds[i].used)
            level(&sfds[i]);
    lx_mutex_unlock(&sfd_lock);
}

void lx_signalfd_dup(int from, int to)
{
    if (!lx_signalfd_active())
        return;
    lx_mutex_lock(&sfd_lock);
    sfd *s = find(from);
    if (s && from != s->w && s->nends < SFD_ENDS)
        s->ends[s->nends++] = to;
    lx_mutex_unlock(&sfd_lock);
}

void lx_signalfd_drop(int h)
{
    if (!lx_signalfd_active())
        return;
    lx_mutex_lock(&sfd_lock);
    sfd *s = find(h);
    if (s) {
        for (int k = 0; k < s->nends; k++)
            if (s->ends[k] == h) {
                s->ends[k] = s->ends[--s->nends];
                break;
            }
        if (s->r == h && s->nends)
            s->r = s->ends[0];
        int others = s->nends;
        for (int fd = 0; fd < LX_MAX_FDS; fd++) {
            int o = lx.fds[fd].host;
            if (o >= 0 && o != h && o != s->w) {
                l_stat st;
                if (hio_fstat(o, &st) == 0 && st.st_dev == s->dev && st.st_ino == s->ino)
                    others++;
            }
        }
        if (!others) {
            hio_close(s->w);
            s->used = false;
            __atomic_sub_fetch(&sfd_count, 1, __ATOMIC_ACQ_REL);
        }
    }
    lx_mutex_unlock(&sfd_lock);
}

/** @brief A 32-bit field of the guest's siginfo at offset off, in host order. */
static uint32_t info32(const uint8_t *info, uint32_t off)
{
    uint32_t v;
    memcpy(&v, info + off, 4);
    return lx_g32(v);
}

/** @brief A word (the guest's long or pointer) of the guest's siginfo at offset off, zero-extended. */
static uint64_t info_word(const uint8_t *info, uint32_t off)
{
    if (lx_arch_word == 4)
        return info32(info, off);
    uint64_t v;
    memcpy(&v, info + off, 8);
    return lx_g64(v);
}

/** @brief Turns a guest siginfo into struct signalfd_siginfo at addr, field by field as the kernel's signalfd_copyinfo does: 0 or -EFAULT. */
static int64_t put_ssi(uint64_t addr, const uint8_t *info)
{
    uint32_t u = lx_siginfo_union_offset(), w = lx_arch_word;
    int32_t signo = (int32_t)info32(info, 0), err = (int32_t)info32(info, 4), code = (int32_t)info32(info, 8);
    uint32_t f[12] = { (uint32_t)signo, (uint32_t)err, (uint32_t)code };
    uint64_t q[4] = { 0 };
    uint32_t syscall_nr = 0, audit_arch = 0;
    uint64_t call_addr = 0;
    bool fault = (signo == 4 || signo == 5 || signo == 7 || signo == 8 || signo == 11) && code > 0;
    if (code == SI_SIGIO_ || (signo == SIGPOLL_ && code > 0 && code <= POLL_CODE_MAX)) {
        f[5] = info32(info, u + w);
        f[7] = (uint32_t)info_word(info, u);
    } else if (signo == SIGSYS_ && code > 0 && code <= SYS_CODE_MAX) {
        call_addr = info_word(info, u);
        syscall_nr = info32(info, u + w);
        audit_arch = info32(info, u + w + 4);
    } else if (fault) {
        q[3] = info_word(info, u);
    } else if (signo == SIGCHLD_ && code > 0) {
        f[3] = info32(info, u);
        f[4] = info32(info, u + 4);
        f[10] = info32(info, u + 8);
        uint32_t t = u + 8 + w;
        q[1] = info_word(info, t);
        q[2] = info_word(info, t + w);
    } else if (code == SI_TIMER_) {
        f[6] = info32(info, u);
        f[8] = info32(info, u + 4);
        f[11] = info32(info, u + 8);
        q[0] = info_word(info, u + 8);
    } else {
        f[3] = info32(info, u);
        f[4] = info32(info, u + 4);
        f[11] = info32(info, u + 8);
        q[0] = info_word(info, u + 8);
    }
    uint8_t o[SSI_BYTES];
    memset(o, 0, sizeof o);
    memcpy(o, f, 48);
    memcpy(o + 48, q, 32);
    memcpy(o + 84, &syscall_nr, 4);
    memcpy(o + 88, &call_addr, 8);
    memcpy(o + 96, &audit_arch, 4);
    return lx_put_as(addr, o, "12w4q2hwqw28b") ? 0 : -L_EFAULT;
}

int64_t lx_signalfd_read(int fd, int h, uint64_t buf, uint64_t n)
{
    (void)fd;
    if (n < SSI_BYTES)
        return -L_EINVAL;
    if (!lx_ok(buf, n, RL_VM_W))
        return -L_EFAULT;
    lx_mutex_lock(&sfd_lock);
    sfd *s = find(h);
    bool emulated = s && s->emul && s->nonblock;
    lx_mutex_unlock(&sfd_lock);
    if (!s)
        return -L_EINVAL;
    int64_t fl = hio_get_status_flags(h);
    bool nonblock = emulated || (fl >= 0 && (fl & L_O_NONBLOCK));
    void *waker = lx_cur()->waker;
    uint64_t done = 0;
    for (;;) {
        uint8_t info[L_SIGINFO_BYTES];
        while (done + SSI_BYTES <= n) {
            lx_mutex_lock(&sfd_lock);
            bool has = lx_signal_take_info(s->mask, info) != 0;
            lx_mutex_unlock(&sfd_lock);
            if (!has)
                break;
            int64_t rc = put_ssi(buf + done, info);
            if (rc < 0)
                return done ? (int64_t)done : rc;
            done += SSI_BYTES;
        }
        if (done || nonblock)
            break;
        if (lx_signal_ready())
            return -L_ERESTARTSYS;
        int64_t w = hio_wait(-1, 0, -1, waker);
        if (w == -L_EINTR)
            hio_waker_clear(waker);
        else if (w < 0)
            return w;
    }
    lx_signalfd_sync();
    return done ? (int64_t)done : -L_EAGAIN;
}

/** @brief signalfd4(2): sizemask, then the mask, then the flags, checked as the kernel checks them; a new descriptor, or the mask of an existing signalfd changed. */
static int64_t sys_signalfd4(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[2] != L_SIGSET_BYTES)
        return -L_EINVAL;
    uint64_t mask;
    if (!lx_get_sigset(a[1], &mask))
        return -L_EFAULT;
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)(SFD_CLOEXEC_ | SFD_NONBLOCK_))
        return -L_EINVAL;
    mask &= ~UNTAKEABLE;
    int fd = (int)a[0];
    if (fd != -1) {
        int h = lx_host_fd(fd);
        if (h < 0)
            return -L_EBADF;
        lx_fd *file = lx_io_fd(fd);
        if (!file || file->records != LX_RECORDS_SIGNALFD)
            return -L_EINVAL;
        lx_mutex_lock(&sfd_lock);
        sfd *s = find(h);
        if (s) {
            s->mask = mask;
            level(s);
        }
        lx_mutex_unlock(&sfd_lock);
        if (!s)
            return -L_EINVAL;
        lx_mutex_lock(&lx_big);
        for (lx_thread *t = lx.threads; t; t = t->next)
            if (t->waker)
                hio_waker_kick(t->waker);
        lx_mutex_unlock(&lx_big);
        return fd;
    }
    int p[2];
    int64_t rc = hio_pipe(p);
    if (rc < 0)
        return rc;
    hio_set_nonblock(p[1], true);
    bool emul = hio_set_nonblock(p[0], true) < 0;
    if (!emul && !(flags & SFD_NONBLOCK_))
        hio_set_nonblock(p[0], false);
    l_stat st;
    if ((rc = hio_fstat(p[0], &st)) < 0) {
        hio_close(p[0]);
        hio_close(p[1]);
        return rc;
    }
    lx_mutex_lock(&sfd_lock);
    sfd *s = NULL;
    for (int i = 0; i < SFD_MAX && !s; i++)
        if (!sfds[i].used)
            s = &sfds[i];
    if (s) {
        *s = (sfd){ .used = true, .dev = st.st_dev, .ino = st.st_ino, .r = p[0], .w = p[1], .mask = mask, .emul = emul, .nonblock = (flags & SFD_NONBLOCK_) != 0, .ends = { p[0] }, .nends = 1 };
        __atomic_add_fetch(&sfd_count, 1, __ATOMIC_ACQ_REL);
    }
    lx_mutex_unlock(&sfd_lock);
    if (!s) {
        hio_close(p[0]);
        hio_close(p[1]);
        return -L_ENFILE;
    }
    int64_t g = lx_fd_install(p[0], (flags & SFD_CLOEXEC_) != 0);
    if (g < 0) {
        lx_mutex_lock(&sfd_lock);
        s->used = false;
        __atomic_sub_fetch(&sfd_count, 1, __ATOMIC_ACQ_REL);
        lx_mutex_unlock(&sfd_lock);
        hio_close(p[1]);
        return g;
    }
    lx_mutex_lock(&lx_big);
    lx.fds[g].records = LX_RECORDS_SIGNALFD;
    lx_mutex_unlock(&lx_big);
    lx_mutex_lock(&sfd_lock);
    level(s);
    lx_mutex_unlock(&sfd_lock);
    return g;
}

int lx_signalfd_nonblock(int h, int set)
{
    lx_mutex_lock(&sfd_lock);
    sfd *s = find(h);
    int r = -1;
    if (s && h != s->w && s->emul) {
        if (set >= 0)
            s->nonblock = set != 0;
        r = s->nonblock;
    }
    lx_mutex_unlock(&sfd_lock);
    return r;
}

lx_sys_fn *lx_sys_signalfd_call(uint32_t nr) { return nr == NR_signalfd4 ? sys_signalfd4 : NULL; }
