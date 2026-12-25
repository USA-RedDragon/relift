/**
 * @file hostcred_wasi.c
 * @brief Credentials on a WASI host: it has no users, groups or capabilities,
 * so the guest's credentials are the Linux layer's alone (uid and gid 1000,
 * as hio_uid says, no supplementary groups, no capabilities), as on the
 * Windows host.
 */
#include "hostcred.h"

#if defined(__wasi__)

void hcred_ids(uint32_t u[3], uint32_t g[3])
{
    u[0] = u[1] = u[2] = 1000;
    g[0] = g[1] = g[2] = 1000;
}

uint32_t hcred_groups(uint32_t *out, uint32_t cap)
{
    if (!cap)
        return 0;
    out[0] = 1000;
    return 1;
}

bool hcred_caps(uint64_t c[3])
{
    (void)c;
    return false;
}

int64_t hcred_proc_caps(int32_t pid, uint64_t c[3])
{
    (void)pid;
    c[0] = c[1] = c[2] = 0;
    return -L_ESRCH;
}

#endif
