/**
 * @file test_ns.c
 * @brief unshare, setns, kcmp and bpf through rl_svc as an aarch64 guest
 * reaches them, against what the Linux kernel returns as an ordinary user
 * and as the root of a user namespace (oracle ns, priv2, bpf2).
 */
#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_fs.h"
#include "sys_proc.h"

#include <string.h>

static const rl_linux_segment ns_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t ns_image[2 * L_PAGE];
static const uint8_t ns_image_id[32] = { 0 };
static const rl_linux_module ns_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = ns_image,
        .file_size = sizeof ns_image,
        .segments = ns_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program ns_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = ns_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = ns_image_id,
};
static char *ns_args[] = { "prog" };

static rl_ctx *ns_boot(void)
{
    memset(ns_image, 0, sizeof ns_image);
    rl_ctx *c = NULL;
    return lx_start(&ns_prog, 1, ns_args, &c) == 0 ? c : NULL;
}

static int64_t ns_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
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

enum { NM = 0x401000, PATH = NM, SLOT = NM + 0x100, ATTR = NM + 0x200 };

enum {
    NEWTIME = 0x80,
    NEWNS = 0x20000,
    NEWCGROUP = 0x02000000,
    NEWUTS = 0x04000000,
    NEWIPC = 0x08000000,
    NEWUSER = 0x10000000,
    NEWPID = 0x20000000,
    NEWNET = 0x40000000,
};

static int64_t ns_sys5(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    c->x[4] = a4;
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[5] = 0;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

static void seed(bool root)
{
    uint32_t id = root ? 0 : 1000;
    lx_cred_seed((const uint32_t[3]){ id, id, id }, (const uint32_t[3]){ id, id, id }, (const uint32_t[1]){ id }, 1, root);
}

static int64_t open_path(rl_ctx *c, const char *p)
{
    memset(rl_mem_base() + PATH, 0, 0x100);
    memcpy(rl_mem_base() + PATH, p, strlen(p));
    return ns_sys(c, NR_openat, (uint64_t)-100, PATH, 0, 0);
}

TEST(unshare_takes_what_one_thread_can_and_a_guest_root_a_uts_and_a_mount_namespace)
{
    rl_ctx *c = ns_boot();
    CHECK(c != NULL);
    for (int r = 0; r < 2; r++) {
        seed(r == 1);
        CHECK_EQ(ns_sys(c, NR_unshare, 0, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_FILES, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_FS, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_SYSVSEM, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_VM, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_SIGHAND, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_THREAD, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWUTS, 0, 0, 0), r ? 0 : -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWNS, 0, 0, 0), r ? 0 : -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWPID, 0, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWNET, 0, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWIPC, 0, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWCGROUP, 0, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWTIME, 0, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, NEWUSER, 0, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_unshare, 0x1, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_SETTLS, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_VFORK, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(ns_sys(c, NR_unshare, 1ull << 40, 0, 0, 0), -L_EINVAL);
    }
    lx_thread other;
    memset(&other, 0, sizeof other);
    other.tid = lx_cur()->tid + 3;
    lx_mutex_lock(&lx_big);
    other.next = lx.threads;
    lx.threads = &other;
    lx.live++;
    lx_mutex_unlock(&lx_big);
    CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_THREAD, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_VM, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(ns_sys(c, NR_unshare, NEWUSER, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(ns_sys(c, NR_unshare, L_CLONE_SYSVSEM | NEWUTS, 0, 0, 0), 0);
    lx_mutex_lock(&lx_big);
    lx.threads = other.next;
    lx.live--;
    lx_mutex_unlock(&lx_big);
    seed(false);
}

TEST(setns_checks_the_descriptor_then_its_type_then_the_callers_capability)
{
    rl_ctx *c = ns_boot();
    CHECK(c != NULL);
    seed(false);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)-1, 0, 0, 0), -L_EBADF);
    CHECK_EQ(ns_sys(c, NR_setns, 99, 0, 0, 0), -L_EBADF);
    int64_t null = open_path(c, "/dev/null");
    CHECK(null >= 0);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)null, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)null, NEWUTS, 0, 0), -L_EINVAL);
    int64_t pfd = ns_sys(c, NR_pidfd_open, (uint64_t)lx.pid, 0, 0, 0);
    CHECK(pfd >= 0);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)pfd, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)pfd, 0x1, 0, 0), -L_EINVAL);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)pfd, NEWUTS, 0, 0), -L_EPERM);
    seed(true);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)pfd, NEWUTS | NEWNET, 0, 0), 0);
    CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)pfd, NEWUSER, 0, 0), -L_EINVAL);
#if defined(__linux__)
    int64_t uts = open_path(c, "/proc/self/ns/uts");
    if (uts >= 0) {
        seed(false);
        CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)uts, 0, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)uts, NEWUTS, 0, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)uts, NEWNET, 0, 0), -L_EINVAL);
        CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)uts, 0x1, 0, 0), -L_EINVAL);
        seed(true);
        CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)uts, 0, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_setns, (uint64_t)uts, NEWUTS, 0, 0), 0);
        CHECK_EQ(ns_sys(c, NR_close, (uint64_t)uts, 0, 0, 0), 0);
    }
#endif
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)pfd, 0, 0, 0), 0);
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)null, 0, 0, 0), 0);
    seed(false);
}

TEST(kcmp_finds_both_processes_then_compares_what_they_share)
{
    rl_ctx *c = ns_boot();
    CHECK(c != NULL);
    int32_t me = lx.pid;
    int64_t a = open_path(c, "/dev/null");
    int64_t b = ns_sys(c, NR_dup, (uint64_t)a, 0, 0, 0);
    int64_t other = open_path(c, "/dev/null");
    CHECK(a >= 0 && b >= 0 && other >= 0);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 0, (uint64_t)a, (uint64_t)a), 0);
#if defined(__linux__)
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 0, (uint64_t)a, (uint64_t)b), 0);
#endif
    int64_t d1 = ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 0, (uint64_t)a, (uint64_t)other);
    int64_t d2 = ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 0, (uint64_t)other, (uint64_t)a);
    CHECK((d1 == 1 && d2 == 2) || (d1 == 2 && d2 == 1));
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 0, 99, 0), -L_EBADF);
    for (uint64_t t = 1; t <= 6; t++)
        CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, t, 0, 0), 0);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 99, 0, 0), -L_EINVAL);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, 0x7fff0000, 1, 0, 0), -L_ESRCH);
    CHECK_EQ(ns_sys5(c, NR_kcmp, 0, (uint64_t)me, 1, 0, 0), -L_ESRCH);
    int64_t pp = ns_sys(c, NR_getppid, 0, 0, 0, 0);
    int64_t v1 = ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)pp, 1, 0, 0);
    int64_t v2 = ns_sys5(c, NR_kcmp, (uint64_t)pp, (uint64_t)me, 1, 0, 0);
    CHECK((v1 == 1 && v2 == 2) || (v1 == 2 && v2 == 1) || (v1 == -L_EPERM && v2 == -L_EPERM));
    uint32_t slot[3] = { 0, 0, 0 };
    memcpy(rl_mem_base() + SLOT, slot, sizeof slot);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 7, (uint64_t)a, SLOT), -L_EINVAL);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 7, (uint64_t)a, 16), -L_EFAULT);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 7, 99, SLOT), -L_EBADF);
#if defined(__linux__)
    int64_t ep = ns_sys(c, NR_epoll_create1, 0, 0, 0, 0);
    CHECK(ep >= 0);
    CHECK_EQ(ns_sys(c, NR_pipe2, SLOT + 0x80, 0, 0, 0), 0);
    int32_t pr[2];
    memcpy(pr, rl_mem_base() + SLOT + 0x80, sizeof pr);
    uint64_t ev[2] = { 1, 0 };
    rl_vm_kernel_write(&lx.vm, SLOT + 0x40, ev, sizeof ev);
    CHECK_EQ(ns_sys(c, NR_epoll_ctl, (uint64_t)ep, 1, (uint64_t)pr[0], SLOT + 0x40), 0);
    slot[0] = (uint32_t)ep;
    slot[1] = (uint32_t)pr[0];
    memcpy(rl_mem_base() + SLOT, slot, sizeof slot);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 7, (uint64_t)pr[0], SLOT), 0);
    int64_t d3 = ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 7, (uint64_t)pr[1], SLOT);
    CHECK(d3 == 1 || d3 == 2);
    slot[1] = (uint32_t)pr[1];
    memcpy(rl_mem_base() + SLOT, slot, sizeof slot);
    CHECK_EQ(ns_sys5(c, NR_kcmp, (uint64_t)me, (uint64_t)me, 7, (uint64_t)pr[0], SLOT), -L_ENOENT);
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)ep, 0, 0, 0), 0);
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)pr[0], 0, 0, 0), 0);
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)pr[1], 0, 0, 0), 0);
#endif
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)a, 0, 0, 0), 0);
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)b, 0, 0, 0), 0);
    CHECK_EQ(ns_sys(c, NR_close, (uint64_t)other, 0, 0, 0), 0);
}

TEST(bpf_runs_the_kernels_generic_checks_then_refuses_as_unprivileged_bpf_does)
{
    static const int8_t zero_answer[38] = {
        -22, -22, -22, -22, -22, -1, -22, -14, -22, -9, -22, -1, -1, -1, -1, -22, -1, -22, -1,
        -1,  -1,  -22, -22, -1,  -22, -22, -22, -22, -22, -22, -1, -1, -1, -22, -22, -22, -22, -22,
    };
    rl_ctx *c = ns_boot();
    CHECK(c != NULL);
    for (int r = 0; r < 2; r++) {
        seed(r == 1);
        memset(rl_mem_base() + ATTR, 0, 0x1000);
        for (int cmd = 0; cmd < 38; cmd++)
            CHECK_EQ(ns_sys(c, NR_bpf, (uint64_t)cmd, ATTR, 128, 0), (int64_t)zero_answer[cmd]);
        CHECK_EQ(ns_sys(c, NR_bpf, 38, ATTR, 128, 0), -L_EINVAL);
        CHECK_EQ(ns_sys(c, NR_bpf, 0x80000000u, ATTR, 128, 0), -L_EINVAL);
        CHECK_EQ(ns_sys(c, NR_bpf, 0, ATTR, 8192, 0), -L_E2BIG);
        rl_mem_base()[ATTR + 167] = 1;
        CHECK_EQ(ns_sys(c, NR_bpf, 1000, ATTR, 1024, 0), -L_EINVAL);
        rl_mem_base()[ATTR + 167] = 0;
        rl_mem_base()[ATTR + 168] = 1;
        CHECK_EQ(ns_sys(c, NR_bpf, 1000, ATTR, 1024, 0), -L_E2BIG);
        CHECK_EQ(ns_sys(c, NR_bpf, 0, ATTR, 288, 0), -L_E2BIG);
        rl_mem_base()[ATTR + 168] = 0;
        CHECK_EQ(ns_sys(c, NR_bpf, 0, 16, 8, 0), -L_EFAULT);
        rl_mem_base()[ATTR] = 1;
        CHECK_EQ(ns_sys(c, NR_bpf, 0, ATTR, 128, 0), -L_EPERM);
        CHECK_EQ(ns_sys(c, NR_bpf, 5, ATTR, 128, 0), -L_EPERM);
        rl_mem_base()[ATTR] = 0;
    }
    seed(false);
}
