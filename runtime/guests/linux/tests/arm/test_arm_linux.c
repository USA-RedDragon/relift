/**
 * @file test_arm_linux.c
 * @brief The Linux layer as a 32-bit Arm EABI guest reaches it: `svc` with
 * the number in r7 and the arguments in r0 to r5, the result in r0, 64-bit
 * arguments in even/odd register pairs, the auxiliary vector, struct
 * stat64's EABI layout, the rt signal frame with its VFP block, the kuser
 * helpers, the exclusive monitor and the thread pointer (set_tls, get_tls,
 * TPIDRURO, CLONE_SETTLS), over the arm32 CPU layer (runtime/cpus/arm32).
 */
#include "abi_arm.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "linux_priv.h"
#include "runner.h"

#include <string.h>

enum { IMG = 0x00010000, BASE = IMG, DATA = IMG + 0x1000 };

static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { DATA, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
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
        .phdr = IMG + 0x34,
        .phent = 32,
        .phnum = 3,
    },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = IMG,
    .code_hi = IMG + 3 * L_PAGE,
    .stack_size = 0x800000,
    .hwcap = 0x80d7,
    .image_id = image_id,
};

static char *g_args[] = { "prog", "one" };

static rl_ctx *g_c;

static rl_ctx *ctx(void) { return g_c; }

static void start(void)
{
    memset(image, 0, sizeof image);
    g_c = NULL;
    CHECK_EQ(lx_start(&prog, 2, g_args, &g_c), 0);
    CHECK(g_c != NULL);
}

/** @brief Runs system call nr through `svc #0`; the result is r0 as the C library reads it. */
static int64_t sys(uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5)
{
    rl_ctx *c = ctx();
    c->r[7] = nr;
    c->r[0] = a0;
    c->r[1] = a1;
    c->r[2] = a2;
    c->r[3] = a3;
    c->r[4] = a4;
    c->r[5] = a5;
    int rc = rl_lx_arm_svc(c, rl_mem_base(), BASE + 4);
    if (rc != RL_OK || c->pc != BASE + 4)
        return INT64_MIN;
    return (int32_t)c->r[0];
}

#if defined(__linux__)
#include "../mlock_refusal.h"

TEST(mlock_host_refusal_keeps_prior_locks_and_guest_quota)
{
    start();
    check_lock_refusal(ctx(), 150, 151, 220);
}
#endif

TEST(arm_svc_reads_r7_and_returns_in_r0)
{
    start();
    CHECK_EQ(sys(ARM_getpid, 0, 0, 0, 0, 0, 0) > 0, 1);
    CHECK_EQ(sys(ARM_close, 0x7fffffff, 0, 0, 0, 0, 0), -L_EBADF);
    CHECK_EQ(sys(0x7ff, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
}

TEST(arm_pci_refuses_before_device_and_pointer_checks)
{
    start();
    CHECK_EQ(sys(271, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    CHECK_EQ(sys(273, 0, 0, 0, 3, 0, 0), -L_EPERM);
    CHECK_EQ(sys(272, 0, 0, 0, 4, 0, 0), -L_EPERM);
    uint8_t *p = rl_mem_base() + DATA;
    for (unsigned n = 1; n <= 4; n++) {
        memset(p, 0, 8);
        CHECK_EQ(sys(272, UINT32_MAX, 0, 0, n, DATA, 0), -L_EPERM);
        for (unsigned i = 0; i < 8; i++)
            CHECK_EQ(p[i], i < n && n != 3 ? 255 : 0);
    }
}

TEST(arm_set_tls_get_tls_and_tpidruro_agree)
{
    start();
    CHECK_EQ(sys(ARM_set_tls, 0x12345678u, 0, 0, 0, 0, 0), 0);
    CHECK_EQ((uint32_t)sys(ARM_get_tls, 0, 0, 0, 0, 0, 0), 0x12345678u);
    CHECK_EQ(rl_lx_arm_tls(ctx()), 0x12345678u);
}

TEST(arm_llseek_and_pread64_take_register_pairs)
{
    start();
    memcpy(rl_mem_base() + DATA, "arm\0", 4);
    int64_t fd = sys(ARM_memfd_create, DATA, 0, 0, 0, 0, 0);
    CHECK_EQ(fd >= 0, 1);
    memcpy(rl_mem_base() + DATA + 64, "0123456789", 10);
    CHECK_EQ(sys(ARM_write, (uint32_t)fd, DATA + 64, 10, 0, 0, 0), 10);
    CHECK_EQ(sys(ARM_llseek, (uint32_t)fd, 0, 3, DATA + 128, 0, 0), 0);
    uint64_t off;
    memcpy(&off, rl_mem_base() + DATA + 128, 8);
    CHECK_EQ(off, 3u);
    memset(rl_mem_base() + DATA + 160, 0, 8);
    CHECK_EQ(sys(ARM_pread64, (uint32_t)fd, DATA + 160, 4, 0, 6, 0), 4);
    CHECK_EQ(memcmp(rl_mem_base() + DATA + 160, "6789", 4), 0);
    CHECK_EQ(sys(ARM_ftruncate64, (uint32_t)fd, 0, 2, 0, 0, 0), 0);
    CHECK_EQ(sys(ARM_fstat64, (uint32_t)fd, DATA + 256, 0, 0, 0, 0), 0);
    uint64_t size;
    memcpy(&size, rl_mem_base() + DATA + 256 + 48, 8);
    CHECK_EQ(size, 2u);
    sys(ARM_close, (uint32_t)fd, 0, 0, 0, 0, 0);
}

TEST(arm_stat64_is_104_bytes_with_the_size_at_48)
{
    start();
    l_stat st;
    memset(&st, 0, sizeof st);
    st.st_dev = 0x0102;
    st.st_ino = 0x1122334455ull;
    st.st_mode = 0100644;
    st.st_nlink = 1;
    st.st_size = 0x123456789ull;
    st.st_blksize = 4096;
    st.st_blocks = 8;
    st.st_mtime_sec = 77;
    memset(rl_mem_base() + DATA, 0xee, 112);
    CHECK_EQ(lx_put_stat(DATA, &st), 1);
    const uint8_t *o = rl_mem_base() + DATA;
    uint32_t w;
    uint64_t q;
    memcpy(&q, o + 0, 8);
    CHECK_EQ(q, 0x0102u);
    memcpy(&w, o + 12, 4);
    CHECK_EQ(w, 0x22334455u);
    memcpy(&w, o + 16, 4);
    CHECK_EQ(w, 0100644u);
    memcpy(&q, o + 48, 8);
    CHECK_EQ(q, 0x123456789ull);
    memcpy(&w, o + 56, 4);
    CHECK_EQ(w, 4096u);
    memcpy(&q, o + 64, 8);
    CHECK_EQ(q, 8u);
    memcpy(&w, o + 80, 4);
    CHECK_EQ(w, 77u);
    memcpy(&q, o + 96, 8);
    CHECK_EQ(q, 0x1122334455ull);
    CHECK_EQ(o[104], 0xee);
}

TEST(arm_time32_calls_write_eight_byte_timespecs)
{
    start();
    uint8_t *m = rl_mem_base();
    memset(m + DATA + 512, 0xee, 24);
    CHECK_EQ(sys(ARM_sched_rr_get_interval, 0, DATA + 512, 0, 0, 0, 0), 0);
    uint32_t w;
    memcpy(&w, m + DATA + 516, 4);
    CHECK_EQ(w < 1000000000u, 1);
    memcpy(&w, m + DATA + 520, 4);
    CHECK_EQ(w, 0xeeeeeeeeu);
    memset(m + DATA + 512, 0xee, 24);
    CHECK_EQ(sys(ARM_clock_gettime, 1, DATA + 512, 0, 0, 0, 0), 0);
    memcpy(&w, m + DATA + 516, 4);
    CHECK_EQ(w < 1000000000u, 1);
    memcpy(&w, m + DATA + 520, 4);
    CHECK_EQ(w, 0xeeeeeeeeu);
}

TEST(arm_fadvise64_64_takes_advice_before_the_register_pairs)
{
    start();
    memcpy(rl_mem_base() + DATA, "arm\0", 4);
    int64_t fd = sys(ARM_memfd_create, DATA, 0, 0, 0, 0, 0);
    CHECK_EQ(fd >= 0, 1);
    CHECK_EQ(sys(ARM_arm_fadvise64_64, (uint32_t)fd, 0, 0, 0, 4096, 0), 0);
    CHECK_EQ(sys(ARM_arm_fadvise64_64, (uint32_t)fd, 99, 0, 0, 4096, 0), -L_EINVAL);
    CHECK_EQ(sys(ARM_arm_fadvise64_64, 0x7fffffff, 0, 0, 0, 0, 0), -L_EBADF);
    sys(ARM_close, (uint32_t)fd, 0, 0, 0, 0, 0);
}

TEST(arm_fstatat64_fills_the_104_byte_layout)
{
    start();
    uint8_t *m = rl_mem_base();
    memcpy(m + DATA, "arm\0", 4);
    int64_t fd = sys(ARM_memfd_create, DATA, 0, 0, 0, 0, 0);
    CHECK_EQ(fd >= 0, 1);
    memcpy(m + DATA + 64, "0123456789", 10);
    CHECK_EQ(sys(ARM_write, (uint32_t)fd, DATA + 64, 10, 0, 0, 0), 10);
    memset(m + DATA + 256, 0xee, 112);
    m[DATA + 192] = 0;
    CHECK_EQ(sys(ARM_fstatat64, (uint32_t)fd, DATA + 192, DATA + 256, 0x1000, 0, 0), 0);
    uint64_t q;
    uint32_t w;
    memcpy(&q, m + DATA + 256 + 48, 8);
    CHECK_EQ(q, 10u);
    memcpy(&w, m + DATA + 256 + 16, 4);
    CHECK_EQ((w & 0170000u), 0100000u);
    CHECK_EQ(m[DATA + 256 + 104], 0xee);
    memcpy(m + DATA + 192, "/\0", 2);
    CHECK_EQ(sys(ARM_fstatat64, (uint32_t)-100, DATA + 192, DATA + 256, 0, 0, 0), 0);
    memcpy(&w, m + DATA + 256 + 16, 4);
    CHECK_EQ((w & 0170000u), 0040000u);
    sys(ARM_close, (uint32_t)fd, 0, 0, 0, 0, 0);
}

TEST(arm_usr26_and_usr32_raise_sigill_and_return_zero)
{
    start();
    lx_cur()->blocked = 1ull << (L_SIGILL - 1);
    CHECK_EQ(lx_signal_pending_set() & (1ull << (L_SIGILL - 1)), 0u);
    CHECK_EQ(sys(ARM_usr26, 5, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(lx_signal_pending_set() != 0, 1);
    lx_cur()->blocked = 0;
    start();
    lx_cur()->blocked = 1ull << (L_SIGILL - 1);
    CHECK_EQ(sys(ARM_usr32, 5, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(lx_signal_pending_set() != 0, 1);
}

TEST(arm_epoll_event_is_not_packed)
{
    start();
    CHECK_EQ(lx_epoll_event_bytes(), 16u);
}

TEST(arm_auxv_has_hwcap_and_the_v6l_platform)
{
    start();
    uint64_t out[8][2];
    size_t n = lx_arch_aux_extra(&prog, out);
    CHECK_EQ(n, 2u);
    CHECK_EQ(out[0][0], (uint64_t)L_AT_HWCAP);
    CHECK_EQ(out[0][1], 0x80d7u);
    CHECK_EQ(strcmp(lx_arch_platform, "v6l"), 0);
    CHECK_EQ(lx_arch_space_top(&lx.vm), 0xbf000000u);
}

TEST(arm_signal_frame_round_trips_registers_mask_and_vfp)
{
    start();
    rl_ctx *c = ctx();
    for (int i = 0; i < 15; i++)
        c->r[i] = 0x1000u + (uint32_t)i;
    uint32_t sp = (uint32_t)(lx.stack_hi - 0x1000);
    c->r[13] = sp;
    c->n = 1;
    c->c = 1;
    c->d[3] = 0x400921fb54442d18ull;
    c->fpscr_ctrl = 0x00c00000u;
    c->fpscr_stat = 0x20000000u;
    lx_cur()->blocked = 0x5;
    lx_pending_sig p = { .code = 0, .pid = 9, .uid = 3 };
    lx_sigaction act = { .handler = BASE + 0x100, .flags = L_SA_SIGINFO | L_SA_RESTORER, .restorer = BASE + 0x200 };
    uint64_t frame = lx_arch_frame_place(c->r[13]);
    CHECK_EQ(frame % 8, 0u);
    CHECK_EQ(lx_arch_frame_build(c, rl_mem_base(), frame, 10, &p, &act, BASE + 0x40), 0);
    CHECK_EQ(c->r[0], 10u);
    CHECK_EQ(c->r[1], (uint32_t)(frame + ARM_FRAME_INFO));
    CHECK_EQ(c->r[2], (uint32_t)(frame + ARM_FRAME_UC));
    CHECK_EQ(c->r[13], (uint32_t)frame);
    CHECK_EQ(c->r[14], BASE + 0x200);
    const uint8_t *vfp = rl_mem_base() + frame + ARM_FRAME_UC + ARM_UC_REGSPACE;
    uint32_t w;
    memcpy(&w, vfp, 4);
    CHECK_EQ(w, (uint32_t)ARM_VFP_MAGIC);
    memcpy(&w, rl_mem_base() + frame + ARM_FRAME_UC + ARM_UC_MCONTEXT + ARM_SC_PC, 4);
    CHECK_EQ(w, BASE + 0x40);
    for (int i = 0; i < 15; i++)
        c->r[i] = 0;
    c->n = c->c = 0;
    c->d[3] = 0;
    c->fpscr_ctrl = c->fpscr_stat = 0;
    uint64_t mask = 0;
    CHECK_EQ(lx_arch_frame_restore(c, rl_mem_base(), frame, &mask), BASE + 0x40);
    CHECK_EQ(mask, 5u);
    CHECK_EQ(c->r[4], 0x1004u);
    CHECK_EQ(c->r[13], sp);
    CHECK_EQ(c->n, 1);
    CHECK_EQ(c->c, 1);
    CHECK_EQ(c->d[3], 0x400921fb54442d18ull);
    CHECK_EQ(c->fpscr_ctrl, 0x00c00000u);
    CHECK_EQ(c->fpscr_stat, 0x20000000u);
    act.flags = L_SA_SIGINFO;
    CHECK_EQ(lx_arch_frame_build(c, rl_mem_base(), frame, 10, &p, &act, BASE + 0x40), 0);
    CHECK_EQ(c->r[14], (uint32_t)ARM_SIGRETURN_CODE);
}

TEST(arm_kuser_helpers_page_version_and_effects)
{
    start();
    uint32_t v;
    CHECK_EQ(lx_get(&v, ARM_KUSER_VERSION, 4), 1);
    CHECK_EQ(v, (uint32_t)ARM_KUSER_HELPERS);
    rl_ctx *c = ctx();
    uint8_t *mem = rl_mem_base();
    sys(ARM_set_tls, 0xcafe0000u, 0, 0, 0, 0, 0);
    c->r[14] = BASE + 8;
    c->pc = ARM_KUSER_GET_TLS;
    CHECK_EQ(rl_dispatch_miss(c, mem), BASE + 8u);
    CHECK_EQ(c->r[0], 0xcafe0000u);
    uint32_t word = 5;
    memcpy(mem + DATA, &word, 4);
    c->r[0] = 5;
    c->r[1] = 9;
    c->r[2] = DATA;
    c->r[14] = BASE + 9;
    c->pc = ARM_KUSER_CMPXCHG;
    CHECK_EQ(rl_dispatch_miss(c, mem), BASE + 8u);
    CHECK_EQ(c->t, 1);
    CHECK_EQ(c->r[0], 0u);
    CHECK_EQ(c->c, 1);
    memcpy(&word, mem + DATA, 4);
    CHECK_EQ(word, 9u);
    c->r[0] = 5;
    c->r[1] = 1;
    c->r[2] = DATA;
    c->r[14] = BASE + 8;
    c->pc = ARM_KUSER_CMPXCHG;
    rl_dispatch_miss(c, mem);
    CHECK_EQ(c->r[0] != 0, 1);
    CHECK_EQ(c->c, 0);
    uint64_t old = 0x1111222233334444ull, want = old, next = 0x5555666677778888ull;
    memcpy(mem + DATA + 8, &old, 8);
    memcpy(mem + DATA + 16, &want, 8);
    memcpy(mem + DATA + 24, &next, 8);
    c->r[0] = DATA + 16;
    c->r[1] = DATA + 24;
    c->r[2] = DATA + 8;
    c->r[14] = BASE + 8;
    c->pc = ARM_KUSER_CMPXCHG64;
    rl_dispatch_miss(c, mem);
    CHECK_EQ(c->r[0], 0u);
    memcpy(&old, mem + DATA + 8, 8);
    CHECK_EQ(old, next);
    c->r[14] = BASE + 8;
    c->pc = ARM_KUSER_MEMORY_BARRIER;
    CHECK_EQ(rl_dispatch_miss(c, mem), BASE + 8u);
}

TEST(arm_clone_settls_sets_the_childs_thread_pointer)
{
    start();
    rl_ctx *c = ctx();
    sys(ARM_set_tls, 0x1000u, 0, 0, 0, 0, 0);
    static rl_ctx child;
    memset(&child, 0, sizeof child);
    c->r[5] = 0x55;
    uint64_t a[6] = { L_CLONE_SETTLS, DATA + 0x800, 0, 0x2000u, 0, 0 };
    CHECK_EQ(lx_arch_clone_regs(&child, c, L_CLONE_SETTLS, a), 0);
    CHECK_EQ(rl_lx_arm_tls(&child), 0x2000u);
    CHECK_EQ(child.r[0], 0u);
    CHECK_EQ(child.r[5], 0x55u);
    CHECK_EQ(child.r[13], DATA + 0x800);
    CHECK_EQ(rl_lx_arm_tls(c), 0x1000u);
    CHECK_EQ(lx_arch_clone_ctid_arg(), 4u);
}

TEST(arm_exclusives_fail_after_another_store)
{
    start();
    rl_ctx *c = ctx();
    uint8_t *mem = rl_mem_base();
    uint32_t w = 1;
    memcpy(mem + DATA, &w, 4);
    CHECK_EQ(rl_lx_arm_excl_load(c, mem, DATA, 4), 1u);
    CHECK_EQ(rl_lx_arm_excl_store(c, mem, DATA, 4, 2), 0u);
    CHECK_EQ(rl_lx_arm_excl_store(c, mem, DATA, 4, 3), 1u);
    rl_lx_arm_excl_load(c, mem, DATA, 4);
    w = 7;
    memcpy(mem + DATA, &w, 4);
    CHECK_EQ(rl_lx_arm_excl_store(c, mem, DATA, 4, 4), 1u);
    rl_lx_arm_excl_load(c, mem, DATA, 4);
    rl_lx_arm_clrex(c, 1);
    CHECK_EQ(rl_lx_arm_excl_store(c, mem, DATA, 4, 4), 1u);
}
