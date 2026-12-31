/** @file pix_typed.c
 * @brief Narrow ordinary prepared MIMG views to the PIX1 static classes. */
#include "pix_typed.h"
#include "draw_sampler.h"
#include "surface_gfx10.h"

enum { LINE = 0, PLANE = 1, VOLUME = 2, CUBE = 3, ARRAY = 5, SHADOW = 257 };

typedef struct {
    uint32_t id, layout, forbidden;
    VkImageType image;
    VkImageViewType view;
} shape;

static const shape *lookup(uint32_t id)
{
    static const shape shapes[] = {
        { LINE, 0x80000fac, UINT32_MAX, VK_IMAGE_TYPE_1D, VK_IMAGE_VIEW_TYPE_1D },
        { PLANE, 0x90000fac, UINT32_MAX, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D },
        { ARRAY, 0xd0000fac, 0xe000e000, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY },
        { VOLUME, 0xa0000fac, 0xffffe000, VK_IMAGE_TYPE_3D, VK_IMAGE_VIEW_TYPE_3D },
        { CUBE, 0xb0000fac | (RL_ORBIS_4KB_S << 20), 0xe000e000, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY },
        { SHADOW, 0x90000804, UINT32_MAX, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D },
    };
    for (unsigned i = 0; i < sizeof shapes / sizeof *shapes; ++i)
        if (shapes[i].id == id)
            return shapes + i;
    return NULL;
}

static const char *operation(rl_pix1_typed_use use)
{
    unsigned code = rl_ps_desc_code(use.op), dim = rl_ps_desc_dim(use.op);
    if (use.class_id == LINE || !dim)
        return "PIX1 explicit 1D owner required";
    if (!(use.op & RL_PS_MIMG) || !rl_ps_desc_valid_op(use.op))
        return "PIX1 typed operation";
    bool shadow = code == 44 || code == 47 || code == 79;
    if (use.class_id != (dim | (shadow ? 256u : 0u)) || !lookup(use.class_id))
        return "PIX1 static class";
    if (shadow || code == 0 || code == 36 || code == 39 ||
        (dim == PLANE && (code == 1 || code == 14 || code == 71)))
        return NULL;
    return "PIX1 typed operation";
}

static const char *description(const shape *kind, const rl_pix1_pair *pair, rl_ps_desc_op op)
{
    const uint32_t *t = pair->image, *s = pair->sampler;
    if (t[6] & (3u << 20))
        return "PIX1 compression";
    if ((t[3] & 0xff000u) || (t[5] & 0xf0u))
        return "PIX1 several levels";
    if (t[5] || t[6] || t[7])
        return "PIX1 metadata";
    uint32_t format = kind->id == SHADOW ? 22 : 56;
    if ((t[1] & 0x3fffff00u) != format << 20 || (t[2] & 0xf0003000u) != 0x80000000u ||
        t[3] != kind->layout || (t[4] & kind->forbidden))
        return "PIX1 typed layout";
    if (kind->id == CUBE || kind->id == ARRAY) {
        unsigned first = t[4] >> 16, end = (t[4] & 8191) + 1;
        if (first >= end)
            return "PIX1 slice range";
        if (kind->id == CUBE && (first % 6 || end % 6))
            return "PIX1 partial cube";
    }
    if (rl_ps_desc_load(op))
        return (s[0] | s[1] | s[2] | s[3]) ? "PIX1 fetch sampler" : NULL;
    if (kind->id == CUBE)
        return s[0] == 0x18000012 && !s[1] && !s[2] && !s[3] ? NULL : "PIX1 cube sampler";
    uint32_t control = s[0] & ~(kind->id == SHADOW ? 7u << 12 : 0u);
    for (unsigned shift = 0; shift <= 6; shift += 3)
        if (((control >> shift) & 7) > 2)
            return "PIX1 address mode";
    uint32_t mode = control & ~0x1ffu, filter = s[2] & ~(3u << 26);
    bool point = mode == (1u << 27) && !filter;
    bool xy = !mode && kind->id != VOLUME &&
              (filter == (5u << 20) || (kind->id != ARRAY && filter == 0x02500000));
    if ((!point && !xy) || (s[1] & ~0xfff000u) || s[1] > (15u << 20) || ((s[2] >> 26) & 3) == 3 || s[3])
        return "PIX1 typed sampler";
    return NULL;
}

static const char *objects(const rl_pix1_context *ctx, const shape *kind,
                           const rl_ps_desc_pin *pin, rl_pix1_binding *out)
{
    const rl_orbis_texture zero = { .image = { .width = 1, .height = 1 }, .depth = kind->id == CUBE ? 6 : 1,
        .anisotropy = 1, .clamp_x = 2, .clamp_y = 2, .clamp_z = 2, .depth_compare = kind->id == SHADOW };
    const rl_orbis_texture *t = pin ? &pin->image->texture : &zero;
    bool depth = kind->id == SHADOW;
    VkFormat format = depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    if (pin && (!rl_ps_desc_view_matches(pin->op, t) || t->sampled_format != (uint32_t)format ||
                t->block_format || t->dcc_base || t->mip_levels > 1 || t->clamp_x > 2 || t->clamp_y > 2 ||
                t->clamp_z > 2 || t->anisotropy != 1 || t->depth_compare_op != ((pin->words[8] >> 12) & 7)))
        return "PIX1 prepared view";
    VkFormatFeatureFlags2 flags = depth ? ctx->depth : ctx->rgba;
    VkFormatFeatureFlags2 need = VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;
    if (depth)
        need |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT;
    if (t->mag_linear || t->min_linear || t->mip_linear)
        need |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((flags & need) != need)
        return "PIX1 format features";
    const VkPhysicalDeviceLimits *limits = ctx->limits;
    uint32_t max = kind->id == VOLUME ? limits->maxImageDimension3D :
                   kind->id == LINE ? limits->maxImageDimension1D : limits->maxImageDimension2D;
    VkExtent3D extent = { t->image.width, t->image.height, kind->id == VOLUME ? t->depth : 1 };
    uint32_t layers = kind->view == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? t->depth : 1;
    if (!extent.width || !extent.height || !extent.depth || !layers || extent.width > max ||
        extent.height > max || extent.depth > max || layers > limits->maxImageArrayLayers)
        return "PIX1 image limits";
    *out = (rl_pix1_binding){ .class_id = kind->id, .pin = pin,
        .image = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = kind->image, .format = format,
            .extent = extent, .mipLevels = 1, .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT },
        .view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .viewType = kind->view, .format = format,
            .subresourceRange = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers } },
        .sampler = draw_sampler_info(t), .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    return NULL;
}

const char *rl_pix1_recipe(const rl_pix1_context *ctx, rl_pix1_typed_use use, const rl_pix1_pair *pair,
                           const rl_ps_desc_pin *pin, rl_pix1_binding *out)
{
    if (!ctx || !ctx->limits || !out || !pair || !pin)
        return "PIX1 typed input";
    const char *why = operation(use);
    if (why)
        return why;
    const shape *kind = lookup(use.class_id);
    why = description(kind, pair, use.op);
    if (why)
        return why;
    if (!pair->view || pair->view != pin->pair.view || !pin->pair.sampler || pair->version != pin->version ||
        ctx->epoch != pin->epoch || ctx->attempt != pin->attempt || pin->op != use.op ||
        memcmp(pair->image, pin->words, sizeof pair->image) ||
        memcmp(pair->sampler, pin->words + 8, sizeof pair->sampler) || !rl_ps_desc_prepared(pin))
        return "PIX1 typed pin";
    return objects(ctx, kind, pin, out);
}

const char *rl_pix1_inert(const rl_pix1_context *ctx, uint32_t class_id, rl_pix1_binding *out)
{
    const shape *kind = lookup(class_id);
    if (!ctx || !ctx->limits || !out)
        return "PIX1 typed input";
    return kind ? objects(ctx, kind, NULL, out) : "PIX1 static class";
}

static const char *profile(const rl_pix1_source *s, const rl_pix1_views *v)
{
    if (!v->slot_count || v->slot_count > RL_PIX1_SLOTS || v->slot_count != s->slot_capacity ||
        !v->use_count || v->use_count != s->use_count || !v->uses || !v->slot_views)
        return "PIX1 typed profile";
    uint32_t classes[RL_PIX1_SLOTS], count = 0;
    for (uint32_t i = 0; i < v->use_count; ++i) {
        rl_pix1_typed_use use = v->uses[i];
        const char *why = operation(use);
        if (why)
            return why;
        uint32_t j = 0;
        while (j < count && classes[j] != use.class_id)
            ++j;
        if (j == count) {
            if (count == v->slot_count)
                return "PIX1 view capacity";
            classes[count++] = use.class_id;
        }
    }
    for (uint32_t i = 0; i < v->slot_count; ++i)
        if (v->slot_views[i] != classes[i % count])
            return "PIX1 slot classes";
    return NULL;
}

const char *rl_pix1_pack_typed(const rl_pix1_source *s, const rl_pix1_views *views,
                               const rl_pix1_context *ctx, const rl_ps_desc_pin *pins,
                               void *memory, size_t capacity, rl_pix1_packed *out, rl_pix1_binding *bindings)
{
    if (!s || !views || !ctx || !out || !bindings || (s->pair_count && (!pins || !s->pairs)))
        return "PIX1 typed input";
    const char *why = profile(s, views);
    if (why)
        return why;
    uint32_t k = views->slot_count;
    rl_pix1_binding plan[RL_PIX1_SLOTS];
    for (uint32_t j = 0; j < k; ++j) {
        why = rl_pix1_inert(ctx, views->slot_views[j], plan + j);
        if (why)
            return why;
    }
    uint32_t destinations[RL_PIX1_SLOTS], use_ids[RL_PIX1_SLOTS], count = 0;
    for (uint32_t i = 0; i < s->pair_count; ++i) {
        const rl_pix1_pair *pair = s->pairs + i;
        if (!pair->use_id || pair->use_id > views->use_count)
            return "PIX1 use ID";
        rl_pix1_binding recipe;
        why = rl_pix1_recipe(ctx, views->uses[pair->use_id - 1], pair, pins + i, &recipe);
        if (why)
            return why;
        uint32_t free_slot = k, duplicate = k;
        for (uint32_t j = 0; j < k; ++j) {
            const rl_ps_desc_pin *old = plan[j].pin;
            if (!old) {
                if (free_slot == k && plan[j].class_id == recipe.class_id)
                    free_slot = j;
                continue;
            }
            if (use_ids[j] == pair->use_id)
                duplicate = j;
            if (old->pair.view == pair->view && (plan[j].class_id != recipe.class_id ||
                old->version != pair->version || memcmp(old->words, pair->image, sizeof pair->image)))
                return "PIX1 view alias";
        }
        if (duplicate != k) {
            if (plan[duplicate].pin->pair.sampler != pins[i].pair.sampler)
                return "PIX1 duplicate use";
            continue;
        }
        if (free_slot == k)
            return "PIX1 view capacity";
        plan[free_slot] = recipe;
        use_ids[free_slot] = pair->use_id;
        destinations[count++] = free_slot;
    }
    rl_pix1_packed dense = { 0 };
    why = rl_pix1_pack(s, memory, capacity, &dense);
    if (why)
        return why;
    *out = dense;
    memset(out->directory, 0, sizeof out->directory);
    memset(out->slots, 0, sizeof out->slots);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t j = destinations[i];
        memcpy(out->directory + j * RL_PIX1_PAIR_WORDS, dense.directory + i * RL_PIX1_PAIR_WORDS,
               RL_PIX1_PAIR_WORDS * sizeof(uint32_t));
        out->slots[j] = dense.slots[i];
    }
    memcpy(bindings, plan, k * sizeof *bindings);
    return NULL;
}

static const char *device(const rl_pix1_exact_layout *m, const VkPhysicalDeviceLimits *l)
{
    uint64_t k = m->views.slot_count, buffers = 4 + (m->math_bytes != 0);
    if (m->colors > 8 || m->colors > l->maxFragmentOutputAttachments)
        return "PIX1 maxFragmentOutputAttachments";
    if (k > l->maxSamplerAllocationCount)
        return "PIX1 maxSamplerAllocationCount";
    if (l->maxBoundDescriptorSets < 2)
        return "PIX1 maxBoundDescriptorSets";
    if (k > l->maxPerStageDescriptorSamplers)
        return "PIX1 maxPerStageDescriptorSamplers";
    if (k > l->maxPerStageDescriptorSampledImages)
        return "PIX1 maxPerStageDescriptorSampledImages";
    if (k + m->other_samplers > l->maxDescriptorSetSamplers)
        return "PIX1 maxDescriptorSetSamplers";
    if (k + m->other_images > l->maxDescriptorSetSampledImages)
        return "PIX1 maxDescriptorSetSampledImages";
    if (buffers > l->maxPerStageDescriptorStorageBuffers)
        return "PIX1 maxPerStageDescriptorStorageBuffers";
    if (buffers + m->other_buffers > l->maxDescriptorSetStorageBuffers)
        return "PIX1 maxDescriptorSetStorageBuffers";
    if (k + buffers + m->colors > l->maxPerStageResources)
        return "PIX1 maxPerStageResources";
    if (buffers + m->colors > l->maxFragmentCombinedOutputResources)
        return "PIX1 maxFragmentCombinedOutputResources";
    if (m->math_bytes > l->maxStorageBufferRange || 4 * RL_PIX1_PAIR_WORDS * k > l->maxStorageBufferRange)
        return "PIX1 maxStorageBufferRange";
    return NULL;
}

static bool same_view(const rl_ps_desc_pin *a, const rl_ps_desc_pin *b)
{
    const rl_orbis_texture *x = &a->image->texture, *y = &b->image->texture;
    return a->version == b->version && !memcmp(a->words, b->words, 8 * sizeof(uint32_t)) &&
           x->image.address == y->image.address && x->image.width == y->image.width &&
           x->image.height == y->image.height && x->image.pitch == y->image.pitch &&
           x->image.bytes_per_pixel == y->image.bytes_per_pixel && x->image.mode == y->image.mode &&
           x->image.pipe_bank_xor == y->image.pipe_bank_xor && x->image.storage_rows == y->image.storage_rows &&
           x->first_layer == y->first_layer && x->depth == y->depth && x->face_stride == y->face_stride;
}

static bool same_sampler(const rl_ps_desc_pin *a, const rl_ps_desc_pin *b)
{
    const rl_orbis_texture *x = &a->image->texture, *y = &b->image->texture;
    return !memcmp(a->words + 8, b->words + 8, 4 * sizeof(uint32_t)) &&
           x->mag_linear == y->mag_linear && x->min_linear == y->min_linear && x->mip_linear == y->mip_linear &&
           x->clamp_x == y->clamp_x && x->clamp_y == y->clamp_y && x->clamp_z == y->clamp_z &&
           x->min_lod == y->min_lod && x->max_lod == y->max_lod && x->volume == y->volume &&
           x->white_border == y->white_border && x->transparent_border == y->transparent_border &&
           x->depth_compare == y->depth_compare && x->depth_compare_op == y->depth_compare_op;
}

static const char *direct(const rl_pix1_source *s, const rl_pix1_exact_layout *m,
                          const rl_pix1_context *ctx, const rl_ps_desc_pin *pins,
                          rl_pix1_binding *plan, const rl_pix1_pair **list)
{
    const rl_pix1_views *v = &m->views;
    uint32_t count = 0;
    for (uint32_t i = 0; i < v->use_count; ++i) {
        const rl_pix1_pair *p = s->pairs + i;
        const rl_ps_desc_pin *pin = pins + i;
        rl_pix1_typed_use use = v->uses[i];
        uint32_t j = m->exact_slots[i];
        if (p->use_id != i + 1)
            return "PIX1 exact use ID";
        if (j > count || j >= v->slot_count)
            return "PIX1 exact slot order";
        if (!lookup(v->slot_views[j]))
            return "PIX1 missing view class";
        if (use.class_id != v->slot_views[j])
            return "PIX1 exact view class";
        uint32_t kind = rl_ps_desc_load(use.op) ? RL_PIX1_FETCH :
                        use.class_id == SHADOW ? RL_PIX1_COMPARE : RL_PIX1_SAMPLE;
        if (kind != m->sampler_kinds[i] || !pin->pair.sampler)
            return "PIX1 exact sampler kind";
        if (!p->view || !pin->image)
            return "PIX1 missing view";
        if (pin->image->texture.depth_compare != (kind == RL_PIX1_COMPARE))
            return "PIX1 exact sampler kind";
        rl_pix1_binding recipe;
        const char *why = rl_pix1_recipe(ctx, use, p, pin, &recipe);
        if (why)
            return !strcmp(why, "PIX1 typed pin") ? "PIX1 descriptor changed" : why;
        if (j < count) {
            const rl_ps_desc_pin *first = plan[j].pin;
            if (m->sampler_kinds[list[j]->use_id - 1] != kind || first->pair.view != pin->pair.view ||
                first->pair.sampler != pin->pair.sampler || !same_view(first, pin) || !same_sampler(first, pin))
                return "PIX1 exact alias";
            continue;
        }
        for (uint32_t a = 0; a < count; ++a) {
            const rl_ps_desc_pin *old = plan[a].pin;
            if (old->pair.view == pin->pair.view && (plan[a].class_id != use.class_id || !same_view(old, pin)))
                return "PIX1 view alias";
            if (old->pair.sampler == pin->pair.sampler && !same_sampler(old, pin))
                return "PIX1 sampler alias";
        }
        list[count] = p;
        plan[count++] = recipe;
    }
    return count == v->slot_count ? NULL : "PIX1 exact slot order";
}

const char *rl_pix1_pack_exact(const rl_pix1_source *s, const rl_pix1_exact_layout *m,
                               const rl_pix1_context *ctx, const rl_ps_desc_pin *pins,
                               void *memory, size_t capacity, rl_pix1_packed *out, rl_pix1_binding *bindings)
{
    if (!s || !m || !ctx || !ctx->limits || !pins || !out || !bindings || !s->pairs ||
        !m->views.uses || !m->exact_slots || !m->sampler_kinds)
        return "PIX1 exact input";
    if (!m->views.slot_views)
        return "PIX1 missing view class";
    uint32_t k = m->views.slot_count;
    if (!k || k > RL_PIX1_EXACT_MAX || s->slot_capacity != k)
        return "PIX1 exact slot count";
    if (s->use_count != m->views.use_count || s->pair_count != s->use_count ||
        s->use_count < k || s->use_count > 4096)
        return "PIX1 exact use count";
    const char *why = device(m, ctx->limits);
    if (why)
        return why;
    rl_pix1_source ranges = *s;
    ranges.slot_capacity = ranges.use_count = ranges.pair_count = 0;
    ranges.pairs = NULL;
    if (ranges.max_storage_bytes > ctx->limits->maxStorageBufferRange)
        ranges.max_storage_bytes = ctx->limits->maxStorageBufferRange;
    if (4 * RL_PIX1_PAIR_WORDS * k > ranges.max_storage_bytes)
        return "PIX1 maxStorageBufferRange";
    const rl_pix1_pair *list[RL_PIX1_EXACT_MAX];
    rl_pix1_binding plan[RL_PIX1_EXACT_MAX];
    why = direct(s, m, ctx, pins, plan, list);
    if (why)
        return why;
    why = rl_pix1_pack(&ranges, memory, capacity, out);
    if (why)
        return !strcmp(why, "PIX1 device limit") ? "PIX1 maxStorageBufferRange" : why;
    out->header[45] = k;
    out->slot_count = k;
    out->directory_words = RL_PIX1_PAIR_WORDS * k;
    for (uint32_t j = 0; j < k; ++j)
        rl_pix1_write_slot(out, j, list[j]);
    memcpy(bindings, plan, k * sizeof *bindings);
    return NULL;
}
