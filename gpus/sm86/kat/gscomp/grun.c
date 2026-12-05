// grun: one geometry program case, drawn two ways on XRUN_DEV (default NVIDIA), for kat.py.
//
//   grun real <vs.spv> <gs.spv> <fs.spv> <mode> <count> <indexed> <stride> <out dir>
//   grun comp <vs.spv> <gs.spv> <pass.spv> <fs.spv> <mode> <count> <indexed> <stride> <record bytes> <slots>
//   <row words> <out topology> <invocations> <max vertices> <out dir>
//
// real: the device's own geometry shader: the vertex program and the geometry program in one pipeline whose fragment
// program draws the output into a 64x64 RGBA32F target (image.raw), and the same draw captured with
// VK_EXT_transform_feedback into buffer 0, <stride> bytes a vertex (capture.bin, count.txt).
//
// comp: what the runtime does for a host without geometry shaders (nvn_draw.c draw_gs_compute): the vertex program
// translated to stash its outputs, run with the rasterizer discarding, over the draw's vertices; a compute dispatch of
// the geometry program translated as compute (one thread per input primitive and invocation) over the primitive vertex
// table (nvn_gs_table.h); then the pass vertex program drawing the rows it left, into the same target (image.raw).
// The records of the capture path are written to scratch.bin for kat.py to pack.
//
// <mode> is an NVN draw mode: 0 points, 1 lines, 3 line strip, 4 triangles, 5 triangle strip, 6 triangle fan, 10 lines
// with adjacency, 11 line strip with adjacency, 12 triangles with adjacency, 13 triangle strip with adjacency.
// An indexed draw reads the index buffer count-1-i, with base vertex 3 (the vertices the draw touches are 3 to
// count+2).
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvn_gs_table.h"
#define CK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "line %d: %s = %d\n", __LINE__, #x, r_); exit(1); } } while (0)

static VkDevice dev; static VkPhysicalDevice pd; static VkQueue q; static VkCommandPool cp;
static VkPhysicalDeviceMemoryProperties mp; static VkPipelineLayout lay; static VkPipelineCache pcache;
static PFN_vkCmdBindTransformFeedbackBuffersEXT bind_xfb; static PFN_vkCmdBeginTransformFeedbackEXT begin_xfb;
static PFN_vkCmdEndTransformFeedbackEXT end_xfb;
enum { W = 64, H = 64, BASE = 3, RECORD_BYTES = 0x400 };

static uint32_t memtype(uint32_t bits, VkMemoryPropertyFlags f) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & f) == f) return i;
    fprintf(stderr, "no memory type\n"); exit(1);
}

typedef struct { VkBuffer b; VkDeviceMemory m; void *p; uint64_t gpu; } Buf;
static Buf mkbuf(size_t n, VkBufferUsageFlags u) {
    Buf b;
    if (!n) n = 16;
    u |= VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, n, u };
    VkMemoryAllocateFlagsInfo fl = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, 0, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    CK(vkCreateBuffer(dev, &bi, 0, &b.b));
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, b.b, &r);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl, r.size,
        memtype(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    CK(vkAllocateMemory(dev, &ai, 0, &b.m));
    CK(vkBindBufferMemory(dev, b.b, b.m, 0));
    CK(vkMapMemory(dev, b.m, 0, n, 0, &b.p));
    memset(b.p, 0, n);
    VkBufferDeviceAddressInfo ba = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, 0, b.b };
    b.gpu = vkGetBufferDeviceAddress(dev, &ba);
    return b;
}

static void *rdfile(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb"); if (!f) { perror(p); exit(1); }
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    void *b = malloc(*n + 4); if (fread(b, 1, *n, f) != *n) exit(1); fclose(f); return b;
}

static void wrfile(const char *dir, const char *name, const void *p, size_t n) {
    char path[4096]; snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb"); if (!f || fwrite(p, 1, n, f) != n) { perror(path); exit(1); } fclose(f);
}

static VkShaderModule shader(const char *p) {
    size_t n; uint32_t *c = rdfile(p, &n);
    VkShaderModuleCreateInfo mi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, n, c };
    VkShaderModule m; CK(vkCreateShaderModule(dev, &mi, 0, &m)); free(c); return m;
}

static VkPrimitiveTopology topology(uint32_t mode) {
    switch (mode) {
    case 0: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 1: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 4: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case 6: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case 10: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case 11: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case 12: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case 13: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    }
    fprintf(stderr, "draw mode %u\n", mode); exit(1);
}

/* A graphics pipeline over no vertex input; fs 0 with the rasterizer discarding and no attachments. */
static VkPipeline gfx(VkShaderModule vs, VkShaderModule gs, VkShaderModule fs, VkPrimitiveTopology topo) {
    VkPipelineShaderStageCreateInfo st[3]; uint32_t ns = 0;
    st[ns++] = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", 0 };
    if (gs) st[ns++] = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_GEOMETRY_BIT, gs, "main", 0 };
    if (fs) st[ns++] = (VkPipelineShaderStageCreateInfo){ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", 0 };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, topo, 0 };
    VkViewport vp = { 0, 0, W, H, 0, 1 }; VkRect2D sc = { { 0, 0 }, { W, H } };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, 0, 0, 0,
        fs ? VK_FALSE : VK_TRUE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1 };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0, VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { 0 }; ba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, 0, 0, 0, 0, fs ? 1u : 0u, &ba };
    VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, fs ? 1u : 0u, &fmt };
    VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, ns, st, &vi, &ia, 0, &vps, &rs, &ms, 0, &cb, 0, lay };
    VkPipeline p; CK(vkCreateGraphicsPipelines(dev, pcache, 1, &pi, 0, &p)); return p;
}

static VkCommandBuffer begin(void) {
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK(vkAllocateCommandBuffers(dev, &ai, &cb));
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CK(vkBeginCommandBuffer(cb, &bi)); return cb;
}

static void submit(VkCommandBuffer cb) {
    CK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, 0, 0, 0, 1, &cb };
    CK(vkQueueSubmit(q, 1, &si, 0)); CK(vkQueueWaitIdle(q));
    vkFreeCommandBuffers(dev, cp, 1, &cb);
}

static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                           VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, 0, 0, 0);
}

static VkImage img; static VkImageView view; static Buf rb;

static void target(void) {
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R32G32B32A32_SFLOAT,
        { W, H, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    CK(vkCreateImage(dev, &ii, 0, &img));
    VkMemoryRequirements ir; vkGetImageMemoryRequirements(dev, img, &ir);
    VkMemoryAllocateInfo iai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, ir.size, memtype(ir.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory im; CK(vkAllocateMemory(dev, &iai, 0, &im)); CK(vkBindImageMemory(dev, img, im, 0));
    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, img, VK_IMAGE_VIEW_TYPE_2D, ii.format,
        { 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    CK(vkCreateImageView(dev, &vci, 0, &view));
    rb = mkbuf((size_t)W * H * 16, 0);
}

static void to_attachment(VkCommandBuffer cb) {
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, ~0u, ~0u, img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, 0, 0, 0, 1, &b);
}

static void begin_draw(VkCommandBuffer cb, VkAttachmentLoadOp load) {
    VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        0, 0, 0, load, VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, { { 0, 0 }, { W, H } }, 1, 0, 1, &att };
    vkCmdBeginRendering(cb, &ri);
}

static void begin_none(VkCommandBuffer cb) {
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, { { 0, 0 }, { W, H } }, 1, 0, 0, 0 };
    vkCmdBeginRendering(cb, &ri);
}

static void read_image(VkCommandBuffer cb) {
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ~0u, ~0u, img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { W, H, 1 } };
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.b, 1, &bic);
}

static void draw_call(VkCommandBuffer cb, uint32_t count, int indexed, Buf *ib) {
    if (indexed) {
        vkCmdBindIndexBuffer(cb, ib->b, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cb, count, 1, 0, BASE, 0);
    } else {
        vkCmdDraw(cb, count, 1, 0, 0);
    }
}

int main(int argc, char **argv) {
    if (argc < 2) return 1;
    int real = !strcmp(argv[1], "real");
    int a = 2;
    const char *vsp = argv[a++], *gsp = argv[a++], *passp = real ? 0 : argv[a++], *fsp = argv[a++];
    uint32_t mode = (uint32_t)atoi(argv[a++]), count = (uint32_t)atoi(argv[a++]);
    int indexed = atoi(argv[a++]);
    uint32_t stride = (uint32_t)atoi(argv[a++]), record = 0, slots = 0, row_words = 0, out_topo = 0, inv = 0, maxv = 0;
    if (!real) {
        record = (uint32_t)atoi(argv[a++]); slots = (uint32_t)atoi(argv[a++]); row_words = (uint32_t)atoi(argv[a++]);
        out_topo = (uint32_t)atoi(argv[a++]); inv = (uint32_t)atoi(argv[a++]); maxv = (uint32_t)atoi(argv[a++]);
    }
    const char *outdir = argv[a];
    const char *want = getenv("XRUN_DEV") ? getenv("XRUN_DEV") : "NVIDIA";
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "grun", 1, 0, 0, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &ai };
    const char *iext[] = { "VK_KHR_portability_enumeration" };
    uint32_t nie = 0; vkEnumerateInstanceExtensionProperties(0, &nie, 0);
    VkExtensionProperties *iep = calloc(nie + 1, sizeof *iep); vkEnumerateInstanceExtensionProperties(0, &nie, iep);
    for (uint32_t i = 0; i < nie; i++)
        if (!strcmp(iep[i].extensionName, iext[0])) {
            ici.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR; ici.enabledExtensionCount = 1; ici.ppEnabledExtensionNames = iext;
        }
    VkInstance inst; CK(vkCreateInstance(&ici, 0, &inst));
    uint32_t n = 8; VkPhysicalDevice pds[8]; CK(vkEnumeratePhysicalDevices(inst, &n, pds));
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pds[i], &p);
        if (strstr(p.deviceName, want)) pd = pds[i];
    }
    if (!pd) { fprintf(stderr, "no device %s\n", want); return 2; }
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    float prio = 1;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &prio };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT fx = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, 0, 1, 0 };
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, real ? (void *)&fx : 0 };
    f12.bufferDeviceAddress = 1; f12.vulkanMemoryModel = 0;
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &f12 };
    f13.dynamicRendering = 1;
    VkPhysicalDeviceVulkan11Features f11 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f13 };
    f11.shaderDrawParameters = 1;
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11 };
    f2.features.geometryShader = real; f2.features.shaderInt64 = 1; f2.features.vertexPipelineStoresAndAtomics = 1;
    f2.features.shaderClipDistance = 1;
    const char *ext[2] = { "VK_EXT_transform_feedback", "VK_KHR_portability_subset" };
    uint32_t nde = 0; vkEnumerateDeviceExtensionProperties(pd, 0, &nde, 0);
    VkExtensionProperties *dep = calloc(nde + 1, sizeof *dep); vkEnumerateDeviceExtensionProperties(pd, 0, &nde, dep);
    uint32_t next = real ? 1u : 0u;
    for (uint32_t i = 0; i < nde; i++)
        if (!strcmp(dep[i].extensionName, ext[1])) ext[next++] = ext[1];
    const char **extp = real ? ext : ext + 1;
    if (!real) next = next ? 1u : 0u;
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, 0, 1, &qi, 0, 0, next, extp };
    CK(vkCreateDevice(pd, &dci, 0, &dev));
    vkGetDeviceQueue(dev, 0, 0, &q);
    bind_xfb = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(dev, "vkCmdBindTransformFeedbackBuffersEXT");
    begin_xfb = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(dev, "vkCmdBeginTransformFeedbackEXT");
    end_xfb = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(dev, "vkCmdEndTransformFeedbackEXT");
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    CK(vkCreateCommandPool(dev, &pci, 0, &cp));
    VkPushConstantRange pr = { VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_COMPUTE_BIT, 0, 128 };
    VkPipelineLayoutCreateInfo li = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 0, 0, 1, &pr };
    CK(vkCreatePipelineLayout(dev, &li, 0, &lay));
    VkPipelineCacheCreateInfo pcc = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    CK(vkCreatePipelineCache(dev, &pcc, 0, &pcache));
    target();

    Buf ib = { 0 };
    if (indexed) {
        ib = mkbuf(4ull * count, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        for (uint32_t i = 0; i < count; i++) ((uint32_t *)ib.p)[i] = count - 1 - i;
    }
    VkShaderModule fs = shader(fsp);
    uint8_t push[128] = { 0 };
    float one = 1.0f; memcpy(push, &one, 4);
    VkCommandBuffer cb = begin();
    to_attachment(cb);

    if (real) {
        uint32_t prims; /* the capture's size: the most vertices the program can emit for the draw */
        (void)prims;
        size_t cap = (size_t)stride * 4096;
        Buf xb = mkbuf(cap, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
        Buf cnt = mkbuf(4, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
        VkPipeline img_p = gfx(shader(vsp), shader(gsp), fs, topology(mode));
        if (getenv("GRUN_CARVE")) {
            size_t cs = 0; CK(vkGetPipelineCacheData(dev, pcache, &cs, 0));
            void *cd = malloc(cs); CK(vkGetPipelineCacheData(dev, pcache, &cs, cd));
            wrfile(outdir, "cache.bin", cd, cs);
            return 0;
        }
        VkPipeline cap_p = gfx(shader(vsp), shader(gsp), 0, topology(mode));
        VkDeviceSize zero = 0, size = cap;
        begin_none(cb);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, cap_p);
        vkCmdPushConstants(cb, lay, pr.stageFlags, 0, sizeof push, push);
        bind_xfb(cb, 0, 1, &xb.b, &zero, &size);
        begin_xfb(cb, 0, 0, 0, 0);
        draw_call(cb, count, indexed, &ib);
        end_xfb(cb, 0, 1, &cnt.b, &zero);
        vkCmdEndRendering(cb);
        barrier(cb);
        begin_draw(cb, VK_ATTACHMENT_LOAD_OP_CLEAR);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, img_p);
        vkCmdPushConstants(cb, lay, pr.stageFlags, 0, sizeof push, push);
        draw_call(cb, count, indexed, &ib);
        vkCmdEndRendering(cb);
        read_image(cb);
        submit(cb);
        uint32_t bytes = *(uint32_t *)cnt.p;
        wrfile(outdir, "capture.bin", xb.p, bytes);
        char text[32]; int tn = snprintf(text, sizeof text, "%u\n", bytes);
        wrfile(outdir, "count.txt", text, (size_t)tn);
        wrfile(outdir, "image.raw", rb.p, (size_t)W * H * 16);
        return 0;
    }

    /* The compute back end. */
    uint32_t corners = nvn_gs_corners(mode), out_corners = out_topo == 6 ? 2 : out_topo == 7 ? 3 : 1;
    uint32_t nprims = 0;
    switch (mode) {
    case 0: nprims = count; break;
    case 1: nprims = count / 2; break;
    case 3: nprims = count ? count - 1 : 0; break;
    case 4: nprims = count / 3; break;
    case 5: case 6: nprims = count > 2 ? count - 2 : 0; break;
    case 10: nprims = count / 4; break;
    case 11: nprims = count > 3 ? count - 3 : 0; break;
    case 12: nprims = count / 6; break;
    case 13: nprims = count > 5 ? (count - 4) / 2 : 0; break;
    }
    uint64_t threads = (uint64_t)nprims * inv, nslots = threads * maxv;
    int64_t lo = indexed ? BASE : 0;
    uint32_t span = count;
    Buf records = mkbuf((size_t)span * RECORD_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buf table = mkbuf(4ull * nprims * corners, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buf rows = mkbuf(nslots * 4ull * row_words, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buf scratch = mkbuf((size_t)record * slots, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    Buf pages = mkbuf(1u << 17, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    for (uint32_t p = 0; p < nprims; p++)
        for (uint32_t c = 0; c < corners; c++) {
            uint32_t i = nvn_gs_vertex_at(mode, p, c, count);
            int64_t v = indexed ? (int64_t)(count - 1 - i) + BASE : i;
            ((uint32_t *)table.p)[p * corners + c] = (uint32_t)(v - lo);
        }
    memcpy(push + 16, &pages.gpu, 8);
    memcpy(push + 24, &scratch.gpu, 8);
    memcpy(push + 32, &records.gpu, 8);
    memcpy(push + 40, &table.gpu, 8);
    memcpy(push + 56, &rows.gpu, 8);
    VkPipeline vsp_p = gfx(shader(vsp), 0, 0, VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
    VkPipeline pass_p = gfx(shader(passp), 0, fs, out_topo == 6 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                                  : out_topo == 7 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
                                                                  : VK_PRIMITIVE_TOPOLOGY_POINT_LIST);
    VkComputePipelineCreateInfo cpi = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader(gsp), "main", 0 }, lay };
    VkPipeline gs_p; CK(vkCreateComputePipelines(dev, 0, 1, &cpi, 0, &gs_p));
    uint32_t first = (uint32_t)lo;
    memcpy(push + 48, &first, 4);
    begin_none(cb);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vsp_p);
    vkCmdPushConstants(cb, lay, pr.stageFlags, 0, sizeof push, push);
    draw_call(cb, count, indexed, &ib);
    vkCmdEndRendering(cb);
    barrier(cb);
    uint32_t nthreads = (uint32_t)threads;
    memcpy(push + 48, &nthreads, 4);
    vkCmdPushConstants(cb, lay, pr.stageFlags, 0, sizeof push, push);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, gs_p);
    vkCmdDispatch(cb, (uint32_t)((threads + 63) / 64), 1, 1);
    barrier(cb);
    begin_draw(cb, VK_ATTACHMENT_LOAD_OP_CLEAR);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pass_p);
    vkCmdPushConstants(cb, lay, pr.stageFlags, 0, sizeof push, push);
    vkCmdDraw(cb, (uint32_t)(nslots * out_corners), 1, 0, 0);
    vkCmdEndRendering(cb);
    read_image(cb);
    submit(cb);
    wrfile(outdir, "scratch.bin", scratch.p, (size_t)record * slots);
    wrfile(outdir, "image.raw", rb.p, (size_t)W * H * 16);
    return 0;
}
