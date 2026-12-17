#include "nvn_memory.h"
/**
 * @file nvn_memrep.c
 * @brief The NVN layer's side of the GPU memory report (core/gpumem.h, setting gpu.profile_memory): names the memory
 * pool a binding falls in and feeds the report core the bindings, transfers and CPU writes the layer sees.
 */
#include "nvn_priv.h"
#include "nvn_vk.h"

#include "gpumem.h"

#include <stdio.h>

void nvn_memrep_bind(uint64_t gpu, uint64_t bytes, uint32_t use)
{
    if (nvn_vk_range_worker())
        return;
    if (!gpu || !rl_gpumem_on())
        return;
    uint64_t memory, size;
    uint32_t where;
    char name[48];
    if (!nvn_pool_find(gpu, &memory, &size, &where)) {
        snprintf(name, sizeof name, "unpooled 0x%llx", (unsigned long long)gpu);
        rl_gpumem_bind(gpu, name, RL_GPUMEM_DEVICE, bytes, bytes, use);
        return;
    }
    snprintf(name, sizeof name, "pool 0x%llx", (unsigned long long)memory);
    /* Bytes past the address are what a binding can reach: a base near a pool's end binds less than the pool. */
    uint64_t guest = nvn_gpu_guest(gpu);
    if (guest >= memory && guest - memory < size && bytes > memory + size - guest)
        bytes = memory + size - guest;
    rl_gpumem_bind(memory, name, (rl_gpumem_where)where, size, bytes, use);
}

void nvn_memrep_cpu_run(uint64_t guest, uint64_t size)
{
    if (!rl_gpumem_on())
        return;
    for (uint64_t at = guest; at < guest + size;) {
        uint64_t memory, psize;
        uint32_t where;
        if (!nvn_pool_find_guest(at, &memory, &psize, &where)) {
            at += 4096;
            continue;
        }
        uint64_t end = memory + psize < guest + size ? memory + psize : guest + size;
        char name[48];
        snprintf(name, sizeof name, "pool 0x%llx", (unsigned long long)memory);
        rl_gpumem_cpu_pages(memory, name, (rl_gpumem_where)where, psize, (end - at + 4095) / 4096);
        at = end;
    }
}

/** @brief Logs one report line. */
static void line(void *ctx, const char *text)
{
    (void)ctx;
    rl_log(RL_LOG_INFO, "nvn", "%s", text);
}

void nvn_memrep_report(double frames) { rl_gpumem_report(frames, line, NULL); }
