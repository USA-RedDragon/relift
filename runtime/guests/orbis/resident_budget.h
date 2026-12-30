/** @file resident_budget.h
 * @brief Separate idle image allocations from private snapshots, including shared heaps. */
#ifndef RELIFT_ORBIS_RESIDENT_BUDGET_H
#define RELIFT_ORBIS_RESIDENT_BUDGET_H

#include "vkdev.h"
#include "vkg_types.h"

typedef struct rl_orbis_target_budget {
    size_t host, device, item;
} rl_orbis_target_budget;

static inline rl_orbis_target_budget rl_orbis_target_limits(const rlvk_memory_properties *memory, uint32_t ram_mb, bool shared)
{
    enum { MIB = 1024 * 1024 };
    uint64_t heap = 0;
    for (unsigned i = 0; i < memory->memoryHeapCount; i++) {
        const rlvk_memory_heap *h = &memory->memoryHeaps[i];
        if ((h->flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && h->size > heap)
            heap = h->size;
    }
    uint64_t gpu = heap ? heap / 8 : 64 * MIB;
    uint64_t cpu = ram_mb ? (uint64_t)ram_mb * MIB / 16 : 192 * MIB;
    if (shared && gpu > cpu / 2)
        gpu = cpu / 2;
    if (gpu > 512 * MIB)
        gpu = 512 * MIB;
    if (cpu > 1024 * MIB)
        cpu = 1024 * MIB;
    uint64_t item = gpu < cpu / 3 ? gpu : cpu / 3;
    return (rl_orbis_target_budget){ (size_t)cpu, (size_t)gpu, item > 160 * MIB ? 160 * MIB : (size_t)item };
}

#endif
