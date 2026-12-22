#ifndef RELIFT_NVN_SUBGROUP_H
#define RELIFT_NVN_SUBGROUP_H

#include <stdint.h>

typedef struct nvn_subgroup_policy {
    uint32_t width;
    VkShaderStageFlags required;
} nvn_subgroup_policy;

static inline nvn_subgroup_policy nvn_subgroup_select(const VkPhysicalDeviceVulkan13Features *f,
                                                       const VkPhysicalDeviceVulkan13Properties *p,
                                                       VkShaderStageFlags supported)
{
    if (!f->subgroupSizeControl || p->minSubgroupSize >= p->maxSubgroupSize)
        return (nvn_subgroup_policy){ 0 };
    VkShaderStageFlags stages = p->requiredSubgroupSizeStages & supported;
    if (!f->computeFullSubgroups)
        stages &= ~(VkShaderStageFlags)VK_SHADER_STAGE_COMPUTE_BIT;
    for (uint32_t width = 32; stages && width <= 128; width *= 2)
        if (width >= p->minSubgroupSize && width <= p->maxSubgroupSize)
            return (nvn_subgroup_policy){ width, stages };
    return (nvn_subgroup_policy){ 0 };
}

static inline uint32_t nvn_subgroup_required(nvn_subgroup_policy p, VkShaderStageFlagBits stage)
{
    return (p.required & stage) ? p.width : 0;
}

static inline uint64_t nvn_subgroup_budget(uint32_t width, const VkPhysicalDeviceVulkan13Properties *p)
{
    return (uint64_t)width * p->maxComputeWorkgroupSubgroups;
}

static inline VkShaderStageFlags nvn_subgroup_reject_wide(nvn_subgroup_policy policy, VkShaderStageFlagBits stage,
                                                        uint32_t limit, const VkPhysicalDeviceVulkan13Properties *p)
{
    uint32_t width = nvn_subgroup_required(policy, stage);
    return width > 32 && (!limit || limit > nvn_subgroup_budget(width, p)) ? (VkShaderStageFlags)stage : 0;
}

#endif
