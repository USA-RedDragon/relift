#include "nvn_memory.h"
#include "nvn_vk.h"

void bypass(replay *r, uint64_t addr)
{
    (void)r;
    nvn_restore_pages(addr, &addr, 1);
}