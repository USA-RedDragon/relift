#ifndef RL_LINUX_MIPS_SIGNALS_H
#define RL_LINUX_MIPS_SIGNALS_H

#include "abi.h"

static inline int mips_wait_signal(int sig)
{
    static const uint8_t numbers[] = {
        0, 1, 2, 3, 4, 5, 6, 10, 8, 9, 16, 11, 17, 13, 14, 15,
        7, 18, 25, 23, 24, 26, 27, 21, 30, 31, 28, 29, 20, 22, 19, 12,
    };
    return (unsigned)sig < sizeof numbers ? numbers[sig] : sig;
}

static inline int mips_signal_number(uint32_t guest)
{
    for (int sig = 0; sig <= L_NSIG; ++sig)
        if ((uint32_t)mips_wait_signal(sig) == guest)
            return sig;
    return -1;
}

static inline uint64_t mips_signal_set(uint64_t input, bool to_guest)
{
    uint64_t output = 0;
    for (int sig = 1; sig <= L_NSIG; sig++) {
        uint64_t canonical = UINT64_C(1) << (sig - 1);
        uint64_t guest = UINT64_C(1) << (mips_wait_signal(sig) - 1);
        if (input & (to_guest ? canonical : guest))
            output |= to_guest ? guest : canonical;
    }
    return output;
}

#endif
