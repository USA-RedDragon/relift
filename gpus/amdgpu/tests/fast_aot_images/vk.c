#include "vkg_types.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "fast image %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define VK(x) ((PFN_vk##x)symbol("vk" #x))
#define OK(x) REQUIRE((x) == VK_SUCCESS)
static void *lib;
static VkDevice dev;
static unsigned layers = 1;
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
        .dstQueueFamilyIndex = UINT32_MAX, .image = image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers } };
    VK(CmdPipelineBarrier)(cmd, a, b, 0, 0, NULL, 0, NULL, 1, &im);
}
int main(int argc, char **argv)
{
    REQUIRE(argc >= 5 && argc <= 11 && (argc & 1));
    const unsigned kind = (unsigned)strtoul(argv[2], NULL, 10);
    const char *shape = getenv("RELIFT_DIM_SHAPE");
    unsigned axes = kind == 0 ? 1 : 2, depth = 1;
    if (shape) {
        REQUIRE(sscanf(shape, "%u:%u:%u", &axes, &depth, &layers) == 3);
        REQUIRE(axes >= 1 && axes <= 3 && depth && depth <= 16 && layers && layers <= 16);
        REQUIRE(kind < 32 && (axes == 3 ? layers == 1 : depth == 1));
    } else {
        REQUIRE(kind < 3);
    }
    const unsigned height = axes == 1 ? 1 : 2;
    const unsigned texels = 2 * height * depth * layers;
    uint32_t words[4];
    REQUIRE(fread(words, 4, 4, stdin) == 4);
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
    VkPhysicalDeviceFeatures features = { .shaderInt64 = 1 };
    VkDeviceCreateInfo dc = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qi, .pEnabledFeatures = &features };
    OK(VK(CreateDevice)(pd, &dc, NULL, &dev));
    VkQueue queue;
    VK(GetDeviceQueue)(dev, q, 0, &queue);
    fprintf(stderr, "DEVICE %s\n", properties.deviceName);
    VkBuffer buf[4];
    VkDeviceMemory bm[4], mem[4];
    VkDescriptorBufferInfo bi[4];
    VkDescriptorImageInfo ii[4];
    uint32_t *mapped[4];
    VkImage image[4];
    VkImageView view[4];
    VkSampler sampler[4];
    VkExtent3D extent = {2, height, depth};
    for (unsigned j = 0; j < 4; ++j) {
        REQUIRE(words[j] > 0 && words[j] < 1000000);
        VkBufferCreateInfo bc = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = 4 * (words[j] + (j == 0 ? 4 * texels : 0)),
            .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT };
        OK(VK(CreateBuffer)(dev, &bc, NULL, &buf[j]));
        VkMemoryRequirements req;
        VK(GetBufferMemoryRequirements)(dev, buf[j], &req);
        bm[j] = allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        OK(VK(BindBufferMemory)(dev, buf[j], bm[j], 0));
        void *ptr;
        OK(VK(MapMemory)(dev, bm[j], 0, bc.size, 0, &ptr));
        mapped[j] = ptr;
        REQUIRE(fread(ptr, 4, words[j], stdin) == words[j]);
        bi[j] = (VkDescriptorBufferInfo){buf[j], 0, words[j]*4};
        VkImageCreateInfo im = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = axes == 1 ? VK_IMAGE_TYPE_1D : axes == 3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = extent, .mipLevels = 1, .arrayLayers = layers,
            .samples = VK_SAMPLE_COUNT_1_BIT, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT };
        OK(VK(CreateImage)(dev, &im, NULL, &image[j]));
        VK(GetImageMemoryRequirements)(dev, image[j], &req);
        mem[j] = allocate(req, 0);
        OK(VK(BindImageMemory)(dev, image[j], mem[j], 0));
        VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image[j],
            .viewType = axes == 1 ? VK_IMAGE_VIEW_TYPE_1D : axes == 3 ? VK_IMAGE_VIEW_TYPE_3D :
                layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
            .format = im.format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,layers} };
        OK(VK(CreateImageView)(dev, &vi, NULL, &view[j]));
        int pair = 3 + 2 * (int)j;
        if (pair >= argc) pair = argc - 2;
        REQUIRE(!strcmp(argv[pair], "nearest") || !strcmp(argv[pair], "linear"));
        REQUIRE(!strcmp(argv[pair+1], "repeat") || !strcmp(argv[pair+1], "clamp"));
        VkFilter filter = !strcmp(argv[pair], "nearest") ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        VkSamplerAddressMode mode = !strcmp(argv[pair+1], "repeat") ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VkSamplerCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .minFilter = filter, .magFilter = filter, .addressModeU = mode, .addressModeV = mode, .addressModeW = mode };
        OK(VK(CreateSampler)(dev, &si, NULL, &sampler[j]));
        ii[j] = (VkDescriptorImageInfo){sampler[j],view[kind == 2 && j == 1 ? 0 : j],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    REQUIRE(fread(mapped[0] + words[0], 4, 4 * texels, stdin) == 4 * texels);
    REQUIRE(fgetc(stdin) == EOF && !ferror(stdin));
    VkDescriptorSetLayout layouts[2];
    VkDescriptorPoolSize pool_sizes[2] = { {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,4} };
    const unsigned first = 3 + 4 * kind;
    for (unsigned i = 0; i < 2; ++i) {
        VkDescriptorSetLayoutBinding b[4];
        for (unsigned j = 0; j < 4; ++j) {
            b[j] = (VkDescriptorSetLayoutBinding){ .binding = i * first + j, .descriptorType = pool_sizes[i].type,
                .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
        }
        VkDescriptorSetLayoutCreateInfo l = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 4, .pBindings = b };
        OK(VK(CreateDescriptorSetLayout)(dev, &l, NULL, &layouts[i]));
    }
    VkDescriptorPoolCreateInfo pc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2, .poolSizeCount = 2, .pPoolSizes = pool_sizes };
    VkDescriptorPool pool;
    OK(VK(CreateDescriptorPool)(dev, &pc, NULL, &pool));
    VkDescriptorSetAllocateInfo sa = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool, .descriptorSetCount = 2, .pSetLayouts = layouts };
    VkDescriptorSet sets[2];
    OK(VK(AllocateDescriptorSets)(dev, &sa, sets));
    for (unsigned j = 0; j < 4; ++j) {
        VkWriteDescriptorSet writes[2] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[0], .dstBinding = j, .descriptorCount = 1,
              .descriptorType = pool_sizes[0].type, .pBufferInfo = &bi[j] },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[1], .dstBinding = first + j, .descriptorCount = 1,
              .descriptorType = pool_sizes[1].type, .pImageInfo = &ii[j] },
        };
        VK(UpdateDescriptorSets)(dev, 2, writes, 0, NULL);
    }
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 2, .pSetLayouts = layouts };
    VkPipelineLayout layout;
    OK(VK(CreatePipelineLayout)(dev, &pl, NULL, &layout));
    FILE *input = fopen(argv[1], "rb");
    REQUIRE(input);
    static uint32_t data[1048576];
    size_t length = fread(data, 1, sizeof data, input);
    REQUIRE(feof(input) && length > 20 && length % 4 == 0);
    fclose(input);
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
    for (unsigned j = 0; j < 4; ++j) {
        barrier(cmd, image[j], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy copy = { .bufferOffset = (words[0] + j * texels) * 4,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,layers}, .imageExtent = extent };
        VK(CmdCopyBufferToImage)(cmd, buf[0], image[j], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(cmd, image[j], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ii[j].imageLayout, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    VK(CmdBindPipeline)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    VK(CmdBindDescriptorSets)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 2, sets, 0, NULL);
    VK(CmdDispatch)(cmd, 1, 1, 1);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VK(CmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    OK(VK(EndCommandBuffer)(cmd));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    OK(VK(QueueSubmit)(queue, 1, &submit, 0));
    OK(VK(QueueWaitIdle)(queue));
    if (getenv("RELIFT_CHECK_PUBLICATION")) {
        REQUIRE(fwrite(mapped[2], 4, words[2], stdout) == words[2]);
    }
    REQUIRE(fwrite(mapped[3], 4, words[3], stdout) == words[3]);
    REQUIRE(fflush(stdout) == 0);
    VK(DestroyCommandPool)(dev, commands, NULL);
    VK(DestroyPipeline)(dev, pipeline, NULL);
    VK(DestroyShaderModule)(dev, module, NULL);
    VK(DestroyPipelineLayout)(dev, layout, NULL);
    VK(DestroyDescriptorPool)(dev, pool, NULL);
    for (unsigned i = 0; i < 2; ++i) VK(DestroyDescriptorSetLayout)(dev, layouts[i], NULL);
    for (unsigned j = 0; j < 4; ++j) {
        VK(DestroySampler)(dev, sampler[j], NULL);
        VK(DestroyImageView)(dev, view[j], NULL);
        VK(DestroyImage)(dev, image[j], NULL);
        VK(FreeMemory)(dev, mem[j], NULL);
        VK(UnmapMemory)(dev, bm[j]);
        VK(DestroyBuffer)(dev, buf[j], NULL);
        VK(FreeMemory)(dev, bm[j], NULL);
    }
    VK(DestroyDevice)(dev, NULL);
    VK(DestroyInstance)(instance, NULL);
    return 0;
}
