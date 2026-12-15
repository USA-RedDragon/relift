#include "launch.h"
#include <string.h>

_Static_assert(sizeof(void *) == 8, "NVX bridge requires the 64-bit Vulkan ABI");

static int read_guest(rl_cu_guest *g, uint64_t addr, void *dst, size_t n)
{
    const void *p = g->map(g->user, addr, n, 0);
    if (!p)
        return 0;
    memcpy(dst, p, n);
    return 1;
}

static int create(rl_cu_guest *g, const uint64_t *a, uint64_t *result, int module)
{
    void *dst = g->map(g->user, a[3], 8, 1);
    if (!dst)
        return 1;
    VkResult rc;
    if (module) {
        VkCuModuleCreateInfoNVX info;
        if (!read_guest(g, a[1], &info, sizeof info) || !info.dataSize)
            return 1;
        info.pData = g->map(g->user, (uintptr_t)info.pData, info.dataSize, 0);
        if (!info.pData)
            return 1;
        VkCuModuleNVX m;
        rc = rl_cu_module_create(g->registry, &info, &m);
        if (rc == VK_SUCCESS)
            memcpy(dst, &m, sizeof m);
    } else {
        VkCuFunctionCreateInfoNVX info;
        if (!read_guest(g, a[1], &info, sizeof info))
            return 1;
        char symbol[4096];
        uintptr_t p = (uintptr_t)info.pName;
        for (size_t i = 0;; ++i) {
            if (i == sizeof symbol || i > UINTPTR_MAX - p || !read_guest(g, p + i, symbol + i, 1))
                return 1;
            if (!symbol[i])
                break;
        }
        info.pName = symbol;
        VkCuFunctionNVX f;
        rc = rl_cu_function_create(g->registry, &info, &f);
        if (rc == VK_SUCCESS)
            memcpy(dst, &f, sizeof f);
    }
    *result = (uint32_t)rc;
    return 0;
}

static int launch(rl_cu_guest *g, const uint64_t *a)
{
    VkCuLaunchInfoNVX info;
    uint64_t tags[5];
    size_t bytes;
    if (!g->launch || !a[0] || !read_guest(g, a[1], &info, sizeof info) ||
        info.sType != VK_STRUCTURE_TYPE_CU_LAUNCH_INFO_NVX || info.pNext || info.paramCount ||
        info.extraCount != 1 || !read_guest(g, (uintptr_t)info.pExtras, tags, sizeof tags) ||
        tags[0] != 1 || tags[2] != 2 || tags[4] || !read_guest(g, tags[3], &bytes, sizeof bytes))
        return 1;
    const rl_cu_kernel *k = rl_cu_lookup(g->registry, info.function);
    if (!k || bytes != k->arg_bytes)
        return 1;
    const void *data = bytes ? g->map(g->user, tags[1], bytes, 0) : NULL;
    if (bytes && !data)
        return 1;
    const void *extra[] = {(void *)1, data, (void *)2, &bytes, NULL};
    info.pParams = NULL;
    info.pExtras = extra;
    return g->launch(g->user, a[0], k, &info);
}

int rl_cu_guest_call(rl_cu_guest *g, const char *name, const uint64_t *a, uint64_t *result)
{
    if (!g || !g->map || !g->registry || !name || !a || !result || !g->device)
        return 1;
    if (!strcmp(name, "vkCmdCuLaunchKernelNVX"))
        return launch(g, a);
    if (a[0] != g->device)
        return 1;
    int narrow = !strcmp(name, "vkGetImageViewHandleNVX");
    if (narrow || !strcmp(name, "vkGetImageViewHandle64NVX")) {
        VkImageViewHandleInfoNVX info;
        if (!g->view || !read_guest(g, a[1], &info, sizeof info) || info.pNext || !info.imageView ||
            info.sType != VK_STRUCTURE_TYPE_IMAGE_VIEW_HANDLE_INFO_NVX)
            return 1;
        uint64_t h = g->view(g->user, &info);
        if (!h || (narrow && h > UINT32_MAX))
            return 1;
        *result = h;
        return 0;
    }
    if (!strcmp(name, "vkGetImageViewAddressNVX")) {
        VkImageViewAddressPropertiesNVX prop;
        void *dst = g->map(g->user, a[2], sizeof prop, 1);
        if (!dst || !g->address || !a[1])
            return 1;
        memcpy(&prop, dst, sizeof prop);
        if (prop.sType != VK_STRUCTURE_TYPE_IMAGE_VIEW_ADDRESS_PROPERTIES_NVX || prop.pNext)
            return 1;
        VkResult rc = g->address(g->user, (VkImageView)a[1], &prop);
        if (rc == VK_SUCCESS)
            memcpy(dst, &prop, sizeof prop);
        *result = (uint32_t)rc;
        return 0;
    }
    if (a[2])
        return 1;
    if (!strcmp(name, "vkCreateCuModuleNVX"))
        return create(g, a, result, 1);
    if (!strcmp(name, "vkCreateCuFunctionNVX"))
        return create(g, a, result, 0);
    if (!strcmp(name, "vkDestroyCuFunctionNVX"))
        return rl_cu_function_destroy(g->registry, (VkCuFunctionNVX)a[1]) != VK_SUCCESS;
    if (!strcmp(name, "vkDestroyCuModuleNVX"))
        return rl_cu_module_destroy(g->registry, (VkCuModuleNVX)a[1]) != VK_SUCCESS;
    return 1;
}
