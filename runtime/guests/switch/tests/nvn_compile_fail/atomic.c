#include "nvn_memory.h"
#include "nvn_vk.h"

void bypass(replay *r, uint64_t addr)
{
    (void)r;
    (__atomic_store_n)(rl_mem_base() + addr, 42, __ATOMIC_RELEASE);
}
