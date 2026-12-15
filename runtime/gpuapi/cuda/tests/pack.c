#include "../launch.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t ram[1024];
static void *map(void *user, uint64_t addr, size_t n, int write)
{
    return addr && addr < sizeof ram && n <= sizeof ram - addr && (!write || addr >= 512)
        ? (uint8_t *)user + addr : NULL;
}

static uint64_t view(void *user, const VkImageViewHandleInfoNVX *info)
{
    assert(user == ram && info->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
    return (uint64_t)(uintptr_t)info->sampler << 32 | (uintptr_t)info->imageView;
}

static VkResult address(void *user, VkImageView image, VkImageViewAddressPropertiesNVX *out)
{
    if (user != ram || image != (VkImageView)5)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    out->deviceAddress = 8192;
    out->size = 100;
    return VK_SUCCESS;
}

static int calls;
static int launch(void *user, uint64_t cmd, const rl_cu_kernel *k, const VkCuLaunchInfoNVX *info)
{
    uint32_t bank[89];
    assert(user == ram && cmd == 7 && k->arg_bytes == 4);
    assert(rl_cu_pack(k, info, bank, sizeof bank) == VK_SUCCESS && bank[88] == 42);
    return ++calls > 1;
}

int main(void)
{
    const rl_cu_kernel add = {.name = "add", .block = {8, 1, 1}, .arg_bytes = 4, .local_bytes = 256};
    const rl_cu_module module = {.sha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                                 .functions = &add, .count = 1};
    assert(!rl_cu_load(&module, 1, "abd", 3));
    assert(rl_cu_load(&module, 1, "abc", 3) == &module);
    assert(!rl_cu_find(&module, "add_one"));
    assert(rl_cu_find(&module, "add") == &add);
    rl_cu_registry *reg = rl_cu_registry_new(&module, 1);
    VkCuModuleCreateInfoNVX mi = {.sType = VK_STRUCTURE_TYPE_CU_MODULE_CREATE_INFO_NVX,
                                   .dataSize = 3, .pData = "abc"};
    VkCuModuleNVX m = VK_NULL_HANDLE;
    assert(reg && rl_cu_module_create(reg, &mi, &m) == VK_SUCCESS && m);
    VkCuFunctionCreateInfoNVX fi = {.sType = VK_STRUCTURE_TYPE_CU_FUNCTION_CREATE_INFO_NVX,
                                     .module = m, .pName = "add"};
    VkCuFunctionNVX f = VK_NULL_HANDLE;
    assert(rl_cu_function_create(reg, &fi, &f) == VK_SUCCESS && f);
    assert(rl_cu_lookup(reg, f) == &add);
    assert(rl_cu_module_destroy(reg, m) != VK_SUCCESS);
    assert(rl_cu_function_destroy(reg, f) == VK_SUCCESS);
    assert(!rl_cu_lookup(reg, f) && rl_cu_function_destroy(reg, f) != VK_SUCCESS);
    assert(rl_cu_module_destroy(reg, m) == VK_SUCCESS);
    assert(rl_cu_function_create(reg, &fi, &f) != VK_SUCCESS);
    assert(rl_cu_module_create(reg, &mi, &m) == VK_SUCCESS && m != fi.module);
    assert(rl_cu_module_destroy(reg, m) == VK_SUCCESS);
    rl_cu_guest guest = {.registry = reg, .map = map, .user = ram, .device = 42};
    uint64_t args[4] = {42, 16, 0, 512};
    uint64_t result = 99;
    mi.pData = (void *)128;
    memcpy(ram + 16, &mi, sizeof mi);
    memcpy(ram + 128, "abc", 3);
    assert(rl_cu_guest_call(&guest, "vkOther", args, &result));
    args[3] = 8;
    assert(rl_cu_guest_call(&guest, "vkCreateCuModuleNVX", args, &result));
    args[3] = 512;
    assert(!rl_cu_guest_call(&guest, "vkCreateCuModuleNVX", args, &result) && !result);
    memcpy(&fi.module, ram + 512, 8);
    fi.pName = (void *)1022;
    memcpy(ram + 1022, "ad", 2);
    memcpy(ram + 16, &fi, sizeof fi);
    args[3] = 520;
    assert(rl_cu_guest_call(&guest, "vkCreateCuFunctionNVX", args, &result));
    fi.pName = (void *)128;
    memcpy(ram + 128, "add", 4);
    memcpy(ram + 16, &fi, sizeof fi);
    assert(!rl_cu_guest_call(&guest, "vkCreateCuFunctionNVX", args, &result) && !result);
    memcpy(&f, ram + 520, 8);
    assert(rl_cu_lookup(reg, f) == &add);
    VkCuLaunchInfoNVX qi = {.sType = VK_STRUCTURE_TYPE_CU_LAUNCH_INFO_NVX, .function = f,
                             .gridDimX = 2, .gridDimY = 1, .gridDimZ = 1,
                             .blockDimX = 8, .blockDimY = 1, .blockDimZ = 1,
                             .extraCount = 1, .pExtras = (void *)256};
    uint64_t tags[] = {1, 320, 2, 328, 0, 0, 0, 0, 42, 4};
    memcpy(ram + 16, &qi, sizeof qi);
    memcpy(ram + 256, tags, sizeof tags);
    guest.launch = launch;
    args[0] = 7;
    ram[256] = 2;
    assert(rl_cu_guest_call(&guest, "vkCmdCuLaunchKernelNVX", args, &result) && !calls);
    ram[256] = 1;
    assert(!rl_cu_guest_call(&guest, "vkCmdCuLaunchKernelNVX", args, &result) && calls == 1);
    assert(rl_cu_guest_call(&guest, "vkCmdCuLaunchKernelNVX", args, &result) && calls == 2);
    args[0] = 42;
    args[1] = (uintptr_t)fi.module;
    assert(rl_cu_guest_call(&guest, "vkDestroyCuModuleNVX", args, &result));
    args[1] = (uintptr_t)f;
    assert(!rl_cu_guest_call(&guest, "vkDestroyCuFunctionNVX", args, &result));
    args[1] = (uintptr_t)fi.module;
    assert(!rl_cu_guest_call(&guest, "vkDestroyCuModuleNVX", args, &result));
    guest.view = view;
    guest.address = address;
    VkImageViewHandleInfoNVX vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_HANDLE_INFO_NVX,
        .imageView = (VkImageView)5, .sampler = (VkSampler)9, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
    args[1] = 16;
    memcpy(ram + 16, &vi, sizeof vi);
    assert(!rl_cu_guest_call(&guest, "vkGetImageViewHandle64NVX", args, &result) && result == 0x900000005);
    assert(rl_cu_guest_call(&guest, "vkGetImageViewHandleNVX", args, &result));
    VkImageViewAddressPropertiesNVX prop = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_ADDRESS_PROPERTIES_NVX};
    memcpy(ram + 512, &prop, sizeof prop);
    args[1] = 5;
    args[2] = 512;
    assert(!rl_cu_guest_call(&guest, "vkGetImageViewAddressNVX", args, &result) && !result);
    memcpy(&prop, ram + 512, sizeof prop);
    assert(prop.deviceAddress == 8192 && prop.size == 100);
    args[1] = 6;
    assert(!rl_cu_guest_call(&guest, "vkGetImageViewAddressNVX", args, &result) && (int32_t)result == VK_ERROR_FEATURE_NOT_PRESENT);
    rl_cu_registry_free(reg);
    uint32_t increment = 17;
    size_t bytes = sizeof increment;
    const void *extras[5] = {(void *)1, &increment, (void *)2, &bytes, NULL};
    VkCuLaunchInfoNVX info = {.sType = VK_STRUCTURE_TYPE_CU_LAUNCH_INFO_NVX,
                              .gridDimX = 2, .gridDimY = 1, .gridDimZ = 1,
                              .blockDimX = 8, .blockDimY = 1, .blockDimZ = 1,
                              .extraCount = 1, .pExtras = extras};
    uint32_t bank[89];
    memset(bank, 0xee, sizeof bank);
    assert(rl_cu_pack(&add, &info, bank, sizeof bank - 1) == VK_ERROR_OUT_OF_HOST_MEMORY);
    assert(bank[0] == 0xeeeeeeee);
    info.blockDimX = 4;
    assert(rl_cu_pack(&add, &info, bank, sizeof bank) == VK_ERROR_FEATURE_NOT_PRESENT);
    info.blockDimX = 8;
    bytes = 3;
    assert(rl_cu_pack(&add, &info, bank, sizeof bank) == VK_ERROR_FEATURE_NOT_PRESENT);
    bytes = sizeof increment;
    assert(rl_cu_pack(&add, &info, bank, sizeof bank) == VK_SUCCESS);
    increment = 0;
    assert(bank[0] == 8 && bank[3] == 2 && bank[10] == 256 && bank[87] == 0 && bank[88] == 17);
    puts("CUDA: module digest, exact export, packed launch and negative cases OK");
}
