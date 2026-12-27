#include "abi_mips.h"
#include "arch.h"
#include "hostio.h"
#include "mips_mman.h"
#include "runner.h"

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
