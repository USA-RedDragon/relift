/**
 * @file mhost.c
 * @brief What every host backend of mhost.h shares: naming an operation the host cannot give.
 */
#include "mac_priv.h"
#include "mhost.h"

#include <string.h>

int64_t mh_unsupported(const char *what)
{
    uint64_t key = 0x4d484f5354000000ull;
    for (const char *p = what; *p; p++)
        key = (key ^ (uint8_t)*p) * 0x100000001b3ull;
    rl_report_unknown(key, "macos", "%s is not answered on this host (ENOSYS)", what);
    return -MH_ENOSYS;
}
