#include "nvn_memory.h"
#include "nvn_vk.h"

void bypass(replay *r, uint64_t addr)
{
    (void)r;
    *(uint8_t *)(rl_mem_base() + addr) = 42;
}
