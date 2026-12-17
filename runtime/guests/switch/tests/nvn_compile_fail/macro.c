#include "nvn_memory.h"
#include "nvn_vk.h"

void bypass(replay *r, uint64_t addr)
{
    (void)r;
    #define STORE(a) rl_mem_base()[a] = 42
    STORE(addr);
}
