#include "nvn_memory.h"
#include "nvn_vk.h"

void bypass(replay *r, uint64_t addr)
{
    (void)r;
    NVN_VM_BASE[addr] = 42;
}