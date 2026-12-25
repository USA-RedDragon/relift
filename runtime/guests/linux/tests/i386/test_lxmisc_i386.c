/**
 * @file test_lxmisc_i386.c
 * @brief The i386 numbers of the memory, time, IPC and socket batch calls
 * (lxmisc.h) reach their shared handlers: 64-bit offsets split over two
 * registers, 32-bit node mask words and page pointer arrays.
 */
#include "abi_i386.h"
#include "arch.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "runner.h"
#include "x86.h"

#include <string.h>

enum { IMG = 0x08048000, VDSO = 0x0804c000 };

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
        .phdr = IMG + 0x34,
        .phent = 32,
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

static char *g_args[] = { "prog" };

static rl_ctx *boot(void)
{
    rl_x86_set_trampoline(1);
    memset(image, 0, sizeof image);
    rl_ctx *c = NULL;
    if (lx_start(&prog, 1, g_args, &c) != 0)
        return NULL;
    return c;
}

static int64_t sys(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5)
{
    rl_x86_regs r;
    rl_x86_regs_get(c, &r);
    r.eax = nr;
    r.ebx = a0;
    r.ecx = a1;
    r.edx = a2;
    r.esi = a3;
    r.edi = a4;
    r.ebp = a5;
    rl_x86_regs_set(c, &r);
    int rc = rl_int80(c, rl_mem_base());
    if (rc == RL_PENDING)
        return INT64_MIN;
    rl_x86_regs_get(c, &r);
    return r.eax >= 0xfffff000u ? (int64_t)(int32_t)r.eax : (int64_t)r.eax;
}

static uint8_t *at(uint64_t a) { return rl_mem_base() + a; }

TEST(i386_memory_calls_split_their_offsets_and_take_32_bit_words)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int64_t a = sys(c, I386_mmap2, 0, 4 * L_PAGE, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, ~0u, 0);
    CHECK(a > 0);
    CHECK_EQ(sys(c, I386_mlock, (uint32_t)a, L_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, I386_msync, (uint32_t)a, L_PAGE, 2, 0, 0, 0), -L_EBUSY);
    CHECK_EQ(sys(c, I386_munlockall, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, I386_pkey_alloc, 0, 0, 0, 0, 0, 0), -L_EINVAL);
    const uint32_t m = IMG + L_PAGE;
    uint32_t nm[2] = { 1, 0 };
    memcpy(at(m), nm, 8);
    CHECK_EQ(sys(c, I386_set_mempolicy, 2, m, 33, 0, 0, 0), 0);
    memset(at(m + 0x10), 9, 8);
    CHECK_EQ(sys(c, I386_get_mempolicy, m + 0x40, m + 0x10, 32, 0, 0, 0), 0);
    CHECK_EQ(*(int32_t *)at(m + 0x40), 2);
    CHECK_EQ(*(uint32_t *)at(m + 0x10), 1);
    CHECK_EQ(*(uint32_t *)at(m + 0x14), 0);
    uint32_t pages[2] = { (uint32_t)a, (uint32_t)a + 8 * L_PAGE };
    memcpy(at(m + 0x80), pages, 8);
    CHECK_EQ(sys(c, I386_move_pages, 0, 2, m + 0x80, 0, m + 0xa0, 0), 0);
    CHECK_EQ(*(int32_t *)at(m + 0xa4), -L_EFAULT);
    memcpy(at(m + 0x100), "/lib/gconv/conf", 16);
    int64_t fd = sys(c, I386_openat, (uint32_t)L_AT_FDCWD, m + 0x100, 0, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK_EQ(sys(c, I386_fadvise64_64, (uint32_t)fd, 0, 0, 0xffffffffu, 0xffffffffu, 3), -L_EINVAL);
    CHECK_EQ(sys(c, I386_fadvise64_64, (uint32_t)fd, 0, 0, 10, 0, 3), 0);
    CHECK_EQ(sys(c, I386_fadvise64, (uint32_t)fd, 0, 0, 10, 6, 0), -L_EINVAL);
    CHECK_EQ(sys(c, I386_fadvise64, (uint32_t)fd, 0, 0, 10, 4, 0), 0);
    CHECK_EQ(sys(c, I386_readahead, (uint32_t)fd, 0, 0, 10, 0, 0), 0);
    CHECK_EQ(sys(c, I386_readahead, 999, 0, 0, 10, 0, 0), -L_EBADF);
}
TEST(i386_time_calls_take_32_bit_structures_unless_they_are_time64)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t m = IMG + L_PAGE;
    memset(at(m), 0, 512);
    int64_t t32 = sys(c, I386_time, m, 0, 0, 0, 0, 0);
    CHECK(t32 > 1700000000);
    CHECK_EQ(*(uint32_t *)at(m), (uint32_t)t32);
    CHECK_EQ(sys(c, I386_time, 8, 0, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, I386_stime, m, 0, 0, 0, 0, 0), -L_EPERM);
    CHECK_EQ(sys(c, I386_stime, 8, 0, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, I386_alarm, 0, 0, 0, 0, 0, 0), 0);
    memset(at(m), 0, 512);
    CHECK_EQ(sys(c, I386_clock_settime, 0, m, 0, 0, 0, 0), -L_EPERM);
    uint32_t bad32[2] = { 0, 1000000000u };
    memcpy(at(m + 0x40), bad32, 8);
    CHECK_EQ(sys(c, I386_clock_settime, 0, m + 0x40, 0, 0, 0, 0), -L_EINVAL);
    int64_t bad64[2] = { 0, 1000000000 };
    memcpy(at(m + 0x40), bad64, 16);
    CHECK_EQ(sys(c, I386_clock_settime64, 0, m + 0x40, 0, 0, 0, 0), -L_EINVAL);
    memset(at(m + 0x40), 0, 16);
    CHECK_EQ(sys(c, I386_clock_settime64, 0, m + 0x40, 0, 0, 0, 0), -L_EPERM);
    uint32_t tv[2] = { 1, 1000001 };
    memcpy(at(m + 0x60), tv, 8);
    CHECK_EQ(sys(c, I386_settimeofday, m + 0x60, 0, 0, 0, 0, 0), -L_EINVAL);
    memset(at(m + 0x100), 0, 256);
    CHECK(sys(c, I386_adjtimex, m + 0x100, 0, 0, 0, 0, 0) >= 0);
    int32_t tick = *(int32_t *)at(m + 0x100 + 44);
    CHECK(tick >= 9000 && tick <= 11000);
    CHECK_EQ(*(uint32_t *)at(m + 0x100 + 128), 0);
    memset(at(m + 0x100), 0, 256);
    CHECK(sys(c, I386_clock_adjtime64, 0, m + 0x100, 0, 0, 0, 0) >= 0);
    int64_t tick64 = *(int64_t *)at(m + 0x100 + 88);
    CHECK(tick64 >= 9000 && tick64 <= 11000);
    memset(at(m + 0x100), 0, 256);
    CHECK_EQ(sys(c, I386_clock_adjtime, 1, m + 0x100, 0, 0, 0, 0), -L_ENOTSUP);
    CHECK_EQ(sys(c, I386_timer_create, 1, 0, m + 0x20, 0, 0, 0), 0);
    uint32_t id = *(uint32_t *)at(m + 0x20);
    uint32_t its32[4] = { 2, 0, 10, 0 };
    memcpy(at(m + 0x80), its32, 16);
    CHECK_EQ(sys(c, I386_timer_settime, id, 0, m + 0x80, 0, 0, 0), 0);
    memset(at(m + 0xc0), 0, 32);
    CHECK_EQ(sys(c, I386_timer_gettime, id, m + 0xc0, 0, 0, 0, 0), 0);
    CHECK_EQ(*(uint32_t *)at(m + 0xc0), 2);
    CHECK(*(uint32_t *)at(m + 0xc8) == 9 || *(uint32_t *)at(m + 0xc8) == 10);
    CHECK_EQ(sys(c, I386_timer_gettime64, id, m + 0xc0, 0, 0, 0, 0), 0);
    CHECK_EQ(*(int64_t *)at(m + 0xc0), 2);
    CHECK(*(int64_t *)at(m + 0xd0) == 9 || *(int64_t *)at(m + 0xd0) == 10);
    int64_t its64[4] = { 0, 0, 0, 0 };
    memcpy(at(m + 0x80), its64, 32);
    CHECK_EQ(sys(c, I386_timer_settime64, id, 0, m + 0x80, m + 0xc0, 0, 0), 0);
    CHECK_EQ(*(int64_t *)at(m + 0xc0), 2);
    CHECK_EQ(sys(c, I386_timer_getoverrun, id, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(sys(c, I386_timer_delete, id, 0, 0, 0, 0, 0), 0);
    uint32_t ub[2] = { 1000, 2000 };
    memcpy(at(m + 0x60), ub, 8);
    CHECK_EQ(sys(c, I386_utime, 8, m + 0x60, 0, 0, 0, 0), -L_EFAULT);
    CHECK_EQ(sys(c, I386_utimes, 8, 0, 0, 0, 0, 0), -L_EFAULT);
}

/** @brief A 32-bit struct mmsghdr at addr with one iovec of len bytes at buf (the iovec at addr + 0x40). */
static void mmsg32(uint32_t addr, uint32_t buf, uint32_t len)
{
    uint32_t iov[2] = { buf, len };
    memcpy(at(addr + 0x40), iov, 8);
    uint32_t hdr[8] = { 0, 0, addr + 0x40, 1, 0, 0, 0, 0xeeeeeeeeu };
    memcpy(at(addr), hdr, sizeof hdr);
}

TEST(i386_mmsg_calls_take_32_bit_entries_and_both_timespecs_and_socketcall_forms)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t m = IMG + L_PAGE;
    CHECK_EQ(sys(c, I386_socketpair, 1, 2, 0, m, 0, 0), 0);
    int32_t sv[2];
    memcpy(sv, at(m), 8);
    memcpy(at(m + 0x300), "abcd", 4);
    mmsg32(m + 0x100, m + 0x300, 4);
    CHECK_EQ(sys(c, I386_sendmmsg, (uint32_t)sv[0], m + 0x100, 1, 0, 0, 0), 1);
    CHECK_EQ(*(uint32_t *)at(m + 0x100 + 28), 4);
    mmsg32(m + 0x100, m + 0x300, 4);
    CHECK_EQ(sys(c, I386_sendmmsg, (uint32_t)sv[0], m + 0x100, 1, 0x80000000u, 0, 0), 1);
    mmsg32(m + 0x100, m + 0x300, 4);
    uint32_t sargs[4] = { (uint32_t)sv[0], m + 0x100, 1, 0 };
    memcpy(at(m + 0x80), sargs, sizeof sargs);
    CHECK_EQ(sys(c, I386_socketcall, 20, m + 0x80, 0, 0, 0, 0), 1);
    uint32_t ts32[2] = { 0, 50000000 };
    memcpy(at(m + 0x20), ts32, 8);
    mmsg32(m + 0x100, m + 0x380, 16);
    CHECK_EQ(sys(c, I386_recvmmsg, (uint32_t)sv[1], m + 0x100, 1, 0, m + 0x20, 0), 1);
    CHECK_EQ(*(uint32_t *)at(m + 0x100 + 28), 4);
    CHECK(*(uint32_t *)at(m + 0x24) > 0 && *(uint32_t *)at(m + 0x24) <= 50000000);
    int64_t ts64[2] = { 0, 50000000 };
    memcpy(at(m + 0x20), ts64, 16);
    mmsg32(m + 0x100, m + 0x380, 16);
    CHECK_EQ(sys(c, I386_recvmmsg_time64, (uint32_t)sv[1], m + 0x100, 1, 0, m + 0x20, 0), 1);
    int64_t left;
    memcpy(&left, at(m + 0x28), 8);
    CHECK(left > 0 && left <= 50000000);
    mmsg32(m + 0x100, m + 0x380, 16);
    uint32_t rargs[5] = { (uint32_t)sv[1], m + 0x100, 1, 0x40, 0 };
    memcpy(at(m + 0x80), rargs, sizeof rargs);
    CHECK_EQ(sys(c, I386_socketcall, 19, m + 0x80, 0, 0, 0, 0), 1);
    CHECK_EQ(sys(c, I386_socketcall, 19, m + 0x80, 0, 0, 0, 0), -L_EAGAIN);
    uint32_t bad[2] = { 0, 1000000000u };
    memcpy(at(m + 0x20), bad, 8);
    CHECK_EQ(sys(c, I386_recvmmsg, (uint32_t)sv[1], m + 0x100, 1, 0, m + 0x20, 0), -L_EINVAL);
}
