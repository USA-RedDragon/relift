/**
 * @file test_prctl.c
 * @brief prctl(2) through rl_svc as an aarch64 guest reaches it, against
 * what the Linux kernel returns as an ordinary user and as the root of a
 * user namespace (oracle prctl): per-thread values, the capability and
 * securebits rules, and every option's argument checks.
 */
#include "arch.h"
#include "arm64.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_proc.h"

#include <string.h>

static const rl_linux_segment pr_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t pr_image[2 * L_PAGE];
static const uint8_t pr_image_id[32] = { 0 };
static const rl_linux_module pr_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = pr_image,
        .file_size = sizeof pr_image,
        .segments = pr_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program pr_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = pr_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = pr_image_id,
};
static char *pr_args[] = { "prog" };

static rl_ctx *pr_boot(void)
{
    memset(pr_image, 0, sizeof pr_image);
    rl_ctx *c = NULL;
    return lx_start(&pr_prog, 1, pr_args, &c) == 0 ? c : NULL;
}

enum { QM = 0x401000, V = QM, NAME = QM + 0x40, BUF = QM + 0x100 };

static int64_t pc(rl_ctx *c, uint64_t o, uint64_t a, uint64_t b, uint64_t d, uint64_t e)
{
    c->x[0] = o;
    c->x[1] = a;
    c->x[2] = b;
    c->x[3] = d;
    c->x[4] = e;
    c->x[5] = 0;
    c->x[8] = NR_prctl;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

static int32_t rd32(uint64_t a)
{
    int32_t v;
    memcpy(&v, rl_mem_base() + a, 4);
    return v;
}

static void seed(bool root)
{
    uint32_t id = root ? 0 : 1000;
    lx_cred_seed((const uint32_t[3]){ id, id, id }, (const uint32_t[3]){ id, id, id }, (const uint32_t[1]){ id }, 1, root);
}

TEST(prctl_keeps_the_threads_own_values_as_the_kernel_does)
{
    rl_ctx *c = pr_boot();
    CHECK(c != NULL);
    seed(false);
    memset(rl_mem_base() + V, 0xee, 8);
    CHECK_EQ(pc(c, 2, V, 0, 0, 0), 0);
    CHECK_EQ(rd32(V), 0);
    CHECK_EQ(pc(c, 2, 16, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(pc(c, 1, 65, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 1, (uint64_t)-1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 1, 10, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 2, V, 0, 0, 0), 0);
    CHECK_EQ(rd32(V), 10);
    CHECK_EQ(pc(c, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 13, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 14, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 14, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 15, 16, 0, 0, 0), -L_EFAULT);
    memcpy(rl_mem_base() + NAME, "abcdefghijklmnopqrst", 21);
    CHECK_EQ(pc(c, 15, NAME, 0, 0, 0), 0);
    memset(rl_mem_base() + BUF, 'x', 32);
    CHECK_EQ(pc(c, 16, BUF, 0, 0, 0), 0);
    CHECK(strcmp((const char *)rl_mem_base() + BUF, "abcdefghijklmno") == 0);
    CHECK_EQ(rl_mem_base()[BUF + 16], 'x');
    CHECK_EQ(pc(c, 16, 16, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(pc(c, 30, 0, 0, 0, 0), 50000);
    CHECK_EQ(pc(c, 29, 1000, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 30, 0, 0, 0, 0), 1000);
    CHECK_EQ(pc(c, 29, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 30, 0, 0, 0, 0), 50000);
    CHECK_EQ(pc(c, 31, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 32, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 34, 0, 0, 0, 0), 2);
    CHECK_EQ(pc(c, 33, 1, 1, 0, 0), 0);
    CHECK_EQ(pc(c, 34, 0, 0, 0, 0), 1);
    CHECK_EQ(pc(c, 33, 1, 2, 0, 0), 0);
    CHECK_EQ(pc(c, 34, 0, 0, 0, 0), 2);
    CHECK_EQ(pc(c, 33, 1, 3, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 33, 0, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 33, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 33, 2, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 33, 1, 1, 1, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 34, 1, 0, 0, 0), -L_EINVAL);
    memset(rl_mem_base() + V, 0xee, 8);
    CHECK_EQ(pc(c, 40, V, 0, 0, 0), 0);
    uint64_t tid_addr;
    memcpy(&tid_addr, rl_mem_base() + V, 8);
    CHECK_EQ(tid_addr, lx_cur()->clear_child_tid);
    CHECK_EQ(pc(c, 40, 16, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(pc(c, 52, 0, 0, 0, 0), 3);
    CHECK_EQ(pc(c, 52, 1, 0, 0, 0), -L_ENODEV);
    CHECK_EQ(pc(c, 52, 3, 0, 0, 0), -L_ENODEV);
    CHECK_EQ(pc(c, 52, 0, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 53, 0, 2, 0, 0), 0);
    CHECK_EQ(pc(c, 53, 0, 64, 0, 0), -L_ERANGE);
    CHECK_EQ(pc(c, 53, 9, 2, 0, 0), -L_ENODEV);
    CHECK_EQ(pc(c, 53, 0, 2, 1, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 53, 0, 4, 0, 0), 0);
    CHECK_EQ(pc(c, 52, 0, 0, 0, 0), 5);
    CHECK_EQ(pc(c, 53, 0, 8, 0, 0), 0);
    CHECK_EQ(pc(c, 53, 0, 2, 0, 0), -L_EPERM);
    CHECK_EQ(pc(c, 52, 0, 0, 0, 0), 9);
    memset(rl_mem_base() + V, 0xee, 8);
    CHECK_EQ(pc(c, 62, 0, 0, 0, V), 0);
    uint64_t cookie;
    memcpy(&cookie, rl_mem_base() + V, 8);
    CHECK_EQ(cookie, 0u);
    CHECK_EQ(pc(c, 62, 9, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 62, 1, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 62, 0, 0, 0, V), 0);
    memcpy(&cookie, rl_mem_base() + V, 8);
    CHECK(cookie != 0);
    CHECK_EQ(pc(c, 62, 0, 0, 1, V), -L_EINVAL);
    CHECK_EQ(pc(c, 62, 0, 0x7fff0000, 0, V), -L_ESRCH);
    CHECK_EQ(pc(c, 62, 1, 0, 0, V), -L_EINVAL);
    lx_thread other;
    memset(&other, 0, sizeof other);
    other.tid = lx_cur()->tid + 7;
    lx_px_clone(&other, lx_cur());
    CHECK_EQ(other.px.pdeathsig, 0);
    CHECK_EQ(other.px.slack_default, 0u);
    CHECK(other.px.comm_set && strcmp(other.px.comm, "abcdefghijklmno") == 0);
}

TEST(prctl_capability_options_follow_the_capability_and_securebits_rules)
{
    rl_ctx *c = pr_boot();
    CHECK(c != NULL);
    for (int r = 0; r < 2; r++) {
        seed(r == 1);
        CHECK_EQ(pc(c, 7, 0, 0, 0, 0), 0);
        CHECK_EQ(pc(c, 8, 2, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(pc(c, 8, 1, 0, 0, 0), 0);
        CHECK_EQ(pc(c, 7, 0, 0, 0, 0), 1);
        CHECK_EQ(pc(c, 8, 0, 0, 0, 0), 0);
        CHECK_EQ(pc(c, 23, 0, 0, 0, 0), 1);
        CHECK_EQ(pc(c, 23, 40, 0, 0, 0), 1);
        CHECK_EQ(pc(c, 23, 41, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(pc(c, 23, (uint64_t)-1, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(pc(c, 24, 41, 0, 0, 0), r ? -L_EINVAL : -L_EPERM);
        CHECK_EQ(pc(c, 24, 39, 0, 0, 0), r ? 0 : -L_EPERM);
        CHECK_EQ(pc(c, 23, 39, 0, 0, 0), r ? 0 : 1);
        CHECK_EQ(pc(c, 27, 0, 0, 0, 0), 0);
        CHECK_EQ(pc(c, 28, 0, 0, 0, 0), r ? 0 : -L_EPERM);
        CHECK_EQ(pc(c, 28, 0x10, 0, 0, 0), r ? 0 : -L_EPERM);
        CHECK_EQ(pc(c, 27, 0, 0, 0, 0), r ? 16 : 0);
        CHECK_EQ(pc(c, 7, 0, 0, 0, 0), r ? 1 : 0);
        CHECK_EQ(pc(c, 28, 0x1000, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pc(c, 28, 0, 0, 0, 0), r ? 0 : -L_EPERM);
        CHECK_EQ(pc(c, 47, 1, 0, 0, 0), 0);
        CHECK_EQ(pc(c, 47, 1, 41, 0, 0), -L_EINVAL);
        CHECK_EQ(pc(c, 47, 2, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pc(c, 47, 3, 0, 0, 0), 0);
        CHECK_EQ(pc(c, 47, 4, 0, 0, 0), 0);
        CHECK_EQ(pc(c, 47, 4, 1, 0, 0), -L_EINVAL);
        CHECK_EQ(pc(c, 47, 5, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(pc(c, 47, 1, 0, 1, 0), -L_EINVAL);
        CHECK_EQ(pc(c, 57, 1, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pc(c, 58, 0, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pc(c, 35, 15, V, 0, 0), 0);
        CHECK_EQ(rd32(V), 104);
        CHECK_EQ(pc(c, 35, 1, 0x400000, 0, 0), -L_EPERM);
        CHECK_EQ(pc(c, 35, 99, 0, 0, 0), -L_EPERM);
        CHECK_EQ(pc(c, 35, 14, 0, 104, 0), -L_EFAULT);
        CHECK_EQ(pc(c, 35, 1, 0x400000, 1, 0), -L_EINVAL);
    }
    lx_cred *cr = lx_cred_cur();
    cr->permitted |= 1ull << 12;
    cr->inheritable |= 1ull << 12;
    CHECK_EQ(pc(c, 47, 2, 12, 0, 0), 0);
    CHECK_EQ(pc(c, 47, 1, 12, 0, 0), 1);
    cr->securebits |= 1u << 6;
    CHECK_EQ(pc(c, 47, 2, 13, 0, 0), -L_EPERM);
    cr->securebits = 0x20;
    CHECK_EQ(pc(c, 8, 1, 0, 0, 0), -L_EPERM);
    cr->securebits = 0;
    seed(false);
}

TEST(prctl_process_options_check_their_arguments_like_the_kernel)
{
    rl_ctx *c = pr_boot();
    CHECK(c != NULL);
    CHECK_EQ(pc(c, 37, V, 0, 0, 0), 0);
    CHECK_EQ(rd32(V), 0);
    CHECK_EQ(pc(c, 36, 5, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 37, V, 0, 0, 0), 0);
    CHECK_EQ(rd32(V), 1);
    CHECK_EQ(pc(c, 37, 16, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(pc(c, 36, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 42, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 42, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 41, 1, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 42, 0, 0, 0, 0), 1);
    CHECK_EQ(pc(c, 41, 1, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 41, 1, 0, 1, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 41, 5, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 42, 0, 0, 0, 0), 1);
    CHECK_EQ(pc(c, 41, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 66, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 66, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 65, 4, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 65, 2, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 65, 1, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 68, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 67, 1, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 68, 0, 0, 0, 0), 1);
    CHECK_EQ(pc(c, 67, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 77, 2, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 77, 1, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 77, 2, 0, 0, 0), 1);
    CHECK(lx_timer_restore_ids());
    CHECK_EQ(pc(c, 77, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 77, 3, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 77, 2, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 78, 2, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 78, 1, 16, 0, 0), 0);
    CHECK_EQ(pc(c, 78, 2, 0, 0, 0), 16);
    CHECK_EQ(pc(c, 78, 1, 3, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 78, 1, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 78, 2, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 78, 3, 0, 0, 0), -L_EINVAL);
    static const uint64_t none[] = { 0, 5, 6, 9, 10, 11, 12, 17, 19, 20, 25, 26, 43, 45, 46, 51, 54, 60, 61, 64, 70, 72, 74, 79 };
    for (size_t i = 0; i < sizeof none / sizeof none[0]; i++)
        CHECK_EQ(pc(c, none[i], 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 56, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 55, 2, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 55, 1, 1, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 55, 1, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 56, 0, 0, 0, 0), 1);
    CHECK_EQ(pc(c, 56, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 55, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 0x59616d61, (uint64_t)-1, 0, 0, 0), 0);
    CHECK_EQ(lx_ptracer(), -1);
    CHECK_EQ(pc(c, 0x59616d61, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 0x59616d61, 0x7fff0000, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 0x59616d61, (uint64_t)hio_ppid(), 0, 0, 0), 0);
    CHECK_EQ(pc(c, 0x53564d41, 9, 0, 0, 0), -L_EINVAL);
    memcpy(rl_mem_base() + NAME, "x\0", 2);
    CHECK_EQ(pc(c, 0x53564d41, 0, 0x401001, 4096, NAME), -L_EINVAL);
    memcpy(rl_mem_base() + NAME, "stk\0", 4);
    CHECK_EQ(pc(c, 0x53564d41, 0, 0x401000, 4096, NAME), 0);
    memcpy(rl_mem_base() + NAME, "a[b\0", 4);
    CHECK_EQ(pc(c, 0x53564d41, 0, 0x401000, 4096, NAME), -L_EINVAL);
    memcpy(rl_mem_base() + NAME, "u\0", 2);
    CHECK_EQ(pc(c, 0x53564d41, 0, 0x10000, 4096, NAME), -L_ENOMEM);
    CHECK_EQ(pc(c, 0x53564d41, 0, 0x401000, 4096, 0), 0);
    int64_t full = pc(c, 0x41555856, BUF, 0x400, 0, 0);
    CHECK(full > 0 && full % 16 == 0);
    uint64_t last[2];
    memcpy(last, rl_mem_base() + BUF + full - 16, 16);
    CHECK(last[0] == 0 && last[1] == 0);
    uint64_t first[2];
    memcpy(first, rl_mem_base() + BUF, 16);
    CHECK_EQ(first[0], (uint64_t)L_AT_PHDR);
    CHECK_EQ(pc(c, 0x41555856, BUF, 8, 0, 0), full);
    CHECK_EQ(pc(c, 0x41555856, BUF, 8, 1, 0), -L_EINVAL);
    CHECK_EQ(pc(c, 0x41555856, 16, 64, 0, 0), -L_EFAULT);
    CHECK_EQ(pc(c, 0x41555856, 0, 0, 0, 0), full);
}

static int64_t sys4(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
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

TEST(tagged_pointers_reach_the_calls_only_with_the_tagged_address_abi)
{
    rl_ctx *c = pr_boot();
    CHECK(c != NULL);
    const uint64_t tag = 0x5aull << 56, fds = QM + 0x200, data = QM + 0x240, uts = QM + 0x300;
    CHECK_EQ(sys4(c, NR_pipe2, fds, 0, 0, 0), 0);
    int32_t p[2];
    memcpy(p, rl_mem_base() + fds, 8);
    memcpy(rl_mem_base() + data, "tagged", 6);
    CHECK_EQ(sys4(c, NR_write, (uint64_t)p[1], data | tag, 6, 0), -L_EFAULT);
    CHECK_EQ(sys4(c, NR_uname, uts | tag, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys4(c, NR_pipe2, fds | tag, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(pc(c, 55, 1, 0, 0, 0), 0);
    CHECK_EQ(sys4(c, NR_write, (uint64_t)p[1], data | tag, 6, 0), 6);
    memset(rl_mem_base() + data, 0, 8);
    CHECK_EQ(sys4(c, NR_read, (uint64_t)p[0], data | tag, 6, 0), 6);
    CHECK(memcmp(rl_mem_base() + data, "tagged", 6) == 0);
    CHECK_EQ(sys4(c, NR_uname, uts | tag, 0, 0, 0), 0);
    CHECK(strcmp((const char *)rl_mem_base() + uts, "Linux") == 0);
    memcpy(rl_mem_base() + NAME, "tagname", 8);
    CHECK_EQ(pc(c, 15, NAME | tag, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 16, BUF | tag, 0, 0, 0), 0);
    CHECK(strcmp((const char *)rl_mem_base() + BUF, "tagname") == 0);
    lx_put_u32(V, 7);
    CHECK_EQ(sys4(c, NR_futex, V | tag, 0x80, 8, 0), -L_EAGAIN);
    CHECK_EQ(sys4(c, NR_futex, V | tag, 0x81, 1, 0), 0);
    lx_thread other;
    memset(&other, 0, sizeof other);
    lx_px_clone(&other, lx_cur());
    CHECK_EQ(other.px.tagged, 1);
    CHECK_EQ(pc(c, 55, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, 16, BUF | tag, 0, 0, 0), -L_EFAULT);
    lx_arch_untag_as(&other.px);
    CHECK_EQ(lx_arch_untag(BUF | tag), BUF);
    lx_arch_untag_as(NULL);
    CHECK_EQ(lx_arch_untag(BUF | tag), BUF | tag);
    CHECK_EQ(sys4(c, NR_futex, V | tag, 0x80, 8, 0), -L_EAGAIN);
    CHECK_EQ(sys4(c, NR_close, (uint64_t)p[0], 0, 0, 0), 0);
    CHECK_EQ(sys4(c, NR_close, (uint64_t)p[1], 0, 0, 0), 0);
}

TEST(no_new_privs_belongs_to_the_calling_thread_and_is_inherited_by_future_clones)
{
    rl_ctx *c = pr_boot();
    CHECK(c != NULL);
    lx_thread *parent = lx_cur();
    lx_thread earlier = {0}, later = {0};
    lx_px_clone(&earlier, parent);
    CHECK_EQ(pc(c, L_PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0), 0);
    CHECK_EQ(pc(c, L_PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    lx_px_clone(&later, parent);
    struct rl_thread *rt = rl_thread_current();
    earlier.rt = later.rt = rt;
    rt->guest = &earlier;
    int64_t before = pc(c, L_PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0);
    rt->guest = &later;
    int64_t after = pc(c, L_PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0);
    rt->guest = parent;
    CHECK_EQ(before, 0);
    CHECK_EQ(after, 1);
    CHECK_EQ(pc(c, L_PR_SET_NO_NEW_PRIVS, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(pc(c, L_PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0), 1);
}
