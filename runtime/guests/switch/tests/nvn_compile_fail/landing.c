#include "nvn_memory.h"
#include "nvn_vk.h"

void bypass(replay *r, uint64_t addr)
{
    (void)r;
    nvn_land_bytes(rl_mem_base() + addr, &addr, 1);
}