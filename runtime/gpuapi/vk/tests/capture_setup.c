#include "../vk_swap.c"
#include <assert.h>

static unsigned buffers, memory, commands, fences, pools, unmaps;
static int fail_map, fail_commands;
static uint8_t mapped[4];

VkResult vkf_device_result(const vkf_dev *d, VkResult result) { (void)d; return result; }
bool rl_vkdev_lost(void) { return false; }
void vkf_capture_flush(void) { abort(); }
void rl_log(int level, const char *tag, const char *fmt, ...) { (void)level; (void)tag; (void)fmt; }

static VkResult VKAPI_PTR make_buffer(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *out)
{
    (void)d; (void)ci; (void)a;
    *out = (VkBuffer)(uintptr_t)++buffers;
    return VK_SUCCESS;
}

static void VKAPI_PTR requirements(VkDevice d, VkBuffer b, VkMemoryRequirements *r)
{
    (void)d; (void)b;
    *r = (VkMemoryRequirements){ .size = sizeof mapped, .alignment = 1, .memoryTypeBits = 1 };
}

static VkResult VKAPI_PTR make_memory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *out)
{
    (void)d; (void)ai; (void)a;
    *out = (VkDeviceMemory)(uintptr_t)++memory;
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR bind_buffer(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize offset)
{
    (void)d; (void)b; (void)m; (void)offset;
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR make_commands(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out)
{
    (void)d;
    if (fail_commands)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < ai->commandBufferCount; i++)
        out[i] = (VkCommandBuffer)(uintptr_t)++commands;
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR make_fence(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *a, VkFence *out)
{
    (void)d; (void)ci; (void)a;
    *out = (VkFence)(uintptr_t)++fences;
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR map(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize len, VkMemoryMapFlags flags, void **out)
{
    (void)d; (void)m; (void)off; (void)len; (void)flags;
    if (fail_map)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out = mapped;
    return VK_SUCCESS;
}

static void VKAPI_PTR unmap(VkDevice d, VkDeviceMemory m) { (void)d; assert(m); unmaps++; }

static VkResult VKAPI_PTR make_pool(VkDevice d, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkCommandPool *out)
{
    (void)d; (void)ci; (void)a;
    *out = (VkCommandPool)(uintptr_t)++pools;
    return VK_SUCCESS;
}

static void VKAPI_PTR free_commands(VkDevice dev, VkCommandPool pool, uint32_t count, const VkCommandBuffer *cb)
{
    (void)dev;
    assert(pool && count == 1 && *cb && commands);
    commands--;
}

static void VKAPI_PTR free_pool(VkDevice d, VkCommandPool pool, const VkAllocationCallbacks *a)
{
    (void)d; (void)a;
    assert(pool && pools);
    pools--;
}

static void VKAPI_PTR destroy_buffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a)
{
    (void)d; (void)a; assert(b && buffers); buffers--;
}

static void VKAPI_PTR free_memory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a)
{
    (void)d; (void)a; assert(m && memory); memory--;
}

static void VKAPI_PTR destroy_fence(VkDevice d, VkFence f, const VkAllocationCallbacks *a)
{
    (void)d; (void)a; assert(f && fences); fences--;
}

int main(int argc, char **argv)
{
    (void)argv;
#define STUB(fn, stub) [VKG_##fn] = (void (*)(void))(stub)
    const vkf_fns fns = {.f = {
        STUB(vkCreateBuffer, make_buffer), STUB(vkGetBufferMemoryRequirements, requirements),
        STUB(vkAllocateMemory, make_memory), STUB(vkBindBufferMemory, bind_buffer),
        STUB(vkAllocateCommandBuffers, make_commands), STUB(vkCreateFence, make_fence),
        STUB(vkMapMemory, map), STUB(vkUnmapMemory, unmap), STUB(vkCreateCommandPool, make_pool),
        STUB(vkFreeCommandBuffers, free_commands), STUB(vkDestroyCommandPool, free_pool),
        STUB(vkDestroyBuffer, destroy_buffer), STUB(vkFreeMemory, free_memory), STUB(vkDestroyFence, destroy_fence),
    }};
#undef STUB
    vkf_dev d = { .type_count = 1, .type_flags = { VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT } };
    vkf_obj obj = { .dev = &d };
    vkf_swap s = { .fns = &fns, .dobj = &obj, .extent = {1, 1}, .n = 1 };
    if (argc == 1) {
        fail_commands = 1;
        assert(ensure_pool(&s, 1) == VK_ERROR_OUT_OF_HOST_MEMORY);
        assert(!s.pool && !pools);
        fail_commands = 0;
    }
    assert(ensure_pool(&s, 1) == VK_SUCCESS && s.pool && s.cmd[0] && pools == 1);
    fail_map = 1;
    assert(!capture_ready(&s));
    assert(!s.cap_ptr && !s.cap_cmd && !s.cap_fence && !s.cap_buf && !s.cap_mem);
    assert(!buffers && !memory && !fences && commands == 1 && !unmaps);
    fail_map = 0;
    assert(capture_ready(&s) && s.cap_ptr == mapped && commands == 2);
    assert(ensure_pool(&s, 2) == VK_SUCCESS && s.pool_family == 2);
    assert(!s.cap_ptr && !s.cap_cmd && !s.cap_fence && !s.cap_buf && !s.cap_mem);
    assert(!buffers && !memory && !fences && commands == 2 && unmaps == 1);
    return 0;
}
