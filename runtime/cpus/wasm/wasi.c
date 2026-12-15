/**
 * @file wasi.c
 * @brief The first WASI preview1 imports, with the lifted signature: the
 * arguments are the window slots c->fp[0..n] and the result (an errno) goes
 * to c->fp[0]. Every guest pointer is checked against the memory size.
 */
#include "wasm.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define WASI_ESUCCESS 0
#define WASI_EBADF 8
#define WASI_EFAULT 21
#define WASI_EINVAL 28
#define WASI_ENOSYS 52

static int g_argc;
static char **g_argv;

void rl_wasi_args(int argc, char **argv)
{
    g_argc = argc;
    g_argv = argv;
}

static int in_bounds(const rl_ctx *c, uint64_t p, uint64_t n) { return p + n <= c->mem_size; }

static uint64_t ret(rl_ctx *c, uint32_t e)
{
    c->fp[0] = e;
    return RL_OK;
}

RL_LIFTED(rlw_wasi_snapshot_preview1__fd_write)
{
    uint32_t fd = (uint32_t)c->fp[0], iovs = (uint32_t)c->fp[1], n = (uint32_t)c->fp[2], out = (uint32_t)c->fp[3];
    if (fd != 1 && fd != 2)
        return ret(c, WASI_EBADF);
    if (!in_bounds(c, iovs, (uint64_t)n * 8) || !in_bounds(c, out, 4))
        return ret(c, WASI_EFAULT);
    uint32_t total = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = rl_ld32(mem, iovs + 8u * i), len = rl_ld32(mem, iovs + 8u * i + 4);
        if (!in_bounds(c, p, len))
            return ret(c, WASI_EFAULT);
        size_t w = fwrite(mem + p, 1, len, fd == 1 ? stdout : stderr);
        total += (uint32_t)w;
    }
    fflush(fd == 1 ? stdout : stderr);
    rl_st32(mem, out, total);
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__proc_exit)
{
    c->exit_code = (uint32_t)c->fp[0];
    return (uint64_t)rl_wasm_trap(c, mem, RL_WASM_TRAP_EXIT, 0);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__args_sizes_get)
{
    uint32_t pc = (uint32_t)c->fp[0], ps = (uint32_t)c->fp[1];
    if (!in_bounds(c, pc, 4) || !in_bounds(c, ps, 4))
        return ret(c, WASI_EFAULT);
    uint32_t size = 0;
    for (int i = 0; i < g_argc; i++)
        size += (uint32_t)strlen(g_argv[i]) + 1;
    rl_st32(mem, pc, (uint32_t)g_argc);
    rl_st32(mem, ps, size);
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__args_get)
{
    uint32_t pv = (uint32_t)c->fp[0], pb = (uint32_t)c->fp[1];
    for (int i = 0; i < g_argc; i++) {
        uint32_t n = (uint32_t)strlen(g_argv[i]) + 1;
        if (!in_bounds(c, pv + 4u * (uint32_t)i, 4) || !in_bounds(c, pb, n))
            return ret(c, WASI_EFAULT);
        rl_st32(mem, pv + 4u * (uint32_t)i, pb);
        memcpy(mem + pb, g_argv[i], n);
        pb += n;
    }
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__environ_sizes_get)
{
    uint32_t pc = (uint32_t)c->fp[0], ps = (uint32_t)c->fp[1];
    if (!in_bounds(c, pc, 4) || !in_bounds(c, ps, 4))
        return ret(c, WASI_EFAULT);
    rl_st32(mem, pc, 0);
    rl_st32(mem, ps, 0);
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__environ_get)
{
    (void)mem;
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__clock_time_get)
{
    uint32_t id = (uint32_t)c->fp[0], out = (uint32_t)c->fp[2];
    if (!in_bounds(c, out, 8))
        return ret(c, WASI_EFAULT);
    struct timespec ts;
    if (clock_gettime(id == 0 ? CLOCK_REALTIME : CLOCK_MONOTONIC, &ts) != 0)
        return ret(c, WASI_EINVAL);
    rl_st64(mem, out, (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec);
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__fd_close)
{
    (void)mem;
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__fd_seek)
{
    (void)mem;
    return ret(c, WASI_ESUCCESS);
}

RL_LIFTED(rlw_wasi_snapshot_preview1__fd_fdstat_get)
{
    uint32_t fd = (uint32_t)c->fp[0], out = (uint32_t)c->fp[1];
    if (fd > 2)
        return ret(c, WASI_EBADF);
    if (!in_bounds(c, out, 24))
        return ret(c, WASI_EFAULT);
    memset(mem + out, 0, 24);
    rl_st8(mem, out, 2);
    return ret(c, WASI_ESUCCESS);
}
