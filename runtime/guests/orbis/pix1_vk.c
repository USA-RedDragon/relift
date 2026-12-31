/** @file pix1_vk.c
 * @brief One private graphics submission for an isolated PIX1 fixture. */
#include "pix1_vk.h"
#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
#include "draw.h"
#include "pix1_depth.h"
#include "pix1_limits.h"
#include "resident_budget.h"
#include "draw_procs.h"
#include <relift/hwprofile.h>
#include <stdlib.h>
#include <string.h>

enum { HEADER, MEMORY, FAULT, DIRECTORY, BUFFERS };
static const unsigned binding[BUFFERS] = { 0, 1, 137, 7 };

typedef struct {
    rlvk_handle image, memory;
    VkImageView view;
    rlvk_buf upload;
    rlvk_buffer_image_copy region;
    VkFormat format;
    VkImageUsageFlags usage;
    uint64_t max_resource;
    size_t bytes;
} plane;

typedef struct {
    rlvk_retired retired;
    const rlvk_dev *v;
    VkDevice dev;
    rl_orbis_target_budget budget;
    rlvk_buf buffers[BUFFERS], result;
    rlvk_handle sets[2], layouts[2], descriptors, layout, modules[2], pool, fence;
    VkPipeline pipeline;
    VkSampler sampler;
    VkRenderPass pass;
    VkFramebuffer fb;
    /** @brief Slot zero is color. Depth excludes sampled slots and uses index one. */
    plane images[1 + RL_PIX1_SLOTS];
    uint32_t slots, storage, inputs, memory_bytes;
    VkExtent2D extent;
    VkFormat color_format;
    size_t bytes, color_bytes;
    bool depth;
    PFN_vkGetPhysicalDeviceImageFormatProperties formats;
#define FIELD(name) PFN_vk##name name;
    DRAW_PROCS(FIELD)
#undef FIELD
} pix_job;

static void release(rlvk_retired *retired)
{
    pix_job *j = (pix_job *)retired;
    const rlvk_dev *v = j->v;
    rlvk_handle d = v->device;
    if (j->fence)
        v->vkDestroyFence(d, j->fence, NULL);
    if (j->pool)
        v->vkDestroyCommandPool(d, j->pool, NULL);
    if (j->pipeline)
        v->vkDestroyPipeline(d, (rlvk_handle)j->pipeline, NULL);
    if (j->fb)
        j->DestroyFramebuffer(j->dev, j->fb, NULL);
    if (j->pass)
        j->DestroyRenderPass(j->dev, j->pass, NULL);
    if (j->descriptors)
        v->vkDestroyDescriptorPool(d, j->descriptors, NULL);
    if (j->layout)
        v->vkDestroyPipelineLayout(d, j->layout, NULL);
    for (unsigned i = 0; i < 2; i++) {
        if (j->layouts[i])
            v->vkDestroyDescriptorSetLayout(d, j->layouts[i], NULL);
        if (j->modules[i])
            v->vkDestroyShaderModule(d, j->modules[i], NULL);
    }
    if (j->sampler)
        j->DestroySampler(j->dev, j->sampler, NULL);
    for (unsigned i = 0; i <= j->slots + j->depth; i++) {
        plane *p = &j->images[i];
        if (p->view)
            j->DestroyImageView(j->dev, p->view, NULL);
        if (p->image)
            v->vkDestroyImage(d, p->image, NULL);
        if (p->memory)
            v->vkFreeMemory(d, p->memory, NULL);
        rl_vkdev_buf_free(v, &p->upload);
    }
    for (unsigned i = 0; i < BUFFERS; i++)
        rl_vkdev_buf_free(v, &j->buffers[i]);
    rl_vkdev_buf_free(v, &j->result);
    free(j);
}

static unsigned slot_binding(unsigned i)
{
    return 3 + i + (i >= 4);
}

/** @brief Cross-check the pinned compiler modules, not arbitrary SPIR-V. */
static const char *module(pix_job *j, rl_pix1_words code, bool ps)
{
    if (!code.data || code.count < 5 || code.count > SIZE_MAX / 4 || code.data[0] != 0x07230203)
        return "PIX1 module";
    uint32_t ids[BUFFERS + RL_PIX1_SLOTS] = { 0 };
    unsigned count = ps ? j->storage + j->slots : 0;
    uint32_t color_id = 0;
    bool entry = false, replacing = false, frag_depth = false, color_output = false;
    for (size_t i = 5; i < code.count;) {
        const uint32_t *p = code.data + i;
        unsigned n = p[0] >> 16, op = p[0] & 65535;
        if (!n || n > code.count - i)
            return "PIX1 instruction length";
        if (op == 54)
            break;
        if (op == 15) {
            if (entry || n < 5 || p[1] != (ps ? 4u : 0u) || p[3] != 0x6e69616d || p[4])
                return "PIX1 entry point";
            entry = true;
        }
        if (ps && op == 16 && n >= 3) {
            if (p[2] == 9)
                return "PIX1 depth early or discard";
            if (p[2] == 12)
                replacing = true;
        }
        if (ps && op == 71 && n == 4 && p[2] == 11) {
            if (p[3] == 22)
                frag_depth = true;
            else if (p[3] == 15 || p[3] == 23)
                j->inputs += p[3] == 15 ? 4u : 1u;
            else
                return "PIX1 fragment built-in";
        }
        if (op == 71 && n == 4 && p[2] == 30) {
            if (!ps || p[3] || color_id || !p[1])
                return "PIX1 private location";
            color_id = p[1];
        }
        if (op == 59 && n >= 4 && p[2] == color_id && p[3] == 3)
            color_output = true;
        if (op == 17 && n == 2 && p[1] == 5379)
            return "PIX1 shaderDemoteToHelperInvocation";
        if (op == 17 && (n != 2 || (p[1] != 1 && p[1] != 11 && p[1] != 4466 && p[1] != 4467)))
            return "PIX1 shader capability";
        if (op == 71 && n >= 3 && p[2] == 34 && (!ps || n != 4 || p[3] != 1))
            return "PIX1 descriptor set";
        if (op == 71 && n >= 3 && p[2] == 33) {
            if (n != 4 || !p[1])
                return "PIX1 descriptor binding";
            unsigned k = 0;
            while (k < count && p[3] != (k < j->storage ? binding[k] : slot_binding(k - j->storage)))
                k++;
            if (k == count || ids[k])
                return "PIX1 descriptor binding";
            ids[k] = p[1];
        }
        i += n;
    }
    for (unsigned i = 0; i < count; i++)
        if (!ids[i])
            return "PIX1 missing binding";
    if (ps && (j->depth != replacing || j->depth != frag_depth))
        return "PIX1 depth module";
    if (ps && !color_output)
        return "PIX1 private location";
    return entry ? NULL : "PIX1 entry point";
}

static const char *shape(pix_job *j, const rl_pix1_fixture *f, rl_pix1_source *src)
{
    const rl_pix1_link *link = f->link;
    if (!link || !link->row || !link->vertex || !f->draw || !f->owner || !f->cancelled)
        return "PIX1 fixture";
    const char *why = rl_pix1_inputs_source(f->inputs, link->ticket, src);
    if (why)
        return why;
    const rl_pix1_row *r = link->row;
    j->depth = link->depth_address != 0;
    if (r->key.context_count != 6 || r->key.context[4].index != 0x1c4 || r->key.context[4].value != j->depth ||
        f->draw->depth.test != j->depth || f->draw->depth.write != j->depth)
        return "PIX1 depth_format";
    if (j->depth) {
        if (r->key.controls.inputs != 2 || r->requirements.site_count || r->key.limits.slots || r->key.limits.ranges ||
            f->draw->depth.image.address != link->depth_address || f->draw->color[0].image.address != link->paired_color_address)
            return "PIX1 depth profile";
        why = pix1_depth_shape(&f->draw->depth, &f->draw->color[0].image);
        if (why)
            return why;
    }
    if (r->key.context[5].index != 0x1c5 || r->key.context[5].value != r->key.controls.colour ||
        r->key.controls.colour != 4)
        return "PIX1 color_format";
    if (r->key.controls.shader_mask != 15 || r->requirements.shader_mask != 15)
        return "PIX1 shader_mask";
    if (r->key.layout_version != 1 || r->key.math_bank || r->key.controls.declared || r->requirements.barycentric ||
        !r->key.limits.fuel)
        return "PIX1 private profile";
    if (src->written != link->written || f->inputs->required != r->key.user_mask ||
        memcmp(src->users, link->users, sizeof src->users) || src->range_capacity != r->key.limits.ranges ||
        src->slot_capacity != r->key.limits.slots || src->use_count != r->requirements.use_count ||
        src->range_capacity > RL_PIX1_ROWS || src->slot_capacity > RL_PIX1_SLOTS || src->pair_count > src->slot_capacity)
        return "PIX1 sealed launch";
    for (unsigned i = 0; i < src->pair_count; i++) {
        const rl_pix1_pair *pair = &src->pairs[i];
        const rl_pix1_rgba8 *copy = &f->copies[i];
        if (copy->view != pair->view || copy->version != pair->version || !copy->texels ||
            !copy->width || !copy->height || copy->width > 16384 || copy->height > 16384 ||
            (uint64_t)copy->width * copy->height * 4 != copy->bytes)
            return "PIX1 RGBA8 copy";
        const uint32_t *t = pair->image;
        uint32_t w = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2)), h = 1 + ((t[2] >> 14) & 16383);
        if (w != copy->width || h != copy->height || (t[1] & 0x3fffff00u) != (56u << 20) ||
            (t[2] & 0xf0003000u) != 0x80000000u || t[3] != 0x90000fac || t[4] || t[5] || t[6] || t[7])
            return "PIX1 RGBA8 descriptor";
        if (!pair->use_id || pair->use_id > src->use_count || !r->requirements.uses)
            return "PIX1 use ID";
        const rl_pix1_use *use = &r->requirements.uses[pair->use_id - 1];
        if (use->id != pair->use_id || (use->opcode != 39 && use->opcode != 36 && use->opcode != 0) ||
            pair->sampler[0] != (use->opcode ? 0x08000092u : 0) || pair->sampler[1] || pair->sampler[2] || pair->sampler[3])
            return "PIX1 RGBA8 use";
    }
    const rl_orbis_color *color = f->draw->color;
    const rl_orbis_attachment *a = &color->image;
    why = pix1_linear_color(color);
    if (why)
        return why;
    if (pix1_color_info(color) != link->color_info)
        return "PIX1 backing format";
    if (!pix1_color_extent(a) || f->draw->count != 3 ||
        f->draw->instances != 1 || f->draw->primitive != RL_ORBIS_PRIM_TRIANGLES)
        return "PIX1 private triangle";
    j->extent = (VkExtent2D){ a->width, a->height };
    j->color_format = rl_orbis_color_desc(color)->view[0];
    size_t pixels = (size_t)a->width * a->height;
    j->color_bytes = pixels * a->bytes_per_pixel;
    j->bytes = j->color_bytes + (j->depth ? pixels * 4 : 0);
    j->slots = src->slot_capacity;
    j->storage = 3 + !!j->slots;
    const rl_orbis_graphics *vs = link->vertex;
    if (vs->spv_bytes % 4 || vs->stage != 3 || vs->requirements != 0x100 || vs->user_sgprs)
        return "PIX1 private vertex";
    why = module(j, (rl_pix1_words){ vs->spv, vs->spv_bytes / 4 }, false);
    return why ? why : module(j, r->fragment, true);
}

static const char *plan_image(pix_job *j, unsigned index, uint32_t w, uint32_t h)
{
    plane *p = &j->images[index];
    const rlvk_dev *v = j->v;
    bool depth = index && j->depth;
    VkFormat format = depth ? VK_FORMAT_D32_SFLOAT : index ? VK_FORMAT_R8G8B8A8_UNORM : j->color_format;
    VkImageAspectFlags aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (depth)
        usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    else
        usage |= index ? VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageFormatProperties caps;
    if (rl_vkdev_result(j->formats((VkPhysicalDevice)(uintptr_t)v->phys, format, VK_IMAGE_TYPE_2D,
                                   VK_IMAGE_TILING_OPTIMAL, usage, 0, &caps)))
        return depth ? "PIX1 D32 usage" : index ? "PIX1 sampled RGBA8 usage" :
               format == VK_FORMAT_R8G8B8A8_UNORM ? "PIX1 RGBA8 usage" : "PIX1 RGBA16F usage";
    uint64_t bytes = index ? (uint64_t)w * h * 4 : j->color_bytes;
    const char *why = pix1_image_limits(&caps, w, h, bytes);
    if (why)
        return why;
    if (bytes > j->budget.item)
        return "PIX1 image size";
    p->bytes = (size_t)bytes;
    p->format = format;
    p->usage = usage;
    p->max_resource = caps.maxResourceSize;
    p->region = (rlvk_buffer_image_copy){ .imageExtent = { w, h, 1 },
        .imageSubresource = { .aspectMask = aspect, .layerCount = 1 } };
    return NULL;
}

static const char *support(pix_job *j, const rl_pix1_fixture *f, rl_pix1_source *src)
{
    const rlvk_dev *v = j->v;
    if (!v || rl_vkdev_lost())
        return "PIX1 device lost";
    const char *why = rl_pix1_draw_features();
    if (why)
        return why;
    if (!v->gipa || !v->checked_QueueSubmit || !v->checked_WaitForFences || !v->guest_queue)
        return "PIX1 device procedures";
    j->dev = (VkDevice)(uintptr_t)v->device;
#define LOAD(name) j->name = (PFN_vk##name)DRAW_PROC(v, name); if (!j->name) return "PIX1 vk" #name;
    DRAW_PROCS(LOAD)
#undef LOAD
    j->formats = (PFN_vkGetPhysicalDeviceImageFormatProperties)v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    if (!j->formats || !props)
        return "PIX1 device queries";
    VkPhysicalDeviceProperties info;
    props((VkPhysicalDevice)(uintptr_t)v->phys, &info);
    const VkPhysicalDeviceLimits *l = &info.limits;
    pix1_layout_need need = { .slots = j->slots, .samplers = !!j->slots, .storage = j->storage, .colors = 1 };
    why = pix1_private_limits(l, need, j->extent, j->inputs, j->depth);
    if (why)
        return why;
    if (src->max_storage_bytes > l->maxStorageBufferRange)
        src->max_storage_bytes = l->maxStorageBufferRange;
    size_t bytes = src->range_count ? 0 : 4;
    for (unsigned i = 0; i < src->range_count; i++) {
        if (src->ranges[i].bytes > UINT32_MAX - bytes)
            return "PIX1 range size";
        bytes += (size_t)src->ranges[i].bytes;
    }
    if (bytes > src->max_storage_bytes || 4 * (RL_PIX1_PREFIX + RL_PIX1_ROW_WORDS * src->range_capacity) > src->max_storage_bytes ||
        4 * RL_PIX1_PAIR_WORDS * j->slots > src->max_storage_bytes)
        return "PIX1 maxStorageBufferRange";
    j->memory_bytes = (uint32_t)bytes;
    rl_hw hw = { 0 };
    bool known = rl_hwprofile_get(&hw);
    j->budget = rl_orbis_target_limits(&v->mem, known ? hw.ram_mb : 0, !known || hw.shared_memory);
    for (unsigned i = 0; i <= j->slots + j->depth; ++i) {
        uint32_t w = j->extent.width, h = j->extent.height;
        if (i && !j->depth) {
            w = i <= src->pair_count ? f->copies[i - 1].width : 1;
            h = i <= src->pair_count ? f->copies[i - 1].height : 1;
        }
        if (w > l->maxImageDimension2D || h > l->maxImageDimension2D)
            return "PIX1 maxImageDimension2D";
        why = plan_image(j, i, w, h);
        if (why)
            return why;
    }
    return NULL;
}

static const char *buffer(pix_job *j, rlvk_buf *b, size_t bytes, uint32_t usage)
{
    if (!bytes || bytes > j->budget.host || bytes > j->budget.item)
        return "PIX1 host budget";
    if (!rl_vkdev_buf_make(j->v, b, bytes, usage, true, true))
        return "PIX1 host buffer";
    if (b->allocation > j->budget.host)
        return "PIX1 host allocation";
    j->budget.host -= (size_t)b->allocation;
    return NULL;
}

static const char *flush(const pix_job *j, const rlvk_buf *b)
{
    rlvk_mapped_memory_range range = { .sType = RLVK_ST_MAPPED_MEMORY_RANGE, .memory = b->memory, .size = UINT64_MAX };
    if (!b->coherent && rl_vkdev_result(j->v->vkFlushMappedMemoryRanges(j->v->device, 1, &range)))
        return "PIX1 flush";
    return NULL;
}

static const char *image(pix_job *j, unsigned index, const void *pixels)
{
    plane *p = &j->images[index];
    const rlvk_dev *v = j->v;
    const char *why = buffer(j, &p->upload, p->bytes, RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    if (why)
        return why;
    memcpy(p->upload.map, pixels, p->bytes);
    why = flush(j, &p->upload);
    if (why)
        return why;
    rlvk_image_create_info info = { .sType = RLVK_ST_IMAGE_CREATE_INFO, .imageType = RLVK_IMAGE_TYPE_2D,
        .format = p->format, .extent = p->region.imageExtent, .mipLevels = 1, .arrayLayers = 1,
        .samples = RLVK_SAMPLE_COUNT_1_BIT, .tiling = RLVK_IMAGE_TILING_OPTIMAL, .usage = p->usage };
    rlvk_handle handle;
    if (rl_vkdev_result(v->vkCreateImage(v->device, &info, NULL, &handle)))
        return "PIX1 image";
    p->image = handle;
    rlvk_memory_requirements req;
    v->vkGetImageMemoryRequirements(v->device, p->image, &req);
    if (req.size > j->budget.device || req.size > j->budget.item || req.size > p->max_resource)
        return "PIX1 image budget";
    j->budget.device -= (size_t)req.size;
    int type = rl_vkdev_memory_type(v, req.memoryTypeBits, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type < 0)
        return "PIX1 image memory type";
    rlvk_memory_allocate_info alloc = { .sType = RLVK_ST_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = (unsigned)type };
    if (rl_vkdev_result(v->vkAllocateMemory(v->device, &alloc, NULL, &handle)))
        return "PIX1 image allocation";
    p->memory = handle;
    if (rl_vkdev_result(v->vkBindImageMemory(v->device, p->image, p->memory, 0)))
        return "PIX1 image bind";
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = (VkImage)p->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = p->format,
        .subresourceRange = { p->region.imageSubresource.aspectMask, 0, 1, 0, 1 } };
    VkImageView result;
    if (rl_vkdev_result(j->CreateImageView(j->dev, &view, NULL, &result)))
        return "PIX1 view";
    p->view = result;
    return NULL;
}

static const char *upload(pix_job *j, const rl_pix1_fixture *f, const rl_pix1_source *src, const uint8_t *seed)
{
    size_t bytes = j->memory_bytes;
    const char *why = buffer(j, &j->buffers[MEMORY], bytes, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (why)
        return why;
    rl_pix1_packed packed;
    why = rl_pix1_pack(src, j->buffers[MEMORY].map, bytes, &packed);
    if (why)
        return why;
    if (packed.slot_count != src->pair_count || packed.memory_bytes != bytes)
        return "PIX1 packed extent";
    const void *data[] = { packed.header, NULL, &packed.fault, packed.directory };
    size_t sizes[] = { 4 * packed.header_words, bytes, 4, 4 * packed.directory_words };
    for (unsigned i = 0; i < j->storage; i++) {
        rlvk_buf *b = &j->buffers[i];
        if (i != MEMORY) {
            why = buffer(j, b, sizes[i], RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            if (why)
                return why;
            memcpy(b->map, data[i], sizes[i]);
        }
        why = flush(j, b);
        if (why)
            return why;
    }
    why = buffer(j, &j->result, j->bytes, RLVK_BUFFER_USAGE_TRANSFER_DST_BIT);
    if (!why)
        why = image(j, 0, seed);
    if (!why && j->depth)
        why = image(j, 1, seed + j->color_bytes);
    if (why || !j->slots)
        return why;
    VkSamplerCreateInfo sampler = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
    VkSampler handle;
    if (rl_vkdev_result(j->CreateSampler(j->dev, &sampler, NULL, &handle)))
        return "PIX1 sampler";
    j->sampler = handle;
    for (unsigned i = 0; i < j->slots; i++) {
        const rl_pix1_rgba8 *copy = &f->copies[i];
        if (i >= packed.slot_count)
            why = image(j, i + 1, &(uint32_t){ 0 });
        else if (packed.slots[i].view != copy->view || packed.slots[i].version != copy->version)
            return "PIX1 slot identity";
        else
            why = image(j, i + 1, copy->texels);
        if (why)
            return why;
    }
    return NULL;
}

static const char *descriptors(pix_job *j)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device, handle;
    rlvk_descriptor_set_layout_binding entries[BUFFERS + RL_PIX1_SLOTS];
    for (unsigned i = 0; i < j->storage + j->slots; i++) {
        bool ssbo = i < j->storage;
        entries[i] = (rlvk_descriptor_set_layout_binding){ .binding = ssbo ? binding[i] : slot_binding(i - j->storage),
            .descriptorType = ssbo ? RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER : RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
    }
    for (unsigned i = 0; i < 2; i++) {
        rlvk_descriptor_set_layout_create_info set = { .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = i ? j->storage + j->slots : 0, .pBindings = entries };
        if (rl_vkdev_result(v->vkCreateDescriptorSetLayout(dev, &set, NULL, &handle)))
            return "PIX1 descriptor layout";
        j->layouts[i] = handle;
    }
    rlvk_descriptor_pool_size sizes[] = { { RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, j->storage },
        { RLVK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, j->slots } };
    rlvk_descriptor_pool_create_info pool = { .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2, .poolSizeCount = 1 + !!j->slots, .pPoolSizes = sizes };
    if (rl_vkdev_result(v->vkCreateDescriptorPool(dev, &pool, NULL, &handle)))
        return "PIX1 descriptor pool";
    j->descriptors = handle;
    rlvk_descriptor_set_allocate_info alloc = { .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = j->descriptors, .descriptorSetCount = 2, .pSetLayouts = j->layouts };
    if (rl_vkdev_result(v->vkAllocateDescriptorSets(dev, &alloc, j->sets)))
        return "PIX1 descriptor sets";
    for (unsigned i = 0; i < j->storage + j->slots; i++) {
        rlvk_write_descriptor_set write = { .sType = RLVK_ST_WRITE_DESCRIPTOR_SET, .dstSet = j->sets[1],
            .dstBinding = entries[i].binding, .descriptorType = entries[i].descriptorType, .descriptorCount = 1 };
        rlvk_descriptor_buffer_info b;
        rlvk_descriptor_image_info im;
        if (i < j->storage) {
            b = (rlvk_descriptor_buffer_info){ .buffer = j->buffers[i].buffer, .range = j->buffers[i].size };
            write.pBufferInfo = &b;
        } else {
            im = (rlvk_descriptor_image_info){ .sampler = (rlvk_handle)j->sampler,
                .imageView = (rlvk_handle)j->images[1 + i - j->storage].view, .imageLayout = RLVK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            write.pImageInfo = &im;
        }
        v->vkUpdateDescriptorSets(dev, 1, &write, 0, NULL);
    }
    rlvk_pipeline_layout_create_info layout = { .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 2, .pSetLayouts = j->layouts };
    if (rl_vkdev_result(v->vkCreatePipelineLayout(dev, &layout, NULL, &handle)))
        return "PIX1 pipeline layout";
    j->layout = handle;
    return NULL;
}

static const char *pipeline(pix_job *j, const rl_pix1_link *link)
{
    VkAttachmentDescription color = { .format = j->color_format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentDescription attachments[2] = { color, color };
    attachments[1].format = VK_FORMAT_D32_SFLOAT;
    attachments[1].initialLayout = attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depth = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &ref, .pDepthStencilAttachment = j->depth ? &depth : NULL };
    VkRenderPassCreateInfo pass = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1u + j->depth, .pAttachments = attachments, .subpassCount = 1, .pSubpasses = &sub };
    VkRenderPass render;
    if (rl_vkdev_result(j->CreateRenderPass(j->dev, &pass, NULL, &render)))
        return "PIX1 render pass";
    j->pass = render;
    VkImageView views[2] = { j->images[0].view, j->images[1].view };
    VkFramebufferCreateInfo fb = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = j->pass,
        .attachmentCount = pass.attachmentCount, .pAttachments = views, .width = j->extent.width, .height = j->extent.height, .layers = 1 };
    VkFramebuffer frame;
    if (rl_vkdev_result(j->CreateFramebuffer(j->dev, &fb, NULL, &frame)))
        return "PIX1 framebuffer";
    j->fb = frame;
    VkPipelineShaderStageCreateInfo stages[2];
    for (unsigned i = 0; i < 2; i++) {
        rlvk_shader_module_create_info info = { .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO,
            .codeSize = i ? link->row->fragment.count * 4 : link->vertex->spv_bytes,
            .pCode = i ? link->row->fragment.data : link->vertex->spv };
        rlvk_handle handle;
        if (rl_vkdev_result(j->v->vkCreateShaderModule(j->v->device, &info, NULL, &handle)))
            return "PIX1 shader module";
        j->modules[i] = handle;
        stages[i] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, .module = (VkShaderModule)handle, .pName = "main" };
    }
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport viewport = { .width = (float)j->extent.width, .height = (float)j->extent.height, .maxDepth = 1 };
    VkRect2D rect = { .extent = j->extent };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &rect };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState blend = { .colorWriteMask = 15 };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &blend };
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_ALWAYS };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vp,
        .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDepthStencilState = j->depth ? &ds : NULL,
        .layout = (VkPipelineLayout)j->layout, .renderPass = j->pass };
    VkPipelineCache cache = (VkPipelineCache)j->v->pipeline_cache;
    if (rl_vkdev_result(j->CreateGraphicsPipelines(j->dev, cache, 1, &info, NULL, &j->pipeline)))
        return "PIX1 graphics pipeline";
    if (cache)
        rl_vkdev_cache_updated();
    return NULL;
}

static void transition(const pix_job *j, rlvk_handle cmd, const plane *p, int32_t old, int32_t next,
                       uint32_t before, uint32_t after, uint32_t src, uint32_t dst)
{
    rlvk_image_memory_barrier barrier = { .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src, .dstAccessMask = dst, .oldLayout = old, .newLayout = next,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = p->image, .subresourceRange = { p->region.imageSubresource.aspectMask, 0, 1, 0, 1 } };
    j->v->vkCmdPipelineBarrier(cmd, before, after, 0, 0, NULL, 0, NULL, 1, &barrier);
}

static const char *submit(pix_job *j, const atomic_bool *cancelled)
{
    const rlvk_dev *v = j->v;
    rlvk_handle dev = v->device, cmd, handle;
    rlvk_command_pool_create_info pool = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = v->family };
    if (rl_vkdev_result(v->vkCreateCommandPool(dev, &pool, NULL, &handle)))
        return "PIX1 command pool";
    j->pool = handle;
    rlvk_fence_create_info fence = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    if (rl_vkdev_result(v->vkCreateFence(dev, &fence, NULL, &handle)))
        return "PIX1 create fence";
    j->fence = handle;
    rlvk_command_buffer_allocate_info alloc = { .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = j->pool, .level = RLVK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    rlvk_command_buffer_begin_info begin = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
        .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (rl_vkdev_result(v->vkAllocateCommandBuffers(dev, &alloc, &cmd)) || rl_vkdev_result(v->vkBeginCommandBuffer(cmd, &begin)))
        return "PIX1 command begin";
    const uint32_t transfer = VK_PIPELINE_STAGE_TRANSFER_BIT, fragment = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    const uint32_t output = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const uint32_t tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    rlvk_memory_barrier barrier = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
    v->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, transfer | fragment, 0, 1, &barrier, 0, NULL, 0, NULL);
    for (unsigned i = 0; i <= j->slots + j->depth; i++) {
        const plane *p = &j->images[i];
        transition(j, cmd, p, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, transfer, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        v->vkCmdCopyBufferToImage(cmd, p->upload.buffer, p->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &p->region);
        if (i && j->depth) {
            transition(j, cmd, p, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                       transfer, tests, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
            continue;
        }
        transition(j, cmd, p, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   i ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                   transfer, i ? fragment : output, VK_ACCESS_TRANSFER_WRITE_BIT,
                   i ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    }
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)cmd;
    VkRenderPassBeginInfo pass = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = j->pass, .framebuffer = j->fb, .renderArea = { .extent = j->extent } };
    j->CmdBeginRenderPass(cb, &pass, VK_SUBPASS_CONTENTS_INLINE);
    j->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, j->pipeline);
    v->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, j->layout, 0, 2, j->sets, 0, NULL);
    j->CmdDraw(cb, 3, 1, 0, 0);
    j->CmdEndRenderPass(cb);
    const plane *color = &j->images[0];
    transition(j, cmd, color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               output, transfer, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    v->vkCmdCopyImageToBuffer(cmd, color->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, j->result.buffer, 1, &color->region);
    if (j->depth) {
        const plane *z = &j->images[1];
        rlvk_buffer_image_copy region = z->region;
        region.bufferOffset = j->color_bytes;
        transition(j, cmd, z, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   tests, transfer, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        v->vkCmdCopyImageToBuffer(cmd, z->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, j->result.buffer, 1, &region);
    }
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    v->vkCmdPipelineBarrier(cmd, transfer | fragment, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    if (rl_vkdev_result(v->vkEndCommandBuffer(cmd)))
        return "PIX1 command end";
    rlvk_submit_info info = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    rl_vkdev_guest_queue_lock();
    const char *why = NULL;
    if (atomic_load(cancelled))
        why = "PIX1 cancelled";
    else if (rl_vkdev_lost())
        why = "PIX1 device lost";
    else if (rl_vkdev_result(v->checked_QueueSubmit(v->guest_queue, 1, &info, j->fence)))
        why = "PIX1 submit";
    rl_vkdev_guest_queue_unlock();
    return why;
}

static const char *readback(const pix_job *j, uint8_t *pixels)
{
    uint32_t fault;
    if (rl_vkdev_read_begin(j->v, &j->buffers[FAULT]))
        return "PIX1 fault invalidate";
    memcpy(&fault, j->buffers[FAULT].map, sizeof fault);
    rl_vkdev_read_end();
    if (fault)
        return "PIX1 fragment fault";
    if (rl_vkdev_read_begin(j->v, &j->result))
        return "PIX1 color invalidate";
    memcpy(pixels, j->result.map, j->bytes);
    rl_vkdev_read_end();
    return NULL;
}

const char *rl_pix1_vk(rl_pix1_fixture *f)
{
    if (!f || atomic_exchange(&f->consumed, true))
        return "PIX1 consumed";
    pix_job plan = { 0 };
    pix_job *j = &plan;
    rl_pix1_source src;
    const char *why = shape(j, f, &src);
    if (!why && atomic_load(f->cancelled))
        why = "PIX1 cancelled";
    if (!why && !rl_orbis_draw_require())
        why = "PIX1 draw registration";
    if (!why) {
        j->v = rl_vkdev();
        why = support(j, f, &src);
    }
    if (!why && j->bytes > j->budget.item)
        why = "PIX1 seed budget";
    if (why)
        return why;
    j = malloc(sizeof *j);
    if (!j)
        return "PIX1 job";
    *j = plan;
    size_t bytes = j->bytes;
    uint8_t *pixels = malloc(bytes);
    rl_pix1_sink *sink = NULL;
    rl_ps_colors target = { .count = 1, .format = 4, .shader_mask = 15, .colors = { f->draw->color[0] } };
    target.depth = j->depth;
    if (!pixels)
        why = "PIX1 seed";
    else if (j->depth)
        why = rl_pix1_sink_pair(&sink, RL_PS_ISOLATED_FIXTURE, f->owner, &target, &f->draw->depth, pixels, bytes);
    else
        why = rl_pix1_sink_begin(&sink, RL_PS_ISOLATED_FIXTURE, f->owner, &target, 1, pixels, bytes);
    if (!why)
        why = upload(j, f, &src, pixels);
    if (!why)
        why = descriptors(j);
    if (!why)
        why = pipeline(j, f->link);
    if (!why)
        why = submit(j, f->cancelled);
    if (!why) {
        const rlvk_dev *v = j->v;
        if (rl_vkdev_result(v->checked_WaitForFences(v->device, 1, &j->fence, 1, UINT64_MAX))) {
            rl_vkdev_retire(&j->retired, release);
            j = NULL;
            why = rl_vkdev_lost() ? "PIX1 device lost" : "PIX1 fence";
        } else {
            why = readback(j, pixels);
        }
    }
    if (j)
        release(&j->retired);
    if (sink) {
        const char *stop = rl_pix1_sink_finish(&sink, !why, f->cancelled, pixels, bytes);
        if (!why)
            why = stop;
    }
    free(pixels);
    return why;
}
#endif
