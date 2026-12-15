#include "launch.h"
#include <relift/datacheck.h>
#include <string.h>

const rl_cu_module *rl_cu_load(const rl_cu_module *modules, size_t count, const void *data, size_t size)
{
    if (!modules || !data || !size)
        return NULL;
    char digest[65];
    rl_data_sha256(data, size, digest);
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(digest, modules[i].sha256))
            return &modules[i];
    return NULL;
}

const rl_cu_kernel *rl_cu_find(const rl_cu_module *module, const char *name)
{
    if (module && name)
        for (size_t i = 0; i < module->count; ++i)
            if (!strcmp(name, module->functions[i].name))
                return &module->functions[i];
    return NULL;
}

VkResult rl_cu_pack(const rl_cu_kernel *kernel, const VkCuLaunchInfoNVX *info, void *bank, size_t capacity)
{
    if (!kernel || !info || info->sType != VK_STRUCTURE_TYPE_CU_LAUNCH_INFO_NVX || info->pNext ||
        info->paramCount || info->extraCount != 1 || !info->pExtras || !info->gridDimX || !info->gridDimY ||
        !info->gridDimZ || info->sharedMemBytes != kernel->dynamic_shared)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    uint32_t dims[] = {info->blockDimX, info->blockDimY, info->blockDimZ, info->gridDimX, info->gridDimY, info->gridDimZ};
    const void *const *extra = info->pExtras;
    if (!dims[0] || !dims[1] || !dims[2] || memcmp(dims, kernel->block, sizeof kernel->block) ||
        (uintptr_t)extra[0] != 1 || (uintptr_t)extra[2] != 2 || !extra[3] || extra[4])
        return VK_ERROR_FEATURE_NOT_PRESENT;
    size_t n;
    memcpy(&n, extra[3], sizeof n);
    if (n != kernel->arg_bytes || (n && !extra[1]))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!bank || capacity < RL_CU_PARAMS || n > capacity - RL_CU_PARAMS)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    memset(bank, 0, RL_CU_PARAMS);
    memcpy(bank, dims, sizeof dims);
    memcpy((uint8_t *)bank + 0x28, &kernel->local_bytes, sizeof kernel->local_bytes);
    if (n)
        memcpy((uint8_t *)bank + RL_CU_PARAMS, extra[1], n);
    return VK_SUCCESS;
}

VkResult rl_cu_record(VkCommandBuffer cmd, const rl_cu_kernel *kernel, const VkCuLaunchInfoNVX *info, void *bank,
                      size_t capacity, VkPipeline pipeline, VkPipelineLayout layout, uint32_t count,
                      const VkDescriptorSet *sets)
{
    if (!cmd || !pipeline || !layout || !count || !sets)
        return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0; i < count; ++i)
        if (!sets[i])
            return VK_ERROR_INITIALIZATION_FAILED;
    VkResult rc = rl_cu_pack(kernel, info, bank, capacity);
    if (rc != VK_SUCCESS)
        return rc;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, count, sets, 0, NULL);
    vkCmdDispatch(cmd, info->gridDimX, info->gridDimY, info->gridDimZ);
    return VK_SUCCESS;
}
