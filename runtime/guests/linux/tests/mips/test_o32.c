#include "abi_mips.h"
#include "arch.h"
#include "hostio.h"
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

TEST(mips_o32_unsupported_syscall_stops_instead_of_returning_errno)
{
    rl_ctx *c = boot();
    CHECK(c != NULL);
    CHECK_EQ(syscall_o32(c, 4215, 0, 0, 0, 0), RL_PENDING);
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
