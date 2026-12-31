#ifndef RELIFT_CORE_VKACCT_NATIVE_H
#define RELIFT_CORE_VKACCT_NATIVE_H

#include "vkacct_call.h"

#if !defined(RL_NO_DEBUG_STUB)

/** @brief Include after the caller's Vulkan declarations. Only replace our own accounting entry points. */
#define ACCT_START(name, id, caller)                                                                        \
    rl_vkacct_call call;                                                                                    \
    PFN_vk##name fn = (PFN_vk##name)rl_vkacct_begin(&call, (uintptr_t)d, RL_ACCT_##id, caller)
#define ACCT_SITE ((uintptr_t)__builtin_return_address(0))
#define ACCT_CREATE(name, id, kind, info, handle, bytes)                                                     \
    static VkResult VKAPI_PTR acct_##name(VkDevice d, const info *ci, const VkAllocationCallbacks *cb,        \
                                          handle *out)                                                       \
    {                                                                                                        \
        _Static_assert(sizeof(handle) == sizeof(uint64_t), "accounted Vulkan handle");                        \
        ACCT_START(name, id, ACCT_SITE);                                                                     \
        VkResult r = fn(d, ci, cb, out);                                                                     \
        rl_vkacct_made(&call, RL_VKACCT_##kind, r == VK_SUCCESS ? out : NULL, 1, ci ? (bytes) : 0);          \
        return r;                                                                                            \
    }
#define ACCT_DESTROY(name, id, kind, handle)                                                                 \
    static void VKAPI_PTR acct_##name(VkDevice d, handle h, const VkAllocationCallbacks *cb)                   \
    {                                                                                                        \
        ACCT_START(name, id, 0);                                                                             \
        fn(d, h, cb);                                                                                        \
        rl_vkacct_gone(&call, RL_VKACCT_##kind, (uint64_t)h);                                                 \
    }
ACCT_CREATE(AllocateMemory, ALLOC, MEMORY, VkMemoryAllocateInfo, VkDeviceMemory, ci->allocationSize)
ACCT_DESTROY(FreeMemory, FREE, MEMORY, VkDeviceMemory)
ACCT_CREATE(CreateImage, CIMAGE, IMAGE, VkImageCreateInfo, VkImage,
            (uint64_t)ci->extent.width * ci->extent.height * ci->extent.depth * ci->arrayLayers)
ACCT_DESTROY(DestroyImage, DIMAGE, IMAGE, VkImage)
ACCT_CREATE(CreateBuffer, CBUF, BUFFER, VkBufferCreateInfo, VkBuffer, ci->size)
ACCT_DESTROY(DestroyBuffer, DBUF, BUFFER, VkBuffer)
ACCT_CREATE(CreateImageView, CVIEW, IMAGE_VIEW, VkImageViewCreateInfo, VkImageView, 0)
ACCT_DESTROY(DestroyImageView, DVIEW, IMAGE_VIEW, VkImageView)
ACCT_CREATE(CreateSampler, CSAMP, SAMPLER, VkSamplerCreateInfo, VkSampler, 0)
ACCT_DESTROY(DestroySampler, DSAMP, SAMPLER, VkSampler)
ACCT_CREATE(CreateDescriptorPool, CDPOOL, DESCRIPTOR_POOL, VkDescriptorPoolCreateInfo, VkDescriptorPool, 0)
ACCT_DESTROY(DestroyDescriptorPool, DDPOOL, DESCRIPTOR_POOL, VkDescriptorPool)
ACCT_CREATE(CreateCommandPool, CCPOOL, COMMAND_POOL, VkCommandPoolCreateInfo, VkCommandPool, 0)
ACCT_DESTROY(DestroyCommandPool, DCPOOL, COMMAND_POOL, VkCommandPool)
ACCT_DESTROY(DestroyPipeline, DPIPE, PIPELINE, VkPipeline)
#undef ACCT_CREATE
#undef ACCT_DESTROY

static VkResult VKAPI_PTR acct_AllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *ai,
                                                     VkDescriptorSet *sets)
{
    _Static_assert(sizeof(VkDescriptorSet) == sizeof(uint64_t), "descriptor set handle");
    ACCT_START(AllocateDescriptorSets, ADSET, ACCT_SITE);
    VkResult r = fn(d, ai, sets);
    rl_vkacct_made(&call, RL_VKACCT_DESCRIPTOR_SET, r == VK_SUCCESS && ai ? sets : NULL,
                   ai ? ai->descriptorSetCount : 0, 0);
    return r;
}

static VkResult VKAPI_PTR acct_FreeDescriptorSets(VkDevice d, VkDescriptorPool pool, uint32_t n,
                                                 const VkDescriptorSet *sets)
{
    PFN_vkFreeDescriptorSets fn = (PFN_vkFreeDescriptorSets)rl_vkacct_begin(NULL, (uintptr_t)d, RL_ACCT_FDSET, 0);
    return fn(d, pool, n, sets);
}

#define ACCT_PIPES(name, id, info)                                                                           \
    static VkResult VKAPI_PTR acct_##name(VkDevice d, VkPipelineCache cache, uint32_t n, const info *ci,       \
                                          const VkAllocationCallbacks *cb, VkPipeline *out)                    \
    {                                                                                                         \
        _Static_assert(sizeof(VkPipeline) == sizeof(uint64_t), "pipeline handle");                             \
        ACCT_START(name, id, ACCT_SITE);                                                                      \
        VkResult r = fn(d, cache, n, ci, cb, out);                                                            \
        rl_vkacct_made(&call, RL_VKACCT_PIPELINE, r >= 0 ? out : NULL, n, 0);                                  \
        return r;                                                                                             \
    }
ACCT_PIPES(CreateGraphicsPipelines, CGPIPE, VkGraphicsPipelineCreateInfo)
ACCT_PIPES(CreateComputePipelines, CCPIPE, VkComputePipelineCreateInfo)
#undef ACCT_PIPES
#undef ACCT_SITE
#undef ACCT_START

static inline rlvk_proc rl_vkacct_native(rlvk_proc proc)
{
#define ACCT_SELECT(id, name, wrapper)                                                                        \
    case RL_ACCT_##id: {                                                                                      \
        PFN_vk##name typed = acct_##name;                                                                     \
        return (rlvk_proc)typed;                                                                              \
    }
    switch (rl_vkacct_command(proc)) {
        RL_VKACCT_COMMANDS(ACCT_SELECT)
    default: return proc;
    }
#undef ACCT_SELECT
}
#else
static inline rlvk_proc rl_vkacct_native(rlvk_proc proc) { return proc; }
#endif
#endif
