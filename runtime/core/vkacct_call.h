#ifndef RELIFT_CORE_VKACCT_CALL_H
#define RELIFT_CORE_VKACCT_CALL_H

#include "vkacct.h"
#include "vkmin.h"

#if !defined(RL_NO_DEBUG_STUB)
#define RL_VKACCT_COMMANDS(X) \
    X(ALLOC, AllocateMemory, w_alloc) \
    X(FREE, FreeMemory, w_free) \
    X(CIMAGE, CreateImage, w_cimage) \
    X(DIMAGE, DestroyImage, w_dimage) \
    X(CBUF, CreateBuffer, w_cbuf) \
    X(DBUF, DestroyBuffer, w_dbuf) \
    X(CVIEW, CreateImageView, w_cview) \
    X(DVIEW, DestroyImageView, w_dview) \
    X(CSAMP, CreateSampler, w_csamp) \
    X(DSAMP, DestroySampler, w_dsamp) \
    X(CDPOOL, CreateDescriptorPool, w_cdpool) \
    X(DDPOOL, DestroyDescriptorPool, w_ddpool) \
    X(ADSET, AllocateDescriptorSets, w_adset) \
    X(FDSET, FreeDescriptorSets, w_fdset) \
    X(CGPIPE, CreateGraphicsPipelines, w_cgpipe) \
    X(CCPIPE, CreateComputePipelines, w_ccpipe) \
    X(DPIPE, DestroyPipeline, w_dpipe) \
    X(CCPOOL, CreateCommandPool, w_cdcpool) \
    X(DCPOOL, DestroyCommandPool, w_ddcpool)

enum {
#define RL_ACCT_ID(id, name, wrapper) RL_ACCT_##id,
    RL_VKACCT_COMMANDS(RL_ACCT_ID)
#undef RL_ACCT_ID
    RL_ACCT_N
};

typedef struct rl_vkacct_call {
    uint64_t device, start;
    uintptr_t at;
} rl_vkacct_call;

RL_RUNTIME_API int rl_vkacct_command(rlvk_proc proc);
RL_RUNTIME_API rlvk_proc rl_vkacct_begin(rl_vkacct_call *call, uint64_t device, int cmd, uintptr_t caller);
RL_RUNTIME_API void rl_vkacct_made(const rl_vkacct_call *call, int kind, const void *handles, uint32_t count,
                                   uint64_t bytes);
RL_RUNTIME_API void rl_vkacct_gone(const rl_vkacct_call *call, int kind, uint64_t handle);
#endif
#endif
