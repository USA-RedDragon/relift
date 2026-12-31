#include "vkg_types.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "compute image %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define VK(x) ((PFN_vk##x)symbol("vk" #x))
#define OK(x) REQUIRE((x) == VK_SUCCESS)
static void *lib;
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties props;
static void *symbol(const char *name)
{
    void *p = dlsym(lib, name);
    REQUIRE(p);
    return p;
}
static VkDeviceMemory allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags)
{
    uint32_t i = 0;
    while (i < props.memoryTypeCount && (!(req.memoryTypeBits & (1u << i)) ||
           (props.memoryTypes[i].propertyFlags & flags) != flags)) ++i;
    REQUIRE(i < props.memoryTypeCount);
    VkMemoryAllocateInfo a = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = i };
    VkDeviceMemory m;
    OK(VK(AllocateMemory)(dev, &a, NULL, &m));
    return m;
}
static void barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout before, VkImageLayout after,
                    VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags a, VkPipelineStageFlags b)
{
    VkImageMemoryBarrier im = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = src,
        .dstAccessMask = dst, .oldLayout = before, .newLayout = after, .srcQueueFamilyIndex = UINT32_MAX,
        .dstQueueFamilyIndex = UINT32_MAX, .image = image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VK(CmdPipelineBarrier)(cmd, a, b, 0, 0, NULL, 0, NULL, 1, &im);
}
enum { WORDS = 640 };
static size_t load(const char *name, const char *suffix, uint32_t *out, size_t capacity)
{
    char path[128];
    int n = snprintf(path, sizeof path, "%s.%s", name, suffix);
    REQUIRE(n > 0 && (size_t)n < sizeof path);
    FILE *f = fopen(path, "rb");
    REQUIRE(f);
    size_t bytes = fread(out, 1, capacity * 4, f);
    REQUIRE(fgetc(f) == EOF && !ferror(f) && bytes % 4 == 0);
    REQUIRE(!fclose(f));
    return bytes;
}

typedef struct {
    VkDeviceMemory memory;
    VkImage image;
    VkDescriptorImageInfo descriptor;
    VkBufferImageCopy copy;
} Surface;

static Surface surface(VkPhysicalDevice pd, unsigned storage)
{
    VkImageCreateInfo im = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R32_UINT, .extent = {15 + storage, 3 + storage, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | (storage ? VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VK_IMAGE_USAGE_SAMPLED_BIT) };
    VkFormatProperties props32;
    VK(GetPhysicalDeviceFormatProperties)(pd, im.format, &props32);
    VkFormatFeatureFlags flags = VK_FORMAT_FEATURE_TRANSFER_DST_BIT | (storage ?
        VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT : VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
    REQUIRE((props32.optimalTilingFeatures & flags) == flags);
    VkImageFormatProperties limits;
    OK(VK(GetPhysicalDeviceImageFormatProperties)(pd, im.format, im.imageType, im.tiling, im.usage, 0, &limits));
    REQUIRE(limits.maxExtent.width >= im.extent.width && limits.maxExtent.height >= im.extent.height &&
        limits.maxExtent.depth >= 1 && limits.maxMipLevels && limits.maxArrayLayers && (limits.sampleCounts & im.samples));
    Surface s = { .copy = { .bufferOffset = (256 + storage * 128) * 4,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}, .imageExtent = im.extent } };
    OK(VK(CreateImage)(dev, &im, NULL, &s.image));
    VkMemoryRequirements req;
    VK(GetImageMemoryRequirements)(dev, s.image, &req);
    s.memory = allocate(req, 0);
    OK(VK(BindImageMemory)(dev, s.image, s.memory, 0));
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = s.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = im.format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1} };
    OK(VK(CreateImageView)(dev, &vi, NULL, &s.descriptor.imageView));
    s.descriptor.imageLayout = storage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    return s;
}

int main(int argc, char **argv)
{
    REQUIRE(argc == 2);
    uint32_t data[65536], ref[WORDS];
    size_t length = load(argv[1], "spv", data, 65536);
    REQUIRE(length > 20);
    REQUIRE(load(argv[1], "want", ref, WORDS) == sizeof ref);
    lib = dlopen("libvulkan.so.1", RTLD_NOW);
    REQUIRE(lib);
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = (1u << 22) | (2u << 12) };
    VkInstanceCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    OK(VK(CreateInstance)(&ic, NULL, &instance));
    uint32_t n = 1;
    VkPhysicalDevice pd;
    OK(VK(EnumeratePhysicalDevices)(instance, &n, &pd));
    REQUIRE(n == 1);
    VkPhysicalDeviceProperties properties;
    VK(GetPhysicalDeviceProperties)(pd, &properties);
    REQUIRE(strstr(properties.deviceName, "llvmpipe"));
    VK(GetPhysicalDeviceMemoryProperties)(pd, &props);
    VkQueueFamilyProperties families[32];
    n = 32;
    VK(GetPhysicalDeviceQueueFamilyProperties)(pd, &n, families);
    uint32_t q = 0;
    while (q < n && !(families[q].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++q;
    REQUIRE(q < n);
    float priority = 1;
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = q, .queueCount = 1, .pQueuePriorities = &priority };
    VkPhysicalDeviceFeatures available;
    VK(GetPhysicalDeviceFeatures)(pd, &available);
    REQUIRE(available.shaderInt64 && properties.limits.maxComputeWorkGroupInvocations >= 68 &&
        properties.limits.maxComputeWorkGroupSize[0] >= 68 && properties.limits.maxPerStageDescriptorStorageBuffers >= 2 &&
        properties.limits.maxPerStageDescriptorSampledImages && properties.limits.maxPerStageDescriptorStorageImages);
    VkPhysicalDeviceFeatures features = { .shaderInt64 = 1 };
    VkDeviceCreateInfo dc = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qi, .pEnabledFeatures = &features };
    OK(VK(CreateDevice)(pd, &dc, NULL, &dev));
    VkQueue queue;
    VK(GetDeviceQueue)(dev, q, 0, &queue);
    VkBufferCreateInfo bc = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sizeof ref,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkBuffer buf;
    OK(VK(CreateBuffer)(dev, &bc, NULL, &buf));
    VkMemoryRequirements req;
    VK(GetBufferMemoryRequirements)(dev, buf, &req);
    VkDeviceMemory bm = allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    OK(VK(BindBufferMemory)(dev, buf, bm, 0));
    void *mapped;
    OK(VK(MapMemory)(dev, bm, 0, bc.size, 0, &mapped));
    uint32_t *dst = mapped;
    REQUIRE(load(argv[1], "in", dst, WORDS) == sizeof ref);
    const unsigned mask = dst[96];
    REQUIRE(mask >= 1 && mask <= 3 && (dst[97] == 1 || dst[97] == 69) && (dst[98] == 24 || dst[98] == 32));
    Surface images[2] = {0};
    VkDescriptorBufferInfo buffers[] = {{buf, 0, dst[97] * 4}, {buf, 512, dst[98] * 4}};
    VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    VkDescriptorSetLayoutBinding bindings[4];
    VkWriteDescriptorSet writes[4];
    uint32_t slots = 0, types = 1;
    for (unsigned i = 0; i < 4; ++i) {
        VkDescriptorType type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (i >= 2) {
            if (!(mask & (1u << (i - 2)))) continue;
            images[i - 2] = surface(pd, i - 2);
            type = i == 2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            sizes[types++] = (VkDescriptorPoolSize){type, 1};
        }
        bindings[slots] = (VkDescriptorSetLayoutBinding){ .binding = i, .descriptorType = type,
            .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
        writes[slots++] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = type,
            .pBufferInfo = i < 2 ? &buffers[i] : NULL, .pImageInfo = i < 2 ? NULL : &images[i - 2].descriptor };
    }
    VkDescriptorSetLayout layout0;
    VkDescriptorSetLayoutCreateInfo l = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = slots, .pBindings = bindings };
    OK(VK(CreateDescriptorSetLayout)(dev, &l, NULL, &layout0));
    VkDescriptorPoolCreateInfo pc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = types, .pPoolSizes = sizes };
    VkDescriptorPool pool;
    OK(VK(CreateDescriptorPool)(dev, &pc, NULL, &pool));
    VkDescriptorSetAllocateInfo sa = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &layout0 };
    VkDescriptorSet set;
    OK(VK(AllocateDescriptorSets)(dev, &sa, &set));
    for (unsigned i = 0; i < slots; ++i) writes[i].dstSet = set;
    VK(UpdateDescriptorSets)(dev, slots, writes, 0, NULL);
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &layout0 };
    VkPipelineLayout layout;
    OK(VK(CreatePipelineLayout)(dev, &pl, NULL, &layout));
    VkShaderModuleCreateInfo sm = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = length, .pCode = data };
    VkShaderModule module;
    OK(VK(CreateShaderModule)(dev, &sm, NULL, &module));
    VkComputePipelineCreateInfo cp = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = module, .pName = "main" }, .layout = layout };
    VkPipeline pipeline;
    OK(VK(CreateComputePipelines)(dev, 0, 1, &cp, NULL, &pipeline));
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = q };
    VkCommandPool commands;
    OK(VK(CreateCommandPool)(dev, &pci, NULL, &commands));
    VkCommandBufferAllocateInfo ca = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commands, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    OK(VK(AllocateCommandBuffers)(dev, &ca, &cmd));
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    OK(VK(BeginCommandBuffer)(cmd, &begin));
    for (unsigned i = 0; i < 2; ++i) {
        if (!(mask & (1u << i))) continue;
        Surface *s = &images[i];
        barrier(cmd, s->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VK(CmdCopyBufferToImage)(cmd, buf, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &s->copy);
        barrier(cmd, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s->descriptor.imageLayout, VK_ACCESS_TRANSFER_WRITE_BIT,
            i ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    VK(CmdBindPipeline)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    VK(CmdBindDescriptorSets)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    VK(CmdDispatch)(cmd, 1, 1, 1);
    VkPipelineStageFlags producers = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkAccessFlags produced = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    if (mask & 2) {
        Surface *s = &images[1];
        barrier(cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            produced, VK_ACCESS_TRANSFER_READ_BIT, producers, VK_PIPELINE_STAGE_TRANSFER_BIT);
        s->copy.bufferOffset = 512 * 4;
        VK(CmdCopyImageToBuffer)(cmd, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &s->copy);
    }
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = produced,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VK(CmdPipelineBarrier)(cmd, producers, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    OK(VK(EndCommandBuffer)(cmd));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    OK(VK(QueueSubmit)(queue, 1, &submit, 0));
    OK(VK(QueueWaitIdle)(queue));
    for (size_t i = 0; i < WORDS; ++i) {
        if (dst[i] != ref[i]) {
            fprintf(stderr, "%s word %zu got %08x expected %08x\n", argv[1], i, dst[i], ref[i]);
            return 1;
        }
    }
    VK(DestroyCommandPool)(dev, commands, NULL);
    VK(DestroyPipeline)(dev, pipeline, NULL);
    VK(DestroyShaderModule)(dev, module, NULL);
    VK(DestroyPipelineLayout)(dev, layout, NULL);
    VK(DestroyDescriptorPool)(dev, pool, NULL);
    VK(DestroyDescriptorSetLayout)(dev, layout0, NULL);
    for (unsigned i = 0; i < 2; ++i) {
        if (!(mask & (1u << i))) continue;
        VK(DestroyImageView)(dev, images[i].descriptor.imageView, NULL);
        VK(DestroyImage)(dev, images[i].image, NULL);
        VK(FreeMemory)(dev, images[i].memory, NULL);
    }
    VK(UnmapMemory)(dev, bm);
    VK(DestroyBuffer)(dev, buf, NULL);
    VK(FreeMemory)(dev, bm, NULL);
    VK(DestroyDevice)(dev, NULL);
    VK(DestroyInstance)(instance, NULL);
    printf("COMPUTE IMAGE exact %s %s\n", argv[1], properties.deviceName);
    return 0;
}
