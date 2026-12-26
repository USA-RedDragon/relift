/**
 * @file sys_a.c
 * @brief The dispatch of the BSD calls 0 to 249 that sys_a_*.c answer; bsd.c hands every number it does not answer
 * here first. The nocancel variants (numbers above 249) share these handlers through bsd.c's own case labels.
 */
#include "sys_a.h"

int mac_sys_a(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend)
{
    (void)pend;
    switch (nr) {
    case 36:
    case 41:
    case 42:
    case 60:
    case 89:
    case 90:
    case 95:
    case 120:
    case 121:
    case 131:
    case 187:
    case 200:
    case 201:
        return mac_sys_a_fd(c, nr, a, r);
    case 49:
    case 79:
    case 81:
    case 82:
    case 96:
    case 100:
    case 117:
    case 147:
    case 151:
    case 194:
    case 195:
        return mac_sys_a_proc(nr, a, r);
    default:
        return -1;
    }
}
