/** @brief Observe the real RISC-V decoder at the dispatch boundary, before a symmetric range check can hide swapped fields. */
#include "arch.h"
#include "gorder.h"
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
    abort();
}

bool lx_put_u64(uint64_t addr, uint64_t value)
{
    (void)addr;
    (void)value;
    abort();
}

int64_t lx_io_call(lx_sys_fn *fn, rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)fn;
    (void)c;
    (void)mem;
    (void)a;
    abort();
}

int64_t lx_fs_statfs64_aligned(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    return lx_dispatch(c, mem, 43, a);
}

int64_t lx_fs_fstatfs64_aligned(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    return lx_dispatch(c, mem, 44, a);
}

int main(void)
{
#ifdef RL_LINUX_RV32
    const uint64_t allocate[6] = { 17, 1, 0x9abcdef0, 0x12345678, 0xabcdef01, 0x23456789 };
    const uint64_t sync[6] = { 17, 0x9abcdef0, 0x12345678, 0xabcdef01, 0x23456789, 5 };
#else
    const uint64_t allocate[6] = { 17, 1, 0x123456789abcdef0ULL, 0x23456789abcdef01ULL };
    const uint64_t sync[6] = { 17, 0x123456789abcdef0ULL, 0x23456789abcdef01ULL, 5 };
#endif
    if (lx_arch_syscall(NULL, NULL, 47, allocate) != 47)
        return 47;
    return lx_arch_syscall(NULL, NULL, 84, sync) == 84 ? 0 : 84;
}
