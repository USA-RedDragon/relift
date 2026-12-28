/**
 * @file test_lxmisc_x64.c
 * @brief The x86-64 numbers of the memory, time, IPC and socket batch calls
 * (lxmisc.h) reach their shared handlers with the x86-64 argument order.
 */
#include "abi_x64.h"
#include "arch.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "runner.h"
#include "x64.h"

#include <string.h>
#ifndef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#endif

enum { IMG = 0x400000, VDSO = 0x404000 };

static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { IMG + L_PAGE, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const rl_linux_module modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = image,
        .file_size = sizeof image,
        .segments = segments,
        .segment_count = 2,
        .base = IMG,
        .span = 3 * L_PAGE,
        .entry = IMG + 0x100,
        .phdr = IMG + 0x40,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = IMG,
    .code_hi = VDSO + 3 * L_PAGE,
    .stack_size = 0x800000,
    .hwcap = 0x178bfbff,
    .image_id = image_id,
    .vdso_base = VDSO,
};

static char *g_args[] = { "prog" };

static rl_ctx *boot(void)
{
    rl_x64_set_trampoline(1);
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    r.r[RL_X64_RAX] = nr;
    r.r[RL_X64_RDI] = a0;
    r.r[RL_X64_RSI] = a1;
    r.r[RL_X64_RDX] = a2;
    r.r[RL_X64_R10] = a3;
    r.r[RL_X64_R8] = a4;
    r.r[RL_X64_R9] = a5;
    r.rip = IMG + 0x150;
    r.rflags = 0x246;
    rl_x64_regs_set(c, &r);
    int rc = rl_syscall(c, rl_mem_base());
    rl_x64_regs_get(c, &r);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)r.r[RL_X64_RAX];
}

#if defined(__linux__)
#include "../mlock_refusal.h"

TEST(mlock_host_refusal_keeps_prior_locks_and_guest_quota)
{
    check_lock_refusal(boot(), 149, 150, 28);
}
#endif

TEST(x64_memory_calls_reach_the_shared_handlers)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t a = sys(c, X64_mmap, 0, 4 * L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, ~0ull, 0);
    CHECK(a > 0);
    CHECK_EQ(sys(c, X64_mlock, (uint64_t)a, L_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_msync, (uint64_t)a, L_PAGE, 2, 0, 0, 0), -L_EBUSY);
    CHECK_EQ(sys(c, X64_munlock, (uint64_t)a, L_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_mlock2, (uint64_t)a, L_PAGE, 2, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_mlockall, 0, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_munlockall, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_mincore, (uint64_t)a + 1, L_PAGE, IMG + L_PAGE, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_membarrier, 8, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, X64_pkey_alloc, 0, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_pkey_free, 0, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_pkey_mprotect, (uint64_t)a, L_PAGE, L_PROT_READ, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_pkey_mprotect, (uint64_t)a, L_PAGE, L_PROT_READ, ~0ull, 0, 0), 0);
    CHECK_EQ(sys(c, X64_map_shadow_stack, 0, L_PAGE, 0, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, X64_set_mempolicy, 7, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_get_mempolicy, 0, 0, 0, 0, 4, 0), 0);
    CHECK_EQ(sys(c, X64_mbind, (uint64_t)a, L_PAGE, 0, 0, 0, 8), -L_EINVAL);
    CHECK_EQ(sys(c, X64_migrate_pages, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_move_pages, 0, 0, 0, 0, 0, 8), -L_EINVAL);
    CHECK_EQ(sys(c, X64_set_mempolicy_home_node, (uint64_t)a, L_PAGE, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_remap_file_pages, (uint64_t)a, L_PAGE, 0, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_process_madvise, 999, 0, 0, 3, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, X64_process_mrelease, 999, 0, 0, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, X64_readahead, 999, 0, 0, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, X64_fadvise64, 999, 0, 0, 3, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, X64_cachestat, 999, 0, 0, 0, 0, 0), -L_EBADF);
}

TEST(x64_mseal_protects_the_guest_mapping)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t page = L_PAGE;
    int64_t mapping = sys(c, X64_mmap, 0, 2 * page, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, ~0ull, 0);
    CHECK(mapping > 0);
    uint64_t a = (uint64_t)mapping;
    CHECK_EQ(sys(c, X64_mseal, a + page, 1, 0, 0, 0, 0), 0);
    rl_mem_base()[a + page] = 42;
    CHECK_EQ(sys(c, X64_munmap, a, 2 * page, 0, 0, 0, 0), -L_EPERM);
    CHECK(lx_ok(a, 1, RL_VM_W));
    CHECK_EQ(sys(c, X64_mprotect, a, 2 * page, L_PROT_READ, 0, 0, 0), -L_EPERM);
    CHECK(!lx_ok(a, 1, RL_VM_W));
    CHECK(lx_ok(a + page, 1, RL_VM_W));
    CHECK_EQ(sys(c, X64_mremap, a + page, page, page, 0, 0, 0), -L_EPERM);
    CHECK_EQ(rl_mem_base()[a + page], 42);
}

TEST(x64_time_calls_reach_the_shared_handlers)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = IMG + L_PAGE;
    memset(rl_mem_base() + m, 0, 256);
    CHECK_EQ(sys(c, X64_clock_settime, 0, m, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, X64_clock_settime, 1, m, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_settimeofday, 0, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK(sys(c, X64_adjtimex, m, 0, 0, 0, 0, 0) >= 0);
    memset(rl_mem_base() + m, 0, 256);
    CHECK_EQ(sys(c, X64_clock_adjtime, 1, m, 0, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, X64_alarm, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_utime, 8, 0, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, X64_utimes, 8, 0, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, X64_timer_create, 1, 0, m + 0x80, 0, 0, 0), 0);
    uint32_t id;
    memcpy(&id, rl_mem_base() + m + 0x80, 4);
    CHECK_EQ(sys(c, X64_timer_gettime, id, m + 0x40, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_timer_settime, id, 0, m, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_timer_getoverrun, id, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_timer_delete, id, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_timer_delete, id, 0, 0, 0, 0, 0), -L_EINVAL);
}

TEST(x64_sendmmsg_and_recvmmsg_reach_the_shared_handlers)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint64_t m = IMG + L_PAGE;
    CHECK_EQ(sys(c, X64_socketpair, 1, 2, 0, m, 0, 0), 0);
    int32_t sv[2];
    memcpy(sv, rl_mem_base() + m, 8);
    memcpy(rl_mem_base() + m + 0x200, "abc", 3);
    uint64_t iov[2] = { m + 0x200, 3 };
    memcpy(rl_mem_base() + m + 0x100, iov, sizeof iov);
    uint64_t hdr[8] = { 0, 0, m + 0x100, 1, 0, 0, 0, 0 };
    memcpy(rl_mem_base() + m + 0x40, hdr, sizeof hdr);
    CHECK_EQ(sys(c, X64_sendmmsg, (uint64_t)sv[0], m + 0x40, 1, 0, 0, 0), 1);
    uint32_t len;
    memcpy(&len, rl_mem_base() + m + 0x40 + 56, 4);
    CHECK_EQ(len, 3);
    iov[1] = 16;
    memcpy(rl_mem_base() + m + 0x100, iov, sizeof iov);
    memcpy(rl_mem_base() + m + 0x40, hdr, sizeof hdr);
    CHECK_EQ(sys(c, X64_recvmmsg, (uint64_t)sv[1], m + 0x40, 4, 0x10000, 0, 0), 1);
    memcpy(&len, rl_mem_base() + m + 0x40 + 56, 4);
    CHECK_EQ(len, 3);
    CHECK_EQ(sys(c, X64_recvmmsg, 999, m + 0x40, 1, 0, 0, 0), -L_EBADF);
}

#ifndef _WIN32
/** @brief Points RELIFT_IPC_DIR at a new directory for the test's IPC namespace; its path in dir. */
static bool ipc_dir(char *dir, size_t cap)
{
    const char *t = getenv("TMPDIR");
    snprintf(dir, cap, "%s/rlipc-XXXXXX", t && *t ? t : ".");
    if (!mkdtemp(dir))
        return false;
    setenv("RELIFT_IPC_DIR", dir, 1);
    return true;
}

/** @brief Removes the namespace directory and the files in it. */
static void ipc_dir_drop(const char *dir)
{
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0)
        rmdir(dir);
}

TEST(x64_ipc_calls_reach_the_shared_handlers_with_the_x64_semid64_ds)
{
    char dir[512];
    CHECK(ipc_dir(dir, sizeof dir));
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = (uint64_t)sys(c, X64_mmap, 0, 0x10000, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, ~0ull, 0);
    uint8_t *p = rl_mem_base() + m;
    int64_t q = sys(c, X64_msgget, 0, 0600, 0, 0, 0, 0);
    CHECK(q >= 0);
    int64_t t = 4;
    memcpy(p, &t, 8);
    memcpy(p + 8, "abc", 3);
    CHECK_EQ(sys(c, X64_msgsnd, (uint64_t)q, m, 3, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_msgrcv, (uint64_t)q, m + 0x100, 64, 4, 04000, 0), 3);
    CHECK_EQ(sys(c, X64_msgrcv, (uint64_t)q, m + 0x100, 64, 0, 04000, 0), -42);
    CHECK_EQ(sys(c, X64_msgctl, (uint64_t)q, 0, 0, 0, 0, 0), 0);
    int64_t s = sys(c, X64_semget, 0, 3, 0600, 0, 0, 0);
    CHECK(s >= 0);
    CHECK_EQ(sys(c, X64_semctl, (uint64_t)s, 1, 16, 7, 0, 0), 0);
    CHECK_EQ(sys(c, X64_semctl, (uint64_t)s, 1, 12, 0, 0, 0), 7);
    CHECK_EQ(sys(c, X64_semctl, (uint64_t)s, 0, 2, m + 0x200, 0, 0), 0);
    uint64_t nsems;
    memcpy(&nsems, p + 0x200 + 80, 8);
    CHECK_EQ(nsems, 3);
    uint16_t sb[3] = { 1, (uint16_t)-1, 0 };
    memcpy(p + 0x300, sb, 6);
    CHECK_EQ(sys(c, X64_semop, (uint64_t)s, m + 0x300, 1, 0, 0, 0), 0);
    int64_t ts[2] = { 0, 1000000 };
    memcpy(p + 0x340, ts, 16);
    sb[1] = (uint16_t)-9;
    memcpy(p + 0x300, sb, 6);
    CHECK_EQ(sys(c, X64_semtimedop, (uint64_t)s, m + 0x300, 1, m + 0x340, 0, 0), -L_EAGAIN);
    CHECK_EQ(sys(c, X64_semctl, (uint64_t)s, 0, 0, 0, 0, 0), 0);
    int64_t h = sys(c, X64_shmget, 0, 4096, 0600, 0, 0, 0);
    CHECK(h >= 0);
    int64_t a = sys(c, X64_shmat, (uint64_t)h, 0, 0, 0, 0, 0);
    CHECK(a > 0);
    CHECK_EQ(sys(c, X64_shmctl, (uint64_t)h, 2, m + 0x400, 0, 0, 0), 0);
    uint64_t nattch;
    memcpy(&nattch, p + 0x400 + 88, 8);
    CHECK_EQ(nattch, 1);
    CHECK_EQ(sys(c, X64_shmdt, (uint64_t)a, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_shmctl, (uint64_t)h, 0, 0, 0, 0, 0), 0);
    strcpy((char *)p + 0x500, "x64q");
    int64_t fd = sys(c, X64_mq_open, m + 0x500, L_O_RDWR | L_O_CREAT, 0600, 0, 0, 0);
    CHECK(fd >= 0);
    CHECK_EQ(sys(c, X64_mq_timedsend, (uint64_t)fd, m, 2, 6, 0, 0), 0);
    CHECK_EQ(sys(c, X64_mq_timedreceive, (uint64_t)fd, m + 0x1000, 8192, m + 0x600, 0, 0), 2);
    CHECK_EQ(sys(c, X64_mq_getsetattr, (uint64_t)fd, 0, m + 0x700, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_mq_notify, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_mq_unlink, m + 0x500, 0, 0, 0, 0, 0), 0);
    ipc_dir_drop(dir);
}
#endif
