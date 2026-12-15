#ifndef RL_CUDA_LAUNCH_H
#define RL_CUDA_LAUNCH_H

#include <vulkan/vulkan.h>

/* Immutable, build-generated metadata. One entry per specialized block shape. */
typedef struct {
    const char *name;
    uint32_t block[3], arg_bytes, local_bytes, dynamic_shared;
} rl_cu_kernel;

typedef struct {
    const char *sha256;
    const rl_cu_kernel *functions;
    size_t count;
} rl_cu_module;

/* One externally synchronized handle space per device. Modules and their
 * immutable definitions outlive the registry; handles never alias host pointers. */
typedef struct rl_cu_registry rl_cu_registry;
rl_cu_registry *rl_cu_registry_new(const rl_cu_module *modules, size_t count);
void rl_cu_registry_free(rl_cu_registry *reg);
VkResult rl_cu_module_create(rl_cu_registry *reg, const VkCuModuleCreateInfoNVX *info, VkCuModuleNVX *out);
VkResult rl_cu_module_destroy(rl_cu_registry *reg, VkCuModuleNVX module);
VkResult rl_cu_function_create(rl_cu_registry *reg, const VkCuFunctionCreateInfoNVX *info, VkCuFunctionNVX *out);
VkResult rl_cu_function_destroy(rl_cu_registry *reg, VkCuFunctionNVX function);
const rl_cu_kernel *rl_cu_lookup(const rl_cu_registry *reg, VkCuFunctionNVX function);

/* 64-bit guest ABI. map must reject holes, overflow and writes to read-only bytes. */
typedef struct {
    rl_cu_registry *registry;
    void *user;
    void *(*map)(void *, uint64_t, size_t, int);
    uint64_t device;
    uint64_t (*view)(void *, const VkImageViewHandleInfoNVX *);
    VkResult (*address)(void *, VkImageView, VkImageViewAddressPropertiesNVX *);
    int (*launch)(void *, uint64_t, const rl_cu_kernel *, const VkCuLaunchInfoNVX *);
} rl_cu_guest;
int rl_cu_guest_call(rl_cu_guest *guest, const char *name, const uint64_t *args, uint64_t *result);

enum { RL_CU_PARAMS = 0x160 };
const rl_cu_module *rl_cu_load(const rl_cu_module *modules, size_t count, const void *data, size_t size);
const rl_cu_kernel *rl_cu_find(const rl_cu_module *module, const char *name);
/* Caller maps all pointers first, including the five entries in the one packed extras list.
 * Destination must be disjoint from the source and unique to this dispatch until retirement. */
VkResult rl_cu_pack(const rl_cu_kernel *kernel, const VkCuLaunchInfoNVX *info, void *bank, size_t capacity);
VkResult rl_cu_record(VkCommandBuffer cmd, const rl_cu_kernel *kernel, const VkCuLaunchInfoNVX *info, void *bank,
                      size_t capacity, VkPipeline pipeline, VkPipelineLayout layout, uint32_t count,
                      const VkDescriptorSet *sets);
#endif
