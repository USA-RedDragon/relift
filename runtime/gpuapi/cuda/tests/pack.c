#include "../launch.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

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
