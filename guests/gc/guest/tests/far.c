/* Force an access across the signed PC-relative limit without a huge file. */
#include <relift/abi_core.h>

RL_TEXT_BOUNDS_DECLARE();
/* Like a small-model runtime global, not a large-model .ldata symbol. */
static volatile unsigned value __attribute__((section(".data"))) = 42;

RL_TEXT __attribute__((noinline)) unsigned lifted(void) { return value; }

int main(void)
{
    uintptr_t pc = (uintptr_t)lifted;
    return pc < (uintptr_t)RL_TEXT_LO || pc >= (uintptr_t)RL_TEXT_HI ||
           pc < (uintptr_t)&value + UINT64_C(0x80000000) || lifted() != 42;
}
