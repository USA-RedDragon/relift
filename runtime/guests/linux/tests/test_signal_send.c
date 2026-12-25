/**
 * @file test_signal_send.c
 * @brief rt_sigqueueinfo, rt_tgsigqueueinfo and pidfd_send_signal through
 * rl_svc as an aarch64 guest's `svc #0` reaches them, against what the
 * Linux kernel returns for the same calls (oracle sig5).
 */
#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_proc.h"

#include <string.h>
#if defined(_WIN32)
#undef OUT
#endif

static const rl_linux_segment ss_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t ss_image[2 * L_PAGE];
static const uint8_t ss_image_id[32] = { 0 };
static const rl_linux_module ss_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = ss_image,
        .file_size = sizeof ss_image,
        .segments = ss_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program ss_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = ss_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = ss_image_id,
};
static char *ss_args[] = { "prog" };

static rl_ctx *ss_boot(void)
{
    memset(ss_image, 0, sizeof ss_image);
    rl_ctx *c = NULL;
    return lx_start(&ss_prog, 1, ss_args, &c) == 0 ? c : NULL;
}

static int64_t ss_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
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

enum { SM = 0x401000, INFO = SM + 0x100, OUT = SM + 0x200 };

static uint64_t sbit(int s) { return 1ull << (s - 1); }

static int32_t rd(uint64_t a)
{
    int32_t v;
    memcpy(&v, rl_mem_base() + a, 4);
    return v;
}

static void info(int signo, int code, int value)
{
    uint8_t b[L_SIGINFO_BYTES];
    memset(b, 0, sizeof b);
    int32_t h[6] = { signo, 0, code, 0, 4242, 77 };
    memcpy(b, h, sizeof h);
    uint64_t v = (uint64_t)(int64_t)value;
    memcpy(b + 24, &v, 8);
    rl_vm_kernel_write(&lx.vm, INFO, b, sizeof b);
}

static int take(rl_ctx *c, int sig)
{
    memset(rl_mem_base() + OUT, 0, 128);
    uint8_t b[L_SIGINFO_BYTES];
    int s = lx_signal_take_info(sbit(sig), b);
    if (s)
        memcpy(rl_mem_base() + OUT, b, sizeof b);
    (void)c;
    return s;
}

TEST(rt_sigqueueinfo_and_rt_tgsigqueueinfo_queue_the_callers_siginfo_and_check_like_the_kernel)
{
    rl_ctx *c = ss_boot();
    CHECK(c != NULL);
    lx_cur()->blocked = sbit(L_SIGUSR1) | sbit(34);
    int32_t me = lx.pid, tid = lx_cur()->tid;
    info(0, -1, 1234);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, L_SIGUSR1, INFO, 0), 0);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    CHECK(rd(OUT) == L_SIGUSR1 && rd(OUT + 8) == -1 && rd(OUT + 16) == 4242 && rd(OUT + 20) == 77 && rd(OUT + 24) == 1234);
    info(0, 0, 1);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, L_SIGUSR1, INFO, 0), 0);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    info(0, -6, 1);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, L_SIGUSR1, INFO, 0), 0);
    info(0, 5, 1);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, L_SIGUSR1, INFO, 0), 0);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    info(0, -1, 1);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)hio_ppid(), 0, INFO, 0), 0);
    info(0, 0, 1);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)hio_ppid(), 0, INFO, 0), -L_EPERM);
    info(0, -1, 1);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, 2000000000u, L_SIGUSR1, INFO, 0), -L_ESRCH);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, 65, INFO, 0), -L_EINVAL);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, (uint64_t)-1, INFO, 0), -L_EINVAL);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, L_SIGUSR1, 16, 0), -L_EFAULT);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, 0, INFO, 0), 0);
    CHECK(!lx_signal_pending_in(~0ull));
    info(L_SIGUSR2, -1, 9);
    CHECK_EQ(ss_sys(c, NR_rt_sigqueueinfo, (uint64_t)me, 34, INFO, 0), 0);
    CHECK_EQ(take(c, 34), 34);
    CHECK(rd(OUT) == 34 && rd(OUT + 24) == 9);
    info(0, -1, 5);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)me, (uint64_t)tid, L_SIGUSR1, INFO), 0);
    CHECK(lx_cur()->pending[L_SIGUSR1].queued);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    CHECK(rd(OUT + 8) == -1 && rd(OUT + 24) == 5);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, 0, (uint64_t)tid, L_SIGUSR1, INFO), -L_EINVAL);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)me, 0, L_SIGUSR1, INFO), -L_EINVAL);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)me, 2000000000u, L_SIGUSR1, INFO), -L_ESRCH);
#if defined(__linux__)
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)hio_ppid(), 2000000000u, L_SIGUSR1, INFO), -L_ESRCH);
#endif
    info(0, 0, 1);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)me, (uint64_t)tid, L_SIGUSR1, INFO), 0);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    info(0, -1, 1);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)me, (uint64_t)tid, 65, INFO), -L_EINVAL);
    lx_thread other;
    memset(&other, 0, sizeof other);
    other.tid = tid + 5;
    other.rt = rl_thread_alloc();
    CHECK(other.rt != NULL);
    other.rt->guest = &other;
    lx_mutex_lock(&lx_big);
    other.next = lx.threads;
    lx.threads = &other;
    lx_mutex_unlock(&lx_big);
    info(0, 0, 1);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)me, (uint64_t)other.tid, L_SIGUSR1, INFO), -L_EPERM);
    info(0, -1, 3);
    CHECK_EQ(ss_sys(c, NR_rt_tgsigqueueinfo, (uint64_t)me, (uint64_t)other.tid, L_SIGUSR1, INFO), 0);
    CHECK(other.pending[L_SIGUSR1].queued && other.pending[L_SIGUSR1].full);
    lx_mutex_lock(&lx_big);
    lx.threads = other.next;
    lx_mutex_unlock(&lx_big);
    rl_thread_free(other.rt);
    lx_cur()->blocked = 0;
}

static int32_t g_fake_pid;
static uint32_t g_fake_flags;

static int32_t fake_lookup(int fd, uint32_t *flags)
{
    if (fd != 7)
        return -L_EBADF;
    *flags = g_fake_flags;
    return g_fake_pid;
}

TEST(pidfd_send_signal_checks_flags_then_the_descriptor_and_sends_through_a_pidfd)
{
    rl_ctx *c = ss_boot();
    CHECK(c != NULL);
    lx_pidfd_lookup = NULL;
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 0, L_SIGUSR1, 0, 8), -L_EINVAL);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 0, L_SIGUSR1, 0, 3), -L_EINVAL);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 99, L_SIGUSR1, 0, 0), -L_EBADF);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, (uint64_t)-1, L_SIGUSR1, 0, 0), -L_EBADF);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 1, L_SIGUSR1, 0, 0), -L_EBADF);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 99, 65, 0, 0), -L_EBADF);
    lx_pidfd_lookup = fake_lookup;
    lx_cur()->blocked = sbit(L_SIGUSR1);
    g_fake_pid = lx.pid;
    g_fake_flags = 0;
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 9, L_SIGUSR1, 0, 0), -L_EBADF);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, L_SIGUSR1, 0, 0), 0);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    CHECK(rd(OUT + 8) == L_SI_USER && rd(OUT + 16) == lx.pid);
    CHECK_EQ((uint32_t)rd(OUT + 20), lx_cred_cur()->uid);
    info(L_SIGUSR2, -1, 1);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, L_SIGUSR1, INFO, 0), -L_EINVAL);
    info(L_SIGUSR1, -1, 44);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, L_SIGUSR1, INFO, 0), 0);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    CHECK(rd(OUT + 8) == -1 && rd(OUT + 24) == 44);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, L_SIGUSR1, 16, 0), -L_EFAULT);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, 65, 0, 0), -L_EINVAL);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, 0, 0, 0), 0);
    g_fake_flags = LX_PIDFD_THREAD;
    g_fake_pid = lx_cur()->tid;
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, L_SIGUSR1, 0, 0), 0);
    CHECK(lx_cur()->pending[L_SIGUSR1].queued);
    CHECK_EQ(take(c, L_SIGUSR1), L_SIGUSR1);
    g_fake_pid = 2000000000;
    g_fake_flags = 0;
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, L_SIGUSR1, 0, 0), -L_ESRCH);
    info(L_SIGUSR1, 0, 1);
    CHECK_EQ(ss_sys(c, NR_pidfd_send_signal, 7, L_SIGUSR1, INFO, 0), -L_EPERM);
    lx_pidfd_lookup = NULL;
    lx_cur()->blocked = 0;
}
