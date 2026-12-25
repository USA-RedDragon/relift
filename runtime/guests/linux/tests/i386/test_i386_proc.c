/**
 * @file test_i386_proc.c
 * @brief The process, signal and key system calls as an i386 guest
 * reaches them: each i386 number, the 16-bit id calls narrowed and widened, lands on the shared handler, with the
 * values the Linux kernel gives for the same calls.
 */
#include "abi_i386.h"
#include "arch.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_proc.h"
#include "x86.h"

#include <string.h>

enum { PX_IMG = 0x08048000, PX_VDSO = 0x0804c000, PM = 0x08049000 };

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
        .phdr = PX_IMG + 0x34,
        .phent = 32,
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
    rl_x86_set_trampoline(1);
    memset(px_image, 0, sizeof px_image);
    rl_ctx *c = NULL;
    return lx_start(&px_prog, 1, px_args, &c) == 0 ? c : NULL;
}

static int64_t px_sys(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2)
{
    rl_x86_regs r;
    rl_x86_regs_get(c, &r);
    r.eax = nr;
    r.ebx = a0;
    r.ecx = a1;
    r.edx = a2;
    r.esi = r.edi = r.ebp = 0;
    rl_x86_regs_set(c, &r);
    int rc = rl_int80(c, rl_mem_base());
    rl_x86_regs_get(c, &r);
    return rc == RL_PENDING ? INT64_MIN : r.eax >= 0xfffff000u ? (int64_t)(int32_t)r.eax : (int64_t)r.eax;
}

static uint32_t px_rd32(uint64_t a)
{
    uint32_t v;
    memcpy(&v, rl_mem_base() + a, 4);
    return v;
}

static uint16_t px_rd16(uint64_t a)
{
    uint16_t v;
    memcpy(&v, rl_mem_base() + a, 2);
    return v;
}

TEST(i386_16_bit_id_calls_narrow_and_widen_and_the_32_bit_ones_do_not)
{
    rl_ctx *c = px_boot();
    CHECK(c != NULL);
    lx_cred_seed((const uint32_t[3]){ 70000, 70001, 5 }, (const uint32_t[3]){ 0, 0, 0 }, (const uint32_t[2]){ 0, 70000 }, 2, true);
    CHECK_EQ(px_sys(c, I386_getuid, 0, 0, 0), 65534);
    CHECK_EQ(px_sys(c, I386_getuid32, 0, 0, 0), 70000);
    CHECK_EQ(px_sys(c, I386_geteuid, 0, 0, 0), 65534);
    CHECK_EQ(px_sys(c, I386_geteuid32, 0, 0, 0), 70001);
    memset(rl_mem_base() + PM, 0xaa, 16);
    CHECK_EQ(px_sys(c, I386_getresuid, PM, PM + 2, PM + 4), 0);
    CHECK(px_rd16(PM) == 65534 && px_rd16(PM + 2) == 65534 && px_rd16(PM + 4) == 5 && px_rd16(PM + 6) == 0xaaaa);
    CHECK_EQ(px_sys(c, I386_getresuid32, PM, PM + 4, PM + 8), 0);
    CHECK(px_rd32(PM) == 70000 && px_rd32(PM + 4) == 70001 && px_rd32(PM + 8) == 5);
    CHECK_EQ(px_sys(c, I386_getgroups, 0, 0, 0), 2);
    CHECK_EQ(px_sys(c, I386_getgroups, 2, PM, 0), 2);
    CHECK(px_rd16(PM) == 0 && px_rd16(PM + 2) == 65534);
    CHECK_EQ(px_sys(c, I386_getgroups32, 2, PM, 0), 2);
    CHECK(px_rd32(PM) == 0 && px_rd32(PM + 4) == 70000);
    CHECK_EQ(px_sys(c, I386_setgid, 0xffff, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, I386_setgid32, 0xffff, 0, 0), 0);
    CHECK_EQ(px_sys(c, I386_getgid32, 0, 0, 0), 0xffff);
    CHECK_EQ(px_sys(c, I386_setresgid, 0xffff, 0xffff, 0xffff), 0);
    CHECK_EQ(px_sys(c, I386_getgid32, 0, 0, 0), 0xffff);
    CHECK_EQ(px_sys(c, I386_setregid, 7, 0xffff, 0), 0);
    CHECK_EQ(px_sys(c, I386_getgid, 0, 0, 0), 7);
    CHECK_EQ(px_sys(c, I386_getegid, 0, 0, 0), 0xffff);
    uint16_t g16[2] = { 4, 0xffff };
    memcpy(rl_mem_base() + PM, g16, 4);
    CHECK_EQ(px_sys(c, I386_setgroups, 2, PM, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, I386_setgroups, 1, PM, 0), 0);
    CHECK_EQ(px_sys(c, I386_getgroups32, 4, PM + 0x10, 0), 1);
    CHECK_EQ(px_rd32(PM + 0x10), 4);
    uint32_t g32[1] = { 0xffff };
    memcpy(rl_mem_base() + PM, g32, 4);
    CHECK_EQ(px_sys(c, I386_setgroups32, 1, PM, 0), 0);
    CHECK_EQ(px_sys(c, I386_getgroups32, 1, PM + 0x10, 0), 1);
    CHECK_EQ(px_rd32(PM + 0x10), 0xffff);
    CHECK_EQ(px_sys(c, I386_setreuid, 0xffff, 0xffff, 0), 0);
    CHECK_EQ(px_sys(c, I386_setreuid32, 0xffffffffu, 0xffffffffu, 0), 0);
    CHECK_EQ(px_sys(c, I386_setuid32, 70000, 0, 0), 0);
    CHECK_EQ(px_sys(c, I386_setuid, 3, 0, 0), 0);
    CHECK_EQ(px_sys(c, I386_getuid32, 0, 0, 0), 3);
    CHECK_EQ(px_sys(c, I386_capget, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(px_sys(c, I386_capset, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(px_sys(c, I386_getpgrp, 0, 0, 0), hio_getpgid(0));
    CHECK_EQ(px_sys(c, I386_getpgid, 0, 0, 0), hio_getpgid(0));
    CHECK_EQ(px_sys(c, I386_getsid, 0, 0, 0), hio_getsid(0));
    CHECK_EQ(px_sys(c, I386_setpgid, 0, 0x7ffffff0u, 0), hio_setpgid(0, 0x7ffffff0));
    CHECK_EQ(px_sys(c, I386_setpriority, 9, 0, 0), -L_EINVAL);
    CHECK_EQ(px_sys(c, I386_getpriority, 9, 0, 0), -L_EINVAL);
}
