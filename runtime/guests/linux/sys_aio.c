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
#include "lxmisc.h"
#include "mips/mips_signals.h"
#include "mnt.h"

#include <stdlib.h>
#include <string.h>

enum {
    AIO_MAX_NR = 65536,
    AIO_LEGACY_CTX_MAX = 64,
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
    AIO_EPOLL_ADD = 1,
    AIO_EPOLL_DEL = 2,
    AIO_EPOLL_ONESHOT = 1u << 30,
};

/** @brief The magic number of struct aio_ring. */
static const uint32_t RING_MAGIC = 0xa10a10a1u;

/** @brief -ERESTARTNOINTR, which abi.h does not name. */
static const int64_t RESTART_NOINTR = -513;

/** @brief A POLL request that waits for its descriptor. */
typedef struct aio_poll {
    uint64_t iocb;
    uint64_t data, ticket;
    int fd;
    uint32_t events;
    int resfd;
} aio_poll;

/** @brief One AIO context: its ring in guest memory and the POLL requests waiting in it. */
typedef struct aio_ctx {
    uint64_t ring;
    uint64_t ring_bytes, generation;
    uint32_t slot, lease;
    uint32_t nr;
    uint32_t cap;
    rl_shm pages;
    uint32_t tail, active;
    bool dying;
    int npoll;
    aio_poll poll[AIO_POLL_MAX];
} aio_ctx;

typedef struct aio_family {
    uint32_t end;
    uint32_t charge[AIO_MAX_NR];
} aio_family;

_Static_assert(sizeof(aio_family) == HIO_AIO_LEDGER_SIZE, "AIO backing size");

#if defined(__linux__)
static const bool native_aio = true;
#else
static const bool native_aio = false;
#endif

static aio_family *family;
static int family_fd = -1;
static lx_mutex budget_lock = LX_MUTEX_INIT;
static uint64_t owned[AIO_MAX_NR / 64];
static bool budget_retired;
static aio_ctx **ctxs;
static uint32_t ctx_slots, first_free;
static lx_mutex aio_lock = LX_MUTEX_INIT;
static lx_cond drained = LX_COND_INIT;
typedef struct aio_waiter {
    struct aio_waiter *next;
    uint64_t generation;
    void *waker;
} aio_waiter;

static aio_waiter *waiters;
static uint64_t next_generation, next_poll_ticket;
static struct rl_thread *poll_worker;
static void *poll_waker;
static int poll_ep = -1;
static bool poll_running, poll_paused, poll_joining, poll_forking, poll_failed;

static int64_t lease_op(uint32_t byte, hio_byte_op op)
{
    return family_fd < 0 ? 0 : hio_lock_byte(family_fd, byte, op);
}

static int64_t budget_attach(bool create)
{
    int table, registry;
    lx_mnt_backings(&table, &registry);
    int64_t fd = hio_aio_owner(registry);
    if (fd < 0)
        return -L_ENOMEM;
    int64_t rc = hio_lock_byte((int)fd, 0, HIO_BYTE_LOCK);
    if (rc < 0) {
        hio_close((int)fd);
        return -L_ENOMEM;
    }
    void *pages;
    rc = hio_aio_ledger((int)fd, create, &pages);
    if (rc != 0) {
        hio_close((int)fd);
        return rc > 0 ? rc : -L_ENOMEM;
    }
    family = pages;
    family_fd = (int)fd;
    return 0;
}

static int64_t budget_enter(bool create)
{
    if (!native_aio)
        return -L_ENOSYS;
    lx_mutex_lock(&budget_lock);
    int64_t rc = budget_retired ? -L_EAGAIN :
        family ? lease_op(0, HIO_BYTE_LOCK) : budget_attach(create);
    if (rc != 0)
        lx_mutex_unlock(&budget_lock);
    return rc;
}

static void budget_leave(void)
{
    lease_op(0, HIO_BYTE_UNLOCK);
    lx_mutex_unlock(&budget_lock);
}

static bool own_lease(uint32_t i)
{
    return (owned[i / 64] & (UINT64_C(1) << (i % 64))) != 0;
}

static int64_t budget_scan(uint32_t *open)
{
    uint32_t total = 0;
    *open = family->end;
    for (uint32_t i = 0; i < family->end; i++) {
        uint32_t n = __atomic_load_n(&family->charge[i], __ATOMIC_ACQUIRE);
        if (n && !own_lease(i)) {
            int64_t busy = lease_op(i + 1, HIO_BYTE_BUSY);
            if (busy < 0)
                return busy;
            if (!busy) {
                __atomic_store_n(&family->charge[i], 0, __ATOMIC_RELEASE);
                n = 0;
            }
        }
        if (!n && *open == family->end)
            *open = i;
        total += n;
    }
    return total;
}

int64_t lx_aio_usage(bool maximum)
{
    if (maximum)
        return native_aio ? AIO_MAX_NR : -L_ENOSYS;
    int64_t rc = budget_enter(false);
    if (rc != 0)
        return rc < 0 ? rc : 0;
    uint32_t unused;
    rc = budget_scan(&unused);
    budget_leave();
    return rc;
}

static int64_t budget_take(uint32_t n, uint32_t *lease)
{
    int64_t rc = budget_enter(true);
    if (rc < 0)
        return rc;
    uint32_t i;
    rc = budget_scan(&i);
    if (rc >= 0) {
        if ((uint64_t)rc + n > AIO_MAX_NR || i >= AIO_MAX_NR) {
            rc = -L_EAGAIN;
        } else {
            rc = lease_op(i + 1, HIO_BYTE_TRY);
            if (!rc) {
                if (i == family->end)
                    family->end++;
                owned[i / 64] |= UINT64_C(1) << (i % 64);
                __atomic_store_n(&family->charge[i], n, __ATOMIC_RELEASE);
                *lease = i;
            }
        }
    }
    budget_leave();
    return rc;
}

static void budget_clear(uint32_t i)
{
    if (own_lease(i)) {
        __atomic_store_n(&family->charge[i], 0, __ATOMIC_RELEASE);
        owned[i / 64] &= ~(UINT64_C(1) << (i % 64));
        lease_op(i + 1, HIO_BYTE_UNLOCK);
    }
}

static void budget_drop(uint32_t i)
{
    if (budget_enter(false) == 0) {
        budget_clear(i);
        budget_leave();
    }
}

static void budget_retire(void)
{
    lx_mutex_lock(&budget_lock);
    budget_retired = true;
    if (family && lease_op(0, HIO_BYTE_LOCK) == 0) {
        for (uint32_t i = 0; i < family->end; i++)
            budget_clear(i);
        lease_op(0, HIO_BYTE_UNLOCK);
    }
    lx_mutex_unlock(&budget_lock);
}

static void free_context(aio_ctx *x)
{
    uint32_t slot = x->slot;
    ctxs[slot] = NULL;
    if (slot < first_free)
        first_free = slot;
    rl_shm_destroy(&x->pages);
    free(x);
}

static aio_ctx *new_context(void)
{
    while (first_free < ctx_slots && ctxs[first_free])
        first_free++;
    if (first_free == ctx_slots) {
        if (ctx_slots >= (native_aio ? AIO_MAX_NR : AIO_LEGACY_CTX_MAX))
            return NULL;
        uint32_t n = ctx_slots ? ctx_slots * 2 : 16;
        aio_ctx **v = realloc(ctxs, n * sizeof *v);
        if (!v)
            return NULL;
        memset(v + ctx_slots, 0, (n - ctx_slots) * sizeof *v);
        ctxs = v;
        ctx_slots = n;
    }
    aio_ctx *x = calloc(1, sizeof *x);
    if (x)
        x->slot = first_free;
    return x;
}

/** @brief The context whose id (its ring's guest address) is id, made by this process, or NULL. Under aio_lock. */
static aio_ctx *find(uint64_t id)
{
    uint32_t slot;
    lx_mutex_lock(&lx_big);
    bool readable = id && lx_get_u32(id, &slot);
    lx_mutex_unlock(&lx_big);
    if (!readable || slot >= ctx_slots)
        return NULL;
    aio_ctx *x = ctxs[slot];
    return x && x->ring == id && !x->dying ? x : NULL;
}

void lx_aio_remap_lock(bool acquire)
{
    if (acquire)
        lx_mutex_lock(&aio_lock);
    else
        lx_mutex_unlock(&aio_lock);
}

int lx_aio_remap_ring(uint64_t old, uint64_t at, uint64_t size)
{
    if (!lx_vma_aio_ring(old, 1))
        return 0;
    rl_vm_block b = rl_vm_query(&lx.vm, old);
    if (size > b.addr + b.size - old || !lx_vma_aio_ring(old, size))
        return -L_EINVAL;
    for (uint32_t slot = 0; slot < ctx_slots; slot++) {
        aio_ctx *x = ctxs[slot];
        if (!x || x->dying || x->ring != old || x->ring_bytes != size)
            continue;
        if (rl_vm_map_shm(&lx.vm, at, size, &x->pages) != 0)
            return -L_ENOMEM;
        x->ring = at;
        return 1;
    }
    return -L_EINVAL;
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

static void wake_waiters(const aio_ctx *x)
{
    for (aio_waiter *w = waiters; w; w = w->next)
        if (w->generation == x->generation)
            hio_waker_kick(w->waker);
}

/** @brief Publish through the retained mapping, independently of guest page permissions. */
static void post(aio_ctx *x, uint64_t data, uint64_t obj, int64_t res, int resfd)
{
    const uint64_t ev[4] = { lx_g64(data), lx_g64(obj), lx_g64((uint64_t)res), 0 };
    memcpy(event_at(x, x->tail), ev, EVENT_BYTES);
    x->tail = (x->tail + 1) % x->nr;
    set_ring_word(x, 3, x->tail);
    notify(resfd);
    wake_waiters(x);
}

static void release_poll(aio_poll *p)
{
    if (poll_ep >= 0 && p->ticket)
        hio_epoll_ctl(poll_ep, AIO_EPOLL_DEL, p->fd, 0, 0);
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

static uint32_t poll_result(uint32_t ready, uint32_t requested)
{
    uint32_t mask = ready & (requested | L_POLLERR | L_POLLHUP);
    if (mask & L_POLLIN)
        mask |= POLLRDNORM_;
    if (mask & L_POLLOUT)
        mask |= POLLWRNORM_;
    return mask;
}

static void complete_ready(const hio_epoll_event *event)
{
    uint32_t slot = (uint32_t)event->data & (AIO_MAX_NR - 1u);
    aio_ctx *x = slot < ctx_slots ? ctxs[slot] : NULL;
    if (!x || x->dying)
        return;
    for (int i = 0; i < x->npoll; i++) {
        aio_poll *p = &x->poll[i];
        if (p->ticket != event->data)
            continue;
        post(x, p->data, p->iocb, poll_result(event->events, p->events), p->resfd);
        release_poll(p);
        *p = x->poll[--x->npoll];
        return;
    }
}

static void fail_all_polls(int64_t error)
{
    for (uint32_t i = 0; i < ctx_slots; i++) {
        aio_ctx *x = ctxs[i];
        if (!x || x->dying)
            continue;
        while (x->npoll) {
            aio_poll *p = &x->poll[--x->npoll];
            post(x, p->data, p->iocb, error, p->resfd);
            release_poll(p);
        }
    }
}

static void poll_worker_main(struct rl_thread *thread)
{
    (void)thread;
    lx_mutex_lock(&aio_lock);
    while (!poll_paused) {
        lx_mutex_unlock(&aio_lock);
        hio_epoll_event events[32];
        int64_t n = hio_epoll_wait(poll_ep, events, 32, -1, poll_waker);
        lx_mutex_lock(&aio_lock);
        if (poll_paused)
            break;
        if (n == -L_EINTR) {
            hio_waker_clear(poll_waker);
            continue;
        }
        if (n < 0) {
            fail_all_polls(n);
            poll_failed = true;
            break;
        }
        for (int64_t i = 0; i < n; i++)
            complete_ready(&events[i]);
    }
    lx_mutex_unlock(&aio_lock);
}

static void poll_close(void)
{
    if (poll_ep >= 0)
        hio_close(poll_ep);
    if (poll_waker)
        hio_waker_free(poll_waker);
    rl_thread_free(poll_worker);
    poll_ep = -1;
    poll_waker = NULL;
    poll_worker = NULL;
    poll_failed = false;
}

static int64_t prepare_poll(void)
{
    if (poll_paused)
        return -L_EAGAIN;
    if (poll_failed) {
        rl_thread_join(poll_worker);
        poll_running = false;
        poll_close();
    }
    if (poll_ep >= 0)
        return 0;
    int64_t fd = hio_epoll_create();
    if (fd < 0)
        return fd;
    poll_ep = (int)fd;
    poll_waker = hio_waker_new();
    poll_worker = rl_thread_alloc();
    if (poll_waker && poll_worker)
        return 0;
    poll_close();
    return -L_ENOMEM;
}

static int64_t arm_poll(aio_ctx *x, aio_poll *p)
{
    if (poll_forking) {
        x->active++;
        while (poll_forking && !x->dying)
            lx_cond_wait(&drained, &aio_lock, -1);
        if (!--x->active)
            lx_cond_broadcast(&drained);
        if (x->dying)
            return -L_EINVAL;
        if (x->npoll >= AIO_POLL_MAX)
            return -L_EAGAIN;
    }
    p->fd = (int)hio_dup(p->fd, 0);
    if (p->fd < 0)
        return p->fd;
    if (p->resfd >= 0) {
        p->resfd = (int)hio_dup(p->resfd, 0);
        if (p->resfd < 0) {
            hio_close(p->fd);
            return p->resfd;
        }
    }
    if (!native_aio) {
        x->poll[x->npoll++] = *p;
        return 0;
    }
    int64_t rc = prepare_poll();
    if (rc < 0) {
        release_poll(p);
        return rc;
    }
    uint64_t ticket = (++next_poll_ticket << 16) | x->slot;
    if (!ticket)
        ticket = (++next_poll_ticket << 16) | x->slot;
    rc = hio_epoll_ctl(poll_ep, AIO_EPOLL_ADD, p->fd, p->events | AIO_EPOLL_ONESHOT, ticket);
    if (rc < 0) {
        if (!poll_running)
            poll_close();
        release_poll(p);
        return rc;
    }
    p->ticket = ticket;
    if (!poll_running && hio_spawn_blocked(poll_worker, poll_worker_main) != 0) {
        poll_close();
        release_poll(p);
        return -L_EAGAIN;
    }
    poll_running = true;
    x->poll[x->npoll++] = *p;
    return 0;
}

static void stop_poll(bool close)
{
    while (poll_joining)
        lx_cond_wait(&drained, &aio_lock, -1);
    poll_paused = true;
    if (poll_running) {
        poll_joining = true;
        hio_waker_kick(poll_waker);
        lx_mutex_unlock(&aio_lock);
        rl_thread_join(poll_worker);
        lx_mutex_lock(&aio_lock);
        poll_running = poll_joining = false;
        lx_cond_broadcast(&drained);
    }
    if (close)
        poll_close();
}

void lx_aio_exec_commit(void)
{
    lx_mutex_lock(&aio_lock);
    stop_poll(true);
    budget_retire();
    lx_mutex_unlock(&aio_lock);
}

static void discard_contexts(bool child)
{
    for (uint32_t i = 0; i < ctx_slots; i++) {
        aio_ctx *x = ctxs[i];
        if (!x || (!child && x->dying))
            continue;
        x->dying = true;
        wake_waiters(x);
        cancel_polls(x, !child);
        if (child || !x->active)
            free_context(x);
    }
}

void lx_aio_budget_fork(bool prepare)
{
    if (prepare)
        lx_mutex_lock(&budget_lock);
    else
        lx_mutex_unlock(&budget_lock);
}

void lx_aio_fork(int step)
{
    if (step == RL_FORK_PREPARE) {
        lx_mutex_lock(&aio_lock);
        poll_forking = true;
        stop_poll(false);
    } else if (step == RL_FORK_PARENT) {
        poll_forking = poll_paused = false;
        if (poll_failed)
            poll_close();
        if (poll_worker) {
            hio_waker_clear(poll_waker);
            if (hio_spawn_blocked(poll_worker, poll_worker_main) == 0) {
                poll_running = true;
            } else {
                fail_all_polls(-L_EAGAIN);
                poll_close();
            }
        }
        lx_cond_broadcast(&drained);
        lx_mutex_unlock(&aio_lock);
    } else {
        static const lx_mutex fresh = LX_MUTEX_INIT;
        static const lx_cond empty = LX_COND_INIT;
        aio_lock = fresh;
        drained = empty;
        waiters = NULL;
        if (family_fd >= 0) {
            hio_close(family_fd);
            hio_shared_free(family, sizeof *family);
        }
        family_fd = -1;
        family = NULL;
        budget_lock = fresh;
        budget_retired = false;
        memset(owned, 0, sizeof owned);
        poll_close();
        poll_forking = poll_paused = false;
        discard_contexts(true);
        free(ctxs);
        ctxs = NULL;
        ctx_slots = first_free = 0;
    }
}

void lx_aio_exit(void)
{
    lx_mutex_lock(&aio_lock);
    stop_poll(true);
    budget_retire();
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
    return poll_result((uint32_t)r, p->events);
}

static void advance_legacy_polls(aio_ctx *x)
{
    if (native_aio)
        return;
    for (int i = 0; i < x->npoll;) {
        aio_poll *p = &x->poll[i];
        uint32_t ready = poll_now(p);
        if (!ready) {
            i++;
            continue;
        }
        post(x, p->data, p->iocb, ready, p->resfd);
        release_poll(p);
        *p = x->poll[--x->npoll];
    }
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
        else
            return arm_poll(x, &p);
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
    uint32_t floor = 4 * hio_cpu_count();
    uint64_t want = 2ull * (nr_events > floor ? nr_events : floor);
    if (native_aio) {
        want = (uint32_t)want;
        if (want > 0x10000000u / EVENT_BYTES)
            return -L_EINVAL;
        if (!want || nr_events > AIO_MAX_NR)
            return -L_EAGAIN;
    } else if (nr_events > 0x10000000u) {
        return -L_EINVAL;
    }
    uint64_t bytes = lx_page_up(RING_HEADER + (want + 2) * EVENT_BYTES);
    uint64_t mask = lx.vm.host_page - 1;
    uint64_t mapped = (bytes + mask) & ~mask;
    uint32_t nr = (uint32_t)(((native_aio ? bytes : mapped) - RING_HEADER) / EVENT_BYTES);
    bytes = mapped;

    lx_mutex_lock(&aio_lock);
    aio_ctx *x = new_context();
    int64_t rc = -L_ENOMEM;
    if (!x) {
        if (!native_aio && first_free == AIO_LEGACY_CTX_MAX)
            rc = -L_EAGAIN;
        goto out;
    }
    if (rl_shm_create(&x->pages, bytes) != 0)
        goto free_slot;
    uint32_t kind = LX_MAP_DONTFORK | (native_aio ? LX_MAP_AIO_RING : 0);
    uint64_t ring = lx_guest_share(&x->pages, bytes, kind);
    if (!ring)
        goto free_pages;
    if (native_aio) {
        rc = budget_take(nr_events, &x->lease);
        if (rc < 0)
            goto unmap;
    }
    x->ring = ring;
    x->ring_bytes = bytes;
    x->generation = ++next_generation;
    x->nr = nr;
    x->cap = nr - 1 < nr_events * 2 ? nr - 1 : nr_events * 2;
    const uint32_t head[8] = { x->slot, nr, 0, 0, RING_MAGIC, 1, 0, RING_HEADER };
    for (unsigned i = 0; i < 8; i++)
        set_ring_word(x, i, head[i]);
    if (!lx_put_ptr(a[1], ring)) {
        budget_drop(x->lease);
        rc = -L_EFAULT;
        goto unmap;
    }
    ctxs[x->slot] = x;
    rc = 0;
    goto out;
unmap:
    lx_guest_unshare(ring, bytes);
free_pages:
    rl_shm_destroy(&x->pages);
free_slot:
    free(x);
out:
    lx_mutex_unlock(&aio_lock);
    return rc;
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
    wake_waiters(x);
    budget_drop(x->lease);
    cancel_polls(x, true);
    while (x->active)
        lx_cond_wait(&drained, &aio_lock, -1);
    lx_guest_unshare(ring, bytes);
    free_context(x);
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
    advance_legacy_polls(x);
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
    uint32_t slot = x ? x->slot : UINT32_MAX;
    lx_mutex_unlock(&aio_lock);
    if (slot == UINT32_MAX)
        return -L_EINVAL;
    if (min_nr > nr || min_nr < 0 || nr < 0)
        return -L_EINVAL;
    uint64_t old = lx_cur()->blocked;
    if (masked)
        lx_cur()->blocked = mask & ~((1ull << 8) | (1ull << 18));
    uint64_t start = rl_clock_ns();
    bool interrupted = false;
    int64_t got = 0, rc = 0;
    for (;;) {
        lx_mutex_lock(&aio_lock);
        x = ctxs[slot];
        if (!x || x->generation != generation || x->dying) {
            lx_mutex_unlock(&aio_lock);
            rc = got ? 0 : -L_EINVAL;
            break;
        }
        advance_legacy_polls(x);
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
        uint64_t elapsed = rl_clock_ns() - start;
        int64_t left = timeout < 0 ? -1 : elapsed >= (uint64_t)timeout ? 0 : timeout - (int64_t)elapsed;
        if (rc < 0 || got >= nr || got >= min_nr || !left) {
            lx_mutex_unlock(&aio_lock);
            break;
        }
        if (native_aio && !interrupted) {
            void *waker = lx_cur()->waker;
            hio_waker_clear(waker);
            if (lx_signal_ready()) {
                interrupted = true;
            } else {
                aio_waiter waiter = { .next = waiters, .generation = generation, .waker = waker };
                waiters = &waiter;
                lx_mutex_unlock(&aio_lock);
                int64_t w = hio_wait(-1, 0, left, waker);
                lx_mutex_lock(&aio_lock);
                aio_waiter **link = &waiters;
                while (*link != &waiter)
                    link = &(*link)->next;
                *link = waiter.next;
                lx_mutex_unlock(&aio_lock);
                if (w < 0 && w != -L_EINTR) {
                    rc = w;
                    break;
                }
                interrupted = w == -L_EINTR && lx_signal_ready();
                continue;
            }
        }
        lx_mutex_unlock(&aio_lock);
        if (!native_aio) {
            int64_t tick = left < 0 || left > EP_WAIT_TICK_NS ? EP_WAIT_TICK_NS : left;
            interrupted = lx_wait(-1, 0, tick) == -L_EINTR;
        }
        if (interrupted) {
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
        *ns = ts.sec > (INT64_MAX - ts.nsec) / 1000000000 ? INT64_MAX : ts.sec * 1000000000 + ts.nsec;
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
            bool mips = !strncmp(lx_arch_name, "mips", 4);
            if (sig[1] != (mips ? 16u : L_SIGSET_BYTES))
                return -L_EINVAL;
            uint64_t words[2] = {0};
            if (!lx_get_bitmap(sig[0], words, (size_t)sig[1]))
                return -L_EFAULT;
            if (words[1]) {
                rl_guest_stop_at(c, lx_arch_name, lx_arch_pc(c), "unsupported wait signal mask above 64");
                return LX_PENDING;
            }
            mask = mips ? mips_signal_set(words[0], false) : words[0];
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
