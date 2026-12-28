/** @brief Observe the real RISC-V decoder at the dispatch boundary, before a symmetric range check can hide swapped fields. */
#include "arch.h"
#include "gorder.h"
#include "lxmisc.h"
#include "sys_fs.h"

#include <stdlib.h>

int64_t lx_dispatch(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[0] != 17)
        return -1;
    if (nr == NR_fallocate)
        return a[1] == 1 && a[2] == 0x123456789abcdef0ULL && a[3] == 0x23456789abcdef01ULL ? 47 : -1;
    if (nr == NR_sync_file_range)
        return a[1] == 0x123456789abcdef0ULL && a[2] == 0x23456789abcdef01ULL && a[3] == 5 ? 84 : -1;
    if (nr == NR_readahead)
        return a[1] == 0x123456789abcdef0ULL && a[2] == 4093 ? 213 : -1;
    if (nr == NR_fadvise64)
        return a[1] == 0x123456789abcdef0ULL && a[2] == 0x23456789abcdef01ULL && a[3] == 3 ? 223 : -1;
    if (nr == NR_mount_setattr)
        return a[1] == 29 && a[2] == 0 && a[3] == 31 && a[4] == 32 ? 442 : -1;
    abort();
}

static const l_statfs sample = {
    .f_type = 1, .f_bsize = 2, .f_blocks = 0x400000003ULL, .f_bfree = 0x600000005ULL, .f_bavail = 0x800000007ULL,
    .f_files = 0xa00000009ULL, .f_ffree = 0xc0000000bULL, .f_fsid = { 13, 14 }, .f_namelen = 15, .f_frsize = 16, .f_flags = 17,
};

int64_t lx_statfs_path(uint64_t addr, l_statfs *st)
{
    *st = sample;
    return addr == 123 ? 0 : -1;
}

int64_t lx_statfs_fd(int fd, l_statfs *st)
{
    *st = sample;
    return fd == 7 ? 0 : -1;
}

bool lx_put(uint64_t addr, const void *src, uint64_t n)
{
    if (addr != 456 || n != 88)
        return false;
    const uint8_t *p = src;
    for (unsigned i = 0; i < 88; i++)
        if (p[i] != (i < 68 && !(i % 4) ? i / 4 + 1 : 0))
            return false;
    return true;
}

int64_t lx_io_call(lx_sys_fn *fn, rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    return fn(c, mem, a);
}

int main(void)
{
#ifdef RL_LINUX_RV32
    if (lx_arch_syscall(NULL, NULL, 43, (uint64_t[6]){ 123, 88, 456 }) ||
        lx_arch_syscall(NULL, NULL, 44, (uint64_t[6]){ 7, 88, 456 }))
        return 43;
    const uint64_t advice[6] = { 17, 0x9abcdef0, 0x12345678, 0xabcdef01, 0x23456789, 3 };
    const uint64_t ahead[6] = { 17, 0x9abcdef0, 0x12345678, 4093 };
    const uint64_t allocate[6] = { 17, 1, 0x9abcdef0, 0x12345678, 0xabcdef01, 0x23456789 };
    const uint64_t sync[6] = { 17, 0x9abcdef0, 0x12345678, 0xabcdef01, 0x23456789, 5 };
#else
    const uint64_t advice[6] = { 17, 0x123456789abcdef0ULL, 0x23456789abcdef01ULL, 3 };
    const uint64_t ahead[6] = { 17, 0x123456789abcdef0ULL, 4093 };
    const uint64_t allocate[6] = { 17, 1, 0x123456789abcdef0ULL, 0x23456789abcdef01ULL };
    const uint64_t sync[6] = { 17, 0x123456789abcdef0ULL, 0x23456789abcdef01ULL, 5 };
#endif
    if (lx_arch_syscall(NULL, NULL, 223, advice) != 223)
        return 223;
    if (lx_arch_syscall(NULL, NULL, 213, ahead) != 213)
        return 213;
    if (lx_arch_syscall(NULL, NULL, 442, (uint64_t[6]){ 17, 29, 0, 31, 32 }) != 442)
        return 42;
    if (lx_arch_syscall(NULL, NULL, 47, allocate) != 47)
        return 47;
    return lx_arch_syscall(NULL, NULL, 84, sync) == 84 ? 0 : 84;
}
