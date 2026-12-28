/**
 * @file sys_aio.c
 * @brief Linux native AIO (io_setup, io_destroy, io_submit, io_cancel,
 * io_getevents, io_pgetevents) and I/O priorities (ioprio_get, ioprio_set),
 * for every architecture. A context is a completion ring in guest memory
 * with the kernel's struct aio_ring header, so a library that reads the
 * ring itself (libaio's fast path) sees the same layout. Reads, writes and
 * flushes run when they are submitted, as the kernel runs buffered AIO, and
 * post their io_event at once; a POLL request waits in the context until
 * its descriptor is ready.
 */
#include "sys_fs.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostfs2.h"
#include "linux_priv.h"

#include <stdlib.h>
#include <string.h>

enum {
    AIO_CTX_MAX = 64,
    AIO_POLL_MAX = 256,
    RING_HEADER = 32,
    EVENT_BYTES = 32,
    CMD_PREAD = 0,
    CMD_PWRITE = 1,
    CMD_FSYNC = 2,
    CMD_FDSYNC = 3,
    CMD_POLL = 5,
    CMD_NOOP = 6,
    CMD_PREADV = 7,
    CMD_PWRITEV = 8,
    FLAG_RESFD = 1,
    FLAG_IOPRIO = 2,
    RWF_KNOWN = 0x1ff,
    POLLRDNORM_ = 0x40,
    POLLWRNORM_ = 0x100,
    POLLPRI_ = 2,
    EP_WAIT_TICK_NS = 1000000,
};

/** @brief The magic number of struct aio_ring. */
static const uint32_t RING_MAGIC = 0xa10a10a1u;

/** @brief -ERESTARTNOINTR, which abi.h does not name. */
static const int64_t RESTART_NOINTR = -513;

/** @brief A POLL request that waits for its descriptor. */
typedef struct aio_poll {
    uint64_t iocb;
    uint64_t data;
    int fd;
    uint32_t events;
    int resfd;
} aio_poll;

/** @brief One AIO context: its ring in guest memory and the POLL requests waiting in it. */
typedef struct aio_ctx {
    uint64_t ring;
    uint64_t ring_bytes, generation;
    uint32_t nr;
    uint32_t cap;
    rl_shm pages;
    uint32_t tail, active;
    bool dying;
    int npoll;
    aio_poll poll[AIO_POLL_MAX];
} aio_ctx;

static aio_ctx ctxs[AIO_CTX_MAX];
static lx_mutex aio_lock = LX_MUTEX_INIT;
static lx_cond drained = LX_COND_INIT;
static uint64_t next_generation;

/** @brief The context whose id (its ring's guest address) is id, made by this process, or NULL. Under aio_lock. */
static aio_ctx *find(uint64_t id)
{
    uint32_t slot;
    lx_mutex_lock(&lx_big);
    bool readable = id && lx_get_u32(id, &slot);
    lx_mutex_unlock(&lx_big);
    if (!readable || slot >= AIO_CTX_MAX)
        return NULL;
    aio_ctx *x = &ctxs[slot];
    return x->ring == id && !x->dying ? x : NULL;
}

static uint32_t ring_word(const aio_ctx *x, unsigned i)
{
    return lx_g32(__atomic_load_n((uint32_t *)(x->pages.host + 4 * i), __ATOMIC_ACQUIRE));
}

static void set_ring_word(const aio_ctx *x, unsigned i, uint32_t v)
{
    __atomic_store_n((uint32_t *)(x->pages.host + 4 * i), lx_g32(v), __ATOMIC_RELEASE);
}

static uint8_t *event_at(const aio_ctx *x, uint32_t index)
{
    return x->pages.host + RING_HEADER + (uint64_t)index * EVENT_BYTES;
}

static uint32_t ready_count(const aio_ctx *x)
{
    return (x->tail + x->nr - ring_word(x, 2) % x->nr) % x->nr;
}

static void notify(int resfd)
{
    if (resfd >= 0) {
        uint64_t one = 1;
        hio_write(resfd, &one, 8);
    }
}

/** @brief Publish through the retained mapping, independently of guest page permissions. */
static void post(aio_ctx *x, uint64_t data, uint64_t obj, int64_t res, int resfd)
{
    const uint64_t ev[4] = { lx_g64(data), lx_g64(obj), lx_g64((uint64_t)res), 0 };
    memcpy(event_at(x, x->tail), ev, EVENT_BYTES);
    x->tail = (x->tail + 1) % x->nr;
    set_ring_word(x, 3, x->tail);
    notify(resfd);
}

static void release_poll(aio_poll *p)
{
    hio_close(p->fd);
    if (p->resfd >= 0)
        hio_close(p->resfd);
}

static void cancel_polls(aio_ctx *x, bool signal)
{
    while (x->npoll) {
        aio_poll *p = &x->poll[--x->npoll];
        if (signal)
            post(x, p->data, p->iocb, 0, p->resfd);
        release_poll(p);
    }
}

static void discard_contexts(bool child)
{
    for (int i = 0; i < AIO_CTX_MAX; i++) {
        aio_ctx *x = &ctxs[i];
        if (!x->ring)
            continue;
        x->dying = true;
        cancel_polls(x, !child);
        if (child || !x->active) {
            rl_shm_destroy(&x->pages);
            x->ring = 0;
        }
    }
}

void lx_aio_fork(int step)
{
    if (step == RL_FORK_PREPARE) {
        lx_mutex_lock(&aio_lock);
    } else if (step == RL_FORK_PARENT) {
        lx_mutex_unlock(&aio_lock);
    } else {
        static const lx_mutex fresh = LX_MUTEX_INIT;
        static const lx_cond empty = LX_COND_INIT;
        aio_lock = fresh;
        drained = empty;
        discard_contexts(true);
    }
}

void lx_aio_exit(void)
{
    lx_mutex_lock(&aio_lock);
    discard_contexts(false);
    lx_mutex_unlock(&aio_lock);
}

/** @brief The kernel's answer for an interrupted call inside an AIO request: the restart codes become EINTR. */
static int64_t aio_res(int64_t r) { return r == -L_ERESTARTSYS || r == -L_ERESTARTNOHAND || r == RESTART_NOINTR || r == -L_ERESTART_RESTARTBLOCK ? -L_EINTR : r; }

/** @brief Whether the descriptor's file is a stream (a pipe, socket or character device), where the offset is ignored. */
static bool stream_fd(int h)
{
    l_stat st;
    if (hio_fstat(h, &st) < 0)
        return false;
    uint32_t t = st.st_mode & L_S_IFMT;
    return t == L_S_IFIFO || t == L_S_IFSOCK || t == L_S_IFCHR;
}

/** @brief The poll bits of a POLL request's descriptor that it waits for, as the kernel reports them, or 0 while none is ready. */
static uint32_t poll_now(const aio_poll *p)
{
    int h = p->fd;
    if (h < 0)
        return L_POLLNVAL;
    int64_t r = hio_poll(h, p->events, 0);
    if (r < 0)
        return L_POLLERR;
    uint32_t m = (uint32_t)r & (p->events | L_POLLERR | L_POLLHUP);
    if (m & L_POLLIN)
        m |= POLLRDNORM_;
    if (m & L_POLLOUT)
        m |= POLLWRNORM_;
    return m;
}

/** @brief Completes every ready POLL request of x: how many. Under aio_lock. */
static int poll_progress(aio_ctx *x)
{
    int done = 0;
    for (int i = 0; i < x->npoll;) {
        uint32_t m = poll_now(&x->poll[i]);
        if (!m) {
            i++;
            continue;
        }
        post(x, x->poll[i].data, x->poll[i].iocb, m, x->poll[i].resfd);
        release_poll(&x->poll[i]);
        x->poll[i] = x->poll[--x->npoll];
        done++;
    }
    return done;
}

/** @brief A host eventfd for IOCB_FLAG_RESFD from guest descriptor fd: its host descriptor, or -EINVAL when it is not an eventfd (-EBADF when not open). */
static int resfd_of(int fd)
{
    lx_fd *f = lx_io_fd(fd);
    if (!f || f->host < 0)
        return -L_EBADF;
    if (f->managed_eventfd)
        return f->host;
    if (f->records == LX_RECORDS_U64 && hio_is_eventfd(f->host))
        rl_report_unknown(0x4c5841494f4556ull, "linux", "external eventfd is unsupported as an AIO notifier");
    return -L_EINVAL;
}

/** @brief The kernel's check of an I/O priority value (ioprio_check_cap): 0, -EINVAL or -EPERM. */
static int64_t ioprio_check(uint32_t v)
{
    uint32_t cls = (v >> 13) & 7, level = v & 7;
    switch (cls) {
    case 1:
        if (hio_uid() != 0)
            return -L_EPERM;
        return 0;
    case 2:
    case 3:
        return 0;
    case 0:
        return level ? -L_EINVAL : 0;
    default:
        return -L_EINVAL;
    }
}

/** @brief Submits one iocb at guest address at to x: 0 when it was taken (its event posted, or a POLL request waiting), or -errno and nothing taken. */
static int64_t submit_one(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    aio_ctx *x = (aio_ctx *)(uintptr_t)a[0];
    uint64_t at = a[1];
    uint8_t raw[64];
    if (!lx_get_as(raw, at, "q2w2hw4q2w"))
        return -L_EFAULT;
    uint64_t data, buf, nbytes, reserved2;
    int64_t offset;
    uint32_t key, fildes, flags, resfd_raw;
    int32_t rw_flags;
    uint16_t opcode;
    int16_t reqprio;
    memcpy(&data, raw, 8);
    if (lx_arch_big) {
        memcpy(&rw_flags, raw + 8, 4);
        memcpy(&key, raw + 12, 4);
    } else {
        memcpy(&key, raw + 8, 4);
        memcpy(&rw_flags, raw + 12, 4);
    }
    memcpy(&opcode, raw + 16, 2);
    memcpy(&reqprio, raw + 18, 2);
    memcpy(&fildes, raw + 20, 4);
    memcpy(&buf, raw + 24, 8);
    memcpy(&nbytes, raw + 32, 8);
    memcpy(&offset, raw + 40, 8);
    memcpy(&reserved2, raw + 48, 8);
    memcpy(&flags, raw + 56, 4);
    memcpy(&resfd_raw, raw + 60, 4);
    (void)key;
    if (reserved2)
        return -L_EINVAL;
    if (flags & ~(uint32_t)(FLAG_RESFD | FLAG_IOPRIO))
        return -L_EINVAL;
    int resfd = -1;
    if (flags & FLAG_RESFD) {
        resfd = resfd_of((int)resfd_raw);
        if (resfd < 0)
            return resfd;
    }
    if (ready_count(x) + x->active + (uint32_t)x->npoll >= x->cap)
        return -L_EAGAIN;
    int fd = (int)fildes;
    bool virt = lx_virt_fd(fd) != NULL;
    int h = lx_host_fd(fd);
    if (h < 0 && !virt)
        return -L_EBADF;
    int64_t acc = virt ? L_O_RDONLY : hio_get_status_flags(h);
    if (acc < 0)
        return acc;
    acc &= L_O_ACCMODE;
    if ((flags & FLAG_IOPRIO) && opcode != CMD_POLL && opcode != CMD_FSYNC && opcode != CMD_FDSYNC) {
        int64_t rc = ioprio_check((uint16_t)reqprio);
        if (rc < 0)
            return rc;
    }
    bool rd = opcode == CMD_PREAD || opcode == CMD_PREADV, wr = opcode == CMD_PWRITE || opcode == CMD_PWRITEV;
    if (rd || wr) {
        if ((rd && acc == L_O_WRONLY) || (wr && acc == L_O_RDONLY))
            return -L_EBADF;
        if ((uint32_t)rw_flags & ~(uint32_t)RWF_KNOWN)
            return -L_ENOTSUP;
        bool stream = !virt && stream_fd(h);
        bool vec = opcode == CMD_PREADV || opcode == CMD_PWRITEV;
        uint32_t nr = vec ? (stream ? (rd ? NR_readv : NR_writev) : (rd ? NR_preadv2 : NR_pwritev2))
                          : (stream ? (rd ? NR_read : NR_write) : (rd ? NR_pread64 : NR_pwrite64));
        lx_sys_fn *fn = vec && !stream ? lx_fsx_call(nr) : lx_fs_call(nr);
        uint64_t args[6] = { (uint64_t)fd, buf, nbytes, stream ? 0 : (uint64_t)offset, 0, vec ? (uint32_t)rw_flags : 0 };
        x->active++;
        lx_mutex_unlock(&aio_lock);
        int64_t r = !stream && offset < 0 ? -L_EINVAL : fn(c, mem, args);
        lx_mutex_lock(&aio_lock);
        if (!--x->active)
            lx_cond_broadcast(&drained);
        post(x, data, at, aio_res(r), resfd);
        return 0;
    }
    switch (opcode) {
    case CMD_FSYNC:
    case CMD_FDSYNC: {
        if (buf || offset || nbytes || rw_flags)
            return -L_EINVAL;
        x->active++;
        lx_mutex_unlock(&aio_lock);
        int64_t r = virt ? -L_EINVAL : hio_fsync(h);
        lx_mutex_lock(&aio_lock);
        if (!--x->active)
            lx_cond_broadcast(&drained);
        post(x, data, at, r, resfd);
        return 0;
    }
    case CMD_POLL: {
        if ((buf >> 16) || offset || nbytes || rw_flags)
            return -L_EINVAL;
        if (x->npoll >= AIO_POLL_MAX)
            return -L_EAGAIN;
        uint32_t ev = (uint32_t)buf & 0xffff;
        uint32_t want = ev & (L_POLLIN | L_POLLOUT | POLLPRI_);
        if (ev & POLLRDNORM_)
            want |= L_POLLIN;
        if (ev & POLLWRNORM_)
            want |= L_POLLOUT;
        aio_poll p = { .iocb = at, .data = data, .fd = h, .events = want, .resfd = resfd };
        uint32_t m = poll_now(&p);
        if (m)
            post(x, data, at, m, resfd);
        else {
            p.fd = (int)hio_dup(h, 0);
            if (p.fd < 0)
                return p.fd;
            if (resfd >= 0) {
                p.resfd = (int)hio_dup(resfd, 0);
                if (p.resfd < 0) {
                    hio_close(p.fd);
                    return p.resfd;
                }
            }
            x->poll[x->npoll++] = p;
        }
        return 0;
    }
    default:
        return -L_EINVAL;
    }
}

/** @brief io_setup(2): the ring the kernel would make for nr_events requests, its address written to *ctxp. */
static int64_t sys_io_setup(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t nr_events = (uint32_t)a[0];
    uint64_t old;
    if (!lx_get_ptr(a[1], &old))
        return -L_EFAULT;
    if (old || !nr_events)
        return -L_EINVAL;
    if (nr_events > 0x10000000u)
        return -L_EINVAL;
    uint64_t want = (uint64_t)(nr_events > 4 * hio_cpu_count() ? nr_events : 4 * hio_cpu_count()) * 2 + 2;
    uint64_t bytes = lx_page_up(RING_HEADER + want * EVENT_BYTES);
    uint64_t mask = lx.vm.host_page - 1;
    bytes = (bytes + mask) & ~mask;
    uint32_t nr = (uint32_t)((bytes - RING_HEADER) / EVENT_BYTES);
    lx_mutex_lock(&aio_lock);
    int slot = 0;
    while (slot < AIO_CTX_MAX && ctxs[slot].ring)
        slot++;
    if (slot == AIO_CTX_MAX) {
        lx_mutex_unlock(&aio_lock);
        return -L_EAGAIN;
    }
    rl_shm pages;
    if (rl_shm_create(&pages, bytes) != 0) {
        lx_mutex_unlock(&aio_lock);
        return -L_ENOMEM;
    }
    uint64_t ring = lx_guest_share(&pages, bytes, true);
    if (!ring) {
        rl_shm_destroy(&pages);
        lx_mutex_unlock(&aio_lock);
        return -L_ENOMEM;
    }
    aio_ctx *x = &ctxs[slot];
    *x = (aio_ctx){ .ring = ring, .ring_bytes = bytes, .generation = ++next_generation, .pages = pages, .nr = nr, .cap = nr - 1 < nr_events * 2 ? nr - 1 : nr_events * 2 };
    const uint32_t head[8] = { (uint32_t)slot, nr, 0, 0, RING_MAGIC, 1, 0, RING_HEADER };
    for (unsigned i = 0; i < 8; i++)
        set_ring_word(x, i, head[i]);
    if (!lx_put_ptr(a[1], ring)) {
        x->ring = 0;
        rl_shm_destroy(&x->pages);
        lx_guest_unshare(ring, bytes);
        lx_mutex_unlock(&aio_lock);
        return -L_EFAULT;
    }
    lx_mutex_unlock(&aio_lock);
    return 0;
}

static int64_t sys_io_destroy(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    lx_mutex_lock(&aio_lock);
    aio_ctx *x = find(a[0]);
    if (!x) {
        lx_mutex_unlock(&aio_lock);
        return -L_EINVAL;
    }
    uint64_t ring = x->ring, bytes = x->ring_bytes;
    x->dying = true;
    cancel_polls(x, true);
    while (x->active)
        lx_cond_wait(&drained, &aio_lock, -1);
    rl_shm_destroy(&x->pages);
    lx_guest_unshare(ring, bytes);
    x->ring = 0;
    lx_mutex_unlock(&aio_lock);
    return 0;
}

/** @brief io_submit(2): the iocbs in order, stopping at the first that fails: how many were taken, or that one's error when none was. */
static int64_t sys_io_submit(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int64_t nr = (int64_t)a[1];
    if (lx_arch_word == 4)
        nr = (int32_t)a[1];
    if (nr < 0)
        return -L_EINVAL;
    lx_mutex_lock(&aio_lock);
    aio_ctx *x = find(a[0]);
    if (!x) {
        lx_mutex_unlock(&aio_lock);
        return -L_EINVAL;
    }
    if (nr > (int64_t)x->cap)
        nr = x->cap;
    poll_progress(x);
    int64_t done = 0, rc = 0;
    for (; done < nr && !x->dying; done++) {
        uint64_t iocb;
        if (!lx_get_ptr(a[2] + (uint64_t)done * lx_arch_word, &iocb)) {
            rc = -L_EFAULT;
            break;
        }
        rc = lx_io_call(submit_one, c, mem, (uint64_t[6]){ (uintptr_t)x, iocb });
        if (rc < 0)
            break;
    }
    lx_mutex_unlock(&aio_lock);
    return done ? done : rc;
}

/** @brief io_cancel(2): a waiting POLL request is cancelled and its event posted with result 0 (-EINPROGRESS, as the kernel answers); every other request has completed already, so it is not found (-EINVAL). */
static int64_t sys_io_cancel(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t key;
    if (!lx_get_u32(a[1] + (lx_arch_big ? 12 : 8), &key))
        return -L_EFAULT;
    if (key)
        return -L_EINVAL;
    lx_mutex_lock(&aio_lock);
    aio_ctx *x = find(a[0]);
    int64_t rc = -L_EINVAL;
    if (x) {
        for (int i = 0; i < x->npoll; i++) {
            if (x->poll[i].iocb != a[1])
                continue;
            post(x, x->poll[i].data, x->poll[i].iocb, 0, x->poll[i].resfd);
            release_poll(&x->poll[i]);
            x->poll[i] = x->poll[--x->npoll];
            rc = -L_EINPROGRESS;
            break;
        }
    }
    lx_mutex_unlock(&aio_lock);
    return rc;
}

/**
 * @brief The wait of io_getevents and io_pgetevents: at least min_nr and at
 * most nr events into the guest's array at out, waiting up to timeout
 * nanoseconds (negative: forever). With a signal mask (masked) the mask is
 * the thread's for the wait, and a signal it lets through is delivered
 * before -EINTR, as in rt_sigsuspend.
 */
static int64_t get_events(rl_ctx *c, uint8_t *mem, uint64_t id, int64_t min_nr, int64_t nr, uint64_t out, int64_t timeout, bool masked, uint64_t mask)
{
    lx_mutex_lock(&aio_lock);
    aio_ctx *x = find(id);
    uint64_t generation = x ? x->generation : 0;
    lx_mutex_unlock(&aio_lock);
    if (!x)
        return -L_EINVAL;
    if (min_nr > nr || min_nr < 0 || nr < 0)
        return -L_EINVAL;
    uint64_t old = lx_cur()->blocked;
    if (masked)
        lx_cur()->blocked = mask & ~((1ull << 8) | (1ull << 18));
    int64_t end = timeout < 0 ? 0 : (int64_t)rl_clock_ns() + timeout;
    int64_t got = 0, rc = 0;
    for (;;) {
        lx_mutex_lock(&aio_lock);
        if (x->generation != generation || !x->ring || x->dying) {
            lx_mutex_unlock(&aio_lock);
            rc = got ? 0 : -L_EINVAL;
            break;
        }
        poll_progress(x);
        uint32_t head = ring_word(x, 2) % x->nr;
        int64_t batch = 0;
        while (got + batch < nr && head != x->tail) {
            if (!lx_put(out + (uint64_t)(got + batch) * EVENT_BYTES, event_at(x, head), EVENT_BYTES)) {
                rc = -L_EFAULT;
                break;
            }
            head = (head + 1) % x->nr;
            batch++;
        }
        if (!rc && batch) {
            set_ring_word(x, 2, head);
            got += batch;
        }
        lx_mutex_unlock(&aio_lock);
        if (rc < 0 || got >= nr || got >= min_nr)
            break;
        int64_t left = timeout < 0 ? -1 : end - (int64_t)rl_clock_ns();
        if (timeout >= 0 && left <= 0)
            break;
        int64_t tick = left < 0 || left > EP_WAIT_TICK_NS ? EP_WAIT_TICK_NS : left;
        int64_t w = lx_wait(-1, 0, tick);
        if (w == -L_EINTR) {
            if (got)
                break;
            if (masked) {
                int d = lx_signal_deliver(c, mem);
                lx_cur()->blocked = old;
                return d != RL_OK ? LX_PENDING : -L_EINTR;
            }
            rc = -L_EINTR;
            break;
        }
    }
    if (masked)
        lx_cur()->blocked = old;
    return got ? got : rc;
}

/** @brief The timeout of io_getevents: the timespec at addr as nanoseconds, negative for none; a negative or overlong one is no wait at all, as the kernel turns it into a time already past. */
static int64_t aio_timeout(uint64_t addr, int64_t *ns)
{
    *ns = -1;
    if (!addr)
        return 0;
    l_timespec ts;
    if (!lx_get_timespec(addr, &ts))
        return -L_EFAULT;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000)
        *ns = 0;
    else
        *ns = ts.sec > INT64_MAX / 1000000000 - 1 ? INT64_MAX : ts.sec * 1000000000 + ts.nsec;
    return 0;
}

static int64_t sys_io_getevents(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int64_t ns;
    int64_t rc = aio_timeout(a[4], &ns);
    if (rc < 0)
        return rc;
    int64_t min_nr = lx_arch_word == 4 ? (int32_t)a[1] : (int64_t)a[1], nr = lx_arch_word == 4 ? (int32_t)a[2] : (int64_t)a[2];
    return get_events(c, mem, a[0], min_nr, nr, a[3], ns, false, 0);
}

/** @brief io_pgetevents(2): io_getevents with an optional struct __aio_sigset (the mask pointer and its size, in the guest's words). */
static int64_t sys_io_pgetevents(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int64_t ns;
    int64_t rc = aio_timeout(a[4], &ns);
    if (rc < 0)
        return rc;
    bool masked = false;
    uint64_t mask = 0;
    if (a[5]) {
        uint64_t sig[2];
        if (!lx_get_ptr(a[5], &sig[0]) || !lx_get_ptr(a[5] + lx_arch_word, &sig[1]))
            return -L_EFAULT;
        if (sig[0]) {
            if (sig[1] != L_SIGSET_BYTES)
                return -L_EINVAL;
            if (!lx_get_sigset(sig[0], &mask))
                return -L_EFAULT;
            masked = true;
        }
    }
    int64_t min_nr = lx_arch_word == 4 ? (int32_t)a[1] : (int64_t)a[1], nr = lx_arch_word == 4 ? (int32_t)a[2] : (int64_t)a[2];
    return get_events(c, mem, a[0], min_nr, nr, a[3], ns, masked, mask);
}

/** @brief The guest's I/O priority on a host without per-task priorities: one value for the process and its threads. */
static uint32_t own_ioprio;

/** @brief Whether who (for IOPRIO_WHO_PROCESS) names the process itself: 0, its pid or one of its threads. */
static bool own_task(int32_t who)
{
    if (who == 0 || who == lx.pid)
        return true;
    bool hit = false;
    lx_mutex_lock(&lx_big);
    for (lx_thread *t = lx.threads; t && !hit; t = t->next)
        hit = t->tid == who;
    lx_mutex_unlock(&lx_big);
    return hit;
}

/**
 * @brief ioprio_get(2) and ioprio_set(2): on a Linux or Android host the
 * host's own, the process and its threads as the calling thread (the
 * guest's tids are not the host's); elsewhere one priority for the process,
 * and any other process cannot be seen (ESRCH).
 */
static int64_t ioprio_call(bool set, int which, int32_t who, uint32_t v)
{
    if (set) {
        int64_t rc = ioprio_check(v);
        if (rc < 0)
            return rc;
    }
    if (which < 1 || which > 3)
        return -L_EINVAL;
    bool own = which == 1 && own_task(who);
    int64_t r = hio_ioprio(set, which, own ? 0 : who, v);
    if (r != -L_ENOSYS)
        return r;
    if (which == 1 && !own)
        return -L_ESRCH;
    if (set)
        own_ioprio = v;
    return set ? 0 : own_ioprio;
}

static int64_t sys_ioprio_get(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return ioprio_call(false, (int)a[0], (int32_t)a[1], 0);
}

static int64_t sys_ioprio_set(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return ioprio_call(true, (int)a[0], (int32_t)a[1], (uint32_t)a[2]);
}

lx_sys_fn *lx_sys_aio_call(uint32_t nr)
{
    switch (nr) {
    case NR_io_setup: return sys_io_setup;
    case NR_io_destroy: return sys_io_destroy;
    case NR_io_submit: return sys_io_submit;
    case NR_io_cancel: return sys_io_cancel;
    case NR_io_getevents: return sys_io_getevents;
    case NR_io_pgetevents: return sys_io_pgetevents;
    case NR_ioprio_get: return sys_ioprio_get;
    case NR_ioprio_set: return sys_ioprio_set;
    default: return NULL;
    }
}
