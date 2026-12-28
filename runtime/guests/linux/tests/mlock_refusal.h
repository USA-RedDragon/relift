/** @brief Checks the ABI's lock and discard calls against a constrained host and a separate guest quota. */
#ifndef RELIFT_TEST_MLOCK_REFUSAL_H
#define RELIFT_TEST_MLOCK_REFUSAL_H

#if defined(__linux__)
#include "arch.h"
#include "linux_priv.h"
#include "runner.h"
#include <sys/mman.h>
#include <sys/resource.h>

static void check_lock_refusal(rl_ctx *c, uint32_t lock_nr, uint32_t unlock_nr, uint32_t advise_nr)
{
    CHECK(c != NULL);
    uint8_t *mem = rl_mem_base();
    const uint64_t page = L_PAGE;
    uint64_t map[6] = { 0, 3 * page, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, ~0ull, 0 };
    int64_t addr = lx_dispatch(c, mem, NR_mmap, map);
    CHECK(addr > 0);
    uint64_t args[6] = { (uint64_t)addr, page, 0, 0, 0, 0 };
    lx.rlim[L_RLIMIT_MEMLOCK][0] = 2 * page;
    CHECK_EQ(lx_arch_syscall(c, mem, lock_nr, args), 0);
    struct rlimit saved;
    CHECK_EQ(getrlimit(RLIMIT_MEMLOCK, &saved), 0);
    struct rlimit zero = saved;
    zero.rlim_cur = 0;
    CHECK_EQ(setrlimit(RLIMIT_MEMLOCK, &zero), 0);
    bool exempt = mlock(mem + addr + page, page) == 0;
    if (exempt)
        munlock(mem + addr + page, page);
    args[1] = 2 * page;
    int64_t result = lx_arch_syscall(c, mem, lock_nr, args);
    CHECK_EQ(setrlimit(RLIMIT_MEMLOCK, &saved), 0);
    CHECK_EQ(result, exempt ? 0 : -L_EAGAIN);
    args[1] = page;
    args[2] = 4;
    CHECK_EQ(lx_arch_syscall(c, mem, advise_nr, args), -L_EINVAL);
    args[0] += page;
    CHECK_EQ(lx_arch_syscall(c, mem, advise_nr, args), exempt ? -L_EINVAL : 0);
    args[0] += page;
    args[2] = 0;
    CHECK_EQ(lx_arch_syscall(c, mem, lock_nr, args), exempt ? -L_ENOMEM : 0);
    args[0] = (uint64_t)addr;
    args[1] = 3 * page;
    CHECK_EQ(lx_arch_syscall(c, mem, unlock_nr, args), 0);
}
#endif
#endif
