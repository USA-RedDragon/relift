#include "abi_mips.h"
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostio.h"
#include "mips_mman.h"
#include "mips_open.h"
#include "runner.h"
#if defined(__linux__)
#include <fcntl.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <termios.h>
#endif

#ifndef RL_LINUX_MIPS_BIG
#define RL_LINUX_MIPS_BIG 0
#endif

enum { IMG = 0x00400000 };
static const uint8_t image[] = { 'o', '3', '2', '\n' };
static const uint8_t image_id[RL_IMAGE_ID_BYTES] = { 0 };
static const rl_linux_segment segments[] = {
    { IMG, L_PAGE, 0, sizeof image, RL_LINUX_RX },
};
static const rl_linux_module modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = image,
        .file_size = sizeof image,
        .segments = segments,
        .segment_count = 1,
        .base = IMG,
        .span = L_PAGE,
        .entry = IMG,
    },
};
static const rl_linux_program prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = modules,
    .module_count = 1,
    .code_lo = IMG,
    .code_hi = IMG + L_PAGE,
    .image_id = image_id,
};

static rl_ctx *boot(void)
{
    char *argv[] = { "prog", "one", "two words", NULL };
    rl_ctx *c = NULL;
    return lx_start(&prog, 3, argv, &c) == 0 ? c : NULL;
}

static uint32_t word(const uint8_t *mem, uint64_t at)
{
    uint32_t raw = rl_ld32(mem, at);
    return RL_LINUX_MIPS_BIG ? __builtin_bswap32(raw) : raw;
}

static int syscall_o32(rl_ctx *c, uint32_t nr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    c->r[2] = nr;
    c->r[4] = a0;
    c->r[5] = a1;
    c->r[6] = a2;
    c->r[7] = a3;
    c->pc = IMG + 4;
    return rl_mips_trap(c, rl_mem_base(), 0);
}

#if defined(__linux__)
#include "../mlock_refusal.h"

TEST(mlock_host_refusal_keeps_prior_locks_and_guest_quota)
{
    check_lock_refusal(boot(), 4154, 4155, 4218);
}
#endif

TEST(mips_o32_startup_stack_uses_guest_byte_order)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint8_t *mem = rl_mem_base();
    uint32_t sp = c->r[29];
    CHECK_EQ(sp % 16, 0);
    CHECK_EQ(word(mem, sp), 3);
    CHECK_EQ(strcmp((const char *)mem + word(mem, sp + 4), "prog"), 0);
    CHECK_EQ(strcmp((const char *)mem + word(mem, sp + 12), "two words"), 0);
    CHECK_EQ(word(mem, sp + 16), 0);
}

TEST(mips_o32_write_reports_count_and_positive_errno)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int pipefd[2];
    CHECK_EQ(hio_pipe(pipefd), 0);
    int64_t fd = lx_fd_install(pipefd[1], false);
    CHECK(fd >= 0);
    CHECK_EQ(syscall_o32(c, 4004, UINT32_MAX, IMG, sizeof image, 0), RL_OK);
    CHECK_EQ(c->r[2], L_EBADF);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(syscall_o32(c, 4004, (uint32_t)fd, UINT32_MAX, sizeof image, 0), RL_OK);
    CHECK_EQ(c->r[2], L_EFAULT);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(syscall_o32(c, 4004, (uint32_t)fd, IMG, sizeof image, 1), RL_OK);
    CHECK_EQ(c->r[2], sizeof image);
    CHECK_EQ(c->r[7], 0);
    uint8_t data[sizeof image] = { 0 };
    CHECK_EQ(hio_read(pipefd[0], data, sizeof data), sizeof data);
    CHECK_EQ(memcmp(data, image, sizeof data), 0);
    CHECK_EQ(hio_close(pipefd[0]), 0);
}

#if defined(__linux__)
TEST(mips_o32_waitid_zeros_nohang_and_translates_child_signal_status)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    c->r[29] = (c->r[29] - 256) & ~7u;
    uint32_t info = c->r[29] + 32;
    rl_st32(mem, c->r[29] + 16, 0);
    memset(mem + info, 0xa5, 128);
    int p[2];
    CHECK_EQ(hio_pipe(p), 0);
    CHECK_EQ(syscall_o32(c, 4002, 0, 0, 0, 0), RL_OK);
    CHECK_EQ(c->r[7], 0);
    uint32_t pid = c->r[2];
    if (!pid) {
        char token;
        hio_close(p[1]);
        while (hio_read(p[0], &token, 1) == -L_EINTR) {
        }
        hio_die_by_signal(L_SIGUSR1);
        _Exit(77);
    }
    hio_close(p[0]);
    CHECK_EQ(syscall_o32(c, 4278, 1, pid, info, 5), RL_OK);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(c->r[2], 0);
    for (uint32_t i = 0; i < 24; i += 4)
        CHECK_EQ(word(mem, info + i), 0);
    CHECK_EQ(word(mem, info + 24), 0xa5a5a5a5u);
    hio_close(p[1]);
    CHECK_EQ(syscall_o32(c, 4278, 1, pid, info, 0x01000004), RL_OK);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(word(mem, info), 18);
    CHECK_EQ(word(mem, info + 4), 2);
    CHECK_EQ(word(mem, info + 8), 0);
    CHECK_EQ(word(mem, info + 12), pid);
    CHECK_EQ(word(mem, info + 20), 16);
    CHECK_EQ(word(mem, info + 24), 0xa5a5a5a5u);
    CHECK_EQ(syscall_o32(c, 4114, pid, info, 0, 0), RL_OK);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(c->r[2], pid);
    CHECK_EQ(word(mem, info), 16);
}

TEST(mips_o32_tty_reports_control_chars_and_size)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    int tty = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(tty >= 0);
    struct termios term;
    CHECK_EQ(tcgetattr(tty, &term), 0);
    term.c_cc[VMIN] = 7;
    term.c_cc[VEOF] = 5;
    term.c_lflag |= IEXTEN;
    term.c_lflag &= ~(tcflag_t)TOSTOP;
    CHECK_EQ(tcsetattr(tty, TCSANOW, &term), 0);
    const struct winsize size = { .ws_row = 45, .ws_col = 132 };
    CHECK_EQ(ioctl(tty, TIOCSWINSZ, &size), 0);
    int64_t fd = lx_fd_install(tty, false);
    CHECK(fd >= 0);
    uint32_t addr = c->r[29] - 64;
    uint8_t *mem = rl_mem_base();
    memset(mem + addr, 0x55, 41);
    CHECK_EQ(syscall_o32(c, 4054, (uint32_t)fd, 0x540d, addr, 0), RL_OK);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(word(mem, addr + 12) & 0x8100, 0x100);
    CHECK_EQ(mem[addr + 21], 7);
    CHECK_EQ(mem[addr + 33], 5);
    CHECK_EQ(mem[addr + 39], 0);
    CHECK_EQ(mem[addr + 40], 0x55);
    CHECK_EQ(syscall_o32(c, 4054, (uint32_t)fd, 0x40087468, addr, 0), RL_OK);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(word(mem, addr), RL_LINUX_MIPS_BIG ? (45u << 16) + 132 : (132u << 16) + 45);
}
#endif

TEST(mips_o32_exit_ends_main_thread_with_low_status_byte)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(syscall_o32(c, 4001, 0x123, 0, 0, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, 0x23);
}

TEST(mips_o32_exit_group_ends_process_with_low_status_byte)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(syscall_o32(c, 4246, 0x137, 0, 0, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, 0x37);
}

TEST(mips_o32_fstat64_writes_the_guest_layout)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t at = (c->r[29] - 256) & ~7u;
    memset(mem + at - 4, 0xa5, 112);
    int pipefd[2];
    CHECK_EQ(hio_pipe(pipefd), 0);
    int64_t fd = lx_fd_install(pipefd[0], false);
    CHECK(fd >= 0);
    l_stat st;
    CHECK_EQ(hio_fstat(pipefd[0], &st), 0);
    CHECK_EQ(syscall_o32(c, 4215, UINT32_MAX, at, 0, 1), RL_OK);
    CHECK_EQ(c->r[2], L_EBADF);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(word(mem, at), 0xa5a5a5a5u);
    CHECK_EQ(syscall_o32(c, 4215, (uint32_t)fd, UINT32_MAX, 0, 0), RL_OK);
    CHECK_EQ(c->r[2], L_EFAULT);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(syscall_o32(c, 4215, (uint32_t)fd, at, 0, 1), RL_OK);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(word(mem, at - 4), 0xa5a5a5a5u);
    CHECK_EQ(word(mem, at), (uint32_t)st.st_dev);
    CHECK_EQ(word(mem, at + 4), 0);
    CHECK_EQ(word(mem, at + (RL_LINUX_MIPS_BIG ? 16 : 20)), (uint32_t)(st.st_ino >> 32));
    CHECK_EQ(word(mem, at + (RL_LINUX_MIPS_BIG ? 20 : 16)), (uint32_t)st.st_ino);
    CHECK_EQ(word(mem, at + 24), st.st_mode);
    CHECK_EQ(word(mem, at + 28), st.st_nlink);
    CHECK_EQ(word(mem, at + 56), 0);
    CHECK_EQ(word(mem, at + 60), 0);
    CHECK_EQ(word(mem, at + 88), (uint32_t)st.st_blksize);
    CHECK_EQ(word(mem, at + 92), 0);
    CHECK_EQ(word(mem, at + 96), 0);
    CHECK_EQ(word(mem, at + 100), 0);
    CHECK_EQ(word(mem, at + 104), 0xa5a5a5a5u);
    CHECK_EQ(hio_close(pipefd[1]), 0);
}

TEST(mips_o32_rt_sigaction_exchanges_before_copyout)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t at = (c->r[29] - 256) & ~7u;
    uint32_t old = at + 32;
    memset(mem + at, 0, 64);
    memset(mem + old, 0xa5, 24);
    rl_st32(mem, at + 4, RL_LINUX_MIPS_BIG ? __builtin_bswap32(IMG) : IMG);
    CHECK_EQ(syscall_o32(c, 4194, 16, at, 1, 16), RL_OK);
    CHECK_EQ(c->r[2], L_EFAULT);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(lx.sig[L_SIGUSR1].handler, IMG);
    CHECK_EQ(syscall_o32(c, 4194, 16, 1, old, 16), RL_OK);
    CHECK_EQ(c->r[2], L_EFAULT);
    CHECK_EQ(word(mem, old), 0xa5a5a5a5u);
    CHECK_EQ(syscall_o32(c, 4194, 0, at, old, 16), RL_OK);
    CHECK_EQ(c->r[2], L_EINVAL);
    CHECK_EQ(word(mem, old), 0xa5a5a5a5u);
    CHECK_EQ(syscall_o32(c, 4194, 9, at, old, 16), RL_OK);
    CHECK_EQ(c->r[2], L_EINVAL);
    CHECK_EQ(word(mem, old), 0xa5a5a5a5u);
    CHECK_EQ(syscall_o32(c, 4194, 16, 0, old, 16), RL_OK);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(word(mem, old + 4), IMG);
}

TEST(mips_o32_rt_sigaction_masks_unknown_flags)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t at = (c->r[29] - 256) & ~7u;
    uint32_t old = at + 32;
    memset(mem + at, 0, 64);
    rl_st32(mem, at, RL_LINUX_MIPS_BIG ? __builtin_bswap32(0x408) : 0x408);
    CHECK_EQ(syscall_o32(c, 4194, 16, at, 0, 16), RL_OK);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(syscall_o32(c, 4194, 16, 0, old, 16), RL_OK);
    CHECK_EQ(word(mem, old), 8);
    memset(mem + old, 0xa5, 24);
    rl_st32(mem, at, RL_LINUX_MIPS_BIG ? __builtin_bswap32(0x10000000) : 0x10000000);
    CHECK_EQ(syscall_o32(c, 4194, 16, at, old, 16), RL_OK);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(word(mem, old), 8);
    CHECK_EQ(syscall_o32(c, 4194, 16, 0, old, 16), RL_OK);
    CHECK_EQ(word(mem, old), 0x10000000);
    memset(mem + old, 0xa5, 24);
    rl_st32(mem, at, RL_LINUX_MIPS_BIG ? __builtin_bswap32(0x40000000) : 0x40000000);
    CHECK_EQ(syscall_o32(c, 4194, 16, at, old, 16), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(word(mem, old), 0xa5a5a5a5u);
    CHECK_EQ(lx.sig[L_SIGUSR1].flags, L_SA_RESTART);
}

TEST(mips_o32_rt_sigaction_uses_the_24_byte_guest_layout)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t at = (c->r[29] - 256) & ~7u;
    uint32_t old = at + 32;
    memset(mem + at, 0, 64);
    memset(mem + old - 4, 0xa5, 32);
    rl_st32(mem, at, RL_LINUX_MIPS_BIG ? __builtin_bswap32(8) : 8);
    rl_st32(mem, at + 4, RL_LINUX_MIPS_BIG ? __builtin_bswap32(IMG) : IMG);
    CHECK_EQ(syscall_o32(c, 4194, 16, at, old, 8), RL_OK);
    CHECK_EQ(c->r[2], L_EINVAL);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(word(mem, old), 0xa5a5a5a5u);
    CHECK_EQ(syscall_o32(c, 4194, 16, at, 0, 16), RL_OK);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(lx.sig[L_SIGUSR1].handler, IMG);
    CHECK_EQ(lx.sig[L_SIGUSR1].flags, L_SA_SIGINFO);
    CHECK_EQ(syscall_o32(c, 4194, 16, 0, old, 16), RL_OK);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(word(mem, old - 4), 0xa5a5a5a5u);
    CHECK_EQ(word(mem, old), 8);
    CHECK_EQ(word(mem, old + 4), IMG);
    for (uint32_t off = 8; off < 24; off += 4)
        CHECK_EQ(word(mem, old + off), 0);
    CHECK_EQ(word(mem, old + 24), 0xa5a5a5a5u);
}

TEST(mips_mapping_flags_translate_only_the_admitted_uapi_bits)
{
    const struct { uint64_t guest, canonical; } cases[] = {
        { 0x001, L_MAP_SHARED },
        { 0x002, L_MAP_PRIVATE },
        { 0x012, L_MAP_PRIVATE | L_MAP_FIXED },
        { 0x802, L_MAP_PRIVATE | L_MAP_ANONYMOUS },
        { 0x100801, L_MAP_SHARED | L_MAP_ANONYMOUS | L_MAP_FIXED_NOREPLACE },
    };
    uint64_t flags = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        CHECK(lx_mips_mmap_flags(cases[i].guest, &flags));
        CHECK_EQ(flags, cases[i].canonical);
    }
    CHECK(!lx_mips_mmap_flags(0x022, &flags));
    CHECK(!lx_mips_mmap_flags(0x003, &flags));
    CHECK(!lx_mips_mmap_flags(0x800, &flags));
    CHECK(!lx_mips_mmap_flags(0x100000802ull, &flags));
}

TEST(mips_o32_mmap2_checks_the_stacked_arguments)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->r[29] = UINT32_MAX - 7;
    CHECK_EQ(syscall_o32(c, 4210, 0, L_PAGE, L_PROT_READ, 0x802), RL_OK);
    CHECK_EQ(c->r[2], L_EFAULT);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(syscall_o32(c, 4210, 0, L_PAGE, L_PROT_READ, 0x022), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(mips_open_modes_and_flags_translate_each_uapi_value)
{
    const struct { uint32_t guest, canonical; } cases[] = {
        { 0, L_O_RDONLY }, { 1, L_O_WRONLY }, { 2, L_O_RDWR },
        { 0x8, L_O_APPEND }, { 0x10, L_O_DSYNC }, { 0x80, L_O_NONBLOCK },
        { 0x100, L_O_CREAT }, { 0x200, L_O_TRUNC }, { 0x400, L_O_EXCL },
        { 0x800, L_O_NOCTTY }, { 0x2000, L_O_LARGEFILE }, { 0x4010, L_O_SYNC },
        { 0x10000, L_O_DIRECTORY }, { 0x20000, L_O_NOFOLLOW }, { 0x80000, L_O_CLOEXEC },
        { 0x80582, L_O_CLOEXEC | L_O_CREAT | L_O_EXCL | L_O_NONBLOCK | L_O_RDWR },
    };
    uint32_t out = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        CHECK(lx_mips_open_decode(cases[i].guest, &out));
        CHECK_EQ(out, cases[i].canonical);
    }
    CHECK(!lx_mips_open_decode(3, &out));
    CHECK(!lx_mips_open_decode(0x4000, &out));
    CHECK(!lx_mips_open_decode(0x8000, &out));
    CHECK(!lx_mips_open_decode(UINT64_C(1) << 32, &out));
}

TEST(mips_errno_translates_every_admitted_errno_value)
{
    const struct { uint32_t canonical, guest; } cases[] = {
        { 35, 45 }, { 36, 78 }, { 38, 89 }, { 39, 93 }, { 40, 90 }, { 75, 79 },
        { 88, 95 }, { 89, 96 }, { 90, 97 }, { 91, 98 }, { 92, 99 }, { 93, 120 },
        { 94, 121 }, { 95, 122 }, { 96, 123 }, { 97, 124 }, { 98, 125 }, { 99, 126 },
        { 100, 127 }, { 101, 128 }, { 102, 129 }, { 103, 130 }, { 104, 131 },
        { 105, 132 }, { 106, 133 }, { 107, 134 }, { 108, 143 }, { 109, 144 },
        { 110, 145 }, { 111, 146 }, { 112, 147 }, { 113, 148 }, { 114, 149 }, { 115, 150 },
    };
    for (uint32_t i = 1; i <= 34; ++i)
        CHECK_EQ(lx_mips_errno_lookup(i), i);
    CHECK_EQ(lx_mips_errno_lookup(61), 61);
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i)
        CHECK_EQ(lx_mips_errno_lookup(cases[i].canonical), cases[i].guest);
    CHECK_EQ(lx_mips_errno_lookup(4095), 0);
}

TEST(mips_o32_open_unmapped_flags_stop_before_path_resolution)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(syscall_o32(c, 4005, 0, 0x4000, 0, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(mips_o32_llseek_faults_on_unreadable_stack_argument)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->r[29] = UINT32_MAX - 15;
    CHECK_EQ(syscall_o32(c, 4140, UINT32_MAX, 0, 0, 0), RL_OK);
    CHECK_EQ(c->r[2], L_EFAULT);
    CHECK_EQ(c->r[7], 1);
}

TEST(mips_o32_sparse_seek_reports_bad_descriptor)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(syscall_o32(c, 4019, UINT32_MAX, 0, L_SEEK_DATA, 0), RL_OK);
    CHECK_EQ(c->r[2], L_EBADF);
    CHECK_EQ(c->r[7], 1);
}

TEST(mips_o32_iovec_length_uses_signed_compat_width)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t at = c->r[29] - 16;
    uint32_t vec[2] = { 0, UINT32_C(0x80000000) };
    CHECK(lx_put_u32s(at, vec, 2));
    uint64_t v[1][2], total = 0;
    CHECK_EQ(lx_iov_get(at, 1, v, &total, RL_VM_W), -L_EINVAL);
    vec[1] = UINT32_C(0x7fffffff);
    CHECK(lx_put_u32s(at, vec, 2));
    CHECK_EQ(lx_iov_get(at, 1, v, &total, RL_VM_W), -L_EFAULT);
}

TEST(mips_o32_scheduler_bitmap_and_interval_widths)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    const uint32_t at = c->r[29] - 32;
    const uint64_t bits[] = { UINT64_C(0x1234567887654321), UINT64_C(0xfedcba9800000001) };
    const uint8_t *mem = rl_mem_base();
    CHECK(lx_put_u32(at + 12, UINT32_MAX));
    CHECK(lx_put_bitmap(at, bits, 12));
    CHECK_EQ(word(mem, at), UINT32_C(0x87654321));
    CHECK_EQ(word(mem, at + 4), UINT32_C(0x12345678));
    CHECK_EQ(word(mem, at + 8), 1);
    CHECK_EQ(word(mem, at + 12), UINT32_MAX);
    CHECK_EQ(syscall_o32(c, 4165, 0, at, 0, 0), 0);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(word(mem, at), 0);
    CHECK(word(mem, at + 4) < 1000000000);
    CHECK_EQ(word(mem, at + 8), 1);
    CHECK(lx_put_u32(at + 16, UINT32_MAX));
    CHECK_EQ(syscall_o32(c, 4423, 0, at, 0, 0), 0);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(word(mem, at), 0);
    CHECK_EQ(word(mem, at + 4), 0);
    CHECK_EQ(word(mem, at + (RL_LINUX_MIPS_BIG ? 8 : 12)), 0);
    CHECK(word(mem, at + (RL_LINUX_MIPS_BIG ? 12 : 8)) < 1000000000);
    CHECK_EQ(word(mem, at + 16), UINT32_MAX);
}

#if defined(__linux__)
TEST(mips_o32_batches_write_two_guest_lengths)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    uint32_t sp = c->r[29] - 512;
    c->r[29] = sp;
    memset(mem + sp, 0, 512);
    CHECK_EQ(syscall_o32(c, 4184, 1, 1, 0, sp + 32), RL_OK);
    CHECK_EQ(c->r[7], 0);
    uint32_t vec = sp + 64;
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t iov = sp + 160 + i * 8;
        CHECK(lx_put_u32(vec + i * 32 + 8, iov));
        CHECK(lx_put_u32(vec + i * 32 + 12, 1));
        CHECK(lx_put_u32(iov, sp + 200 + i * 4));
        CHECK(lx_put_u32(iov + 4, i + 1));
    }
    memcpy(mem + sp + 200, "a...bc", 6);
    CHECK_EQ(syscall_o32(c, 4343, word(mem, sp + 32), vec, 2, 0), RL_OK);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(c->r[2], 2);
    CHECK_EQ(word(mem, vec + 28), 1);
    CHECK_EQ(word(mem, vec + 60), 2);
    memset(mem + sp + 200, 0, 6);
    CHECK(lx_put_u32(vec + 28, 0));
    CHECK(lx_put_u32(vec + 60, 0));
    CHECK_EQ(syscall_o32(c, 4335, word(mem, sp + 36), vec, 2, 0x40), RL_OK);
    CHECK_EQ(c->r[7], 0);
    CHECK_EQ(c->r[2], 2);
    CHECK_EQ(word(mem, vec + 28), 1);
    CHECK_EQ(word(mem, vec + 60), 2);
    CHECK_EQ(mem[sp + 200], 'a');
    CHECK_EQ(memcmp(mem + sp + 204, "bc", 2), 0);
}

TEST(mips_o32_timerfd_expires_with_old_and_wide_times)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t p = c->r[29] - 128;
    uint8_t *mem = rl_mem_base();
    CHECK_EQ(syscall_o32(c, 4321, 1, 0, 0, 0), RL_OK);
    CHECK_EQ(c->r[7], 0);
    uint32_t fd = c->r[2];
    for (unsigned wide = 0; wide < 2; wide++) {
        memset(mem + p, 0, 128);
        if (wide) {
            CHECK(lx_put_u64(p + 24, 1));
        } else {
            CHECK(lx_put_u32(p + 12, 1));
        }
        CHECK_EQ(syscall_o32(c, wide ? 4411 : 4323, fd, 1, p, 0), RL_OK);
        CHECK_EQ(c->r[7], 0);
        CHECK_EQ(syscall_o32(c, 4003, fd, p + 64, 8, 0), RL_OK);
        CHECK_EQ(c->r[7], 0);
        CHECK_EQ(c->r[2], 8);
        CHECK_EQ(word(mem, p + 64), RL_LINUX_MIPS_BIG ? 0 : 1);
        CHECK_EQ(word(mem, p + 68), RL_LINUX_MIPS_BIG ? 1 : 0);
    }
}
#endif

TEST(mips_o32_epoll_does_not_ignore_a_signal_mask)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    c->r[29] -= 64;
    CHECK(lx_put_u32(c->r[29] + 16, c->r[29] + 32));
    CHECK(lx_put_u32(c->r[29] + 20, 8));
    CHECK_EQ(syscall_o32(c, 4313, UINT32_MAX, 0, 1, 0), RL_OK);
    CHECK_EQ(c->r[7], 1);
    CHECK_EQ(c->r[2], L_EINVAL);
    CHECK(lx_put_u32(c->r[29] + 20, 16));
    memset(rl_mem_base() + c->r[29] + 32, 0, 16);
    CHECK(lx_put_u32(c->r[29] + 40, 1));
    CHECK_EQ(syscall_o32(c, 4313, UINT32_MAX, 0, 1, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, RL_EXIT_SOFTWARE);
}

TEST(mips_o32_external_queued_signal_stops_before_delivery)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    uint32_t info = (c->r[29] - 256) & ~7u;
    memset(rl_mem_base() + info, 0, 128);
    rl_st32(rl_mem_base(), info, RL_LINUX_MIPS_BIG ? __builtin_bswap32(16) : 16);
    rl_st32(rl_mem_base(), info + 4, UINT32_MAX);
    CHECK_EQ(syscall_o32(c, 4198, INT32_MAX, 16, info, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, RL_EXIT_SOFTWARE);
}

TEST(mips_o32_unknown_socket_option_stops_before_dispatch)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(syscall_o32(c, 4173, UINT32_MAX, 0xffff, 0x7fff, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, RL_EXIT_SOFTWARE);
}

TEST(mips_o32_unsupported_syscall_stops_instead_of_returning_errno)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(syscall_o32(c, 4999, 0, 0, 0, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, RL_EXIT_SOFTWARE);
}

TEST(mips_o32_unsupported_cpu_operation_stops)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(rl_mips_trap(c, rl_mem_base(), 9), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, RL_EXIT_SOFTWARE);
}
