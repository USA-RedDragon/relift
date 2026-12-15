#include "launch.h"
#include <stdlib.h>

typedef struct binding {
    struct binding *next;
    uintptr_t id, owner;
    const rl_cu_module *module;
    const rl_cu_kernel *kernel;
} binding;

struct rl_cu_registry {
    const rl_cu_module *modules;
    size_t count;
    uintptr_t last;
    binding *live;
};

rl_cu_registry *rl_cu_registry_new(const rl_cu_module *modules, size_t count)
{
    if (!modules || !count)
        return NULL;
    rl_cu_registry *r = calloc(1, sizeof *r);
    if (r) {
        r->modules = modules;
        r->count = count;
    }
    return r;
}

void rl_cu_registry_free(rl_cu_registry *r)
{
    if (!r)
        return;
    while (r->live) {
        binding *b = r->live;
        r->live = b->next;
        free(b);
    }
    free(r);
}

static binding *insert(rl_cu_registry *r)
{
    if (r->last == UINTPTR_MAX)
        return NULL;
    binding *b = calloc(1, sizeof *b);
    if (b) {
        b->next = r->live;
        b->id = ++r->last;
        r->live = b;
    }
    return b;
}

static const binding *lookup(const rl_cu_registry *r, uintptr_t id)
{
    for (const binding *b = r ? r->live : NULL; b; b = b->next)
        if (b->id == id)
            return b;
    return NULL;
}

VkResult rl_cu_module_create(rl_cu_registry *r, const VkCuModuleCreateInfoNVX *info, VkCuModuleNVX *out)
{
    if (!r || !info || !out || info->sType != VK_STRUCTURE_TYPE_CU_MODULE_CREATE_INFO_NVX || info->pNext)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const rl_cu_module *module = rl_cu_load(r->modules, r->count, info->pData, info->dataSize);
    if (!module)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    binding *b = insert(r);
    if (!b)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    b->module = module;
    *out = (VkCuModuleNVX)b->id;
    return VK_SUCCESS;
}

VkResult rl_cu_function_create(rl_cu_registry *r, const VkCuFunctionCreateInfoNVX *info, VkCuFunctionNVX *out)
{
    if (!r || !info || !out || info->sType != VK_STRUCTURE_TYPE_CU_FUNCTION_CREATE_INFO_NVX || info->pNext)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const binding *m = lookup(r, (uintptr_t)info->module);
    const rl_cu_kernel *kernel = m ? rl_cu_find(m->module, info->pName) : NULL;
    if (!kernel)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    binding *b = insert(r);
    if (!b)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    b->owner = m->id;
    b->kernel = kernel;
    *out = (VkCuFunctionNVX)b->id;
    return VK_SUCCESS;
}

const rl_cu_kernel *rl_cu_lookup(const rl_cu_registry *r, VkCuFunctionNVX function)
{
    const binding *b = lookup(r, (uintptr_t)function);
    return b ? b->kernel : NULL;
}

static VkResult drop(rl_cu_registry *r, uintptr_t id, int module)
{
    if (!r || !id)
        return VK_ERROR_INITIALIZATION_FAILED;
    for (binding **link = &r->live; *link; link = &(*link)->next) {
        binding *b = *link;
        /* Children are inserted after their owner, so they come first. */
        if (b->owner == id)
            return VK_ERROR_INITIALIZATION_FAILED;
        if (b->id == id && !!b->module == module) {
            *link = b->next;
            free(b);
            return VK_SUCCESS;
        }
    }
    return VK_ERROR_INITIALIZATION_FAILED;
}

VkResult rl_cu_module_destroy(rl_cu_registry *r, VkCuModuleNVX module)
{
    return drop(r, (uintptr_t)module, 1);
}

VkResult rl_cu_function_destroy(rl_cu_registry *r, VkCuFunctionNVX function)
{
    return drop(r, (uintptr_t)function, 0);
}
