#include <relift/abi_core.h>
#include <assert.h>

_Static_assert(RL_CODE_WIN_BITS == 32, "PS4 dispatch covers the 32-bit guest address space");
static uint32_t windows[1u << (RL_CODE_WIN_BITS - RL_CODE_WIN_SHIFT)];
uint32_t *rl_code_win = windows;

int main(void)
{
    windows[UINT32_MAX >> RL_CODE_WIN_SHIFT] = 1;
    assert(rl_code_index(UINT32_MAX) == (1u << RL_CODE_WIN_SHIFT) - 1);
    assert(rl_code_index(UINT64_C(1) << 32) == UINT64_MAX);
    assert(rl_code_index(0) == UINT64_MAX);
    return 0;
}
