/** @file pair.c
 * @brief Direct ordinary draw versus the same fragment and a FAST reader. */
#include "fast_pair.h"
#include "vkg_types.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(c)                                                                                                     \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fprintf(stderr, "FAST pair %d: %s\n", __LINE__, #c);                                                     \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)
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
    while (i < props.memoryTypeCount &&
           (!(req.memoryTypeBits & (1u << i)) || (props.memoryTypes[i].propertyFlags & flags) != flags))
        ++i;
    REQUIRE(i < props.memoryTypeCount);
    VkMemoryAllocateInfo a = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = i};
    VkDeviceMemory m;
    OK(VK(AllocateMemory)(dev, &a, NULL, &m));
    return m;
}
static size_t load(const char *path, uint32_t *data, size_t cap)
{
    FILE *f = fopen(path, "rb");
    REQUIRE(f);
    size_t bytes = fread(data, 1, cap, f);
    REQUIRE(feof(f) && bytes && bytes % 4 == 0);
    REQUIRE(!fclose(f));
    return bytes;
}

#include "misses.inc"

static VkShaderModule shader(rl_fast_words code)
{
    VkShaderModuleCreateInfo sm = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = code.count * 4, .pCode = code.data};
    VkShaderModule module;
    OK(VK(CreateShaderModule)(dev, &sm, NULL, &module));
    return module;
}

enum { PAD = 256, SIDE = 32, PIXELS = SIDE * SIDE, GUARD = 0x5a };
static void check_guards(const unsigned char *mem, size_t len)
{
    for (unsigned i = 0; i < PAD; ++i) {
        REQUIRE(mem[i] == GUARD);
        REQUIRE(mem[PAD + len + i] == GUARD);
    }
}
static void draw(VkQueue queue, VkCommandPool commands, VkPipelineLayout layout, const VkDescriptorSet *sets,
                 VkBuffer buffer, const rl_fast_pair *pair, rl_fast_words ordinary, uint32_t *result)
{
    VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {SIDE, SIDE, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImage image;
    OK(VK(CreateImage)(dev, &ic, NULL, &image));
    VkMemoryRequirements req;
    VK(GetImageMemoryRequirements)(dev, image, &req);
    VkDeviceMemory backing = allocate(req, 0);
    OK(VK(BindImageMemory)(dev, image, backing, 0));
    VkImageViewCreateInfo vic = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = image,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = ic.format,
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    OK(VK(CreateImageView)(dev, &vic, NULL, &view));
    VkAttachmentDescription attachment = {.format = ic.format,
                                          .samples = ic.samples,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                          .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                          .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    VkRenderPassCreateInfo rpc = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                  .attachmentCount = 1,
                                  .pAttachments = &attachment,
                                  .subpassCount = 1,
                                  .pSubpasses = &sub};
    VkRenderPass pass;
    OK(VK(CreateRenderPass)(dev, &rpc, NULL, &pass));
    VkFramebufferCreateInfo fc = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                  .renderPass = pass,
                                  .attachmentCount = 1,
                                  .pAttachments = &view,
                                  .width = SIDE,
                                  .height = SIDE,
                                  .layers = 1};
    VkFramebuffer fb;
    OK(VK(CreateFramebuffer)(dev, &fc, NULL, &fb));
    uint32_t mask = 1;
    VkSpecializationMapEntry spec = { .constantID = 0x554e, .size = sizeof mask };
    VkSpecializationInfo unorm = { .mapEntryCount = 1, .pMapEntries = &spec, .dataSize = sizeof mask, .pData = &mask };
    VkPipelineShaderStageCreateInfo stages[] = {{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                 .stage = VK_SHADER_STAGE_VERTEX_BIT,
                                                 .module = shader(ordinary.data ? ordinary : pair->reader),
                                                 .pName = "main"},
                                                {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                 .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                                                 .module = shader(pair->fragment),
                                                 .pSpecializationInfo = pair->profile == RL_FAST_PS_CATALOG ? &unorm : NULL,
                                                 .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkRect2D rect = {{0, 0}, {SIDE, SIDE}};
    VkViewport vp = {0, 0, SIDE, SIDE, 0, 1};
    VkPipelineViewportStateCreateInfo viewport = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                  .viewportCount = 1,
                                                  .pViewports = &vp,
                                                  .scissorCount = 1,
                                                  .pScissors = &rect};
    VkPipelineRasterizationStateCreateInfo raster = {.sType =
                                                         VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                     .polygonMode = VK_POLYGON_MODE_FILL,
                                                     .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = ic.samples};
    VkPipelineColorBlendAttachmentState color = {.colorWriteMask = 15};
    VkPipelineColorBlendStateCreateInfo blend = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                 .attachmentCount = 1,
                                                 .pAttachments = &color};
    VkGraphicsPipelineCreateInfo graphics = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                             .stageCount = 2,
                                             .pStages = stages,
                                             .pVertexInputState = &vi,
                                             .pInputAssemblyState = &ia,
                                             .pViewportState = &viewport,
                                             .pRasterizationState = &raster,
                                             .pMultisampleState = &ms,
                                             .pColorBlendState = &blend,
                                             .layout = layout,
                                             .renderPass = pass};
    VkPipeline pipeline;
    OK(VK(CreateGraphicsPipelines)(dev, 0, 1, &graphics, NULL, &pipeline));
    VkBufferCreateInfo bc = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size = 2 * PAD + PIXELS * 4,
                             .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer copy;
    OK(VK(CreateBuffer)(dev, &bc, NULL, &copy));
    VK(GetBufferMemoryRequirements)(dev, copy, &req);
    VkDeviceMemory mem = allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    OK(VK(BindBufferMemory)(dev, copy, mem, 0));
    void *ptr;
    OK(VK(MapMemory)(dev, mem, 0, bc.size, 0, &ptr));
    memset(ptr, GUARD, bc.size);
    VkCommandBufferAllocateInfo ca = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = commands, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    OK(VK(AllocateCommandBuffers)(dev, &ca, &cmd));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(VK(BeginCommandBuffer)(cmd, &begin));
    VkClearValue clear = {.color.float32 = {0, 0, 0, 1}};
    VkRenderPassBeginInfo rb = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                .renderPass = pass,
                                .framebuffer = fb,
                                .renderArea = rect,
                                .clearValueCount = 1,
                                .pClearValues = &clear};
    VK(CmdBeginRenderPass)(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    VK(CmdBindPipeline)(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    VK(CmdBindDescriptorSets)(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 0, NULL);
    if (ordinary.data) {
        VK(CmdDraw)(cmd, 3, 1, 0, 0);
    } else {
        VK(CmdBindIndexBuffer)(cmd, buffer, PAD + 512 * 4, VK_INDEX_TYPE_UINT32);
        VK(CmdDrawIndexedIndirect)(cmd, buffer, PAD + 896 * 4, 1, 20);
    }
    VK(CmdEndRenderPass)(cmd);
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                    .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    .srcQueueFamilyIndex = UINT32_MAX,
                                    .dstQueueFamilyIndex = UINT32_MAX,
                                    .image = image,
                                    .subresourceRange = vic.subresourceRange};
    VK(CmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                           NULL, 0, NULL, 1, &barrier);
    VkBufferImageCopy region = {
        .bufferOffset = PAD, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = ic.extent};
    VK(CmdCopyImageToBuffer)(cmd, image, barrier.newLayout, copy, 1, &region);
    VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                          .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    VK(CmdPipelineBarrier)(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    OK(VK(EndCommandBuffer)(cmd));
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    OK(VK(QueueSubmit)(queue, 1, &submit, 0));
    OK(VK(QueueWaitIdle)(queue));
    check_guards(ptr, PIXELS * 4);
    memcpy(result, (uint32_t *)ptr + PAD / 4, PIXELS * 4);
    VK(UnmapMemory)(dev, mem);
    VK(DestroyBuffer)(dev, copy, NULL);
    VK(FreeMemory)(dev, mem, NULL);
    VK(DestroyPipeline)(dev, pipeline, NULL);
    for (unsigned i = 0; i < 2; ++i)
        VK(DestroyShaderModule)(dev, stages[i].module, NULL);
    VK(DestroyFramebuffer)(dev, fb, NULL);
    VK(DestroyRenderPass)(dev, pass, NULL);
    VK(DestroyImageView)(dev, view, NULL);
    VK(DestroyImage)(dev, image, NULL);
    VK(FreeMemory)(dev, backing, NULL);
}

static void publication(uint32_t *dst, const rl_fast_candidate *c)
{
    const float pos[3][4] = {{-1,-1,0,1}, {3,-1,0,1}, {-1,3,0,1}};
    memcpy(dst, pos, sizeof pos);
    memcpy(dst + 512, (uint32_t[]){0, 1, 2}, 12);
    memcpy(dst + 896, (uint32_t[]){3, 1, 0, 0, 0}, 20);
    if (c->publication_abi == 1)
        return;
    memcpy(dst + 901, c->link_key, sizeof c->link_key);
    if (c->publication_abi == 3)
        memcpy(dst + 910, c->link_extension, sizeof c->link_extension);
    uint32_t *base = dst + (c->publication_abi == 3 ? 914 : 910);
    if (c->link_key[1]) {
        for (unsigned k = 0; k < 3; ++k) {
            const float clip[] = {pos[k][0], 1, 1, pos[k][1]};
            memcpy(base + 4 * k, clip, c->link_key[1] == 1 ? sizeof(float) : sizeof clip);
        }
        base += 512;
    }
    for (unsigned i = 0; i < c->link_key[2]; ++i) {
        uint32_t *plane = base + i * 512;
        for (unsigned k = 0; k < 3; ++k) {
            float x = (float)(i + 1) / 64.0f + (k ? 0.5f : 0);
            memcpy(plane + 4 * k, &x, sizeof x);
        }
    }
}

int main(int argc, char **argv)
{
    REQUIRE(argc == 8);
    static uint32_t reader[65536], fragment[65536], reference[65536], key[14], code[2049];
    static uint32_t binding[5121], header[1024], payload[2048];
    rl_fast_words vertex = {reader, load(argv[2], reader, sizeof reader) / 4};
    rl_fast_words pixel = {fragment, load(argv[3], fragment, sizeof fragment) / 4};
    rl_fast_words ordinary = {reference, load(argv[4], reference, sizeof reference) / 4};
    REQUIRE(load(argv[5], key, sizeof key) == 13 * 4);
    bool catalog = strcmp(argv[6], "native") != 0;
    size_t bytes = catalog ? load(argv[6], code, sizeof code) : 0;
    uint32_t count = key[5], clip = key[1], version = count || clip ? key[0] : 1;
    REQUIRE(count <= 32);
    rl_fast_candidate c = {
        .version = 1, .stage = 2, .wave_size = 64, .idx_format = 1, .pos_format = clip ? 0x44 : 4,
        .vs_out_cntl = clip ? 0x400000 | clip : 0,
        .out_config = count ? 2 * (count - 1) : 128, .publication_abi = version,
        .publication_words = version == 1 ? 901 : (count > 9 ? 914 : 910) + 512 * (count + !!clip),
        .scratch_words = 16 + (3 + (count < 9 ? 9 : count)) * 640, .reader = vertex,
        .variants = {{.waves = 1}, {.waves = 2}},
    };
    memcpy(c.link_key, key, sizeof c.link_key);
    memcpy(c.link_extension, key + 9, sizeof c.link_extension);
    rl_fast_match match = {
        .candidate = &c, .variant = &c.variants[0],
        .launch = {.primitive = RL_ORBIS_PRIM_POINTS, .count = 1, .instances = 1, .stages = 0x82030,
                   .wave_size = 64, .idx_format = 1, .pos_format = c.pos_format, .out_config = c.out_config, .out_primitive = 2},
    };
    rl_orbis_graphics ps = {
        .code = catalog ? code : NULL, .code_bytes = bytes, .spv = fragment, .spv_bytes = pixel.count * 4,
        .stage = 1, .wave_size = 64, .rsrc1_mode = 0xc0000, .ps_input_addr = catalog ? 0 : 2,
        .requirements = catalog ? (count ? RL_ORBIS_PS_FLAT_PARAM0 : RL_ORBIS_PS_NO_LIVE_INPUTS) : RL_ORBIS_PS_PERSP_PARAM0,
        .color_format = 9, .shader_mask = catalog ? 0 : 15, .flat_params = catalog ? 0 : key[6],
    };
    rl_fast_ps_pin pin = { .pixel = &ps };
    if (catalog) {
        size_t words = load(argv[7], binding, sizeof binding) / 4;
        REQUIRE(words >= 24 && binding[16] == sizeof(uint32_t) * 48 && binding[17] == bytes + 8);
        size_t h = binding[16] / 4, p = binding[17] / 4;
        REQUIRE(h + p + bytes / 4 == words && p <= 2048);
        pin.header = (rl_fast_words){binding, h};
        pin.payload = (rl_fast_words){binding + h, p};
        pin.reachable = (rl_fast_words){binding + h + p, bytes / 4};
        memcpy(header, pin.header.data, h * 4);
        memcpy(payload, pin.payload.data, p * 4);
        REQUIRE(!memcmp(pin.reachable.data, ps.code, bytes));
        if (!strcmp(argv[1], "clip"))
            REQUIRE(pin.reachable.count > 260);
    }
    rl_fast_pair_input d = {
        .version = 2, .complete = 1, .profile = catalog ? RL_FAST_PS_CATALOG : RL_FAST_PS_AUTHORED,
        .match = &match, .variant = match.variant, .candidate = &c, .pixel = &ps, .pixel_count = 1,
        .reader = vertex, .fragment = pixel, .original = {catalog ? payload : NULL, pin.payload.count},
        .header = {catalog ? header : NULL, pin.header.count}, .pins = catalog ? &pin : NULL, .pin_count = catalog,
        .rsrc1 = 0xc0000, .input_addr = ps.ps_input_addr, .input_ena = ps.ps_input_addr, .input_count = count,
        .input_written = count == 32 ? UINT32_MAX : (1u << count) - 1, .topology = RL_ORBIS_PRIM_TRIANGLES,
        .samples = 1, .sample_mask = 1, .colors = 1, .color_format = 9, .target_mask = 15, .shader_mask = 15,
        .unorm8 = 1, .width = SIDE, .height = SIDE, .private_abi = 1, .clip = clip,
        .raster = {.viewport_enabled = true, .w0_format = true, .dx_clip = true, .width = SIDE, .height = SIDE,
                   .max_depth = 1, .right = SIDE, .bottom = SIDE},
    };
    for (unsigned i = 0; i < count; ++i) {
        d.controls[i] = i | (((key[6] >> i) & 1) << 10);
        if (!catalog)
            ps.param_channels[i / 8] |= 1u << (4 * (i % 8));
    }
    lib = dlopen("libvulkan.so.1", RTLD_NOW);
    REQUIRE(lib);
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = (1u << 22) | (2u << 12)};
    VkInstanceCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance;
    OK(VK(CreateInstance)(&ic, NULL, &instance));
    uint32_t n = 1;
    VkPhysicalDevice pd;
    OK(VK(EnumeratePhysicalDevices)(instance, &n, &pd));
    REQUIRE(n == 1);
    VkPhysicalDeviceProperties properties;
    VK(GetPhysicalDeviceProperties)(pd, &properties);
    REQUIRE(strstr(properties.deviceName, "llvmpipe"));
    VkPhysicalDeviceFeatures available;
    VK(GetPhysicalDeviceFeatures)(pd, &available);
    d.max_outputs = properties.limits.maxVertexOutputComponents;
    d.max_inputs = properties.limits.maxFragmentInputComponents;
    d.clip_distance = clip ? available.shaderClipDistance : 0;
    d.max_clip = properties.limits.maxClipDistances;
    d.max_combined = properties.limits.maxCombinedClipAndCullDistances;
    d.int64 = available.shaderInt64;
    d.fragment_atomics = available.fragmentStoresAndAtomics;
    misses(c, ps, d, reader, fragment);
    rl_fast_pair pair = checked(&match, &d);
    match.variant = d.variant = &c.variants[1];
    checked(&match, &d);
    match.variant = d.variant = &c.variants[0];
    VK(GetPhysicalDeviceMemoryProperties)(pd, &props);
    VkQueueFamilyProperties families[32];
    n = 32;
    VK(GetPhysicalDeviceQueueFamilyProperties)(pd, &n, families);
    uint32_t q = 0;
    const VkQueueFlags flags = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT;
    while (q < n && (families[q].queueFlags & flags) != flags)
        ++q;
    REQUIRE(q < n);
    float priority = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                  .queueFamilyIndex = q,
                                  .queueCount = 1,
                                  .pQueuePriorities = &priority};
    VkPhysicalDeviceFeatures features = {
        .shaderInt64 = 1, .fragmentStoresAndAtomics = 1, .shaderClipDistance = d.clip_distance};
    VkDeviceCreateInfo dc = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                             .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &qi,
                             .pEnabledFeatures = &features};
    OK(VK(CreateDevice)(pd, &dc, NULL, &dev));
    VkQueue queue;
    VK(GetDeviceQueue)(dev, q, 0, &queue);
    VkBuffer buffers[3];
    VkDeviceMemory memory[3];
    void *mapped[3];
    VkDescriptorBufferInfo infos[3];
    VkDescriptorSetLayoutBinding bindings[3];
    VkWriteDescriptorSet writes[3];
    const size_t sizes[3] = {36 * 4, 4, c.publication_words * 4};
    uint32_t *words[3];
    for (unsigned i = 0; i < 3; ++i) {
        VkBufferCreateInfo bc = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                 .size = sizes[i] + 2 * PAD,
                                 .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
        if (i == 2)
            bc.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        OK(VK(CreateBuffer)(dev, &bc, NULL, &buffers[i]));
        VkMemoryRequirements req;
        VK(GetBufferMemoryRequirements)(dev, buffers[i], &req);
        memory[i] = allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        OK(VK(BindBufferMemory)(dev, buffers[i], memory[i], 0));
        OK(VK(MapMemory)(dev, memory[i], 0, bc.size, 0, &mapped[i]));
        memset(mapped[i], GUARD, bc.size);
        words[i] = (uint32_t *)mapped[i] + PAD / 4;
        for (size_t j = 0; j < sizes[i] / 4; ++j)
            words[i][j] = 0;
        infos[i] = (VkDescriptorBufferInfo){buffers[i], PAD, sizes[i]};
        bindings[i] =
            (VkDescriptorSetLayoutBinding){.binding = i,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                           .descriptorCount = 1,
                                           .stageFlags = i == 2 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT};
    }
    publication(words[2], &c);
    rl_fast_words record = { words[2], c.publication_words };
    REQUIRE(!rl_orbis_fast_pair_record(&pair, record));
    record.count--;
    REQUIRE(!strcmp(rl_orbis_fast_pair_record(&pair, record), "record extent"));
    record.count++;
    for (unsigned i = 901; i < (version == 1 ? 901u : version == 2 ? 910u : 914u); ++i) {
        words[2][i] ^= 1;
        REQUIRE(!strcmp(rl_orbis_fast_pair_record(&pair, record), "record key"));
        words[2][i] ^= 1;
    }
    REQUIRE(!rl_orbis_fast_pair_record(&pair, record));
    VkDescriptorSetLayout sl[2];
    VkDescriptorSetLayoutCreateInfo l = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &bindings[2]};
    OK(VK(CreateDescriptorSetLayout)(dev, &l, NULL, &sl[0]));
    l.bindingCount = 2;
    l.pBindings = bindings;
    OK(VK(CreateDescriptorSetLayout)(dev, &l, NULL, &sl[1]));
    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
    VkDescriptorPoolCreateInfo pc = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                     .maxSets = 2,
                                     .poolSizeCount = 1,
                                     .pPoolSizes = &pool_size};
    VkDescriptorPool pool;
    OK(VK(CreateDescriptorPool)(dev, &pc, NULL, &pool));
    VkDescriptorSetAllocateInfo sa = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool = pool,
                                      .descriptorSetCount = 2,
                                      .pSetLayouts = sl};
    VkDescriptorSet set[2];
    OK(VK(AllocateDescriptorSets)(dev, &sa, set));
    for (unsigned i = 0; i < 3; ++i) {
        writes[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                           .dstSet = set[i != 2],
                                           .dstBinding = bindings[i].binding,
                                           .descriptorCount = 1,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                           .pBufferInfo = &infos[i]};
    }
    VK(UpdateDescriptorSets)(dev, 3, writes, 0, NULL);
    VkPipelineLayoutCreateInfo pl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2, .pSetLayouts = sl};
    VkPipelineLayout layout;
    OK(VK(CreatePipelineLayout)(dev, &pl, NULL, &layout));
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = q};
    VkCommandPool commands;
    OK(VK(CreateCommandPool)(dev, &pci, NULL, &commands));
    uint32_t expected[PIXELS], actual[PIXELS];
    draw(queue, commands, layout, set, buffers[2], &pair, ordinary, expected);
    REQUIRE(words[0][33] == 0);
    draw(queue, commands, layout, set, buffers[2], &pair, (rl_fast_words){0}, actual);
    REQUIRE(words[0][33] == 0);
    for (unsigned i = 0; i < 3; ++i)
        check_guards(mapped[i], sizes[i]);
    unsigned first = clip ? SIDE / 2 : 0;
    if (clip == 15)
        first += PIXELS / 2;
    for (unsigned i = 0; i < PIXELS; ++i) {
        REQUIRE(actual[i] == expected[i]);
        if ((clip && i % SIDE < SIDE / 2) || (clip == 15 && i / SIDE < SIDE / 2)) {
            REQUIRE(actual[i] == 0xff000000u);
            continue;
        }
        REQUIRE((actual[i] >> 24) == 255 && (actual[i] & 255));
        if (catalog)
            REQUIRE(actual[i] == (count ? 0xff000004u : 0xff0000ffu));
        if (count > 1)
            REQUIRE(((actual[i] >> 8) & 255) == ((actual[first] >> 8) & 255));
    }
    if (!catalog)
        REQUIRE((actual[first] & 255) < (actual[PIXELS - 1] & 255));
    VK(DestroyCommandPool)(dev, commands, NULL);
    VK(DestroyPipelineLayout)(dev, layout, NULL);
    VK(DestroyDescriptorPool)(dev, pool, NULL);
    VK(DestroyDescriptorSetLayout)(dev, sl[1], NULL);
    VK(DestroyDescriptorSetLayout)(dev, sl[0], NULL);
    for (unsigned i = 0; i < 3; ++i) {
        VK(UnmapMemory)(dev, memory[i]);
        VK(DestroyBuffer)(dev, buffers[i], NULL);
        VK(FreeMemory)(dev, memory[i], NULL);
    }
    VK(DestroyDevice)(dev, NULL);
    VK(DestroyInstance)(instance, NULL);
    printf("PAIR %s inputs=%u exact=%u llvmpipe\n", argv[1], count, PIXELS);
    return 0;
}
