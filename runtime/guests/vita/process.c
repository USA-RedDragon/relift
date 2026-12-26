/**
 * @file process.c
 * @brief Process time and thread-local storage keys, with the signatures
 * of vita-headers' psp2/kernel/processmgr.h and psp2/kernel/threadmgr:
 * sceKernelGetProcessTime (a SceKernelSysClock, microseconds since the
 * process started), sceKernelGetProcessTimeLow and
 * sceKernelGetProcessTimeWide, and sceKernelGetTLSAddr and
 * sceKernelGetThreadTLSAddr, the address of a 4-byte key slot in a thread's
 * TLS area (slot key at TLS + 4 * key; a key past the area gives NULL).
 */
#include "vita.h"

/** @brief Microseconds since the process started. */
static uint64_t process_us(void) { return (rl_clock_ns() - vita_p.start_ns) / 1000u; }

static int get_process_time(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint64_t us = process_us();
    uint32_t out[2] = { (uint32_t)us, (uint32_t)(us >> 32) };
    c->r[0] = vita_write(c->r[0], out, sizeof out) ? SCE_OK : SCE_KERNEL_ERROR_ILLEGAL_ADDR;
    return RL_OK;
}

static int get_process_time_low(rl_ctx *c, vita_thread *t)
{
    (void)t;
    c->r[0] = (uint32_t)process_us();
    return RL_OK;
}

static int get_process_time_wide(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint64_t us = process_us();
    c->r[0] = (uint32_t)us;
    c->r[1] = (uint32_t)(us >> 32);
    return RL_OK;
}

/** @brief The address of key's slot in t's TLS, or 0. */
static uint32_t tls_slot(const vita_thread *t, uint32_t key)
{
    return t && key < VITA_TLS_SIZE / 4u ? t->tls + 4u * key : 0u;
}

static int get_tls_addr(rl_ctx *c, vita_thread *t)
{
    c->r[0] = tls_slot(t, c->r[0]);
    return RL_OK;
}

static int get_thread_tls_addr(rl_ctx *c, vita_thread *t)
{
    vita_thread *of = c->r[0] ? (vita_thread *)vita_obj_get(c->r[0], VITA_K_THREAD) : t;
    c->r[0] = tls_slot(of, c->r[1]);
    return RL_OK;
}

/// coverage: vita/imports SceLibKernel:0x4C4672BF SceLibKernel:0xE9F973B1 SceLibKernel:0xB110C123 SceLibKernel:0xB295EB61 SceThreadmgr:0xBACA6891
const vita_hle vita_hle_process[] = {
    { VITA_LIB_SCELIBKERNEL, 0x4C4672BFu, "sceKernelGetProcessTime", get_process_time },
    { VITA_LIB_SCELIBKERNEL, 0xE9F973B1u, "sceKernelGetProcessTimeLow", get_process_time_low },
    { VITA_LIB_SCELIBKERNEL, 0xB110C123u, "sceKernelGetProcessTimeWide", get_process_time_wide },
    { VITA_LIB_SCELIBKERNEL, 0xB295EB61u, "sceKernelGetTLSAddr", get_tls_addr },
    { VITA_LIB_SCETHREADMGR, 0xBACA6891u, "sceKernelGetThreadTLSAddr", get_thread_tls_addr },
};
const uint32_t vita_hle_process_count = sizeof vita_hle_process / sizeof vita_hle_process[0];
