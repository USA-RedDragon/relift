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