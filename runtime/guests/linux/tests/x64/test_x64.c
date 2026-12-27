/**
 * @file test_x64.c
 * @brief The Linux layer as an x86-64 guest reaches it: `syscall` with the
 * x86-64 numbers and the rdi, rsi, rdx, r10, r8, r9 convention, rcx and r11
 * clobbered, the initial stack and auxiliary vector, arch_prctl, the x86-64
 * struct stat and packed epoll_event, clone with a TLS pointer, and the
 * rt_sigframe with its XSAVE area, over the stand-in x86-64 CPU layer
 * (runtime/cpus/x64), with handlers standing in for lifted code.
 */
#include "abi_x64.h"
#include "arch.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "vdso_x64.h"
#include "runner.h"
#include "x64.h"

#include <stdlib.h>
#include <string.h>

enum { IMG = 0x400000, VDSO = 0x404000 };

static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { IMG + L_PAGE, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const uint8_t conf_bytes[] = "alias a b\n";
static const char *const conf_paths[] = { "/lib/gconv/conf" };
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
    { .name = "data", .role = RL_LINUX_DATA, .paths = conf_paths, .path_count = 1, .file = conf_bytes, .file_size = sizeof conf_bytes - 1 },
};
static rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 2,
    .code_lo = IMG,
    .code_hi = VDSO + 3 * L_PAGE,
    .stack_size = 0x800000,
    .hwcap = 0x178bfbff,
    .image_id = image_id,
    .vdso_base = VDSO,
};

static char *g_args[] = { "prog", "one", "two words" };

static rl_ctx *boot(void)
{
    rl_x64_set_trampoline(1);
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 3, g_args, &c) != 0)
        return NULL;
    return c;
}

static rl_x64_regs shadow;

static rl_x64_regs *regs(rl_ctx *c)
{
    rl_x64_regs_get(c, &shadow);
    return &shadow;
}

static void sync(rl_ctx *c) { rl_x64_regs_set(c, &shadow); }

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

static uint64_t rd64(uint64_t a)
{
    uint64_t v;
    memcpy(&v, at(a), 8);
    return v;
}

static uint32_t rd32(uint64_t a)
{
    uint32_t v;
    memcpy(&v, at(a), 4);
    return v;
}

static void wr64(uint64_t a, uint64_t v) { memcpy(at(a), &v, 8); }

static void put_str(uint64_t a, const char *s) { memcpy(at(a), s, strlen(s) + 1); }

static int64_t sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    rl_x64_regs *r = regs(c);
    r->r[RL_X64_RAX] = nr;
    r->r[RL_X64_RDI] = a0;
    r->r[RL_X64_RSI] = a1;
    r->r[RL_X64_RDX] = a2;
    r->r[RL_X64_R10] = a3;
    r->r[RL_X64_R8] = a4;
    r->r[RL_X64_R9] = a5;
    r->rip = IMG + 0x150;
    r->rflags = 0x246;
    sync(c);
    int rc = rl_syscall(c, rl_mem_base());
    return rc == RL_PENDING ? INT64_MIN : (int64_t)regs(c)->r[RL_X64_RAX];
}

/** @brief The XSAVE area size the CPU layer's XCR0 gives a frame: with AVX only when the layer lifts it. */
static uint32_t xsave_expected(void)
{
    return (rl_x64_xcr0() & RL_X64_XF_AVX) ? X64_XSAVE_AVX_BYTES : X64_XSAVE_SSE_BYTES;
}

TEST(x64_ldt_and_io_permissions_validate_arguments_first)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, 172, 4, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 172, 1, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, 172, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 173, 65535, 2, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 173, 0, 0, 1, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 173, 0, 1, 1, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, 173, 0, 1, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 154, 0, 0, 16, 0, 0, 0), 0);
    const uint32_t buf = IMG + L_PAGE;
    uint32_t d[4] = {7, 0x12345000, 0xfffff, 0x51};
    CHECK_EQ(sys(c, 154, 2, buf, 256, 0, 0, 0), 128);
    memcpy(at(buf), d, sizeof d);
    CHECK_EQ(sys(c, 154, 0x11, buf, 16, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 154, 0, buf, 128, 0, 0, 0), 128);
    CHECK_EQ(rd32(buf + 56), 0x5000ffff);
    CHECK_EQ(rd32(buf + 60), 0x12dff334);
    d[1] = d[2] = 0;
    d[3] = 0x28;
    memcpy(at(buf), d, sizeof d);
    CHECK_EQ(sys(c, 154, 0x11, buf, 16, 0, 0, 0), 0);
    CHECK_EQ(sys(c, 154, 0, buf, 128, 0, 0, 0), 128);
    CHECK_EQ(rd32(buf + 56), 0);
    CHECK_EQ(rd32(buf + 60), 0);
    CHECK_EQ((int32_t)sys(c, 154, 1, 0, 15, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 154, 1, 0, 16, 0, 0, 0), (uint32_t)-L_EFAULT);
}

TEST(x64_uprobe_outside_a_kernel_trampoline_is_a_protocol_error)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, 336, 0, 0, 0, 0, 0, 0), -71);
}

TEST(the_initial_stack_has_8_byte_words_and_the_x86_64_auxiliary_vector)
{
    setenv("RELIFT_LX_TEST", "value", 1);
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t sp = regs(c)->r[RL_X64_RSP];
    CHECK_EQ(sp % 16, 0);
    CHECK_EQ(rd64(sp), 3);
    CHECK(strcmp((char *)at(rd64(sp + 8)), "prog") == 0);
    CHECK(strcmp((char *)at(rd64(sp + 16)), "one") == 0);
    CHECK(strcmp((char *)at(rd64(sp + 24)), "two words") == 0);
    CHECK_EQ(rd64(sp + 32), 0);
    uint64_t env = sp + 40;
    bool found = false;
    for (; rd64(env); env += 8)
        if (strcmp((char *)at(rd64(env)), "RELIFT_LX_TEST=value") == 0)
            found = true;
    CHECK(found);
    uint64_t pagesz = 0, entry = 0, phdr = 0, hwcap = 0, platform = 0, minsig = 0, sysinfo = 0;
    uint64_t aux = env + 8;
    for (; rd64(aux); aux += 16) {
        uint64_t v = rd64(aux + 8);
        switch (rd64(aux)) {
        case L_AT_PAGESZ: pagesz = v; break;
        case L_AT_ENTRY: entry = v; break;
        case L_AT_PHDR: phdr = v; break;
        case L_AT_HWCAP: hwcap = v; break;
        case L_AT_PLATFORM: platform = v; break;
        case L_AT_MINSIGSTKSZ: minsig = v; break;
        case X64_AT_SYSINFO_EHDR: sysinfo = v; break;
        default: break;
        }
    }
    CHECK_EQ(pagesz, 4096);
    CHECK_EQ(entry, IMG + 0x100);
    CHECK_EQ(phdr, IMG + 0x40);
    CHECK_EQ(hwcap, 0x178bfbff);
    CHECK_EQ(sysinfo, VDSO);
    CHECK(minsig > X64_FRAME_BYTES + xsave_expected());
    CHECK(strcmp((char *)at(platform), "x86_64") == 0);
    CHECK_EQ(regs(c)->rflags, 0x202);
    CHECK_EQ(regs(c)->cs, 0x33);
}

TEST(a_system_call_takes_rdi_rsi_rdx_r10_r8_r9_and_clobbers_rcx_and_r11)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, X64_getpid, 0, 0, 0, 0, 0, 0), lx.pid);
    CHECK_EQ(regs(c)->r[RL_X64_RCX], IMG + 0x150);
    CHECK_EQ(regs(c)->r[RL_X64_R11], 0x246);
    CHECK_EQ(sys(c, 9999, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    put_str(0x401000, "x");
    CHECK_EQ(sys(c, X64_write, 1, 0x401000, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_close, 99, 0, 0, 0, 0, 0), -L_EBADF);
}

TEST(mmap_takes_a_byte_offset_and_the_guest_space_is_39_bits)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(lx.vm.size, 1ull << 39);
    put_str(0x401000, "/lib/gconv/conf");
    int64_t fd = sys(c, X64_open, 0x401000, 0, 0, 0, 0, 0);
    CHECK(fd >= 3);
    int64_t m = sys(c, X64_mmap, 0, L_PAGE, L_PROT_READ, L_MAP_PRIVATE, (uint64_t)fd, 0);
    CHECK(m > 0);
    CHECK(memcmp(at((uint64_t)m), "alias a b\n", 10) == 0);
    int64_t anon = sys(c, X64_mmap, 0, 3 * L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, ~0ull, 0);
    CHECK(anon > 0 && anon + 3 * (int64_t)L_PAGE <= (int64_t)lx.stack_lo);
    CHECK_EQ(sys(c, X64_munmap, (uint64_t)anon, 3 * L_PAGE, 0, 0, 0, 0), 0);
}

TEST(arch_prctl_sets_and_gets_the_fs_and_gs_bases)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, X64_arch_prctl, X64_ARCH_SET_FS, 0x7000, 0, 0, 0, 0), 0);
    CHECK_EQ(regs(c)->fs_base, 0x7000);
    CHECK_EQ(sys(c, X64_arch_prctl, X64_ARCH_SET_GS, 0x8000, 0, 0, 0, 0), 0);
    CHECK_EQ(regs(c)->gs_base, 0x8000);
    CHECK_EQ(sys(c, X64_arch_prctl, X64_ARCH_GET_FS, 0x401100, 0, 0, 0, 0), 0);
    CHECK_EQ(rd64(0x401100), 0x7000);
    CHECK_EQ(sys(c, X64_arch_prctl, X64_ARCH_GET_GS, 0x401100, 0, 0, 0, 0), 0);
    CHECK_EQ(rd64(0x401100), 0x8000);
    CHECK_EQ(sys(c, X64_arch_prctl, X64_ARCH_SET_FS, 1ull << 47, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, X64_arch_prctl, 0x7777, 0, 0, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, X64_arch_prctl, X64_ARCH_GET_CPUID, 0, 0, 0, 0, 0), 1);
}

TEST(stat_has_the_x86_64_layout)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    put_str(0x401000, "/lib/gconv/conf");
    int64_t fd = sys(c, X64_open, 0x401000, 0, 0, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, X64_fstat, (uint64_t)fd, 0x401100, 0, 0, 0, 0), 0);
    CHECK_EQ(rd32(0x401100 + 24) & L_S_IFMT, L_S_IFREG);
    CHECK_EQ(rd64(0x401100 + 48), 10);
    CHECK(rd64(0x401100 + 56) > 0);
    CHECK_EQ(sys(c, X64_stat, 0x401000, 0x401200, 0, 0, 0, 0), 0);
    CHECK_EQ(rd64(0x401200 + 48), 10);
    CHECK_EQ(sys(c, X64_newfstatat, (uint64_t)(int64_t)L_AT_FDCWD, 0x401000, 0x401300, 0, 0, 0), 0);
    CHECK_EQ(rd64(0x401300 + 48), 10);
    CHECK_EQ(rd64(0x401300 + 16), rd64(0x401200 + 16));
}

TEST(open_flags_and_fcntl_use_the_x86_values)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    put_str(0x401000, "/dev/null");
    int64_t fd = sys(c, X64_open, 0x401000, L_O_NONBLOCK | 1, 0, 0, 0, 0);
    CHECK(fd >= 3);
    int64_t fl = sys(c, X64_fcntl, (uint64_t)fd, L_F_GETFL, 0, 0, 0, 0);
    CHECK(fl >= 0 && (fl & L_O_NONBLOCK) && (fl & 3) == 1);
    CHECK_EQ(sys(c, X64_close, (uint64_t)fd, 0, 0, 0, 0, 0), 0);
    put_str(0x401000, "/lib/gconv/conf");
    CHECK(sys(c, X64_open, 0x401000, X64_O_NOFOLLOW, 0, 0, 0, 0) >= 3);
}

TEST(epoll_events_are_packed_and_readv_takes_16_byte_iovecs)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, X64_pipe, 0x401000, 0, 0, 0, 0, 0), 0);
    int64_t fd = rd32(0x401000), wfd = rd32(0x401004);
    put_str(0x401050, "alias a b\n");
    CHECK_EQ(sys(c, X64_write, (uint64_t)wfd, 0x401050, 10, 0, 0, 0), 10);
    wr64(0x401100, 0x401200);
    wr64(0x401108, 5);
    wr64(0x401110, 0x401300);
    wr64(0x401118, 5);
    CHECK_EQ(sys(c, X64_readv, (uint64_t)fd, 0x401100, 2, 0, 0, 0), 10);
    CHECK(memcmp(at(0x401200), "alias", 5) == 0);
    CHECK_EQ(sys(c, X64_pipe, 0x401010, 0, 0, 0, 0, 0), 0);
    int64_t ev = rd32(0x401010), evw = rd32(0x401014);
    int64_t ep = sys(c, X64_epoll_create1, 0, 0, 0, 0, 0, 0);
    CHECK(ev >= 3 && ep >= 3);
    uint8_t e[12] = { 0 };
    uint32_t in = 1;
    uint64_t data = 0x1122334455667788ull;
    memcpy(e, &in, 4);
    memcpy(e + 4, &data, 8);
    memcpy(at(0x401400), e, 12);
    CHECK_EQ(sys(c, X64_epoll_ctl, (uint64_t)ep, 1, (uint64_t)ev, 0x401400, 0, 0), 0);
    wr64(0x401500, 1);
    CHECK_EQ(sys(c, X64_write, (uint64_t)evw, 0x401500, 8, 0, 0, 0), 8);
    memset(at(0x401600), 0, 32);
    CHECK_EQ(sys(c, X64_epoll_wait, (uint64_t)ep, 0x401600, 4, 100, 0, 0), 1);
    CHECK_EQ(rd32(0x401600), 1);
    CHECK(memcmp(at(0x401604), &data, 8) == 0);
    CHECK_EQ(rd32(0x40160c), 0);
}

TEST(clone_registers_give_the_child_zero_its_stack_and_the_tls_pointer_from_r8)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    rl_x64_regs *cur = regs(c);
    cur->r[RL_X64_RSP] = 0x7fff0000;
    cur->rip = IMG + 0x200;
    cur->r[RL_X64_RAX] = 77;
    cur->r[RL_X64_RBX] = 0x1234;
    cur->fs_base = 0x1111;
    sync(c);
    struct rl_thread *rt = rl_thread_alloc();
    CHECK(rt != NULL);
    uint64_t a[6] = { L_CLONE_THREAD_SET | L_CLONE_SETTLS, 0x7fe00000, 0, 0, 0x2222, 0 };
    CHECK_EQ(lx_arch_clone_regs(rt->ctx, c, a[0], a), 0);
    rl_x64_regs n;
    rl_x64_regs_get(rt->ctx, &n);
    CHECK_EQ(n.r[RL_X64_RAX], 0);
    CHECK_EQ(n.r[RL_X64_RSP], 0x7fe00000);
    CHECK_EQ(n.r[RL_X64_RBX], 0x1234);
    CHECK_EQ(n.rip, IMG + 0x200);
    CHECK_EQ(n.fs_base, 0x2222);
    CHECK_EQ(lx_arch_clone_ctid_arg(), 3);
    rl_thread_free(rt);
}

static uint64_t seen_sig, seen_info, seen_uc, seen_ret, seen_rip, seen_rax, seen_rsp, seen_fp, seen_xsave_size, seen_magic2, seen_flags;
static uint8_t seen_xmm1[16], seen_ymm1[16];

static uint64_t rt_handler(rl_ctx *c, uint8_t *mem)
{
    rl_x64_regs *r = regs(c);
    uint64_t sp = r->r[RL_X64_RSP];
    seen_ret = rd64(sp);
    seen_sig = r->r[RL_X64_RDI];
    seen_info = r->r[RL_X64_RSI];
    seen_uc = r->r[RL_X64_RDX];
    uint64_t sc = seen_uc + X64_UC_MCONTEXT;
    seen_flags = rd64(seen_uc + X64_UC_FLAGS);
    seen_rip = rd64(sc + X64_SC_RIP);
    seen_rax = rd64(sc + X64_SC_RAX);
    seen_rsp = rd64(sc + X64_SC_RSP);
    seen_fp = rd64(sc + X64_SC_FPSTATE);
    seen_xsave_size = rd32(seen_fp + X64_FX_SW_RESERVED + 16);
    seen_magic2 = rd32(seen_fp + seen_xsave_size);
    memcpy(seen_xmm1, at(seen_fp + 160 + 16), 16);
    if (seen_xsave_size == X64_XSAVE_AVX_BYTES)
        memcpy(seen_ymm1, at(seen_fp + X64_XSAVE_YMMH + 16), 16);
    wr64(sc + X64_SC_RAX, 0x4242);
    memset(at(seen_fp + 160 + 16), 0x77, 16);
    if (seen_xsave_size == X64_XSAVE_AVX_BYTES)
        memset(at(seen_fp + X64_XSAVE_YMMH + 16), 0x88, 16);
    r->r[RL_X64_RAX] = X64_rt_sigreturn;
    sync(c);
    rl_syscall(c, mem);
    return RL_PENDING;
}

TEST(an_rt_sigframe_has_the_kernel_layout_with_an_xsave_area_and_sigreturn_restores_it)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t act[4] = { IMG + 0x200, L_SA_SIGINFO | L_SA_RESTORER, IMG + 0x300, 0 };
    memcpy(at(0x401000), act, 32);
    CHECK_EQ(sys(c, X64_rt_sigaction, L_SIGUSR1, 0x401000, 0, 8, 0, 0), 0);
    CHECK_EQ(rl_dispatch_set(IMG + 0x200, rt_handler), 0);
    rl_x64_regs *r = regs(c);
    r->r[RL_X64_RBX] = 0xb0b;
    sync(c);
    memset(&c->xmm[1], 0x11, 16);
    memset(&c->ymmh[1], 0x22, 16);
    uint64_t sp0 = r->r[RL_X64_RSP];
    sys(c, X64_tgkill, (uint64_t)lx.pid, (uint64_t)lx_cur()->tid, L_SIGUSR1, 0, 0, 0);
    CHECK_EQ(seen_sig, L_SIGUSR1);
    CHECK_EQ(seen_ret, IMG + 0x300);
    CHECK_EQ(seen_info, seen_uc + X64_UCONTEXT_BYTES);
    CHECK_EQ(seen_flags, X64_UC_FP_XSTATE | X64_UC_SIGCONTEXT_SS);
    CHECK_EQ(seen_rip, IMG + 0x150);
    CHECK_EQ(seen_rax, 0);
    CHECK_EQ(seen_rsp, sp0);
    CHECK_EQ(seen_fp % 64, 0);
    CHECK(seen_fp >= seen_info + 128);
    CHECK(seen_fp < sp0 - X64_REDZONE);
    CHECK_EQ(seen_xsave_size, xsave_expected());
    CHECK_EQ(seen_magic2, X64_FP_XSTATE_MAGIC2);
    CHECK_EQ(seen_xmm1[0], 0x11);
    if (rl_x64_xcr0() & RL_X64_XF_AVX)
        CHECK_EQ(seen_ymm1[0], 0x22);
    CHECK_EQ((seen_ret == IMG + 0x300) ? ((seen_info - X64_UCONTEXT_BYTES - X64_FRAME_UC + 8) % 16) : 1, 0);
    r = regs(c);
    CHECK_EQ(r->r[RL_X64_RAX], 0x4242);
    CHECK_EQ(r->r[RL_X64_RSP], sp0);
    CHECK_EQ(r->rip, IMG + 0x150);
    CHECK_EQ(r->r[RL_X64_RBX], 0xb0b);
    CHECK_EQ(((uint8_t *)&c->xmm[1])[3], 0x77);
    if (rl_x64_xcr0() & RL_X64_XF_AVX)
        CHECK_EQ(((uint8_t *)&c->ymmh[1])[3], 0x88);
}

TEST(a_handler_without_a_restorer_cannot_be_delivered)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint64_t act[4] = { IMG + 0x200, 0, 0, 0 };
    memcpy(at(0x401000), act, 32);
    CHECK_EQ(sys(c, X64_rt_sigaction, L_SIGUSR2, 0x401000, 0, 8, 0, 0), 0);
    CHECK_EQ(rl_dispatch_set(IMG + 0x200, rt_handler), 0);
    CHECK_EQ(sys(c, X64_tgkill, (uint64_t)lx.pid, (uint64_t)lx_cur()->tid, L_SIGUSR2, 0, 0, 0), INT64_MIN);
}

TEST(uname_reports_x86_64_and_time_stores_eight_bytes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, X64_uname, 0x401000, 0, 0, 0, 0, 0), 0);
    CHECK(strcmp((char *)at(0x401000 + 4 * 65), "x86_64") == 0);
    wr64(0x401100, 0);
    int64_t t = sys(c, X64_time, 0x401100, 0, 0, 0, 0, 0);
    CHECK(t > 1700000000);
    CHECK_EQ(rd64(0x401100), (uint64_t)t);
    CHECK_EQ(sys(c, X64_clock_gettime, L_CLOCK_REALTIME, 0x401200, 0, 0, 0, 0), 0);
    CHECK(rd64(0x401200) > 1700000000u);
}

/** @brief The address of the dynamic symbol name in the ELF image mapped at base, through its DT_HASH chain table; 0 when absent. */
static uint64_t vdso_symbol(uint64_t base, const char *name)
{
    uint64_t phoff = rd64(base + 32);
    uint32_t phnum = rd32(base + 56) & 0xffff;
    uint64_t dyn = 0;
    for (uint32_t i = 0; i < phnum; i++) {
        uint64_t ph = base + phoff + 56ull * i;
        if (rd32(ph) == 2)
            dyn = base + rd64(ph + 16);
    }
    uint64_t symtab = 0, strtab = 0, hash = 0;
    for (; dyn && rd64(dyn); dyn += 16) {
        uint64_t v = base + rd64(dyn + 8);
        switch (rd64(dyn)) {
        case 6: symtab = v; break;
        case 5: strtab = v; break;
        case 4: hash = v; break;
        default: break;
        }
    }
    uint32_t nchain = rd32(hash + 4);
    for (uint32_t i = 1; i < nchain; i++) {
        uint64_t sym = symtab + 24ull * i;
        if (strcmp((char *)at(strtab + rd32(sym)), name) == 0)
            return base + rd64(sym + 8);
    }
    return 0;
}

TEST(the_vdso_is_an_elf_image_whose_clock_calls_enter_the_layer_with_syscall)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK(lx_ok(VDSO, LX_X64_VDSO_SPAN, RL_VM_R | RL_VM_X));
    CHECK(!lx_ok(VDSO, 1, RL_VM_W));
    CHECK(memcmp(at(VDSO), "\177ELF", 4) == 0);
    static const struct {
        const char *name;
        uint8_t nr;
    } calls[] = { { "__vdso_clock_gettime", 228 }, { "__vdso_gettimeofday", 96 }, { "__vdso_time", 201 }, { "__vdso_clock_getres", 229 } };
    for (unsigned i = 0; i < sizeof calls / sizeof calls[0]; i++) {
        uint64_t f = vdso_symbol(VDSO, calls[i].name);
        CHECK(f != 0);
        const uint8_t code[8] = { 0xb8, calls[i].nr, 0, 0, 0, 0x0f, 0x05, 0xc3 };
        CHECK(f != 0 && memcmp(at(f), code, 8) == 0);
    }
    CHECK_EQ(vdso_symbol(VDSO, "__vdso_nothing"), 0);
}

TEST(the_interval_timer_calls_take_four_8_byte_longs)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    /* struct itimerval: interval (sec, usec), then value (sec, usec). */
    wr64(0x401000, 0);
    wr64(0x401008, 250000);
    wr64(0x401010, 30);
    wr64(0x401018, 0);
    memset(at(0x401100), 0xee, 40);
    CHECK_EQ(sys(c, X64_setitimer, 0, 0x401000, 0x401100, 0, 0, 0), 0);
    CHECK_EQ(rd64(0x401100), 0);
    CHECK_EQ(rd64(0x401118), 0);
    CHECK_EQ(rd64(0x401120), 0xeeeeeeeeeeeeeeeeull);
    CHECK_EQ(sys(c, X64_getitimer, 0, 0x401200, 0, 0, 0, 0), 0);
    CHECK_EQ(rd64(0x401200), 0);
    CHECK_EQ(rd64(0x401208), 250000);
    CHECK(rd64(0x401210) == 29 || rd64(0x401210) == 30);
    CHECK(rd64(0x401218) < 1000000);
    memset(at(0x401000), 0, 32);
    CHECK_EQ(sys(c, X64_setitimer, 0, 0x401000, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, X64_getitimer, 3, 0x401200, 0, 0, 0, 0), -L_EINVAL);
}

TEST(pselect6_takes_8_byte_fd_set_words_and_a_16_byte_timespec)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, X64_pipe, 0x401000, 0, 0, 0, 0, 0), 0);
    uint64_t fd = rd32(0x401000), wfd = rd32(0x401004);
    CHECK(fd < 64);
    wr64(0x401100, 1ull << fd);
    wr64(0x401200, 0);
    wr64(0x401208, 1000000);
    CHECK_EQ(sys(c, X64_pselect6, fd + 1, 0x401100, 0, 0, 0x401200, 0), 0);
    CHECK_EQ(rd64(0x401100), 0);
    put_str(0x401300, "x");
    CHECK_EQ(sys(c, X64_write, wfd, 0x401300, 1, 0, 0, 0), 1);
    wr64(0x401100, 1ull << fd);
    wr64(0x401208, 0);
    CHECK_EQ(sys(c, X64_pselect6, fd + 1, 0x401100, 0, 0, 0x401200, 0), 1);
    CHECK_EQ(rd64(0x401100), 1ull << fd);
}

TEST(the_socket_ids_and_inotify_calls_reach_the_layer_from_x86_64)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    /* socketpair, sendto, recvfrom: bytes cross a unix stream pair. */
    CHECK_EQ(sys(c, X64_socketpair, 1, 1, 0, 0x401000, 0, 0), 0);
    uint64_t s0 = rd32(0x401000), s1 = rd32(0x401004);
    put_str(0x401100, "ping");
    CHECK_EQ(sys(c, X64_sendto, s0, 0x401100, 4, 0, 0, 0), 4);
    CHECK_EQ(sys(c, X64_recvfrom, s1, 0x401200, 16, 0, 0, 0), 4);
    CHECK(memcmp(at(0x401200), "ping", 4) == 0);
    CHECK_EQ(sys(c, X64_shutdown, s0, 2, 0, 0, 0, 0), 0);
    int64_t s = sys(c, X64_socket, 1, 1, 0, 0, 0, 0);
    CHECK(s >= 0);
    CHECK_EQ(sys(c, X64_close, (uint64_t)s, 0, 0, 0, 0, 0), 0);
    /* getresuid writes three ids; sched_getscheduler names a policy. */
    memset(at(0x401300), 0xee, 12);
    CHECK_EQ(sys(c, X64_getresuid, 0x401300, 0x401304, 0x401308, 0, 0, 0), 0);
    CHECK(rd32(0x401300) != 0xeeeeeeeeu && rd32(0x401308) != 0xeeeeeeeeu);
    CHECK(sys(c, X64_sched_getscheduler, 0, 0, 0, 0, 0, 0) >= 0);
    /* inotify: init1 rejects unknown flags, a watch gets a descriptor. Only a
     * Linux host has inotify; elsewhere the layer answers ENOSYS. */
    CHECK_EQ(sys(c, X64_inotify_init1, 0x1234, 0, 0, 0, 0, 0), -L_EINVAL);
    int64_t fd = sys(c, X64_inotify_init1, 04000, 0, 0, 0, 0, 0);
#if defined(__linux__)
    CHECK(fd >= 0);
    put_str(0x401400, "/");
    CHECK(sys(c, X64_inotify_add_watch, (uint64_t)fd, 0x401400, 0x100, 0, 0, 0) >= 1);
#else
    CHECK_EQ(fd, -L_ENOSYS);
#endif
}

TEST(fork_and_vfork_give_the_child_zero_and_wait4_reports_its_status)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
#if defined(_WIN32)
    CHECK_EQ(sys(c, X64_fork, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    t_skip("a Windows host has no fork: relift runs the program as one process, so fork and clone3 without CLONE_THREAD are ENOSYS there");
    return;
#endif
    int64_t pid = sys(c, X64_fork, 0, 0, 0, 0, 0, 0);
    if (pid == 0)
        _Exit(5);
    CHECK(pid > 0);
    wr64(0x401f00, 0xdeadbeefdeadbeefull);
    CHECK_EQ(sys(c, X64_wait4, (uint64_t)pid, 0x401f00, 0, 0, 0, 0), pid);
    CHECK_EQ(rd32(0x401f00), 5u << 8);
    pid = sys(c, X64_vfork, 0, 0, 0, 0, 0, 0);
    if (pid == 0)
        _Exit(6);
    CHECK(pid > 0);
    CHECK_EQ(sys(c, X64_wait4, (uint64_t)pid, 0x401f00, 0, 0, 0, 0), pid);
    CHECK_EQ(rd32(0x401f00), 6u << 8);
}

TEST(pause_waits_for_a_signal_and_is_interrupted_by_the_signal)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
#if defined(_WIN32)
    CHECK_EQ(sys(c, X64_fork, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
    t_skip("a Windows host has no fork: relift runs the program as one process, so fork and clone3 without CLONE_THREAD are ENOSYS there");
    return;
#endif
    int64_t pid = sys(c, X64_fork, 0, 0, 0, 0, 0, 0);
    if (pid == 0) {
        for (int i = 0; i < 5000 && !lx_signal_ready(); i++)
            rl_sleep_ns(1000000);
        int64_t r = sys(c, X64_pause, 0, 0, 0, 0, 0, 0);
        _Exit(r < 0 && r != -L_ENOSYS ? 9 : 8);
    }
    CHECK(pid > 0);
    rl_sleep_ns(100000000);
    CHECK_EQ(sys(c, X64_kill, (uint64_t)pid, 15, 0, 0, 0, 0), 0);
    wr64(0x401f00, 0xdeadbeefdeadbeefull);
    CHECK_EQ(sys(c, X64_wait4, (uint64_t)pid, 0x401f00, 0, 0, 0, 0), pid);
    CHECK_EQ(rd32(0x401f00), 9u << 8);
}
