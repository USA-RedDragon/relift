/* Run on a native wide host with -U__SIZEOF_INT128__ to exercise the fallback. */
#include <relift/abi_core.h>
#include "../../../../core/emit/src/prelude.h"
#include <assert.h>

int main(void)
{
    uint64_t a = UINT64_MAX, b = UINT64_MAX;
    for (unsigned i = 0; i < 10000; ++i) {
        uint64_t d = i == 0 ? 1 : (a ^ b) | 1;
        assert(rl_muldiv64(a, b, d) == (uint64_t)(((unsigned __int128)a * b) / d));
        assert(rl_muladddiv64(a, b, d, d) == (uint64_t)(((unsigned __int128)a * b + d) / d));
        a = a * 6364136223846793005ULL + 1;
        b = b * 2862933555777941757ULL + 3037000493ULL;
    }
    assert(rl_e_sdiv64(0x80, 0xff, 8) == 128);
}
