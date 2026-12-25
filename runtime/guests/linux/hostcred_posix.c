/**
 * @file hostcred_posix.c
 * @brief Credentials on a POSIX host: the ids, groups and capabilities the
 * process starts with. Nothing here changes them: the runtime keeps its
 * own ids whatever the guest sets.
 */
#include "hostcred.h"

#if !defined(_WIN32) && !defined(__wasi__)

#include <errno.h>
#include <grp.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

int lx_errno(int e);

#if defined(__linux__)
static int64_t fail(void) { return -(int64_t)lx_errno(errno); }
#endif

void hcred_ids(uint32_t u[3], uint32_t g[3])
{
#if defined(__linux__)
    uid_t r, e, s;
    gid_t gr, ge, gs;
    if (getresuid(&r, &e, &s) == 0 && getresgid(&gr, &ge, &gs) == 0) {
        u[0] = r, u[1] = e, u[2] = s;
        g[0] = gr, g[1] = ge, g[2] = gs;
        return;
    }
#endif
    u[0] = (uint32_t)getuid();
    u[1] = u[2] = (uint32_t)geteuid();
    g[0] = (uint32_t)getgid();
    g[1] = g[2] = (uint32_t)getegid();
}

uint32_t hcred_groups(uint32_t *out, uint32_t cap)
{
    int n = getgroups(0, NULL);
    if (n <= 0)
        return 0;
    gid_t *g = malloc((size_t)n * sizeof *g);
    if (!g)
        return 0;
    n = getgroups(n, g);
    uint32_t k = 0;
    for (int i = 0; i < n && k < cap; i++)
        out[k++] = (uint32_t)g[i];
    free(g);
    return k;
}

#if defined(__linux__)
static bool caps_of(int32_t pid, uint64_t c[3])
{
    uint32_t head[2] = { 0x20080522u, (uint32_t)pid };
    uint32_t d[6];
    if (syscall(SYS_capget, head, d) != 0)
        return false;
    c[0] = d[2] | (uint64_t)d[5] << 32;
    c[1] = d[1] | (uint64_t)d[4] << 32;
    c[2] = d[0] | (uint64_t)d[3] << 32;
    return true;
}
#endif

bool hcred_caps(uint64_t c[3])
{
#if defined(__linux__)
    return caps_of(0, c);
#else
    (void)c;
    return false;
#endif
}

int64_t hcred_proc_caps(int32_t pid, uint64_t c[3])
{
#if defined(__linux__)
    if (caps_of(pid, c))
        return 0;
    return fail();
#else
    if (kill(pid, 0) != 0 && errno == ESRCH)
        return -L_ESRCH;
    c[0] = c[1] = c[2] = 0;
    return 0;
#endif
}

#endif
