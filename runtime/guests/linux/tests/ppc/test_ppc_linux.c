/**
 * @file test_ppc_linux.c
 * @brief The Linux layer as a 32-bit PowerPC guest reaches it: `sc` with the
 * PowerPC numbers in r0 and the arguments in r3 to r8, the result in r3 with
 * CR0.SO and a positive errno on failure, the big-endian initial stack and
 * auxiliary vector, struct stat64's PowerPC layout, the 32-bit forms of
 * itimerval and pselect6's timespec, and the rt signal frame, over the
 * PowerPC CPU layer (runtime/cpus/ppc).
 */
#include "abi_ppc.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostfsat.h"
#include "lxmisc.h"
#include "sys_fs.h"
#include "linux_priv.h"
#include "ppc.h"
#include "runner.h"

#include <string.h>

enum { IMG = 0x10000000, DATA = IMG + 0x1000 };

static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { DATA, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t image[2 * L_PAGE];
static const uint8_t image_id[32] = { 0 };
static const char *const module_paths[] = { "/ppc-fixture/prog" };
static const rl_linux_module modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .paths = module_paths,
        .path_count = 1,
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
    .hwcap = PPC_HWCAP_750,
    .image_id = image_id,
};

static char *g_args[] = { "prog", "one", "two words" };

static rl_ctx *boot(void)
{
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 3, g_args, &c) != 0)
        return NULL;
    return c;
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

/** @brief The big-endian word at guest address a. */
static uint32_t be32(uint64_t a) { return (uint32_t)at(a)[0] << 24 | (uint32_t)at(a)[1] << 16 | (uint32_t)at(a)[2] << 8 | at(a)[3]; }

static uint64_t be64(uint64_t a) { return (uint64_t)be32(a) << 32 | be32(a + 4); }

static void wbe32(uint64_t a, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        at(a)[i] = (uint8_t)(v >> (24 - 8 * i));
}

/** @brief Runs system call nr through `sc`; the result is r3, negated when CR0.SO is set, as musl reads it. */
static int64_t sys(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5)
{
    c->r[0] = nr;
    c->r[3] = a0;
    c->r[4] = a1;
    c->r[5] = a2;
    c->r[6] = a3;
    c->r[7] = a4;
    c->r[8] = a5;
    c->pc = IMG + 0x204;
    int rc = rl_ppc_trap(c, rl_mem_base(), RL_PPC_TRAP_SC);
    if (rc == RL_PENDING)
        return INT64_MIN;
    return c->cr[3] ? -(int64_t)c->r[3] : (int64_t)(int32_t)c->r[3];
}

#if defined(__linux__)
#include "../mlock_refusal.h"

TEST(mlock_host_refusal_keeps_prior_locks_and_guest_quota)
{
    check_lock_refusal(boot(), 150, 151, 205);
}
#endif

TEST(ppc_mount_setattr_checks_the_fifth_argument_before_accessing_guest_memory)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, 442, 0, 0, 0, 0, 31, 0), -L_EINVAL);
    CHECK_EQ(sys(c, 442, 0, 0, 0, 0, L_PAGE + 1, 0), -L_E2BIG);
    CHECK_EQ(sys(c, 442, 0, 0, 1, 0, L_PAGE + 1, 0), -L_EINVAL);
}

TEST(ppc_xattrat_preserves_the_value_address_and_checks_extension_bytes)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA + 64), "user.x", 7);
    wbe32(DATA, 1);
    wbe32(DATA + 4, DATA + 64);
    wbe32(DATA + 8, 1);
    wbe32(DATA + 12, 0);
    wbe32(DATA + 16, 1);
    CHECK_EQ(sys(c, 463, 0, 0, 0, DATA + 64, DATA, 20), -L_E2BIG);
    wbe32(DATA + 16, 0);
    CHECK_EQ(sys(c, 463, 0, DATA + 64, 0, DATA + 64, DATA, 20), -L_EFAULT);
    wbe32(DATA + 8, 65537);
    CHECK_EQ(sys(c, 463, 0, DATA + 64, 0, DATA + 64, DATA, 16), -L_E2BIG);
}

TEST(ppc_the_initial_stack_is_big_endian_with_the_ppc_auxiliary_vector)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK(lx_guest_big);
    uint64_t sp = lx_arch_sp(c);
    CHECK_EQ(sp % 16, 0);
    CHECK_EQ(be32(sp), 3);
    CHECK_EQ(strcmp((const char *)at(be32(sp + 4)), "prog"), 0);
    CHECK_EQ(strcmp((const char *)at(be32(sp + 12)), "two words"), 0);
    CHECK_EQ(be32(sp + 16), 0);
    uint64_t p = sp + 20;
    while (be32(p))
        p += 4;
    p += 4;
    bool hwcap = false, pagesz = false, dcache = false;
    for (; be32(p) != L_AT_NULL; p += 8) {
        hwcap |= be32(p) == L_AT_HWCAP && be32(p + 4) == PPC_HWCAP_750;
        pagesz |= be32(p) == L_AT_PAGESZ && be32(p + 4) == 4096;
        dcache |= be32(p) == PPC_AT_DCACHEBSIZE && be32(p + 4) == 32;
    }
    CHECK(hwcap);
    CHECK(pagesz);
    CHECK(dcache);
}

TEST(ppc_sc_results_and_errors_use_cr0_so)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, PPC_getpid, 0, 0, 0, 0, 0, 0), (int64_t)lx.pid);
    CHECK_EQ(c->cr[3], 0);
    CHECK_EQ(sys(c, PPC_close, 999, 0, 0, 0, 0, 0), -L_EBADF);
    CHECK_EQ(c->cr[3], 1);
    CHECK_EQ(c->r[3], L_EBADF);
    CHECK_EQ(sys(c, 9999, 0, 0, 0, 0, 0, 0), -L_ENOSYS);
}

TEST(ppc_write_and_pipe_fds_are_big_endian_words)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(sys(c, PPC_pipe, DATA, 0, 0, 0, 0, 0), 0);
    uint32_t r = be32(DATA), w = be32(DATA + 4);
    CHECK(r > 2 && w == r + 1);
    memcpy(at(DATA + 0x100), "hi\n", 3);
    CHECK_EQ(sys(c, PPC_write, w, DATA + 0x100, 3, 0, 0, 0), 3);
    CHECK_EQ(sys(c, PPC_read, r, DATA + 0x200, 16, 0, 0, 0), 3);
    CHECK(memcmp(at(DATA + 0x200), "hi\n", 3) == 0);
    CHECK_EQ(sys(c, PPC_fstat64, r, DATA + 0x300, 0, 0, 0, 0), 0);
    CHECK_EQ(be32(DATA + 0x300 + 16) & L_S_IFMT, L_S_IFIFO);
    CHECK_EQ(sys(c, PPC_close, r, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, PPC_close, w, 0, 0, 0, 0, 0), 0);
}

TEST(ppc_legacy_stat_and_dirent_records_are_big_endian)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), "/ppc-fixture/prog", sizeof "/ppc-fixture/prog");
    memset(at(DATA + 0x100), 0xa7, 33);
    CHECK_EQ(sys(c, 18, DATA, DATA + 0x100, 0, 0, 0, 0), 0);
    CHECK_EQ(be32(DATA + 0x100) & 0xffff, 0x1000);
    CHECK_EQ((be32(DATA + 0x104) >> 16) & L_S_IFMT, L_S_IFREG);
    CHECK_EQ(at(DATA + 0x120)[0], 0xa7);
    int64_t f = sys(c, PPC_open, DATA, 0, 0, 0, 0, 0);
    CHECK(f >= 0);
    CHECK_EQ(sys(c, 28, f, DATA + 0x200, 0, 0, 0, 0), 0);
    CHECK(memcmp(at(DATA + 0x100), at(DATA + 0x200), 32) == 0);
    CHECK_EQ(sys(c, 84, DATA, DATA + 0x200, 0, 0, 0, 0), 0);
    CHECK(memcmp(at(DATA + 0x100), at(DATA + 0x200), 32) == 0);
    CHECK_EQ(sys(c, PPC_close, f, 0, 0, 0, 0, 0), 0);
    memcpy(at(DATA), "/ppc-fixture", sizeof "/ppc-fixture");
    f = sys(c, PPC_open, DATA, PPC_O_DIRECTORY, 0, 0, 0, 0);
    CHECK(f >= 0);
    CHECK_EQ(sys(c, 89, f, DATA + 0x300, 1, 0, 0, 0), 1);
    CHECK_EQ(be32(DATA + 0x300), 0x901);
    CHECK_EQ(be32(DATA + 0x304), 1);
    CHECK_EQ(at(DATA + 0x30a)[0], '.');
    CHECK_EQ(at(DATA + 0x30b)[0], 0);
    CHECK_EQ(sys(c, 141, f, DATA + 0x300, 1, 0, 0, 0), -L_EINVAL);
    CHECK(sys(c, 141, f, DATA + 0x300, 128, 0, 0, 0) > 0);
    CHECK_EQ(be32(DATA + 0x300), 0x902);
    CHECK_EQ(be32(DATA + 0x304), 2);
    CHECK_EQ(strcmp((const char *)at(DATA + 0x30a), ".."), 0);
    CHECK_EQ(sys(c, PPC_close, f, 0, 0, 0, 0, 0), 0);
}

TEST(ppc_native_stat_record_uses_32_bit_mode_and_ids)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), "/ppc-fixture/prog", sizeof "/ppc-fixture/prog");
    const uint32_t out = DATA + 0x100;
    memset(at(out), 0xff, 73);
    CHECK_EQ(sys(c, 106, DATA, out, 0, 0, 0, 0), 0);
    CHECK_EQ(be32(out + 4), 0x1000);
    CHECK_EQ(be32(out + 8), L_S_IFREG | 0755);
    CHECK_EQ(be32(out + 12), 0x00010000);
    CHECK_EQ(be32(out + 16), 0);
    CHECK_EQ(be32(out + 20), 0);
    CHECK_EQ(be32(out + 28), sizeof image);
    CHECK_EQ(be32(out + 32), 4096);
    CHECK_EQ(be32(out + 64), 0);
    CHECK_EQ(be32(out + 68), 0);
    CHECK_EQ(at(out + 72)[0], 0xff);
    CHECK_EQ(sys(c, 106, DATA, 1, 0, 0, 0, 0), -L_EFAULT);
}

TEST(ppc_shared_cachestat_reads_and_writes_big_endian_records)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), "/ppc-fixture/prog", sizeof "/ppc-fixture/prog");
    int64_t fd = sys(c, PPC_open, DATA, 0, 0, 0, 0, 0);
    CHECK(fd >= 0);
    const uint32_t in = DATA + 0x100, out = DATA + 0x200;
    memset(at(in), 0, 16);
    wbe32(in + 4, L_PAGE);
    wbe32(in + 12, L_PAGE);
    memset(at(out), 0x5a, 41);
    uint64_t args[6] = { (uint64_t)fd, in, out, 0 };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_cachestat, args), 0);
    CHECK_EQ(be64(out), 1);
    for (int i = 1; i < 5; ++i)
        CHECK_EQ(be64(out + i * 8), 0);
    CHECK_EQ(at(out + 40)[0], 0x5a);
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
}

TEST(ppc_shared_file_setattr_validates_flags_in_guest_order)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), "", 1);
    const uint32_t in = DATA + 0x100;
    memset(at(in), 0, 32);
    wbe32(in + 4, 0x80);
    uint64_t args[6] = { (uint64_t)(int64_t)L_AT_FDCWD, DATA, in, 32, 0 };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_file_setattr, args), -L_ENOENT);
    wbe32(in, 1);
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_file_setattr, args), -L_EINVAL);
    wbe32(in, 0);
    at(in + 24)[0] = 1;
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_file_setattr, args), -L_E2BIG);
}

#if defined(__linux__)
TEST(ppc_shared_file_getattr_writes_big_endian_fields_and_a_zero_tail)
{
    T_SCOPED_DIR(d);
    CHECK(t_scoped_dir_make(&d, "relift-ppc-attrs-XXXXXX"));
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const size_t n = strlen(d.path);
    CHECK(n < 240);
    memcpy(at(DATA), d.path, n);
    memcpy(at(DATA + n), "/attr", sizeof "/attr");
    int64_t fd = sys(c, PPC_open, DATA, 0102, 0600, 0, 0, 0);
    CHECK(fd >= 0);
    hfa_attr fa = { .xflags = 0x80 };
    CHECK_EQ(hfa_fileattr(true, lx_host_fd((int)fd), NULL, false, &fa), 0);
    CHECK_EQ(hfa_fileattr(false, lx_host_fd((int)fd), NULL, false, &fa), 0);
    CHECK((fa.xflags & 0x80) != 0);
    const uint32_t out = DATA + 0x100;
    memset(at(out), 0x5a, 33);
    uint64_t args[6] = { (uint64_t)fd, 0, out, 32, L_AT_EMPTY_PATH };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_file_getattr, args), 0);
    CHECK_EQ(be64(out), fa.xflags);
    CHECK_EQ(be32(out + 8), fa.extsize);
    CHECK_EQ(be32(out + 12), fa.nextents);
    CHECK_EQ(be32(out + 16), fa.projid);
    CHECK_EQ(be32(out + 20), fa.cowextsize);
    CHECK_EQ(be64(out + 24), 0);
    CHECK_EQ(at(out + 32)[0], 0x5a);
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
}
#endif

TEST(ppc_shared_mempolicy_writes_the_policy_in_guest_order)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t mask = DATA + 0x100, mode = DATA + 0x200;
    wbe32(mask, 1);
    wbe32(mask + 4, 0);
    uint64_t set[6] = { 2, mask, 64 };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_set_mempolicy, set), 0);
    memset(at(mode), 0x5a, 5);
    uint64_t get[6] = { mode, mask, 64 };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_get_mempolicy, get), 0);
    CHECK_EQ(be32(mode), 2);
    CHECK_EQ(at(mode + 4)[0], 0x5a);
    CHECK_EQ(be32(mask), 1);
    CHECK_EQ(be32(mask + 4), 0);
    uint64_t reset[6] = { 0 };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_set_mempolicy, reset), 0);
}

TEST(ppc_shared_move_pages_reads_guest_pointers)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t pages = DATA + 0x100, status = DATA + 0x200, nodes = DATA + 0x300;
    wbe32(pages, DATA);
    wbe32(nodes, 0);
    memset(at(status), 0x5a, 5);
    uint64_t query[6] = { 0, 1, pages, nodes, status, 2 };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_move_pages, query), 0);
    CHECK_EQ(be32(status), 0);
    CHECK_EQ(at(status + 4)[0], 0x5a);
    wbe32(nodes, 0x00000100);
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_move_pages, query), -L_ENODEV);
    CHECK_EQ(be32(status), 0);
}

TEST(ppc_shared_move_pages_writes_guest_status)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t pages = DATA + 0x100, status = DATA + 0x200;
    wbe32(pages, 0);
    memset(at(status), 0x5a, 5);
    uint64_t query[6] = { 0, 1, pages, 0, status };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_move_pages, query), 0);
    CHECK_EQ(be32(status), (uint32_t)-L_EFAULT);
    CHECK_EQ(at(status + 4)[0], 0x5a);
}

TEST(ppc_shared_signalfd_reads_a_big_endian_record)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t mask = DATA + 0x100, in = DATA + 0x200, out = DATA + 0x300;
    wbe32(mask, 1u << 9);
    wbe32(mask + 4, 0);
    CHECK_EQ(sys(c, PPC_rt_sigprocmask, 0, mask, 0, 8, 0, 0), 0);
    uint64_t args[6] = { (uint64_t)-1, mask, 8, L_O_NONBLOCK };
    int64_t fd = lx_dispatch(c, rl_mem_base(), NR_signalfd4, args);
    CHECK(fd >= 0);
    CHECK_EQ(sys(c, PPC_read, (uint32_t)fd, out, 128, 0, 0, 0), -L_EAGAIN);
    memset(at(in), 0, 128);
    wbe32(in, 10);
    wbe32(in + 8, (uint32_t)-1);
    wbe32(in + 12, 0x12345678);
    wbe32(in + 16, 0x76543210);
    wbe32(in + 20, 0x89abcdef);
    lx_signal_post_info(NULL, 10, at(in));
    memset(at(out), 0x5a, 129);
    CHECK_EQ(sys(c, PPC_read, (uint32_t)fd, out, 127, 0, 0, 0), -L_EINVAL);
    CHECK_EQ(sys(c, PPC_read, (uint32_t)fd, out, 128, 0, 0, 0), 128);
    static const uint8_t expected[128] = {
        [3] = 10, [8] = 0xff, 0xff, 0xff, 0xff,
        [12] = 0x12, 0x34, 0x56, 0x78, [16] = 0x76, 0x54, 0x32, 0x10,
        [44] = 0x89, 0xab, 0xcd, 0xef, [52] = 0x89, 0xab, 0xcd, 0xef,
    };
    CHECK_EQ(be32(out), 10);
    CHECK(memcmp(at(out), expected, sizeof expected) == 0);
    CHECK_EQ(at(out + 128)[0], 0x5a);
    CHECK_EQ(sys(c, PPC_read, (uint32_t)fd, out, 128, 0, 0, 0), -L_EAGAIN);
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
}

TEST(ppc_signalfd_selectors_keep_the_three_and_four_argument_abis)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t mask = DATA + 0x100, out = DATA + 0x200;
    wbe32(mask, 1u << 9);
    wbe32(mask + 4, 0);
    CHECK_EQ(sys(c, PPC_rt_sigprocmask, 0, mask, 0, 8, 0, 0), 0);
    int64_t fd = sys(c, 305, (uint32_t)-1, mask, 8, (uint32_t)-1, 0, 0);
    int64_t invalid_size = sys(c, 313, (uint32_t)-1, mask, 4, 0, 0, 0);
    unsigned absent = (fd == -L_ENOSYS) | ((invalid_size == -L_ENOSYS) << 1);
    CHECK_EQ(absent, 0);
    CHECK(fd >= 0);
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(invalid_size, -L_EINVAL);
    CHECK_EQ(sys(c, 313, (uint32_t)-1, mask, 8, 1, 0, 0), -L_EINVAL);
    fd = sys(c, 313, (uint32_t)-1, mask, 8, L_O_NONBLOCK | L_O_CLOEXEC, 0, 0);
    CHECK(fd >= 0);
    CHECK_EQ(sys(c, PPC_fcntl, (uint32_t)fd, L_F_GETFD, 0, 0, 0, 0), 1);
    CHECK_EQ(sys(c, PPC_read, (uint32_t)fd, out, 128, 0, 0, 0), -L_EAGAIN);
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
}

TEST(ppc_shared_file_handle_writes_and_reads_the_big_endian_header)
{
    T_SCOPED_DIR(d);
    CHECK(t_scoped_dir_make(&d, "relift-ppc-handle-XXXXXX"));
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const size_t n = strlen(d.path);
    CHECK(n < 240);
    memcpy(at(DATA), d.path, n);
    memcpy(at(DATA + n), "/handle", sizeof "/handle");
    int64_t fd = sys(c, PPC_open, DATA, 0102, 0600, 0, 0, 0);
    CHECK(fd >= 0);
    const uint32_t h = DATA + 0x100, mnt = DATA + 0x200;
    memset(at(h), 0x5a, 25);
    wbe32(h, 0);
    uint64_t args[6] = { (uint64_t)(int64_t)L_AT_FDCWD, DATA, h, mnt, 0 };
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_name_to_handle_at, args), -L_EOVERFLOW);
    CHECK_EQ(be32(h), 16);
    CHECK_EQ(be32(h + 4), 0x5a5a5a5a);
    CHECK_EQ(lx_dispatch(c, rl_mem_base(), NR_name_to_handle_at, args), 0);
    CHECK_EQ(be32(h), 16);
    CHECK_EQ(be32(h + 4), 0x72);
    CHECK_EQ(at(h + 24)[0], 0x5a);
    wbe32(h + 4, 0);
    const uint64_t request[6] = { (uint64_t)fd, h, 0 };
    int64_t rc = lx_dispatch(c, rl_mem_base(), NR_open_by_handle_at, request);
    CHECK(rc == -L_EPERM || rc == -116);
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
}

TEST(ppc_llseek_takes_its_offset_in_two_words_and_writes_a_big_endian_result)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), "m", 2);
    int64_t fd = sys(c, PPC_memfd_create, DATA, 0, 0, 0, 0, 0);
    CHECK(fd >= 0);
    CHECK_EQ(sys(c, PPC_llseek, (uint32_t)fd, 0, 0x1234, DATA + 0x100, L_SEEK_SET, 0), 0);
    CHECK_EQ(be64(DATA + 0x100), 0x1234);
}

/**
 * setitimer reads struct itimerval as four 32-bit longs. A read of 64-bit
 * words would take the four zeros as two and the 0xFF filler after them as
 * the value's seconds and microseconds, which is EINVAL.
 */
TEST(ppc_setitimer_reads_four_32_bit_longs)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(at(DATA), 0xFF, 64);
    for (int i = 0; i < 4; i++)
        wbe32(DATA + 4u * i, 0);
    CHECK_EQ(sys(c, PPC_setitimer, 0, DATA, 0, 0, 0, 0), 0);
}

/**
 * getitimer writes struct itimerval as four 32-bit longs: the value's
 * seconds in the third word, and nothing past the sixteenth byte. A write
 * of 64-bit words would fill 32 bytes.
 */
TEST(ppc_getitimer_writes_four_32_bit_longs)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(at(DATA), 0, 16);
    wbe32(DATA + 8, 100);
    CHECK_EQ(sys(c, PPC_setitimer, 0, DATA, 0, 0, 0, 0), 0);
    memset(at(DATA + 0x100), 0xEE, 32);
    CHECK_EQ(sys(c, PPC_getitimer, 0, DATA + 0x100, 0, 0, 0, 0), 0);
    uint32_t sec = be32(DATA + 0x100 + 8);
    CHECK(sec == 99 || sec == 100);
    for (int i = 16; i < 32; i++)
        CHECK_EQ(at(DATA + 0x100)[i], 0xEE);
    memset(at(DATA), 0, 16);
    CHECK_EQ(sys(c, PPC_setitimer, 0, DATA, 0, 0, 0, 0), 0);
}

/**
 * pselect6 (not _time64) takes a 32-bit timespec: {0, 0} is a poll that
 * returns at once. A read of a 64-bit timespec would take the 0xFF filler
 * after it as a negative nanosecond count, which is EINVAL.
 */
TEST(ppc_pselect6_reads_a_32_bit_timespec)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(at(DATA), 0xFF, 32);
    wbe32(DATA, 0);
    wbe32(DATA + 4, 0);
    CHECK_EQ(sys(c, PPC_pselect6, 0, 0, 0, 0, DATA, 0), 0);
    memset(at(DATA + 0x40), 0, 16);
    CHECK_EQ(sys(c, PPC_pselect6_time64, 0, 0, 0, 0, DATA + 0x40, 0), 0);
}

TEST(ppc_sched_attr_keeps_nice_and_priority_in_separate_words)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memset(at(DATA), 0, 56);
    wbe32(DATA, 56);
    wbe32(DATA + 16, 19);
    CHECK_EQ(sys(c, 355, 0, DATA, 0, 0, 0, 0), 0);
    memset(at(DATA), 0xa5, 56);
    CHECK_EQ(sys(c, 356, 0, DATA, 56, 0, 0, 0), 0);
    CHECK_EQ(be32(DATA + 16), 19);
    CHECK_EQ(be32(DATA + 20), 0);
    wbe32(DATA + 20, 1);
    CHECK_EQ(sys(c, 355, 0, DATA, 0, 0, 0, 0), -L_EINVAL);
}

TEST(ppc_openat2_uses_the_powerpc_open_how_bits)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), "/dev/null", 10);
    const uint32_t how = DATA + 64;
    memset(at(how), 0, 24);
    wbe32(how + 4, 040000);
    CHECK_EQ(sys(c, 437, (uint32_t)-100, DATA, how, 24, 0, 0), -L_ENOTDIR);
    wbe32(how + 4, 0100000 | 0200000);
    int64_t fd = sys(c, 437, (uint32_t)-100, DATA, how, 24, 0, 0);
    CHECK(fd >= 3);
    int64_t fl = sys(c, PPC_fcntl, (uint32_t)fd, L_F_GETFL, 0, 0, 0, 0);
    CHECK(fl >= 0 && (fl & 0200000) && !(fl & 0400000));
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
    wbe32(how + 4, 0400000);
    CHECK_EQ(sys(c, 437, (uint32_t)-100, DATA, how, 24, 0, 0), -L_EINVAL);
    wbe32(how, 1);
    wbe32(how + 4, 0);
    CHECK_EQ(sys(c, 437, (uint32_t)-100, DATA, how, 24, 0, 0), -L_EINVAL);
}

TEST(ppc_open_flags_and_ioctl_requests_use_the_powerpc_values)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), "/dev/null", 10);
    CHECK_EQ(sys(c, PPC_open, DATA, PPC_O_DIRECTORY, 0, 0, 0, 0), -L_ENOTDIR);
    int64_t fd = sys(c, PPC_open, DATA, PPC_O_LARGEFILE | L_O_NONBLOCK | 1, 0, 0, 0, 0);
    CHECK(fd >= 3);
    int64_t fl = sys(c, PPC_fcntl, (uint32_t)fd, L_F_GETFL, 0, 0, 0, 0);
    CHECK(fl >= 0 && (fl & L_O_NONBLOCK) && (fl & 3) == 1);
    CHECK_EQ(sys(c, PPC_fcntl64, (uint32_t)fd, L_F_SETFD, L_FD_CLOEXEC, 0, 0, 0), 0);
    CHECK_EQ(sys(c, PPC_fcntl64, (uint32_t)fd, L_F_GETFD, 0, 0, 0, 0), L_FD_CLOEXEC);
    int64_t tty = sys(c, PPC_ioctl, (uint32_t)fd, PPC_TIOCGWINSZ, DATA + 0x100, 0, 0, 0);
#if defined(__APPLE__)
    /* macOS answers a window size request on /dev/null with ENODEV, Linux with ENOTTY: either way the request
     * reached the host as the host's own value and /dev/null is no terminal. */
    CHECK(tty == -L_ENOTTY || tty == -L_ENODEV);
#else
    CHECK_EQ(tty, -L_ENOTTY);
#endif
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
}

TEST(ppc_a_signal_frame_holds_the_registers_big_endian_and_restores_them)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    for (int i = 0; i < 32; i++)
        c->r[i] = 0x1000u + (uint32_t)i;
    c->r[1] = (uint32_t)(lx.stack_hi - 0x1000);
    c->lr = 0x10000404;
    c->ctr = 0x55;
    c->cr[2] = 1;
    c->f[31] = 0x400921FB54442D18ull;
    lx_cur()->blocked = 0x8000000000000001ull;
    lx_pending_sig p = { .queued = true, .code = L_SI_TKILL, .pid = 7, .uid = 8 };
    lx_sigaction act = { .handler = 0x10000800, .flags = 0 };
    uint64_t sp = c->r[1];
    uint64_t frame = lx_arch_frame_place(sp);
    CHECK_EQ(frame % 16, 0);
    CHECK_EQ(lx_arch_frame_build(c, rl_mem_base(), frame, L_SIGUSR1, &p, &act, 0x10000200), 0);
    CHECK_EQ(c->r[3], L_SIGUSR1);
    CHECK_EQ(c->r[4], frame);
    CHECK_EQ(c->r[5], frame + PPC_FRAME_UC);
    CHECK_EQ(c->r[1], frame - PPC_SIGNAL_FRAMESIZE);
    CHECK_EQ(be32(c->r[1]), sp);
    CHECK_EQ(be32(frame), L_SIGUSR1);
    CHECK_EQ(be32(frame + 12), 7);
    uint64_t mc = frame + PPC_FRAME_UC + PPC_UC_MCONTEXT;
    CHECK_EQ(be32(frame + PPC_FRAME_UC + PPC_UC_REGS), mc);
    CHECK_EQ(be32(mc + 4 * 31), 0x101F);
    CHECK_EQ(be32(mc + 4 * PPC_PT_NIP), 0x10000200);
    CHECK_EQ(be32(mc + 4 * PPC_PT_LNK), 0x10000404);
    CHECK_EQ(be32(mc + 4 * PPC_PT_CCR), 0x20000000);
    CHECK_EQ(be64(mc + PPC_MC_FREGS + 8 * 31), 0x400921FB54442D18ull);
    CHECK_EQ(be32(frame + PPC_FRAME_UC + PPC_UC_SIGMASK), 1);
    CHECK_EQ(be32(frame + PPC_FRAME_UC + PPC_UC_SIGMASK + 4), 0x80000000u);
    memset(c->r, 0, sizeof c->r);
    c->f[31] = 0;
    c->lr = 0;
    c->cr[2] = 0;
    uint64_t mask = 0;
    CHECK_EQ(lx_arch_frame_restore(c, rl_mem_base(), frame, &mask), 0x10000200);
    CHECK_EQ(c->r[31], 0x101F);
    CHECK_EQ(c->r[1], sp);
    CHECK_EQ(c->lr, 0x10000404);
    CHECK_EQ(c->cr[2], 1);
    CHECK_EQ(c->f[31], 0x400921FB54442D18ull);
    CHECK_EQ(mask, 0x8000000000000001ull);
}

TEST(ppc_statfs_reports_host_counts_in_big_endian_words_and_doublewords)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    memcpy(at(DATA), ".", 2);
    l_statfs ref;
    CHECK_EQ(hio_statfs(-1, ".", &ref), 0);
    int64_t fd = sys(c, PPC_openat, (uint32_t)-100, DATA, 0, 0, 0, 0);
    CHECK(fd >= 0);
    uint32_t out = DATA + 128;
    for (int by_fd = 0; by_fd < 2; by_fd++) {
        uint32_t obj = by_fd ? (uint32_t)fd : DATA;
        uint32_t nr = by_fd ? PPC_fstatfs64 : PPC_statfs64;
        memset(at(out), 0x55, 96);
        CHECK_EQ(sys(c, nr, obj, 84, out, 0, 0, 0), -L_EINVAL);
        CHECK_EQ(sys(c, nr, obj, 88, out, 0, 0, 0), 0);
        CHECK_EQ(be32(out), (uint32_t)ref.f_type);
        CHECK_EQ(be32(out + 4), (uint32_t)ref.f_bsize);
        CHECK_EQ(be64(out + 8), ref.f_blocks);
        CHECK(be64(out + 16) <= ref.f_blocks);
        CHECK(be64(out + 24) <= be64(out + 16));
        CHECK(be64(out + 40) <= be64(out + 32));
        CHECK_EQ(be32(out + 48), (uint32_t)ref.f_fsid[0]);
        CHECK_EQ(be32(out + 52), (uint32_t)ref.f_fsid[1]);
        CHECK_EQ(be32(out + 56), (uint32_t)ref.f_namelen);
        CHECK_EQ(be32(out + 60), (uint32_t)ref.f_frsize);
        for (uint32_t i = 68; i < 88; i += 4)
            CHECK_EQ(be32(out + i), 0);
        CHECK_EQ(be32(out + 88), 0x55555555);
        memset(at(out), 0x55, 68);
        int64_t rc = sys(c, by_fd ? PPC_fstatfs : PPC_statfs, obj, out, 0, 0, 0, 0);
        if (ref.f_blocks > UINT32_MAX || (ref.f_files != UINT64_MAX && ref.f_files > UINT32_MAX)) {
            CHECK_EQ(rc, -L_EOVERFLOW);
            continue;
        }
        CHECK_EQ(rc, 0);
        CHECK_EQ(be32(out + 4), (uint32_t)ref.f_bsize);
        CHECK_EQ(be32(out + 8), (uint32_t)ref.f_blocks);
        CHECK_EQ(be32(out + 36), (uint32_t)ref.f_namelen);
        CHECK_EQ(be32(out + 40), (uint32_t)ref.f_frsize);
        CHECK_EQ(be32(out + 60), 0);
        CHECK_EQ(be32(out + 64), 0x55555555);
    }
    CHECK_EQ(sys(c, PPC_close, (uint32_t)fd, 0, 0, 0, 0, 0), 0);
}
