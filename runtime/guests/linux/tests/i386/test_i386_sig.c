/**
 * @file test_i386_sig.c
 * @brief The i386 calls on the old 32-bit signal set (signal, sigaction,
 * sgetmask, ssetmask, sigpending, sigprocmask) and the queued signal calls
 * by their i386 numbers, against what the Linux kernel returns to a 32-bit
 * program for the same calls (oracle sig32).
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

enum { SG_IMG = 0x08048000, SG_VDSO = 0x0804c000, GM = 0x08049000 };

static const rl_linux_segment sg_segments[] = {
    { SG_IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { SG_IMG + L_PAGE, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t sg_image[2 * L_PAGE];
static const uint8_t sg_image_id[32] = { 0 };
static const rl_linux_module sg_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = sg_image,
        .file_size = sizeof sg_image,
        .segments = sg_segments,
        .segment_count = 2,
        .base = SG_IMG,
        .span = 3 * L_PAGE,
        .entry = SG_IMG + 0x100,
        .phdr = SG_IMG + 0x34,
        .phent = 32,
        .phnum = 3,
    },
};
static rl_linux_program sg_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = sg_modules,
    .module_count = 1,
    .code_lo = SG_IMG,
    .code_hi = SG_VDSO + 3 * L_PAGE,
    .stack_size = 0x800000,
    .image_id = sg_image_id,
    .vdso_base = SG_VDSO,
};
static char *sg_args[] = { "prog" };

static rl_ctx *sg_boot(void)
{
    rl_x86_set_trampoline(1);
    memset(sg_image, 0, sizeof sg_image);
    rl_ctx *c = NULL;
    return lx_start(&sg_prog, 1, sg_args, &c) == 0 ? c : NULL;
}

static int64_t sg_sys(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2)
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

static uint32_t sg_rd32(uint64_t a)
{
    uint32_t v;
    memcpy(&v, rl_mem_base() + a, 4);
    return v;
}

static uint64_t gbit(int s) { return 1ull << (s - 1); }

static void sa_put(uint32_t handler, uint32_t mask, uint32_t flags)
{
    uint32_t w[4] = { handler, mask, flags, 0 };
    memcpy(rl_mem_base() + GM, w, 16);
}

TEST(i386_old_sigaction_and_signal_use_the_32_bit_struct_and_the_kernels_rules)
{
    rl_ctx *c = sg_boot();
    CHECK(c != NULL);
    const uint32_t H = SG_IMG + 0x200, O = GM + 0x40;
    sa_put(H, 0x5, 0x10000000u);
    memset(rl_mem_base() + O, 0xee, 16);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGUSR1, GM, O), 0);
    CHECK(sg_rd32(O) == 0 && sg_rd32(O + 4) == 0 && sg_rd32(O + 8) == 0);
    memset(rl_mem_base() + O, 0xee, 16);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGUSR1, 0, O), 0);
    CHECK(sg_rd32(O) == H && sg_rd32(O + 4) == 5 && sg_rd32(O + 8) == 0x10000000u);
    CHECK_EQ(lx.sig[L_SIGUSR1].handler, H);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGKILL, GM, 0), -L_EINVAL);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGKILL, 0, O), 0);
    CHECK_EQ(sg_sys(c, I386_sigaction, 65, 0, O), -L_EINVAL);
    CHECK_EQ(sg_sys(c, I386_sigaction, 0, 0, O), -L_EINVAL);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGUSR1, 16, 0), -L_EFAULT);
    sa_put(H, 0xffffffffu, 0);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGUSR2, GM, 0), 0);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGUSR2, 0, O), 0);
    CHECK_EQ(sg_rd32(O + 4), 0xfffbfeffu);
    CHECK_EQ(sg_sys(c, I386_signal, L_SIGUSR1, H + 0x10, 0), H);
    CHECK_EQ(sg_sys(c, I386_sigaction, L_SIGUSR1, 0, O), 0);
    CHECK(sg_rd32(O + 4) == 0 && sg_rd32(O + 8) == 0xc0000000u);
    CHECK_EQ(sg_sys(c, I386_signal, L_SIGUSR1, 1, 0), H + 0x10);
    CHECK_EQ(sg_sys(c, I386_signal, L_SIGKILL, 1, 0), -L_EINVAL);
    CHECK_EQ(sg_sys(c, I386_signal, 65, 1, 0), -L_EINVAL);
    CHECK_EQ(sg_sys(c, I386_signal, 0, 1, 0), -L_EINVAL);
    CHECK_EQ(sg_sys(c, I386_signal, L_SIGUSR1, 0, 0), 1);
}

TEST(i386_old_signal_masks_change_only_the_low_word_and_ssetmask_clears_the_rest)
{
    rl_ctx *c = sg_boot();
    CHECK(c != NULL);
    lx_cur()->blocked = gbit(41) | gbit(2);
    CHECK_EQ(sg_sys(c, I386_sgetmask, 0, 0, 0), 2);
    CHECK_EQ(sg_sys(c, I386_ssetmask, 0x300u | 1u << 8 | 1u << 18, 0, 0), 2);
    CHECK_EQ(lx_cur()->blocked, 0x200);
    CHECK_EQ(sg_sys(c, I386_sgetmask, 0, 0, 0), 0x200);
    lx_cur()->blocked = gbit(41) | gbit(2);
    uint32_t v = 0x4;
    memcpy(rl_mem_base() + GM, &v, 4);
    memset(rl_mem_base() + GM + 4, 0xee, 4);
    CHECK_EQ(sg_sys(c, I386_sigprocmask, L_SIG_BLOCK, GM, GM + 4), 0);
    CHECK_EQ(sg_rd32(GM + 4), 2);
    CHECK_EQ(lx_cur()->blocked, gbit(41) | 6);
    v = 0x2;
    memcpy(rl_mem_base() + GM, &v, 4);
    CHECK_EQ(sg_sys(c, I386_sigprocmask, L_SIG_UNBLOCK, GM, 0), 0);
    CHECK_EQ(lx_cur()->blocked, gbit(41) | 4);
    v = 0x100 | 0x8;
    memcpy(rl_mem_base() + GM, &v, 4);
    CHECK_EQ(sg_sys(c, I386_sigprocmask, L_SIG_SETMASK, GM, 0), 0);
    CHECK_EQ(lx_cur()->blocked, gbit(41) | 8);
    memset(rl_mem_base() + GM + 4, 0xee, 4);
    CHECK_EQ(sg_sys(c, I386_sigprocmask, 7, GM, GM + 4), -L_EINVAL);
    CHECK_EQ(sg_rd32(GM + 4), 0xeeeeeeeeu);
    CHECK_EQ(sg_sys(c, I386_sigprocmask, 7, 0, GM + 4), 0);
    CHECK_EQ(sg_rd32(GM + 4), 8);
    CHECK_EQ(sg_sys(c, I386_sigprocmask, L_SIG_BLOCK, 16, 0), -L_EFAULT);
    CHECK_EQ(sg_sys(c, I386_sigprocmask, L_SIG_BLOCK, GM, 16), -L_EFAULT);
    lx_cur()->blocked = gbit(L_SIGUSR1) | gbit(41);
    CHECK_EQ(sg_sys(c, I386_kill, (uint32_t)lx.pid, L_SIGUSR1, 0), 0);
    CHECK_EQ(sg_sys(c, I386_tgkill, (uint32_t)lx.pid, (uint32_t)lx_cur()->tid, 41), 0);
    memset(rl_mem_base() + GM, 0, 4);
    CHECK_EQ(sg_sys(c, I386_sigpending, GM, 0, 0), 0);
    CHECK_EQ(sg_rd32(GM), 0x200);
    CHECK_EQ(sg_sys(c, I386_sigpending, 16, 0, 0), -L_EFAULT);
    lx_cur()->pending[L_SIGUSR1].queued = false;
    lx_cur()->pending[41].queued = false;
    lx_cur()->blocked = 0;
}

TEST(i386_queued_signal_numbers_take_the_32_bit_siginfo)
{
    rl_ctx *c = sg_boot();
    CHECK(c != NULL);
    lx_cur()->blocked = gbit(L_SIGUSR1);
    uint8_t b[128];
    memset(b, 0, sizeof b);
    int32_t h[6] = { 0, 0, -1, 4242, 77, 31337 };
    memcpy(b, h, sizeof h);
    memcpy(rl_mem_base() + GM, b, sizeof b);
    CHECK_EQ(sg_sys(c, I386_rt_sigqueueinfo, (uint32_t)lx.pid, L_SIGUSR1, GM), 0);
    uint8_t got[128];
    CHECK_EQ(lx_signal_take_info(gbit(L_SIGUSR1), got), L_SIGUSR1);
    int32_t g[6];
    memcpy(g, got, sizeof g);
    CHECK(g[0] == L_SIGUSR1 && g[2] == -1 && g[3] == 4242 && g[4] == 77 && g[5] == 31337);
    CHECK_EQ(sg_sys(c, I386_pidfd_send_signal, 99, L_SIGUSR1, 0), -L_EBADF);
    lx_cur()->blocked = 0;
}

TEST(i386_olduname_and_oldolduname_fill_five_fields_of_65_and_9_bytes)
{
    rl_ctx *c = sg_boot();
    CHECK(c != NULL);
    memset(rl_mem_base() + GM, 0x55, 6 * 65);
    CHECK_EQ(sg_sys(c, I386_olduname, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sg_sys(c, I386_olduname, GM, 0, 0), 0);
    const char *b = (const char *)rl_mem_base() + GM;
    CHECK(strcmp(b, "Linux") == 0 && strcmp(b + 130, "6.1.0-relift") == 0 && strcmp(b + 260, "i686") == 0);
    CHECK_EQ((uint8_t)b[325], 0x55);
    memset(rl_mem_base() + GM, 0x55, 6 * 65);
    CHECK_EQ(sg_sys(c, I386_oldolduname, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sg_sys(c, I386_oldolduname, GM, 0, 0), 0);
    CHECK(strcmp(b, "Linux") == 0 && strcmp(b + 18, "6.1.0-re") == 0 && strcmp(b + 36, "i686") == 0);
    CHECK_EQ((uint8_t)b[45], 0x55);
}

TEST(i386_arch_prctl_flock_and_mseal_reach_their_calls)
{
    rl_ctx *c = sg_boot();
    CHECK(c != NULL);
    CHECK_EQ(sg_sys(c, I386_arch_prctl, 0x1011, 0, 0), 1);
    CHECK_EQ(sg_sys(c, I386_arch_prctl, 0x1012, 1, 0), 0);
    CHECK_EQ(sg_sys(c, I386_arch_prctl, 0x1012, 0, 0), -L_ENODEV);
    CHECK_EQ(sg_sys(c, I386_arch_prctl, 0x1002, 0, 0), -L_EINVAL);
    CHECK_EQ(sg_sys(c, I386_flock, 99, 2, 0), -L_EBADF);
    CHECK_EQ(sg_sys(c, I386_mseal, 0x08049001, 0x1000, 0), -L_EINVAL);
    CHECK_EQ(sg_sys(c, 172, 25, GM, 0), 0);
    CHECK_EQ(sg_rd32(GM), 1u);
}
