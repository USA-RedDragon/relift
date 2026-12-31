/**
 * @file test_lxipc.c
 * @brief System V message queues, semaphores and shared memory and POSIX
 * message queues on aarch64, through rl_svc: every call's results and errors,
 * the ds layouts, IPC_INFO limits, and the cross-process behaviour of the
 * shared namespace (a message, a semaphore wake, shared memory, SEM_UNDO of a
 * killed process, a queue and its notification between a guest and its
 * forked child). The expected results are the ones Linux 7.2 gives the same
 * calls (oracle/ipc.c of the lane that added them). Each test uses its own
 * namespace directory (RELIFT_IPC_DIR).
 */
#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "ipcns.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "runner.h"

#ifndef _WIN32
#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#endif
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const rl_linux_segment segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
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
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .hwcap = 0xfb,
    .image_id = image_id,
};

static char *g_args[] = { "prog" };
static char g_dir[512];

/** @brief Removes the test's namespace directory. */
static void drop_dir(void)
{
    DIR *d = opendir(g_dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.')
                continue;
            char p[1024];
            snprintf(p, sizeof p, "%s/%s", g_dir, e->d_name);
            unlink(p);
        }
        closedir(d);
    }
    rmdir(g_dir);
}

static rl_ctx *boot(void)
{
    const char *t = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/rlipc-XXXXXX", t && *t ? t : ".");
    if (!mkdtemp(g_dir))
        return NULL;
    setenv("RELIFT_IPC_DIR", g_dir, 1);
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = a4;
    c->x[5] = a5;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static int64_t rd64(uint64_t a)
{
    int64_t v;
    memcpy(&v, at(a), 8);
    return v;
}

static int32_t rd32(uint64_t a)
{
    int32_t v;
    memcpy(&v, at(a), 4);
    return v;
}

static void wr64(uint64_t a, int64_t v) { memcpy(at(a), &v, 8); }

static void wr32(uint64_t a, int32_t v) { memcpy(at(a), &v, 4); }

/** @brief A struct sembuf at a. */
static void sembuf(uint64_t a, uint16_t num, int16_t op, int16_t flg)
{
    memcpy(at(a), &num, 2);
    memcpy(at(a + 2), &op, 2);
    memcpy(at(a + 4), &flg, 2);
}

/** @brief 64 KiB of scratch memory. */
static uint64_t scratch(rl_ctx *c) { return (uint64_t)sys(c, NR_mmap, 0, 0x10000, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, ~0ull, 0); }

static int32_t wait_child(rl_ctx *c, int64_t pid, uint64_t buf)
{
    if (sys(c, NR_wait4, (uint64_t)pid, buf, 0, 0, 0, 0) != pid)
        return -1;
    return rd32(buf);
}

enum { CREAT = 01000, EXCL = 02000, NOWAIT = 04000, X_ENOMSG = 42 };

TEST(msg_queues_check_arguments_and_take_messages_by_type_as_the_kernel_does)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    const int32_t key = 0x52490010;
    CHECK_EQ(sys(c, NR_msgget, key, 0600, 0, 0, 0, 0), -L_ENOENT);
    int64_t id = sys(c, NR_msgget, key, CREAT | 0640, 0, 0, 0, 0);
    CHECK(id >= 0);
    CHECK_EQ(sys(c, NR_msgget, key, CREAT | 0600, 0, 0, 0, 0), id);
    CHECK_EQ(sys(c, NR_msgget, key, CREAT | EXCL | 0600, 0, 0, 0, 0), -L_EEXIST);
    CHECK_EQ(sys(c, NR_msgget, key, 0, 0, 0, 0, 0), id);
    CHECK_EQ(sys(c, NR_msgget, key, 0777, 0, 0, 0, 0), -L_EACCES);
    int64_t p1 = sys(c, NR_msgget, 0, 0600, 0, 0, 0, 0), p2 = sys(c, NR_msgget, 0, 0600, 0, 0, 0, 0);
    CHECK(p1 >= 0 && p2 >= 0 && p1 != p2);
    CHECK_EQ(p2 % 32768 - p1 % 32768, 1);
    wr64(m, 0);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, 4, 0, 0, 0), -L_EINVAL);
    wr64(m, -5);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, 4, 0, 0, 0), -L_EINVAL);
    wr64(m, 1);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, 8193, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, ~0ull, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, 8, 4, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_msgsnd, ~0ull, m, 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgsnd, 32767, m, 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id + 32768, m, 4, 0, 0, 0), -L_EINVAL);
    for (int t = 1; t <= 5; t++) {
        wr64(m, t);
        memset(at(m + 8), 'a' + t, 10);
        CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, (uint64_t)t * 2, 0, 0, 0), 0);
    }
    wr64(m, 2);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, 1, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 2, m + 0x1000, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 0x1000 + 80), 6);
    CHECK_EQ(rd64(m + 0x1000 + 72), 31);
    CHECK_EQ(rd64(m + 0x1000 + 88), 16384);
    CHECK_EQ(rd32(m + 0x1000 + 96), hio_pid());
    CHECK_EQ(rd32(m + 0x1000 + 100), 0);
    CHECK_EQ(rd32(m + 0x1000 + 20), 0640);
    CHECK(rd64(m + 0x1000 + 48) > 0);
    CHECK_EQ(rd64(m + 0x1000 + 56), 0);
    CHECK_EQ(rd32(m + 0x1000), key);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 1, 0, 0, 0), -L_E2BIG);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 1, 0, 010000, 0), 1);
    CHECK_EQ(rd64(m), 1);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 3, 0, 0), 6);
    CHECK_EQ(rd64(m), 3);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, (uint64_t)-4, 0, 0), 4);
    CHECK_EQ(rd64(m), 2);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 2, 020000, 0), 8);
    CHECK_EQ(rd64(m), 4);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 0, 040000, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 0, 040000 | NOWAIT | 020000, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 1, 040000 | NOWAIT, 0), 1);
    CHECK_EQ(rd64(m), 2);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 9, 040000 | NOWAIT, 0), -X_ENOMSG);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 0, 0, 040000 | NOWAIT, 0), -L_E2BIG);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 7, NOWAIT, 0), -X_ENOMSG);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, ~0ull, 0, NOWAIT, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, 8, 100, 0, NOWAIT, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 0, NOWAIT, 0), 1);
    CHECK_EQ(rd64(m), 2);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m, 100, 0, NOWAIT, 0), -X_ENOMSG);
    wr64(m, 1);
    int n = 0;
    while (sys(c, NR_msgsnd, (uint64_t)id, m, 8192, NOWAIT, 0, 0) == 0)
        n++;
    CHECK_EQ(n, 2);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, 8192, NOWAIT, 0, 0), -L_EAGAIN);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m, 0, NOWAIT, 0, 0), 0);
    sys(c, NR_msgctl, (uint64_t)p1, 0, 0, 0, 0, 0);
    sys(c, NR_msgctl, (uint64_t)p2, 0, 0, 0, 0, 0);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 0, 0, 0, 0, 0), 0);
    drop_dir();
}

TEST(msgctl_sets_reports_and_removes_queues_with_the_kernels_limits)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    int64_t id = sys(c, NR_msgget, 0, 0640, 0, 0, 0, 0);
    CHECK(id >= 0);
    memset(at(m), 0, 120);
    wr64(m + 88, 16385);
    wr32(m + 20, 0600);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 1, m, 0, 0, 0), -L_EPERM);
    wr64(m + 88, 100);
    wr32(m + 4, (int32_t)lx_cred_cur()->euid);
    wr32(m + 8, (int32_t)lx_cred_cur()->egid);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 1, m, 0, 0, 0), 0);
    wr32(m + 4, -1);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 1, m, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 1, 8, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 2, m + 0x200, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 0x200 + 88), 100);
    CHECK_EQ(rd32(m + 0x200 + 20), 0600);
    int64_t mx = sys(c, NR_msgctl, 0, 3, m + 0x400, 0, 0, 0);
    CHECK_EQ(mx, id % 32768);
    const int32_t want[8] = { 512000, 16384, 8192, 16384, 32000, 16, 16384, 65535 };
    for (int i = 0; i < 8; i++)
        CHECK_EQ(rd32(m + 0x400 + 4 * (uint64_t)i), want[i]);
    wr64(m + 0x800, 3);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m + 0x800, 7, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_msgctl, 0, 12, m + 0x400, 0, 0, 0), mx);
    CHECK_EQ(rd32(m + 0x400), 1);
    CHECK_EQ(rd32(m + 0x404), 1);
    CHECK_EQ(rd32(m + 0x418), 7);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)(id % 32768), 11, m + 0x200, 0, 0, 0), id);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)(id % 32768), 13, m + 0x200, 0, 0, 0), id);
    CHECK_EQ(sys(c, NR_msgctl, 255, 11, m + 0x200, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 99, m, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 2 | 0x100, m, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgctl, ~0ull, 2, m, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 2, 8, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_msgsnd, (uint64_t)id, m + 0x800, 4, 0, 0, 0), -L_EINVAL);
    drop_dir();
}

TEST(a_message_sent_by_a_forked_child_wakes_the_blocked_receiver)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    int64_t id = sys(c, NR_msgget, 0, 0600, 0, 0, 0, 0);
    CHECK(id >= 0);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        wr64(m, 9);
        memcpy(at(m + 8), "child", 5);
        _exit(sys(c, NR_msgsnd, (uint64_t)id, m, 5, 0, 0, 0) == 0 ? 0 : 1);
    }
    CHECK(pid > 0);
    CHECK_EQ(sys(c, NR_msgrcv, (uint64_t)id, m + 0x100, 100, 9, 0, 0), 5);
    CHECK(memcmp(at(m + 0x108), "child", 5) == 0);
    CHECK_EQ(wait_child(c, pid, m + 0x800), 0);
    CHECK_EQ(sys(c, NR_msgctl, (uint64_t)id, 2, m + 0x200, 0, 0, 0), 0);
    CHECK_EQ(rd32(m + 0x200 + 96), (int32_t)pid);
    CHECK_EQ(rd32(m + 0x200 + 100), hio_pid());
    sys(c, NR_msgctl, (uint64_t)id, 0, 0, 0, 0, 0);
    drop_dir();
}

TEST(semaphores_check_arguments_and_operate_atomically_as_the_kernel_does)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    const int32_t key = 0x52490020;
    CHECK_EQ(sys(c, NR_semget, 0, (uint64_t)-1, 0600, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semget, 0, 32001, 0600, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semget, 0, 0, 0600, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semget, key, 0, 0600, 0, 0, 0), -L_ENOENT);
    int64_t id = sys(c, NR_semget, key, 3, CREAT | 0600, 0, 0, 0);
    CHECK(id >= 0);
    CHECK_EQ(sys(c, NR_semget, key, 4, 0600, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semget, key, 2, 0600, 0, 0, 0), id);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 501, 0, 0, 0), -L_E2BIG);
    sembuf(m, 3, 1, 0);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), -L_EFBIG);
    sembuf(m, 0, -1, NOWAIT);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), -L_EAGAIN);
    sembuf(m, 0, 2, 0);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 12, 0, 0, 0), 2);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 11, 0, 0, 0), hio_pid());
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 1, 11, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 3, 12, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, (uint64_t)-1, 12, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 1, 16, 32768, 0, 0), -L_ERANGE);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 1, 16, ~0ull, 0, 0), -L_ERANGE);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 1, 16, 32767, 0, 0), 0);
    sembuf(m, 1, 1, NOWAIT);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), -L_ERANGE);
    sembuf(m, 0, 1, 0);
    sembuf(m + 6, 1, -32767, 0);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 2, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 13, m + 0x100, 0, 0), 0);
    uint16_t all[3];
    memcpy(all, at(m + 0x100), 6);
    CHECK(all[0] == 3 && all[1] == 0 && all[2] == 0);
    uint16_t set[3] = { 5, 6, 32768 };
    memcpy(at(m + 0x100), set, 6);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 17, m + 0x100, 0, 0), -L_ERANGE);
    set[2] = 7;
    memcpy(at(m + 0x100), set, 6);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 17, m + 0x100, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 13, 8, 0, 0), -L_EFAULT);
    sembuf(m, 2, 0, NOWAIT);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), -L_EAGAIN);
    sembuf(m, 2, -7, 0);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), 0);
    sembuf(m, 2, 0, NOWAIT);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), 0);
    wr64(m + 0x200, 0);
    wr64(m + 0x208, 1000000);
    sembuf(m, 2, -1, 0);
    CHECK_EQ(sys(c, NR_semtimedop, (uint64_t)id, m, 1, m + 0x200, 0, 0), -L_EAGAIN);
    wr64(m + 0x208, 1000000000);
    CHECK_EQ(sys(c, NR_semtimedop, (uint64_t)id, m, 1, m + 0x200, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semtimedop, (uint64_t)id, m, 1, 8, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, 8, 1, 0, 0, 0), -L_EFAULT);
    sembuf(m, 2, 1, 0x1000);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), 0);
    sembuf(m, 2, -32767, 0x1000 | NOWAIT);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), -L_EAGAIN);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 14, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 15, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 2, m + 0x300, 0, 0), 0);
    CHECK_EQ(rd64(m + 0x300 + 64), 3);
    CHECK(rd64(m + 0x300 + 48) > 0);
    CHECK(rd64(m + 0x300 + 56) > 0);
    CHECK_EQ(sys(c, NR_semctl, 0, 0, 3, m + 0x400, 0, 0), id % 32768);
    const int32_t want[10] = { 65536, 256, 65536, 65536, 32000, 500, 500, 20, 32767, 32767 };
    for (int i = 0; i < 10; i++)
        CHECK_EQ(rd32(m + 0x400 + 4 * (uint64_t)i), want[i]);
    CHECK_EQ(sys(c, NR_semctl, 0, 0, 19, m + 0x400, 0, 0), id % 32768);
    CHECK_EQ(rd32(m + 0x400 + 28), 1);
    CHECK_EQ(rd32(m + 0x400 + 36), 3);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)(id % 32768), 0, 18, m + 0x300, 0, 0), id);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)(id % 32768), 0, 20, m + 0x300, 0, 0), id);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 99, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semctl, ~0ull, 0, 12, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 0, 0, 0, 0), -L_EINVAL);
    drop_dir();
}

TEST(a_semaphore_wait_is_woken_by_another_process)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    int64_t id = sys(c, NR_semget, 0, 1, 0600, 0, 0, 0);
    CHECK(id >= 0);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        bool waiting = false;
        for (int i = 0; i < 10000 && !waiting; i++) {
            waiting = sys(c, NR_semctl, (uint64_t)id, 0, 14, 0, 0, 0) == 1;
            if (!waiting)
                rl_sleep_ns(1000000);
        }
        sembuf(m + 0x100, 0, 2, 0);
        _exit(waiting && sys(c, NR_semop, (uint64_t)id, m + 0x100, 1, 0, 0, 0) == 0 ? 0 : 1);
    }
    CHECK(pid > 0);
    sembuf(m, 0, -2, 0);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), 0);
    CHECK_EQ(wait_child(c, pid, m + 0x800), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 12, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 14, 0, 0, 0), 0);
    sys(c, NR_semctl, (uint64_t)id, 0, 0, 0, 0, 0);
    drop_dir();
}

TEST(sem_undo_is_applied_when_the_other_process_is_killed)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    int64_t id = sys(c, NR_semget, 0, 2, 0600, 0, 0, 0);
    CHECK(id >= 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 16, 5, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 1, 16, 1, 0, 0), 0);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        sembuf(m, 0, -5, 0x1000);
        sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0);
        sembuf(m, 1, 0, 0);
        sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0);
        _exit(3);
    }
    CHECK(pid > 0);
    bool waiting = false;
    for (int i = 0; i < 10000 && !waiting; i++) {
        waiting = sys(c, NR_semctl, (uint64_t)id, 1, 15, 0, 0, 0) == 1;
        if (!waiting)
            rl_sleep_ns(1000000);
    }
    CHECK(waiting);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 12, 0, 0, 0), 0);
    CHECK_EQ(hio_kill((int32_t)pid, L_SIGKILL), 0);
    CHECK_EQ(wait_child(c, pid, m + 0x800), L_SIGKILL);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 12, 0, 0, 0), 5);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 11, 0, 0, 0), (int32_t)pid);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 1, 15, 0, 0, 0), 0);
    sembuf(m, 0, -1, 0x1000);
    CHECK_EQ(sys(c, NR_semop, (uint64_t)id, m, 1, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_semctl, (uint64_t)id, 0, 16, 3, 0, 0), 0);
    sys(c, NR_semctl, (uint64_t)id, 0, 0, 0, 0, 0);
    drop_dir();
}

TEST(shared_memory_attaches_report_and_remove_segments_as_the_kernel_does)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    const int32_t key = 0x52490030;
    CHECK_EQ(sys(c, NR_shmget, 0, 0, 0600, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmget, key, 4096, 0600, 0, 0, 0), -L_ENOENT);
    int64_t id = sys(c, NR_shmget, key, 5000, CREAT | 0600, 0, 0, 0);
    CHECK(id >= 0);
    CHECK_EQ(sys(c, NR_shmget, key, 9000, 0600, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmget, key, 10, 0600, 0, 0, 0), id);
    CHECK_EQ(sys(c, NR_shmget, key, 10, CREAT | EXCL | 0600, 0, 0, 0), -L_EEXIST);
    int64_t a = sys(c, NR_shmat, (uint64_t)id, 0, 0, 0, 0, 0);
    CHECK(a > 0 && (a & 4095) == 0);
    at((uint64_t)a)[0] = 'x';
    int64_t b = sys(c, NR_shmat, (uint64_t)id, 0, 010000, 0, 0, 0);
    CHECK(b > 0 && b != a);
    CHECK_EQ(at((uint64_t)b)[0], 'x');
    CHECK_EQ(rl_vm_query(&lx.vm, (uint64_t)b).perm & RL_VM_W, 0u);
    CHECK(rl_vm_query(&lx.vm, (uint64_t)a).perm & RL_VM_W);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 48), 5000);
    CHECK_EQ(rd64(m + 88), 2);
    CHECK_EQ(rd32(m + 80), hio_pid());
    CHECK_EQ(rd32(m + 84), hio_pid());
    CHECK(rd64(m + 56) > 0);
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)id, (uint64_t)a + 1, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)id, 0, 040000, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)id, (uint64_t)a, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)id, (uint64_t)a, 040000, 0, 0, 0), a);
    CHECK_EQ(at((uint64_t)a)[0], 'x');
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)id, (uint64_t)a + 100, 020000 | 040000, 0, 0, 0), a);
    CHECK_EQ(sys(c, NR_shmat, ~0ull, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)id + 32768, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmdt, (uint64_t)a + 1, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmdt, m, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 88), 2);
    CHECK_EQ(sys(c, NR_shmdt, (uint64_t)b, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_shmdt, (uint64_t)b, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(at((uint64_t)a)[0], 'x');
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)id, (uint64_t)b, 010000, 0, 0, 0), b);
    CHECK_EQ(at((uint64_t)b)[0], 'x');
    CHECK_EQ(sys(c, NR_munmap, (uint64_t)b, 5000, 0, 0, 0, 0), 0);
    CHECK_EQ(at((uint64_t)a)[0], 'x');
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 11, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd32(m + 20), 02600);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 12, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd32(m), 0);
    CHECK_EQ(rd32(m + 20), 01600);
    CHECK_EQ(sys(c, NR_shmget, key, 10, 0600, 0, 0, 0), -L_ENOENT);
    int64_t c2 = sys(c, NR_shmat, (uint64_t)id, 0, 0, 0, 0, 0);
    CHECK(c2 > 0);
    CHECK_EQ(sys(c, NR_shmdt, (uint64_t)c2, 0, 0, 0, 0, 0), 0);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        at((uint64_t)a)[1] = 'y';
        _exit(0);
    }
    CHECK(pid > 0);
    CHECK_EQ(wait_child(c, pid, m + 0x800), 0);
    CHECK_EQ(at((uint64_t)a)[1], 'y');
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 88), 1);
    CHECK_EQ(sys(c, NR_shmdt, (uint64_t)a, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmctl, 0, 3, m, 0, 0, 0), 0);
    CHECK_EQ((uint64_t)rd64(m), 0xfffffffffeffffffull);
    CHECK_EQ(rd64(m + 8), 1);
    CHECK_EQ(rd64(m + 16), 256);
    CHECK_EQ(rd64(m + 24), 256);
    CHECK_EQ(sys(c, NR_shmctl, 0, 99, m, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_shmctl, 0, 3 | 0x100, m, 0, 0, 0), -L_EINVAL);
    int64_t ro = sys(c, NR_shmget, 0, 4096, 0400, 0, 0, 0);
    CHECK_EQ(sys(c, NR_shmat, (uint64_t)ro, 0, 0, 0, 0, 0), -L_EACCES);
    int64_t r = sys(c, NR_shmat, (uint64_t)ro, 0, 010000, 0, 0, 0);
    CHECK(r > 0);
    CHECK_EQ(sys(c, NR_munmap, (uint64_t)r, L_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)ro, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 88), 0);
    sys(c, NR_shmctl, (uint64_t)ro, 0, 0, 0, 0, 0);
    drop_dir();
}

#if defined(__linux__) && defined(SYS_fcntl) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ && __SIZEOF_LONG__ == 8
TEST(shmat_refuses_an_unpinned_backing_before_replacing_an_existing_mapping)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    int64_t id = sys(c, NR_shmget, 0, L_PAGE, 0600, 0, 0, 0);
    CHECK(id >= 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        struct sock_filter filter[] = {
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_fcntl, 0, 3),
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1])),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, F_DUPFD_CLOEXEC, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EMFILE),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };
        struct sock_fprog prog_filter = { sizeof filter / sizeof *filter, filter };
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog_filter))
            _exit(1);
        if (sys(c, NR_shmat, (uint64_t)id, 0, 0, 0, 0, 0) != -L_EMFILE)
            _exit(2);
        at(m)[0] = 73;
        if (sys(c, NR_shmat, (uint64_t)id, m, 040000, 0, 0, 0) != -L_EMFILE)
            _exit(3);
        _exit(lx_mapped(m, L_PAGE) && at(m)[0] == 73 ? 0 : 4);
    }
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 88), 0);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 0, 0, 0, 0, 0), 0);
    drop_dir();
}
#endif

TEST(mseal_keeps_a_shared_memory_fragment_and_its_attachment_on_shmdt)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    int64_t id = sys(c, NR_shmget, 0, 2 * L_PAGE, 0600, 0, 0, 0);
    CHECK(id >= 0);
    int64_t mapping = sys(c, NR_shmat, (uint64_t)id, 0, 0, 0, 0, 0);
    CHECK(mapping > 0);
    uint64_t a = (uint64_t)mapping;
    at(a + L_PAGE)[0] = 42;
    CHECK_EQ(sys(c, 462, a + L_PAGE, L_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_shmdt, a, 0, 0, 0, 0, 0), 0);
    CHECK(!lx_mapped(a, L_PAGE));
    CHECK(lx_mapped(a + L_PAGE, L_PAGE));
    CHECK_EQ(at(a + L_PAGE)[0], 42);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 2, m, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 88), 1);
    CHECK_EQ(sys(c, NR_shmctl, (uint64_t)id, 0, 0, 0, 0, 0), 0);
    drop_dir();
}

/** @brief Opens POSIX queue name (written at m) with flags and attributes at attr (0 for none). */
static int64_t mq_open_at(rl_ctx *c, uint64_t m, const char *name, uint32_t flags, uint64_t attr)
{
    strcpy((char *)at(m), name);
    return sys(c, NR_mq_open, m, flags, 0600, attr, 0, 0);
}

TEST(posix_queues_check_names_limits_and_order_messages_by_priority)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    const uint64_t attr = m + 0x100, nm = m + 0x200, buf = m + 0x1000;
    int64_t a4[8] = { 0, 4, 64, 0, 0, 0, 0, 0 };
    memcpy(at(attr), a4, sizeof a4);
    CHECK_EQ(mq_open_at(c, nm, "q1", L_O_RDWR, 0), -L_ENOENT);
    CHECK_EQ(mq_open_at(c, nm, "/x", L_O_RDWR | L_O_CREAT, 0), -L_EACCES);
    CHECK_EQ(mq_open_at(c, nm, "a/b", L_O_RDWR | L_O_CREAT, 0), -L_EACCES);
    CHECK_EQ(mq_open_at(c, nm, "", L_O_RDWR | L_O_CREAT, 0), -L_ENOENT);
    CHECK_EQ(mq_open_at(c, nm, ".", L_O_RDWR | L_O_CREAT, 0), -L_EACCES);
    CHECK_EQ(mq_open_at(c, nm, "..", L_O_RDWR | L_O_CREAT, 0), -L_EACCES);
    char longn[300];
    memset(longn, 'n', 256);
    longn[256] = 0;
    CHECK_EQ(mq_open_at(c, nm, longn, L_O_RDWR | L_O_CREAT, 0), -L_ENAMETOOLONG);
    CHECK_EQ(sys(c, NR_mq_open, 8, L_O_RDWR | L_O_CREAT, 0600, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(mq_open_at(c, nm, "q1", L_O_RDWR | L_O_CREAT, 8), -L_EFAULT);
    int64_t bad[8] = { 0, 0, 64, 0, 0, 0, 0, 0 };
    memcpy(at(m + 0x180), bad, sizeof bad);
    CHECK_EQ(mq_open_at(c, nm, "q1", L_O_RDWR | L_O_CREAT, m + 0x180), -L_EINVAL);
    bad[1] = 11;
    memcpy(at(m + 0x180), bad, sizeof bad);
    CHECK_EQ(mq_open_at(c, nm, "q1", L_O_RDWR | L_O_CREAT, m + 0x180), -L_EINVAL);
    bad[1] = 4;
    bad[2] = 8193;
    memcpy(at(m + 0x180), bad, sizeof bad);
    CHECK_EQ(mq_open_at(c, nm, "q1", L_O_RDWR | L_O_CREAT, m + 0x180), -L_EINVAL);
    int64_t fd = mq_open_at(c, nm, "q1", L_O_RDWR | L_O_CREAT | L_O_EXCL, attr);
    CHECK(fd >= 0);
    CHECK(lx.fds[fd].cloexec);
    CHECK_EQ(mq_open_at(c, nm, "q1", L_O_RDWR | L_O_CREAT | L_O_EXCL, attr), -L_EEXIST);
    CHECK_EQ(mq_open_at(c, nm, "q1", 3, 0), -L_EINVAL);
    int64_t wo = mq_open_at(c, nm, "q1", L_O_WRONLY, 0);
    int64_t ro = mq_open_at(c, nm, "q1", L_O_RDONLY | L_O_NONBLOCK, 0);
    CHECK(wo >= 0 && ro >= 0);
    CHECK_EQ(sys(c, NR_mq_getsetattr, (uint64_t)fd, 0, m + 0x300, 0, 0, 0), 0);
    CHECK(rd64(m + 0x300) == 0 && rd64(m + 0x308) == 4 && rd64(m + 0x310) == 64 && rd64(m + 0x318) == 0);
    CHECK_EQ(sys(c, NR_mq_getsetattr, (uint64_t)ro, 0, m + 0x300, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 0x300), L_O_NONBLOCK);
    int64_t nw[8] = { L_O_NONBLOCK | L_O_APPEND, 0, 0, 0, 0, 0, 0, 0 };
    memcpy(at(m + 0x380), nw, sizeof nw);
    CHECK_EQ(sys(c, NR_mq_getsetattr, (uint64_t)fd, m + 0x380, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mq_getsetattr, 0, 0, m + 0x300, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_mq_getsetattr, 999, 0, m + 0x300, 0, 0, 0), -L_EBADF);
    int h = lx_host_fd((int)fd);
    CHECK_EQ(hio_poll(h, L_POLLIN | L_POLLOUT, 0), L_POLLOUT);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 32768, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 65, 0, 0, 0), -L_EMSGSIZE);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)ro, buf, 1, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_mq_timedsend, 0, buf, 1, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, 8, 1, 0, 0, 0), -L_EFAULT);
    wr64(m + 0x400, 0);
    wr64(m + 0x408, 1000000000);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 0, m + 0x400, 0), -L_EINVAL);
    memcpy(at(buf), "a", 1);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 1, 0, 0), 0);
    memcpy(at(buf), "bb", 2);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 2, 5, 0, 0), 0);
    memcpy(at(buf), "ccc", 3);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 3, 1, 0, 0), 0);
    CHECK_EQ(hio_poll(h, L_POLLIN | L_POLLOUT, 0), L_POLLIN | L_POLLOUT);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 0, 0, 0, 0), 0);
    CHECK_EQ(hio_poll(h, L_POLLIN | L_POLLOUT, 0), L_POLLIN);
    CHECK_EQ(hio_poll(lx_host_fd((int)ro), L_POLLIN | L_POLLOUT, 0), L_POLLIN);
    int64_t now = hio_realtime_ns() + 10000000;
    wr64(m + 0x400, now / 1000000000);
    wr64(m + 0x408, now % 1000000000);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 0, m + 0x400, 0), -L_ETIMEDOUT);
    wr64(m + 0x400, 0);
    wr64(m + 0x408, 0);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 0, m + 0x400, 0), -L_ETIMEDOUT);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 63, m + 0x500, 0, 0), -L_EMSGSIZE);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)wo, buf, 64, m + 0x500, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 64, m + 0x500, 0, 0), 2);
    CHECK_EQ(rd32(m + 0x500), 5);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 64, m + 0x500, 0, 0), 1);
    CHECK_EQ(rd32(m + 0x500), 1);
    CHECK_EQ(at(buf)[0], 'a');
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 64, m + 0x500, 0, 0), 3);
    CHECK_EQ(at(buf)[0], 'c');
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 64, 0, 0, 0), 0);
    CHECK_EQ(hio_poll(h, L_POLLIN | L_POLLOUT, 0), L_POLLOUT);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)ro, buf, 64, m + 0x500, 0, 0), -L_EAGAIN);
    now = hio_realtime_ns() + 10000000;
    wr64(m + 0x400, now / 1000000000);
    wr64(m + 0x408, now % 1000000000);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 64, m + 0x500, m + 0x400, 0), -L_ETIMEDOUT);
    nw[0] = L_O_NONBLOCK;
    memcpy(at(m + 0x380), nw, sizeof nw);
    CHECK_EQ(sys(c, NR_mq_getsetattr, (uint64_t)fd, m + 0x380, m + 0x300, 0, 0, 0), 0);
    CHECK_EQ(rd64(m + 0x300), 0);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 64, m + 0x500, 0, 0), -L_EAGAIN);
    int64_t dup = sys(c, NR_dup, (uint64_t)fd, 0, 0, 0, 0, 0);
    CHECK(dup >= 0);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)dup, buf, 1, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 64, 0, 0, 0), 1);
    strcpy((char *)at(nm), "q1");
    CHECK_EQ(sys(c, NR_mq_unlink, nm, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_unlink, nm, 0, 0, 0, 0, 0), -L_ENOENT);
    strcpy((char *)at(nm), "a/b");
    CHECK_EQ(sys(c, NR_mq_unlink, nm, 0, 0, 0, 0, 0), -L_EACCES);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 0, 0, 0), 0);
    CHECK_EQ(mq_open_at(c, nm, "q1", L_O_RDWR, 0), -L_ENOENT);
    sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0);
    sys(c, NR_close, (uint64_t)dup, 0, 0, 0, 0, 0);
    sys(c, NR_close, (uint64_t)wo, 0, 0, 0, 0, 0);
    sys(c, NR_close, (uint64_t)ro, 0, 0, 0, 0, 0);
    drop_dir();
}

TEST(posix_queues_charge_rlimit_msgqueue_as_the_kernel_counts_it)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    lx.rlim[12][0] = lx.rlim[12][1] = 819200;
    int made = 0;
    int64_t last = 0;
    for (int i = 0; i < 12; i++) {
        char n[32];
        snprintf(n, sizeof n, "r%d", i);
        int64_t r = mq_open_at(c, m, n, L_O_RDWR | L_O_CREAT, 0);
        if (r >= 0)
            made++;
        else
            last = r;
    }
    CHECK_EQ(made, 9);
    CHECK_EQ(last, -L_EMFILE);
    drop_dir();
}

/** @brief A struct sigevent at a. */
static void sigevent(uint64_t a, uint64_t value, int32_t signo, int32_t notify)
{
    memset(at(a), 0, 64);
    memcpy(at(a), &value, 8);
    memcpy(at(a + 8), &signo, 4);
    memcpy(at(a + 12), &notify, 4);
}

TEST(mq_charge_follows_creator_real_uid_not_file_owner_or_effective_uid)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c), attr = m + 256;
    wr64(attr + 8, 1);
    wr64(attr + 16, 32);
    lx.rlim[12][0] = 128;
    lx_cred *cr = lx_cred_cur();
    cr->uid = 100;
    cr->fsuid = 101;
    int64_t fd = mq_open_at(c, m, "charge", L_O_CREAT | L_O_RDWR, attr);
    CHECK(fd >= 0);
    cr->fsuid = cr->euid = 102;
    CHECK_EQ(mq_open_at(c, m, "second", L_O_CREAT | L_O_RDWR, attr), -L_EMFILE);
    cr->uid = 103;
    CHECK(mq_open_at(c, m, "other", L_O_CREAT | L_O_RDWR, attr) >= 0);
    drop_dir();
}

TEST(mq_charge_lasts_until_the_final_duplicate_of_an_unlinked_queue_closes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c), attr = m + 256;
    wr64(attr + 8, 1);
    wr64(attr + 16, 32);
    lx.rlim[12][0] = 128;
    int64_t fd = mq_open_at(c, m, "charge", L_O_CREAT | L_O_RDWR, attr);
    CHECK(fd >= 0);
    int64_t copy = sys(c, NR_dup, (uint64_t)fd, 0, 0, 0, 0, 0);
    CHECK(copy >= 0);
    CHECK_EQ(sys(c, NR_mq_unlink, m, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(mq_open_at(c, m, "second", L_O_CREAT | L_O_RDWR, attr), -L_EMFILE);
    CHECK_EQ(sys(c, NR_close, (uint64_t)copy, 0, 0, 0, 0, 0), 0);
    CHECK(mq_open_at(c, m, "second", L_O_CREAT | L_O_RDWR, attr) >= 0);
    drop_dir();
}

typedef struct mq_pin {
    rl_ctx *ctx;
    uint64_t fd;
    int ready[2], resume[2];
    int64_t result;
} mq_pin;

static int64_t hold_queue(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    mq_pin *pin = (mq_pin *)(uintptr_t)a[0];
    lx_fd *file = lx_io_fd((int)pin->fd);
    char byte = 0;
    if (write(pin->ready[1], &byte, 1) != 1 || read(pin->resume[0], &byte, 1) != 1)
        return -L_EIO;
    l_stat st;
    return file ? hio_fstat(file->host, &st) : -L_EBADF;
}

static void *pin_queue(void *arg)
{
    mq_pin *pin = arg;
    pin->result = lx_io_call(hold_queue, pin->ctx, rl_mem_base(), (uint64_t[6]){ (uintptr_t)pin });
    return NULL;
}

TEST(mq_final_unpin_releases_messages_before_another_open)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c), buf = m + 512;
    int64_t fd = mq_open_at(c, m, "held", L_O_CREAT | L_O_RDWR, 0);
    CHECK(fd >= 0);
    CHECK_EQ(sys(c, NR_mq_unlink, m, 0, 0, 0, 0, 0), 0);
    int64_t next = mq_open_at(c, m, "next", L_O_CREAT | L_O_RDWR, 0);
    CHECK(next >= 0);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 128, 0, 0, 0), 0);
    int64_t err;
    CHECK(ns_lock(&err) != NULL);
    for (unsigned bytes = NS_HEAP_BYTES / 2; bytes >= 16; bytes /= 2)
        while (ns_alloc(bytes)) {
        }
    ns_unlock();
    mq_pin pin = { .ctx = c, .fd = (uint64_t)fd };
    CHECK_EQ(pipe(pin.ready), 0);
    CHECK_EQ(pipe(pin.resume), 0);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, pin_queue, &pin), 0);
    char byte;
    CHECK_EQ(read(pin.ready[0], &byte, 1), 1);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    int64_t during = sys(c, NR_mq_timedsend, (uint64_t)next, buf, 128, 0, 0, 0);
    CHECK_EQ(write(pin.resume[1], &byte, 1), 1);
    CHECK_EQ(pthread_join(th, NULL), 0);
    for (int i = 0; i < 2; i++) {
        close(pin.ready[i]);
        close(pin.resume[i]);
    }
    CHECK_EQ(pin.result, 0);
    CHECK_EQ(during, -L_ENOMEM);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)next, buf, 128, 0, 0, 0), 0);
    drop_dir();
}

TEST(mq_close_duplicate_deregisters_only_the_matching_queue)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c), ev = m + 256;
    sigevent(ev, 0, 0, 1);
    int64_t fd = mq_open_at(c, m, "notify", L_O_CREAT | L_O_RDWR, 0);
    int64_t other = mq_open_at(c, m, "other", L_O_CREAT | L_O_RDWR, 0);
    CHECK(fd >= 0 && other >= 0);
    int64_t copy = sys(c, NR_dup, (uint64_t)fd, 0, 0, 0, 0, 0);
    CHECK(copy >= 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, (uint64_t)other, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)copy, ev, 0, 0, 0, 0), -L_EBUSY);
    CHECK_EQ(sys(c, NR_close, (uint64_t)copy, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    drop_dir();
}

/** @brief Waits up to 5 s for signal sig to be pending and takes it: its siginfo. */
static int take(int sig, uint8_t info[L_SIGINFO_BYTES])
{
    for (int i = 0; i < 5000; i++) {
        int got = lx_signal_take_info(1ull << (sig - 1), info);
        if (got)
            return got;
        rl_sleep_ns(1000000);
    }
    return 0;
}

TEST(mq_notify_signals_once_with_si_mesgq_and_refuses_a_second_registration)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    lx_cur()->blocked |= 1ull << (L_SIGUSR1 - 1);
    int64_t fd = mq_open_at(c, m, "n1", L_O_RDWR | L_O_CREAT, 0);
    int64_t wo = mq_open_at(c, m, "n1", L_O_WRONLY, 0);
    CHECK(fd >= 0 && wo >= 0);
    const uint64_t ev = m + 0x100, buf = m + 0x1000;
    sigevent(ev, 0, L_SIGUSR1, 7);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), -L_EINVAL);
    sigevent(ev, 0, 65, 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), -L_EINVAL);
    sigevent(ev, 4242, L_SIGUSR1, 0);
    CHECK_EQ(sys(c, NR_mq_notify, 0, ev, 0, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, 8, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), -L_EBUSY);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)wo, ev, 0, 0, 0, 0), -L_EBUSY);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 0, 0, 0), 0);
    uint8_t info[L_SIGINFO_BYTES];
    CHECK_EQ(take(L_SIGUSR1, info), L_SIGUSR1);
    int32_t code, pid;
    uint64_t value;
    memcpy(&code, info + 8, 4);
    memcpy(&pid, info + 16, 4);
    memcpy(&value, info + 24, 8);
    CHECK_EQ(code, -3);
    CHECK_EQ(pid, hio_pid());
    CHECK_EQ(value, 4242);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 0, 0, 0), 0);
    sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 8192, 0, 0, 0);
    sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 8192, 0, 0, 0);
    CHECK_EQ(sys(c, NR_mq_timedsend, (uint64_t)fd, buf, 1, 0, 0, 0), 0);
    CHECK_EQ(lx_signal_take_info(1ull << (L_SIGUSR1 - 1), info), 0);
    sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 8192, 0, 0, 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    uint8_t cookie[32] = { 0 };
    memcpy(at(m + 0x200), cookie, 32);
    sigevent(ev, m + 0x200, 0, 2);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), -L_ENOTSOCK);
    sigevent(ev, m + 0x200, 999, 2);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), -L_EBADF);
    sigevent(ev, 8, 0, 2);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), -L_EFAULT);
    sigevent(ev, 0, 0, 1);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), -L_EBUSY);
    lx_cur()->blocked &= ~(1ull << (L_SIGUSR1 - 1));
    drop_dir();
}

TEST(a_posix_queue_carries_messages_and_notifications_between_processes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t m = scratch(c);
    lx_cur()->blocked |= 1ull << (L_SIGUSR2 - 1);
    int64_t fd = mq_open_at(c, m, "x1", L_O_RDWR | L_O_CREAT, 0);
    CHECK(fd >= 0);
    const uint64_t ev = m + 0x100, buf = m + 0x1000;
    sigevent(ev, 77, L_SIGUSR2, 0);
    CHECK_EQ(sys(c, NR_mq_notify, (uint64_t)fd, ev, 0, 0, 0, 0), 0);
    int64_t pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        memcpy(at(m + 0x800), "kid", 3);
        _exit(sys(c, NR_mq_timedsend, (uint64_t)fd, m + 0x800, 3, 3, 0, 0) == 0 ? 0 : 1);
    }
    CHECK(pid > 0);
    uint8_t info[L_SIGINFO_BYTES];
    CHECK_EQ(take(L_SIGUSR2, info), L_SIGUSR2);
    int32_t code, from;
    uint64_t value;
    memcpy(&code, info + 8, 4);
    memcpy(&from, info + 16, 4);
    memcpy(&value, info + 24, 8);
    CHECK_EQ(code, -3);
    CHECK_EQ(from, (int32_t)pid);
    CHECK_EQ(value, 77);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 8192, m + 0x500, 0, 0), 3);
    CHECK_EQ(rd32(m + 0x500), 3);
    CHECK(memcmp(at(buf), "kid", 3) == 0);
    CHECK_EQ(wait_child(c, pid, m + 0x900), 0);
    pid = sys(c, NR_clone, L_SIGCHLD, 0, 0, 0, 0, 0);
    if (pid == 0) {
        memcpy(at(m + 0x800), "two", 3);
        _exit(sys(c, NR_mq_timedsend, (uint64_t)fd, m + 0x800, 3, 9, 0, 0) == 0 ? 0 : 1);
    }
    CHECK(pid > 0);
    CHECK_EQ(sys(c, NR_mq_timedreceive, (uint64_t)fd, buf, 8192, m + 0x500, 0, 0), 3);
    CHECK_EQ(rd32(m + 0x500), 9);
    CHECK_EQ(wait_child(c, pid, m + 0x900), 0);
    lx_cur()->blocked &= ~(1ull << (L_SIGUSR2 - 1));
    drop_dir();
}
#endif
