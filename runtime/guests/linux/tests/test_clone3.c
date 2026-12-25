/**
 * @file test_clone3.c
 * @brief clone3 and clone's CLONE_PIDFD through rl_svc as an aarch64 guest
 * reaches them, against what the Linux kernel returns for the same calls
 * (oracle clone3): every argument check, a fork, a child's pidfd and
 * CLONE_CLEAR_SIGHAND. Children end by writing their exit code, and the
 * parent reaps them with wait4.
 */
#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_fs.h"
#include "sys_proc.h"

#include <stdlib.h>
#include <string.h>

static const rl_linux_segment c3_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t c3_image[2 * L_PAGE];
static const uint8_t c3_image_id[32] = { 0 };
static const rl_linux_module c3_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = c3_image,
        .file_size = sizeof c3_image,
        .segments = c3_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program c3_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = c3_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = c3_image_id,
};
static char *c3_args[] = { "prog" };

static rl_ctx *c3_boot(void)
{
    memset(c3_image, 0, sizeof c3_image);
    rl_ctx *c = NULL;
    return lx_start(&c3_prog, 1, c3_args, &c) == 0 ? c : NULL;
}

static int64_t c3_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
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

#if defined(_WIN32)
#undef OUT
#endif
enum { CM = 0x401000, ARGS = CM, BIG = CM + 0x100, TIDS = CM + 0x300, OUT = CM + 0x340, ST = CM + 0x350 };

enum { F_PIDFD = 0x1000, F_PARENT = 0x8000, F_DETACHED = 0x400000 };
#define F_CLEAR_SIGHAND (1ull << 32)
#define F_INTO_CGROUP (1ull << 33)

typedef struct ca {
    uint64_t flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls, set_tid, set_tid_size, cgroup;
} ca;

static ca base(void) { return (ca){ .exit_signal = L_SIGCHLD }; }

static int64_t c3(rl_ctx *c, ca a, uint64_t size)
{
    memset(rl_mem_base() + ARGS, 0, 0x100);
    memcpy(rl_mem_base() + ARGS, &a, sizeof a);
    int64_t r = c3_sys(c, NR_clone3, ARGS, size, 0, 0);
    if (r == 0)
        _Exit(7);
    return r;
}

static int reaped(rl_ctx *c, int64_t pid)
{
    memset(rl_mem_base() + ST, 0, 4);
    if (c3_sys(c, NR_wait4, (uint64_t)pid, ST, 0, 0) != pid)
        return -1;
    uint32_t st;
    memcpy(&st, rl_mem_base() + ST, 4);
    return (st & 0x7f) ? -2 : (int)((st >> 8) & 0xff);
}

TEST(clone3_checks_its_arguments_in_the_kernels_order_before_any_child_exists)
{
    rl_ctx *c = c3_boot();
    CHECK(c != NULL);
    ca a = base();
    CHECK_EQ(c3(c, a, 63), -L_EINVAL);
    CHECK_EQ(c3(c, a, 4097), -L_E2BIG);
    CHECK_EQ(c3_sys(c, NR_clone3, 16, 64, 0, 0), -L_EFAULT);
    memset(rl_mem_base() + BIG, 0, 256);
    memcpy(rl_mem_base() + BIG, &a, sizeof a);
    rl_mem_base()[BIG + 200] = 1;
    CHECK_EQ(c3_sys(c, NR_clone3, BIG, 256, 0, 0), -L_E2BIG);
    a.exit_signal = 65;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.exit_signal = 1ull << 32 | L_SIGCHLD;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a = base();
    a.flags = L_SIGCHLD;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.flags = F_DETACHED;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.flags = L_CLONE_SIGHAND | F_CLEAR_SIGHAND | L_CLONE_VM;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.flags = L_CLONE_THREAD | L_CLONE_SIGHAND | L_CLONE_VM;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.flags = F_PARENT;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a = base();
    a.stack = 0x1000;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.stack = 0;
    a.stack_size = 4096;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a = base();
    a.set_tid_size = 33;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.set_tid_size = 1;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    int32_t want = 30000;
    memcpy(rl_mem_base() + TIDS, &want, 4);
    a.set_tid = TIDS;
    a.set_tid_size = 0;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.set_tid_size = 2;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.set_tid_size = 1;
    CHECK_EQ(c3(c, a, 88), -L_EPERM);
    want = 0;
    memcpy(rl_mem_base() + TIDS, &want, 4);
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    want = -5;
    memcpy(rl_mem_base() + TIDS, &want, 4);
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.set_tid = 16;
    CHECK_EQ(c3(c, a, 88), -L_EFAULT);
    a = base();
    a.flags = F_INTO_CGROUP;
    a.cgroup = 1ull << 40;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.cgroup = 1;
    CHECK_EQ(c3(c, a, 80), -L_EINVAL);
    a.cgroup = 99;
    CHECK_EQ(c3(c, a, 88), -L_EBADF);
    a.cgroup = 1;
    CHECK_EQ(c3(c, a, 88), -L_EBADF);
    a = base();
    a.flags = 1ull << 40;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.flags = L_CLONE_THREAD;
    a.exit_signal = 0;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a.flags = L_CLONE_SIGHAND;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    a = base();
    a.flags = F_PIDFD;
    a.pidfd = 16;
    CHECK_EQ(c3(c, a, 88), -L_EFAULT);
    a.flags = F_PIDFD | L_CLONE_PARENT_SETTID;
    a.pidfd = a.parent_tid = OUT;
    CHECK_EQ(c3(c, a, 88), -L_EINVAL);
    CHECK_EQ(c3_sys(c, NR_clone, F_PIDFD | L_CLONE_PARENT_SETTID | L_SIGCHLD, 0, OUT, 0), -L_EINVAL);
    CHECK_EQ(c3_sys(c, NR_clone, F_PIDFD | F_DETACHED | L_SIGCHLD, 0, OUT, 0), -L_EINVAL);
    CHECK_EQ(c3_sys(c, NR_wait4, (uint64_t)-1, 0, 1, 0), -L_ECHILD);
}

TEST(clone3_forks_and_gives_the_parent_a_close_on_exec_pidfd_of_its_child)
{
    rl_ctx *c = c3_boot();
    CHECK(c != NULL);
#if defined(_WIN32)
    CHECK_EQ(c3(c, base(), 64), -L_ENOSYS);
    t_skip("a Windows host has no fork: relift runs the program as one process, so fork and clone3 without CLONE_THREAD are ENOSYS there");
    return;
#endif
    memset(rl_mem_base() + BIG, 0, 256);
    ca a = base();
    memcpy(rl_mem_base() + BIG, &a, sizeof a);
    int64_t pid = c3_sys(c, NR_clone3, BIG, 256, 0, 0);
    if (pid == 0)
        _Exit(7);
    CHECK(pid > 0);
    CHECK_EQ(reaped(c, pid), 7);
    pid = c3(c, a, 64);
    CHECK(pid > 0);
    CHECK_EQ(reaped(c, pid), 7);
    a.flags = F_PIDFD | L_CLONE_PARENT_SETTID;
    a.pidfd = OUT;
    a.parent_tid = OUT + 8;
    memset(rl_mem_base() + OUT, 0xff, 16);
    pid = c3(c, a, 88);
    CHECK(pid > 0);
    int32_t fd, ptid;
    memcpy(&fd, rl_mem_base() + OUT, 4);
    memcpy(&ptid, rl_mem_base() + OUT + 8, 4);
    CHECK(fd >= 3 && ptid == (int32_t)pid);
    CHECK_EQ(c3_sys(c, NR_fcntl, (uint64_t)fd, 1, 0, 0), 1);
    CHECK_EQ(lx_pidfd_pid(fd), (int32_t)pid);
    CHECK_EQ(reaped(c, pid), 7);
    CHECK_EQ(c3_sys(c, NR_close, (uint64_t)fd, 0, 0, 0), 0);
    memset(rl_mem_base() + OUT, 0xff, 4);
    pid = c3_sys(c, NR_clone, F_PIDFD | L_SIGCHLD, 0, OUT, 0);
    if (pid == 0)
        _Exit(5);
    CHECK(pid > 0);
    memcpy(&fd, rl_mem_base() + OUT, 4);
    CHECK(fd >= 3);
    CHECK_EQ(lx_pidfd_pid(fd), (int32_t)pid);
    CHECK_EQ(reaped(c, pid), 5);
    CHECK_EQ(c3_sys(c, NR_close, (uint64_t)fd, 0, 0, 0), 0);
}

TEST(clone3_clear_sighand_resets_the_childs_handlers_and_keeps_what_is_ignored)
{
    rl_ctx *c = c3_boot();
    CHECK(c != NULL);
#if defined(_WIN32)
    CHECK_EQ(c3(c, base(), 88), -L_ENOSYS);
    t_skip("a Windows host has no fork: relift runs the program as one process, so fork and clone3 without CLONE_THREAD are ENOSYS there");
    return;
#endif
    lx.sig[L_SIGUSR1] = (lx_sigaction){ .handler = L_SIG_IGN };
    lx.sig[L_SIGUSR2] = (lx_sigaction){ .handler = 0x400000, .flags = 0x4, .mask = 0x10 };
    ca a = base();
    a.flags = F_CLEAR_SIGHAND;
    memcpy(rl_mem_base() + ARGS, &a, sizeof a);
    int64_t pid = c3_sys(c, NR_clone3, ARGS, 88, 0, 0);
    if (pid == 0) {
        int code = (lx.sig[L_SIGUSR1].handler == L_SIG_IGN ? 1 : 0) |
                   (lx.sig[L_SIGUSR2].handler == L_SIG_DFL && !lx.sig[L_SIGUSR2].flags && !lx.sig[L_SIGUSR2].mask ? 2 : 0);
        _Exit(code);
    }
    CHECK(pid > 0);
    CHECK_EQ(reaped(c, pid), 3);
    CHECK_EQ(lx.sig[L_SIGUSR2].handler, 0x400000u);
    lx.sig[L_SIGUSR1] = (lx_sigaction){ .handler = L_SIG_DFL };
    lx.sig[L_SIGUSR2] = (lx_sigaction){ .handler = L_SIG_DFL };
}
