#include "../vk_mem.c"
#include "call_fixture.h"
#include <assert.h>

static vkf_mem records[3];
static unsigned calls;
void *vkf_map_get(const vkf_map *map, uint64_t key)
{
    (void)map;
    assert(key > 0 && key <= 3);
    return &records[key - 1];
}
int rl_vm_host_access(rl_vm *vm, uint64_t addr, uint64_t size, bool access)
{
    (void)vm; (void)addr; (void)size; (void)access; abort();
}
bool rl_vkdev_lost(void) { abort(); }
rlvk_result rl_vkdev_read_begin(const rlvk_dev *d, const rlvk_buf *b) { (void)d; (void)b; abort(); }
void rl_vkdev_read_end(void) { abort(); }
VkMappedMemoryRange *vkg_ain_VkMappedMemoryRange(vkf_call *k, uint64_t g, uint64_t n)
{
    static VkMappedMemoryRange scratch[3];
    assert(n <= 3);
    memcpy(scratch, vkf_ptr(k, g), n * sizeof *scratch);
    return scratch;
}
static VkResult VKAPI_PTR check_ranges(VkDevice d, uint32_t n, const VkMappedMemoryRange *r)
{
    assert(d && n == 2 && (uintptr_t)r[0].memory == 2 && (uintptr_t)r[1].memory == 3);
    assert(r[0].offset == 1 && r[0].size == 1 && r[1].size == VK_WHOLE_SIZE);
    calls++;
    return VK_SUCCESS;
}

int main(void)
{
    device.type_count = 2;
    device.type_flags[0] = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    device.type_flags[1] = device.type_flags[0] | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    assert(import_type(&device, 0, 1) < 0);
    assert(import_type(&device, 0, 3) == 1);
    assert(import_type(&device, 1, 2) == 1);
    pthread_mutex_init(&device.lock, NULL);
    table.f[VKG_vkFlushMappedMemoryRanges] = (void (*)(void))check_ranges;
    table.f[VKG_vkInvalidateMappedMemoryRanges] = (void (*)(void))check_ranges;
    VkMappedMemoryRange input[4] = {
        { 0 },
        { .memory = (VkDeviceMemory)1, .size = VK_WHOLE_SIZE },
        { .memory = (VkDeviceMemory)2, .offset = 1, .size = 1 },
        { .memory = (VkDeviceMemory)3, .size = VK_WHOLE_SIZE },
    };
    uint8_t guest[4] = { 0, 8, 9, 0 }, host[2] = { 0 }, base[2] = { 0 };
    rl_vm vm = { .base = guest };
    vkf.cfg.vm = &vm;
    records[0] = (vkf_mem){ .mode = RL_VK_MAP_IMPORT, .va = 32 };
    records[1] = (vkf_mem){ .mode = RL_VK_MAP_SHADOW, .mapped = true, .va = 1, .size = 2, .host = host, .base = base };
    records[2] = (vkf_mem){ .mode = RL_VK_MAP_PLACED, .mapped = true };
    for (unsigned n = 1; n <= 3; n += 2) {
        rl_ctx c = { .x = { 1, n, sizeof input[0] } };
        assert(vkh_vkFlushMappedMemoryRanges(&c, (uint8_t *)input) == VK_SUCCESS);
        assert(host[0] == 0 && host[1] == (n == 1 ? 0 : 9));
        c.x[0] = 1;
        host[1] = 7;
        assert(vkh_vkInvalidateMappedMemoryRanges(&c, (uint8_t *)input) == VK_SUCCESS);
        assert(guest[1] == 8 && guest[2] == (n == 1 ? 9 : 7));
        assert(calls == n - 1);
    }
    pthread_mutex_destroy(&device.lock);
    return 0;
}
