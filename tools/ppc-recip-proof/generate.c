// Expose only raw 32-bit VMX lane results from the calibration ABI.
#include <relift/ppc/abi.h>

uint32_t query(uint32_t selector, uint32_t x) {
    return (uint32_t)rl_ppc_fcore(13, selector, x, 0, 0);
}

uint32_t query_nj(uint32_t selector, uint32_t x) {
    return (uint32_t)rl_ppc_fcore(13, selector, x, 0, 32);
}
