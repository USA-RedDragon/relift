/** Guest ABI adapters. Only nvn_memory.c receives the runtime's mutable memory argument. */
#pragma once
#include "nvn_priv.h"

#define NVN_ABI(name) \
    nvn_proc_fn nvn_drain_##name; \
    rl_fn_t nvn_entry_##name; \
    rl_fn_t nvn_drained_##name;
#define NVN_ABI_RECORDED(op, name) NVN_ABI(name)
NVN_PROCS(NVN_ABI)
NVN_RECORDED(NVN_ABI_RECORDED)
#undef NVN_ABI
#undef NVN_ABI_RECORDED
rl_fn_t nvn_entry_zero;
rl_fn_t nvn_entry_NvRmGpuMappingModify;
rl_fn_t nvn_entry_NvRmMemHandleAllocNativeImage;
nvn_proc_fn *nvn_dlss_fn(uint32_t i);
uint64_t nvn_miss(rl_ctx *c, const uint8_t *mem, uint32_t slot);
extern rl_fn nvn_slot_fns[RL_NVN_SLOTS];
extern rl_fn const nvn_counts[RL_NVN_SLOTS];
extern rl_fn const nvn_misses[RL_NVN_SLOTS];
