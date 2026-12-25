/**
 * @file test_x64_proc.c
 * @brief The process, signal and key system calls as an x86-64 guest
 * reaches them: each x86-64 number lands on the shared handler, with the
 * values the Linux kernel gives for the same calls.
 */
#include "abi_x64.h"
#include "arch.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_proc.h"
#include "x64.h"

#include <string.h>

enum { PX_IMG = 0x400000, PX_VDSO = 0x404000, PM = 0x401000 };

static const rl_linux_segment px_segments[] = {
    { PX_IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { PX_IMG + L_PAGE, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t px_image[2 * L_PAGE];
static const uint8_t px_image_id[32] = { 0 };
static const rl_linux_module px_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = px_image,
        .file_size = sizeof px_image,
        .segments = px_segments,
        .segment_count = 2,
        .base = PX_IMG,
        .span = 3 * L_PAGE,
        .entry = PX_IMG + 0x100,
        .phdr = PX_IMG + 0x40,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program px_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = px_modules,
    .module_count = 1,
    .code_lo = PX_IMG,
    .code_hi = PX_VDSO + 3 * L_PAGE,
    .stack_size = 0x800000,
    .image_id = px_image_id,
    .vdso_base = PX_VDSO,
};
static char *px_args[] = { "prog" };

static rl_ctx *px_boot(void)
{
    rl_x64_set_trampoline(1);
    memset(px_image, 0, sizeof px_image);
    rl_ctx *c = NULL;
    return lx_start(&px_prog, 1, px_args, &c) == 0 ? c : NULL;
}

static int64_t px_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2)
{
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    r.r[RL_X64_RAX] = nr;
    r.r[RL_X64_RDI] = a0;
    r.r[RL_X64_RSI] = a1;
    r.r[RL_X64_RDX] = a2;
    r.r[RL_X64_R10] = r.r[RL_X64_R8] = r.r[RL_X64_R9] = 0;
    r.rip = PX_IMG + 0x150;
    rl_x64_regs_set(c, &r);
    int rc = rl_syscall(c, rl_mem_base());
    rl_x64_regs_get(c, &r);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)r.r[RL_X64_RAX];
}

static uint32_t px_rd32(uint64_t a)
{
    uint32_t v;
    memcpy(&v, rl_mem_base() + a, 4);
    return v;
}

TEST(x86_64_credential_and_process_group_numbers_reach_the_shared_calls)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    lx_cred_seed((const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[1]){ 0 }, 1, true);
    CHECK_EQ(px_sys(c, X64_setresgid, 10, 11, 12), 0);
    CHECK_EQ(px_sys(c, X64_getresgid, PM, PM + 4, PM + 8), 0);
    CHECK(px_rd32(PM) == 10 && px_rd32(PM + 4) == 11 && px_rd32(PM + 8) == 12);
    CHECK_EQ(px_sys(c, X64_setregid, 0xffffffffu, 13, 0), 0);
    CHECK_EQ(px_sys(c, X64_getegid, 0, 0, 0), 13);
    CHECK_EQ(px_sys(c, X64_setgid, 14, 0, 0), 0);
    CHECK_EQ(px_sys(c, X64_getgid, 0, 0, 0), 14);
    uint32_t gl[2] = { 9, 2 };
    memcpy(rl_mem_base() + PM + 0x100, gl, 8);
    CHECK_EQ(px_sys(c, X64_setgroups, 2, PM + 0x100, 0), 0);
    CHECK_EQ(px_sys(c, X64_getgroups, 2, PM + 0x200, 0), 2);
    CHECK(px_rd32(PM + 0x200) == 2 && px_rd32(PM + 0x204) == 9);
    CHECK_EQ(px_sys(c, X64_setreuid, 0xffffffffu, 20, 0), 0);
    CHECK_EQ(px_sys(c, X64_geteuid, 0, 0, 0), 20);
    uint32_t h[2] = { 0x20080522u, 0 };
    memcpy(rl_mem_base() + PM + 0x300, h, 8);
    CHECK_EQ(px_sys(c, X64_capget, PM + 0x300, PM + 0x400, 0), 0);
    CHECK(px_rd32(PM + 0x400) == 0 && px_rd32(PM + 0x404) == 0xffffffffu && px_rd32(PM + 0x410) == 0x1ff);
    uint32_t d[6] = { 0, 0xffffffffu, 0, 0, 0x1ff, 0 };
    memcpy(rl_mem_base() + PM + 0x400, d, 24);
    CHECK_EQ(px_sys(c, X64_capset, PM + 0x300, PM + 0x400, 0), 0);
    CHECK_EQ(px_sys(c, X64_setuid, 0, 0, 0), 0);
    CHECK_EQ(px_sys(c, X64_setresuid, 30, 31, 32), 0);
    CHECK_EQ(px_sys(c, X64_getresuid, PM, PM + 4, PM + 8), 0);
    CHECK(px_rd32(PM) == 30 && px_rd32(PM + 4) == 31 && px_rd32(PM + 8) == 32);
    CHECK_EQ(px_sys(c, X64_getuid, 0, 0, 0), 30);
    CHECK_EQ(px_sys(c, X64_getpgrp, 0, 0, 0), px_sys(c, X64_getpgid, 0, 0, 0));
    CHECK_EQ(px_sys(c, X64_getpgrp, 0, 0, 0), hio_getpgid(0));
    CHECK_EQ(px_sys(c, X64_getsid, 0, 0, 0), hio_getsid(0));
    CHECK_EQ(px_sys(c, X64_setpgid, 0, 0x7ffffff0u, 0), hio_setpgid(0, 0x7ffffff0));
    CHECK_EQ(px_sys(c, X64_getpriority, 0, 0, 0), px_sys(c, X64_getpriority, 0, 0, 0));
    CHECK_EQ(px_sys(c, X64_getpriority, 9, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, X64_setpriority, 9, 0, 0), -L_EINVAL);
}

TEST(x86_64_prctl_has_the_tsc_and_three_speculation_controls_and_flock_reaches_the_shared_call)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    memset(rl_mem_base() + PM, 0xee, 8);
    CHECK_EQ(px_sys(c, 157, 25, PM, 0), 0);
    CHECK_EQ(px_rd32(PM), 1u);
    CHECK_EQ(px_sys(c, 157, 26, 3, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, 157, 26, 2, 0), 0);
    CHECK_EQ(px_sys(c, 157, 25, PM, 0), 0);
    CHECK_EQ(px_rd32(PM), 2u);
    CHECK_EQ(px_sys(c, 157, 26, 1, 0), 0);
    CHECK_EQ(px_sys(c, 157, 25, 16, 0), -L_EFAULT);
    CHECK_EQ(px_sys(c, 157, 52, 0, 0), 3);
    CHECK_EQ(px_sys(c, 157, 52, 1, 0), 3);
    CHECK_EQ(px_sys(c, 157, 52, 2, 0), 8);
    CHECK_EQ(px_sys(c, 157, 52, 3, 0), -L_ENODEV);
    CHECK_EQ(px_sys(c, 157, 53, 1, 16), -L_ERANGE);
    CHECK_EQ(px_sys(c, 157, 53, 2, 2), -L_EPERM);
    CHECK_EQ(px_sys(c, 157, 53, 1, 4), 0);
    CHECK_EQ(px_sys(c, 157, 52, 1, 0), 5);
    CHECK_EQ(px_sys(c, 157, 54, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, 157, 56, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, 73, 99, 2, 0), -L_EBADF);
}
