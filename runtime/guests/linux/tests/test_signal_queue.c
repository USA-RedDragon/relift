/**
 * @file test_signal_queue.c
 * @brief The signal queue: rt_sigtimedwait against what the Linux kernel
 * returns for the same calls, signals sent to the process while every
 * thread blocks them, and the take, peek and wait calls a signalfd reads
 * through. Senders on other host threads post with lx_signal_post, as the
 * helper thread does, and every wait has an end the test controls.
 */
#include "arch.h"
#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_fs.h"

#include <pthread.h>
#include <string.h>
#if defined(__linux__)
#include <sched.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

static const rl_linux_segment sq_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t sq_image[2 * L_PAGE];
static const uint8_t sq_image_id[32] = { 0 };
static const rl_linux_module sq_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = sq_image,
        .file_size = sizeof sq_image,
        .segments = sq_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program sq_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = sq_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = sq_image_id,
};
static char *sq_args[] = { "prog" };

static rl_ctx *sq_boot(void)
{
    memset(sq_image, 0, sizeof sq_image);
    rl_ctx *c = NULL;
    return lx_start(&sq_prog, 1, sq_args, &c) == 0 ? c : NULL;
}

static int64_t sq_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = c->x[5] = 0;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

enum { SM = 0x401000, SET = SM, INFO = SM + 0x100, TS = SM + 0x200 };

static uint64_t sbit(int s) { return 1ull << (s - 1); }

static int32_t si32(unsigned off)
{
    int32_t v;
    memcpy(&v, rl_mem_base() + INFO + off, 4);
    return v;
}

static int64_t stw(rl_ctx *c, uint64_t set, uint64_t info, int64_t sec, int64_t nsec, uint64_t size)
{
    rl_vm_kernel_write(&lx.vm, SET, &set, 8);
    int64_t ts[2] = { sec, nsec };
    rl_vm_kernel_write(&lx.vm, TS, ts, 16);
    return sq_sys(c, NR_rt_sigtimedwait, SET, info, sec < -1 ? 0 : TS, size);
}

typedef struct disposition_race {
    int started;
    int stop;
} disposition_race;

static void *swap_actions(void *arg)
{
    disposition_race *race = arg;
    lx_sigaction caught = { .handler = 0x400000, .flags = L_SA_RESTART };
    lx_sigaction reset = { .handler = L_SIG_DFL };
    while (!__atomic_load_n(&race->stop, __ATOMIC_ACQUIRE)) {
        lx_mutex_lock(&lx_big);
        lx_sigaction_swap(L_SIGUSR1, &caught, NULL);
        lx_sigaction_swap(L_SIGUSR1, &reset, NULL);
        lx_mutex_unlock(&lx_big);
        __atomic_store_n(&race->started, 1, __ATOMIC_RELEASE);
    }
    return NULL;
}

TEST(signal_rt_sigaction_commits_before_copyout)
{
    rl_ctx *c = sq_boot();
    CHECK(c != NULL);
    uint64_t act[4] = { L_SIG_IGN, 0, 0, sbit(L_SIGALRM) };
    uint64_t old[4] = { 73, 0, 0, 0 };
    CHECK(lx_put_sigaction(SM + 0x400, act));
    CHECK(lx_put_sigaction(SM + 0x440, old));
    CHECK_EQ(sq_sys(c, NR_rt_sigaction, L_SIGKILL, SM + 0x400, SM + 0x440, 8), -L_EINVAL);
    CHECK_EQ(sq_sys(c, NR_rt_sigaction, L_SIGUSR1, 1, SM + 0x440, 8), -L_EFAULT);
    CHECK(lx_get_sigaction(SM + 0x440, old));
    CHECK_EQ(old[0], 73);
    CHECK_EQ(sq_sys(c, NR_rt_sigaction, L_SIGUSR1, SM + 0x400, 1, 8), -L_EFAULT);
    CHECK_EQ(sq_sys(c, NR_rt_sigaction, L_SIGUSR1, 0, SM + 0x440, 8), 0);
    CHECK(lx_get_sigaction(SM + 0x440, old));
    CHECK_EQ(old[0], L_SIG_IGN);
    CHECK_EQ(old[3], act[3]);
}

TEST(signal_peek_uses_one_disposition_for_handler_and_restart_flags)
{
    CHECK(sq_boot() != NULL);
    lx_cur()->pending[L_SIGUSR1].queued = true;
    disposition_race race = { 0 };
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, swap_actions, &race), 0);
    while (!__atomic_load_n(&race.started, __ATOMIC_ACQUIRE))
        hio_wait(-1, 0, 100000, NULL);
    bool mixed = false;
    for (unsigned i = 0; i < 500000 && !mixed; i++) {
        uint64_t flags = 0;
        mixed = lx_signal_peek(&flags) && flags != L_SA_RESTART;
    }
    __atomic_store_n(&race.stop, 1, __ATOMIC_RELEASE);
    CHECK_EQ(pthread_join(worker, NULL), 0);
    lx_cur()->pending[L_SIGUSR1].queued = false;
    CHECK(!mixed);
}

TEST(rt_sigtimedwait_takes_thread_signals_before_process_ones_and_checks_like_the_kernel)
{
    rl_ctx *c = sq_boot();
    CHECK(c != NULL);
    lx_cur()->blocked = sbit(L_SIGUSR1) | sbit(L_SIGUSR2);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), INFO, 0, 0, 8), -L_EAGAIN);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), INFO, 0, 0, 4), -L_EINVAL);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), INFO, 0, 1000000000, 8), -L_EINVAL);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), INFO, -1, 0, 8), -L_EINVAL);
    CHECK_EQ(sq_sys(c, NR_rt_sigtimedwait, 16, INFO, TS, 8), -L_EFAULT);
    CHECK_EQ(sq_sys(c, NR_kill, (uint64_t)lx.pid, L_SIGUSR1, 0, 0), 0);
    CHECK_EQ(sq_sys(c, NR_rt_sigtimedwait, SET, INFO, 16, 8), -L_EFAULT);
    memset(rl_mem_base() + INFO, 0, 128);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), INFO, 0, 0, 8), L_SIGUSR1);
    CHECK(si32(0) == L_SIGUSR1 && si32(4) == 0 && si32(8) == 0 && si32(16) == lx.pid);
    CHECK_EQ((uint32_t)si32(20), hio_uid());
    CHECK_EQ(sq_sys(c, NR_kill, (uint64_t)lx.pid, L_SIGUSR2, 0, 0), 0);
    CHECK_EQ(sq_sys(c, NR_tgkill, (uint64_t)lx.pid, (uint64_t)lx_cur()->tid, L_SIGUSR1, 0), 0);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1) | sbit(L_SIGUSR2), INFO, 0, 0, 8), L_SIGUSR1);
    CHECK_EQ(si32(8), L_SI_TKILL);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1) | sbit(L_SIGUSR2), INFO, 0, 0, 8), L_SIGUSR2);
    CHECK_EQ(sq_sys(c, NR_kill, (uint64_t)lx.pid, L_SIGUSR1, 0, 0), 0);
    CHECK_EQ(sq_sys(c, NR_tgkill, (uint64_t)lx.pid, (uint64_t)lx_cur()->tid, L_SIGUSR2, 0), 0);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1) | sbit(L_SIGUSR2), INFO, 0, 0, 8), L_SIGUSR2);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1) | sbit(L_SIGUSR2), INFO, 0, 0, 8), L_SIGUSR1);
    CHECK_EQ(sq_sys(c, NR_kill, (uint64_t)lx.pid, L_SIGUSR1, 0, 0), 0);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), 0, 0, 0, 8), L_SIGUSR1);
    CHECK_EQ(sq_sys(c, NR_kill, (uint64_t)lx.pid, L_SIGUSR2, 0, 0), 0);
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), INFO, 0, 0, 8), -L_EAGAIN);
    uint64_t pend = 0;
    CHECK_EQ(sq_sys(c, NR_rt_sigpending, SM + 0x300, 8, 0, 0), 0);
    memcpy(&pend, rl_mem_base() + SM + 0x300, 8);
    CHECK(pend & sbit(L_SIGUSR2));
    CHECK_EQ(stw(c, sbit(L_SIGUSR2), INFO, 0, 0, 8), L_SIGUSR2);
    CHECK_EQ(stw(c, sbit(L_SIGKILL), INFO, 0, 0, 8), -L_EAGAIN);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(stw(c, sbit(L_SIGUSR1), INFO, 0, 20000000, 8), -L_EAGAIN);
    CHECK(rl_clock_ns() - t0 >= 20000000ull);
}

TEST(a_signal_every_thread_blocks_waits_in_the_process_queue_for_any_thread)
{
    rl_ctx *c = sq_boot();
    CHECK(c != NULL);
    lx_thread other;
    memset(&other, 0, sizeof other);
    other.tid = lx_cur()->tid + 9;
    other.blocked = ~0ull;
    lx_mutex_lock(&lx_big);
    other.next = lx.threads;
    lx.threads = &other;
    lx_mutex_unlock(&lx_big);
    lx_cur()->blocked = sbit(L_SIGUSR1);
    uint64_t seq = lx_signal_seq();
    CHECK(!lx_signal_pending_in(sbit(L_SIGUSR1)));
    lx_signal_post(L_SIGUSR1, L_SI_USER, 4321, 77);
    CHECK(lx_signal_seq() != seq);
    CHECK(!lx_cur()->pending[L_SIGUSR1].queued);
    CHECK(!other.pending[L_SIGUSR1].queued);
    CHECK(lx_signal_pending_in(sbit(L_SIGUSR1)));
    CHECK(!lx_signal_pending_in(sbit(L_SIGUSR2)));
    CHECK(!lx_signal_ready());
    int32_t head[3], pid;
    uint32_t uid;
    CHECK_EQ(lx_signal_take(sbit(L_SIGUSR2), head, &pid, &uid), 0);
    CHECK_EQ(lx_signal_take(sbit(L_SIGUSR1) | sbit(L_SIGUSR2), head, &pid, &uid), L_SIGUSR1);
    CHECK(head[0] == L_SIGUSR1 && head[1] == 0 && head[2] == L_SI_USER && pid == 4321 && uid == 77);
    CHECK(!lx_signal_pending_in(sbit(L_SIGUSR1)));
    CHECK_EQ(lx_signal_take(sbit(L_SIGUSR1), head, &pid, &uid), 0);
    lx_signal_post(L_SIGUSR1, L_SI_USER, 1, 1);
    lx.sig[L_SIGUSR1].handler = 0x400000;
    lx_cur()->blocked = 0;
    CHECK(lx_signal_ready());
    uint64_t flags = 0;
    CHECK_EQ(lx_signal_peek(&flags), 1);
    lx_cur()->blocked = sbit(L_SIGUSR1);
    CHECK_EQ(sq_sys(c, NR_rt_sigaction, L_SIGUSR1, 0, 0, 8), 0);
    lx.sig[L_SIGUSR1].handler = L_SIG_IGN;
    uint64_t act[4] = { L_SIG_IGN, 0, 0, 0 };
    rl_vm_kernel_write(&lx.vm, SM + 0x400, act, sizeof act);
    CHECK_EQ(sq_sys(c, NR_rt_sigaction, L_SIGUSR1, SM + 0x400, 0, 8), 0);
    CHECK(!lx_signal_pending_in(sbit(L_SIGUSR1)));
    lx_mutex_lock(&lx_big);
    lx.threads = other.next;
    lx_mutex_unlock(&lx_big);
}

typedef struct sender {
    int sig;
    int ready;
} sender;

static void *send_later(void *p)
{
    sender *s = p;
    lx_signal_post(s->sig, L_SI_USER, 99, 0);
    __atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
    return NULL;
}

TEST(a_waiter_wakes_for_a_blocked_signal_in_its_mask_and_is_interrupted_by_a_handled_one)
{
    rl_ctx *c = sq_boot();
    CHECK(c != NULL);
    lx_cur()->blocked = sbit(L_SIGUSR1);
    for (int round = 0; round < 3; round++) {
        sender s = { L_SIGUSR1, 0 };
        pthread_t th;
        CHECK_EQ(pthread_create(&th, NULL, send_later, &s), 0);
        CHECK_EQ(lx_signal_wait_in(sbit(L_SIGUSR1), -1), 1);
        pthread_join(th, NULL);
        int32_t head[3], pid;
        uint32_t uid;
        CHECK_EQ(lx_signal_take(sbit(L_SIGUSR1), head, &pid, &uid), L_SIGUSR1);
        CHECK_EQ(pid, 99);
    }
    lx.sig[L_SIGUSR2].handler = 0x400000;
    sender s2 = { L_SIGUSR2, 0 };
    pthread_t th2;
    CHECK_EQ(pthread_create(&th2, NULL, send_later, &s2), 0);
    CHECK_EQ(lx_signal_wait_in(sbit(L_SIGUSR1), -1), -L_EINTR);
    pthread_join(th2, NULL);
    lx_cur()->pending[L_SIGUSR2].queued = false;
    lx.sig[L_SIGUSR2].handler = 0;
    CHECK_EQ(lx_signal_wait_in(sbit(L_SIGUSR1), 0), 0);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(lx_signal_wait_in(sbit(L_SIGUSR1), 10000000), 0);
    CHECK(rl_clock_ns() - t0 >= 10000000ull);
    sender s3 = { L_SIGUSR1, 0 };
    pthread_t th3;
    CHECK_EQ(pthread_create(&th3, NULL, send_later, &s3), 0);
    int64_t ts[2] = { 30, 0 };
    uint64_t set = sbit(L_SIGUSR1);
    rl_vm_kernel_write(&lx.vm, SET, &set, 8);
    rl_vm_kernel_write(&lx.vm, TS, ts, 16);
    CHECK_EQ(sq_sys(c, NR_rt_sigtimedwait, SET, INFO, TS, 8), L_SIGUSR1);
    pthread_join(th3, NULL);
    CHECK_EQ(si32(16), 99);
}

#if defined(__linux__)
typedef struct sfd_change {
    long reader;
    int64_t fd, changed;
    bool replace, parked, read_done, fallback;
    pthread_mutex_t lock;
    pthread_cond_t cond;
} sfd_change;

static bool reader_parked(const sfd_change *s)
{
    char path[80];
    snprintf(path, sizeof path, "/proc/self/task/%ld/syscall", s->reader);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    long nr = -1;
    int n = fscanf(f, "%ld", &nr);
    fclose(f);
    if (n != 1)
        return false;
#if defined(SYS_poll)
    if (nr == SYS_poll)
        return true;
#endif
    return nr == SYS_ppoll;
}

static void *sfd_change_mask(void *arg)
{
    sfd_change *s = arg;
    uint64_t end = rl_clock_ns() + 2000000000ull;
    while (!(s->parked = reader_parked(s)) && rl_clock_ns() < end)
        sched_yield();
    struct rl_thread *rt = rl_thread_alloc();
    if (rt) {
        lx_thread guest = { .rt = rt, .blocked = sbit(L_SIGUSR1) | sbit(L_SIGUSR2) };
        rt->guest = &guest;
        rl_thread_bind(rt);
        lx_signal_post(L_SIGUSR2, L_SI_USER, 99, 0);
        uint64_t args[6] = { (uint64_t)s->fd, SET + 8, 8, 0, 0, 0 };
        if (s->replace) {
            uint64_t old[6] = { (uint64_t)s->fd };
            lx_dispatch(rt->ctx, rl_mem_base(), NR_close, old);
            args[0] = (uint64_t)-1;
        }
        s->changed = lx_dispatch(rt->ctx, rl_mem_base(), NR_signalfd4, args);
        rl_thread_bind(NULL);
        rl_thread_free(rt);
    }
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    ++deadline.tv_sec;
    pthread_mutex_lock(&s->lock);
    while (!s->read_done && pthread_cond_timedwait(&s->cond, &s->lock, &deadline) == 0) {
    }
    s->fallback = !s->read_done;
    pthread_mutex_unlock(&s->lock);
    if (s->fallback) {
        lx_signal_post(L_SIGUSR1, L_SI_USER, 99, 0);
        lx_signal_post(L_SIGUSR2, L_SI_USER, 99, 0);
    }
    return NULL;
}

TEST(a_blocked_signalfd_read_rechecks_the_descriptor_mask_after_a_change)
{
    rl_ctx *c = sq_boot();
    CHECK(c != NULL);
    uint64_t masks[] = { sbit(L_SIGUSR1), sbit(L_SIGUSR2) };
    lx_cur()->blocked = masks[0] | masks[1];
    rl_vm_kernel_write(&lx.vm, SET, masks, sizeof masks);
    int64_t fd = sq_sys(c, NR_signalfd4, (uint64_t)-1, SET, 8, 0);
    CHECK(fd >= 0);
    sfd_change s = { .reader = syscall(SYS_gettid), .fd = fd, .changed = -L_ENOMEM,
                     .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, sfd_change_mask, &s), 0);
    int64_t got = sq_sys(c, NR_read, fd, INFO, 128, 0);
    pthread_mutex_lock(&s.lock);
    s.read_done = true;
    pthread_cond_signal(&s.cond);
    pthread_mutex_unlock(&s.lock);
    CHECK_EQ(pthread_join(th, NULL), 0);
    pthread_mutex_destroy(&s.lock);
    pthread_cond_destroy(&s.cond);
    CHECK(s.parked);
    CHECK_EQ(s.changed, fd);
    CHECK_EQ(got, 128);
    CHECK_EQ(si32(0), L_SIGUSR2);
    CHECK(!s.fallback);
    CHECK_EQ(sq_sys(c, NR_close, fd, 0, 0, 0), 0);
}

TEST(a_blocked_signalfd_read_keeps_its_own_mask_when_the_descriptor_is_replaced)
{
    rl_ctx *c = sq_boot();
    CHECK(c != NULL);
    uint64_t masks[] = { sbit(L_SIGUSR1), sbit(L_SIGUSR2) };
    lx_cur()->blocked = masks[0] | masks[1];
    rl_vm_kernel_write(&lx.vm, SET, masks, sizeof masks);
    int64_t fd = sq_sys(c, NR_signalfd4, (uint64_t)-1, SET, 8, 0);
    CHECK(fd >= 0);
    sfd_change s = { .reader = syscall(SYS_gettid), .fd = fd, .replace = true, .changed = -L_ENOMEM,
                     .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, sfd_change_mask, &s), 0);
    int64_t got = sq_sys(c, NR_read, fd, INFO, 128, 0);
    pthread_mutex_lock(&s.lock);
    s.read_done = true;
    pthread_cond_signal(&s.cond);
    pthread_mutex_unlock(&s.lock);
    CHECK_EQ(pthread_join(th, NULL), 0);
    pthread_mutex_destroy(&s.lock);
    pthread_cond_destroy(&s.cond);
    CHECK(s.parked);
    CHECK(s.changed >= 0);
    CHECK_EQ(got, 128);
    CHECK_EQ(si32(0), L_SIGUSR1);
    CHECK(s.fallback);
    CHECK_EQ(sq_sys(c, NR_close, (uint64_t)s.changed, 0, 0, 0), 0);
}
#endif

typedef struct info_sender {
    lx_thread *to;
    int sig;
    uint8_t info[L_SIGINFO_BYTES];
} info_sender;

static void *post_info_later(void *p)
{
    info_sender *s = p;
    lx_signal_post_info(s->to, s->sig, s->info);
    return NULL;
}

static void timer_info(uint8_t info[L_SIGINFO_BYTES], int sig, int32_t timerid, int32_t overrun, uint64_t value)
{
    memset(info, 0, L_SIGINFO_BYTES);
    int32_t head[4] = { sig, 0, -2, 0 };
    memcpy(info, head, 16);
    memcpy(info + 16, &timerid, 4);
    memcpy(info + 20, &overrun, 4);
    memcpy(info + 24, &value, 8);
    info[127] = 0x5a;
}

TEST(a_whole_siginfo_posted_from_another_host_thread_reaches_sigtimedwait_and_the_signal_frame)
{
    rl_ctx *c = sq_boot();
    CHECK(c != NULL);
    lx_cur()->blocked = sbit(L_SIGUSR1) | sbit(L_SIGUSR2);
    info_sender s = { NULL, L_SIGUSR1, { 0 } };
    timer_info(s.info, 0, 7, 3, 0x1122334455667788ull);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, post_info_later, &s), 0);
    uint64_t set = sbit(L_SIGUSR1);
    int64_t ts[2] = { 30, 0 };
    rl_vm_kernel_write(&lx.vm, SET, &set, 8);
    rl_vm_kernel_write(&lx.vm, TS, ts, 16);
    memset(rl_mem_base() + INFO, 0xee, 128);
    CHECK_EQ(sq_sys(c, NR_rt_sigtimedwait, SET, INFO, TS, 8), L_SIGUSR1);
    pthread_join(th, NULL);
    uint8_t want[L_SIGINFO_BYTES];
    timer_info(want, L_SIGUSR1, 7, 3, 0x1122334455667788ull);
    CHECK(memcmp(rl_mem_base() + INFO, want, L_SIGINFO_BYTES) == 0);
    info_sender s2 = { lx_cur(), L_SIGUSR2, { 0 } };
    timer_info(s2.info, L_SIGUSR2, 9, 0, 42);
    CHECK_EQ(pthread_create(&th, NULL, post_info_later, &s2), 0);
    pthread_join(th, NULL);
    CHECK(lx_signal_queued_for(lx_cur(), L_SIGUSR2));
    uint8_t got[L_SIGINFO_BYTES];
    CHECK_EQ(lx_signal_take_info(sbit(L_SIGUSR2), got), L_SIGUSR2);
    timer_info(want, L_SIGUSR2, 9, 0, 42);
    CHECK(memcmp(got, want, L_SIGINFO_BYTES) == 0);
    lx_pending_sig p = { .full = true };
    timer_info(p.info, 0, 5, 1, 99);
    uint8_t frame[L_SIGINFO_BYTES];
    lx_pending_siginfo(&p, L_SIGALRM, frame);
    timer_info(want, L_SIGALRM, 5, 1, 99);
    CHECK(memcmp(frame, want, L_SIGINFO_BYTES) == 0);
    lx_pending_sig old = { .code = L_SI_USER, .pid = 12, .uid = 34 };
    lx_pending_siginfo(&old, L_SIGTERM, frame);
    int32_t w[6];
    memcpy(w, frame, sizeof w);
    CHECK(w[0] == L_SIGTERM && w[1] == 0 && w[2] == L_SI_USER && w[4] == 12 && w[5] == 34);
    lx_cur()->blocked = 0;
}
