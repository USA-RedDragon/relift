#include "fast_publish.h"

enum { PUBLISH_PITCH = FAST_W + 4, PUBLISH_SIZE = PUBLISH_PITCH * (FAST_H + 1) * 4 };

typedef enum {
    PUB_COLD, PUB_PADDING, PUB_INPUT, PUB_ALIAS, PUB_REMAP, PUB_CANCEL, PUB_FRAGMENT,
    PUB_COMPUTE_WAIT, PUB_DRAW_WAIT, PUB_OWNER, PUB_RANGE, PUB_EXTENT, PUB_GROUP, PUB_VECTORS,
    PUB_ACTIVE, PUB_LEFT, PUB_REVERSE, PUB_LOSS, PUB_READBACK, PUB_EMPTY, PUB_UNPROVEN, PUB_STOPPED,
    PUB_SHORT, PUB_WRITER, PUB_STALE, PUB_SMOOTH, PUB_LIMIT, PUB_LAST, PUB_ID, PUB_LAYER, PUB_SAMPLE,
    PUB_EXACT, PUB_CAP, PUB_EVIDENCE, PUB_PS_CAP, PUB_CLIP, PUB_FEATURE,
    PUB_RANGE_LIMIT, PUB_STORAGE, PUB_SETS, PUB_TOTAL, PUB_RESOURCES, PUB_COMBINED, PUB_ATOMICS,
    PUB_FORMAT, PUB_WIDTH, PUB_SAMPLES, PUB_IMAGE_BYTES, PUB_COLOR, PUB_FS_OUTPUT, PUB_FRAME, PUB_VIEWPORT
} publish_case;

static struct {
    publish_case test;
    uint64_t address, offset;
    unsigned waits, vertex_limit, input_limit, range_limit, distances, outputs;
    bool injected;
    atomic_bool *cancelled;
    uint32_t expected[RL_ORBIS_PAGE / 4];
} pub;

static bool publish_map(void)
{
    return !ps_map(fast_vk.io, pub.address, pub.offset, 1, RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE);
}

static rlvk_result RLVK_CALL publish_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                          uint32_t all, uint64_t timeout)
{
    ++pub.waits;
    fast_vk.failed = pub.waits == 1 ? pub.test == PUB_COMPUTE_WAIT : pub.test == PUB_DRAW_WAIT;
    rlvk_result rc = fast_wait(dev, n, fences, all, timeout);
    if (!rc && pub.waits == 2 && pub.test == PUB_READBACK)
        pub.injected = rl_vkdev_result(RLVK_ERROR_DEVICE_LOST) == RLVK_ERROR_DEVICE_LOST;
    return rc;
}

static void RLVK_CALL publish_destroy(rlvk_handle dev, rlvk_handle fence, const void *alloc)
{
    fast_vk.real->vkDestroyFence(dev, fence, alloc);
    if (pub.waits == 1 && pub.test == PUB_ALIAS) {
        uint64_t alias = pub.address + 2 * page_bytes;
        uint32_t changed = pub.expected[0] ^ 1;
        pub.injected = !ps_map(fast_vk.io, alias, pub.offset, 1, rw) &&
                       rl_orbis_write(alias, &changed, 4) && rl_orbis_write(alias, pub.expected, 4) &&
                       !rl_orbis_munmap(alias, page_bytes);
    }
    if (pub.waits != 2)
        return;
    switch (pub.test) {
    case PUB_STALE:
        pub.expected[1] ^= 1;
        pub.injected = rl_orbis_agc_write(pub.address + 4, &pub.expected[1], 4);
        break;
    case PUB_PADDING:
        pub.injected = rl_orbis_agc_write(pub.address + PUBLISH_SIZE - 4, &pub.expected[PUBLISH_SIZE / 4 - 1], 4);
        break;
    case PUB_INPUT:
        if (rl_ps_versions_lock()) {
            rl_versions_write_locked(ps_gpu, 4);
            rl_ps_versions_unlock();
            pub.injected = true;
        }
        break;
    case PUB_REMAP:
        pub.injected = !rl_orbis_munmap(pub.address, page_bytes) && publish_map();
        break;
    case PUB_CANCEL:
        atomic_store(pub.cancelled, true);
        pub.injected = true;
        break;
    case PUB_LOSS:
        pub.injected = rl_vkdev_result(RLVK_ERROR_DEVICE_LOST) == RLVK_ERROR_DEVICE_LOST;
        break;
    default: break;
    }
}

static void RLVK_CALL publish_limits(VkPhysicalDevice phys, VkPhysicalDeviceProperties *info)
{
    const rlvk_dev *v = fast_vk.real;
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    props(phys, info);
    VkPhysicalDeviceLimits *l = &info->limits;
    l->maxCombinedClipAndCullDistances = pub.distances - (pub.test == PUB_LIMIT);
    l->maxClipDistances = pub.distances - (pub.test == PUB_CLIP);
    l->maxVertexOutputComponents = pub.vertex_limit - (pub.test == PUB_CAP);
    l->maxFragmentInputComponents = pub.input_limit - (pub.test == PUB_PS_CAP);
    l->maxStorageBufferRange = pub.range_limit - (pub.test == PUB_RANGE_LIMIT);
    l->maxPerStageDescriptorStorageBuffers = 2 - (pub.test == PUB_STORAGE);
    l->maxBoundDescriptorSets = 2 - (pub.test == PUB_SETS);
    l->maxDescriptorSetStorageBuffers = 3 - (pub.test == PUB_TOTAL);
    l->maxPerStageResources = 3 - (pub.test == PUB_RESOURCES);
    l->maxFragmentCombinedOutputResources = pub.outputs - (pub.test == PUB_COMBINED);
    l->maxFragmentOutputAttachments = pub.test != PUB_FS_OUTPUT;
    l->maxColorAttachments = pub.test != PUB_COLOR;
    l->maxFramebufferWidth = FAST_W - (pub.test == PUB_FRAME);
    l->maxImageDimension2D = l->maxViewportDimensions[0] = FAST_W;
    l->maxFramebufferHeight = l->maxViewportDimensions[1] = FAST_H;
    l->viewportBoundsRange[1] = (float)(FAST_W - (pub.test == PUB_VIEWPORT));
}

static void RLVK_CALL publish_features(VkPhysicalDevice phys, VkPhysicalDeviceFeatures *info)
{
    const rlvk_dev *v = fast_vk.real;
    PFN_vkGetPhysicalDeviceFeatures features = (PFN_vkGetPhysicalDeviceFeatures)
        v->gipa(v->instance, "vkGetPhysicalDeviceFeatures");
    features(phys, info);
    if (pub.test == PUB_ATOMICS)
        info->fragmentStoresAndAtomics = 0;
    else
        info->shaderClipDistance = 0;
}

static VkResult RLVK_CALL publish_format(VkPhysicalDevice phys, VkFormat format, VkImageType type,
                                         VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags,
                                         VkImageFormatProperties *info)
{
    const rlvk_dev *v = fast_vk.real;
    PFN_vkGetPhysicalDeviceImageFormatProperties real = (PFN_vkGetPhysicalDeviceImageFormatProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
    if (pub.test == PUB_FORMAT || format != VK_FORMAT_R8G8B8A8_UNORM || type != VK_IMAGE_TYPE_2D || flags ||
        tiling != VK_IMAGE_TILING_OPTIMAL || usage != (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkResult rc = real(phys, format, type, tiling, usage, flags, info);
    if (rc == VK_SUCCESS) {
        info->maxExtent = (VkExtent3D){ FAST_W - (pub.test == PUB_WIDTH), FAST_H, 1 };
        info->maxMipLevels = info->maxArrayLayers = 1;
        info->maxResourceSize = FAST_AREA * 4 - (pub.test == PUB_IMAGE_BYTES);
        info->sampleCounts = pub.test == PUB_SAMPLES ? 0 : VK_SAMPLE_COUNT_1_BIT;
    }
    return rc;
}

static rlvk_proc RLVK_CALL publish_resolve(rlvk_handle instance, const char *name)
{
    if (!strcmp(name, "vkGetPhysicalDeviceImageFormatProperties"))
        return (rlvk_proc)publish_format;
    if ((pub.test == PUB_FEATURE || pub.test == PUB_ATOMICS) && !strcmp(name, "vkGetPhysicalDeviceFeatures"))
        return (rlvk_proc)publish_features;
    if (!strcmp(name, "vkGetPhysicalDeviceProperties"))
        return (rlvk_proc)publish_limits;
    return fast_vk.real->gipa(instance, name);
}

static void publish_cases(fast_fixture *f, const rl_fast_pair_input *d, unsigned waves)
{
    static const struct publish_expectation {
        publish_case test;
        unsigned waits;
        const char *reason;
    } cases[] = {
        { PUB_COLD, 0, "PIX1 cold backing" },
        { PUB_PADDING, 2, "PIX1 stale version" },
        { PUB_CAP, 1, "FAST maxVertexOutputComponents" },
        { PUB_INPUT, 2, "PIX1 stale version" },
        { PUB_ALIAS, 1, "FAST input changed" },
        { PUB_REMAP, 2, "PIX1 unavailable" },
        { PUB_CANCEL, 2, "PIX1 cancelled" },
        { PUB_FRAGMENT, 2, "FAST fragment fault" },
        { PUB_COMPUTE_WAIT, 1, "FAST fence" },
        { PUB_DRAW_WAIT, 2, "FAST draw fence" },
        { PUB_OWNER, 0, "PIX1 remapped" },
        { PUB_RANGE, 0, "FAST owner inputs" },
        { PUB_EXTENT, 0, "FAST output extent" },
        { PUB_GROUP, 0, "FAST wave to group mapping" },
        { PUB_VECTORS, 0, "FAST start vectors" },
        { PUB_ACTIVE, 1, "FAST worker 1 fault" },
        { PUB_UNPROVEN, 0, "FAST owner inputs" },
        { PUB_STOPPED, 0, "FAST cancelled" },
        { PUB_EMPTY, 2, NULL },
        { PUB_LEFT, 2, NULL },
        { PUB_REVERSE, 2, NULL },
        { PUB_LOSS, 2, "PIX1 unavailable" },
        { PUB_READBACK, 2, "FAST fragment status read" }
    }, linked[] = {
        { PUB_LEFT, 2, NULL },
        { PUB_EXACT, 2, NULL },
        { PUB_CAP, 1, "FAST maxVertexOutputComponents" },
        { PUB_EVIDENCE, 0, "FAST maxVertexOutputComponents" },
        { PUB_PS_CAP, 1, "FAST maxFragmentInputComponents" },
        { PUB_SHORT, 0, "ABI" },
        { PUB_WRITER, 1, "FAST publication key" },
        { PUB_ACTIVE, 1, "FAST worker 1 fault" },
        { PUB_FRAGMENT, 2, "FAST fragment fault" },
        { PUB_STALE, 2, "PIX1 stale version" },
        { PUB_INPUT, 2, "PIX1 stale version" },
        { PUB_RANGE_LIMIT, 1, "FAST maxStorageBufferRange" },
        { PUB_STORAGE, 1, "FAST graphics descriptors" },
        { PUB_SETS, 1, "FAST graphics descriptors" },
        { PUB_TOTAL, 1, "FAST graphics descriptors" },
        { PUB_RESOURCES, 1, "FAST graphics descriptors" },
        { PUB_COMBINED, 1, "FAST fragment outputs" },
        { PUB_ATOMICS, 1, "FAST writable stages" },
        { PUB_FORMAT, 1, "FAST color format" },
        { PUB_WIDTH, 1, "FAST color extent" },
        { PUB_SAMPLES, 1, "FAST color extent" },
        { PUB_IMAGE_BYTES, 1, "FAST color extent" },
        { PUB_COLOR, 1, "FAST fragment outputs" },
        { PUB_FS_OUTPUT, 1, "FAST fragment outputs" },
        { PUB_FRAME, 1, "FAST framebuffer limits" },
        { PUB_VIEWPORT, 1, "FAST framebuffer limits" },
        { PUB_LIMIT, 1, "FAST maxCombinedClipAndCullDistances" },
        { PUB_CLIP, 1, "FAST maxClipDistances" },
        { PUB_FEATURE, 1, "FAST shaderClipDistance" },
        { PUB_LAST, 0, "provoking vertex" },
        { PUB_ID, 0, "primitive ID" },
        { PUB_LAYER, 0, "FAST layer" },
        { PUB_SAMPLE, 0, "samples" }
    }, smooth[] = { { PUB_SMOOTH, 0, "FAST smooth interpolation" } };
    bool wide = f->c.publication_abi != 1;
    bool interpolate = d->input_written != f->c.link_key[6];
    pub.vertex_limit = d->max_outputs;
    pub.input_limit = d->max_inputs;
    pub.range_limit = f->c.publication_words * 4;
    pub.outputs = d->profile == RL_FAST_PS_CATALOG ? 3 : 1;
    pub.distances = d->clip == 15 ? 4 : d->clip;
    const struct publish_expectation *plan = interpolate ? smooth : wide ? linked : cases;
    size_t total = interpolate ? 1 : wide ? sizeof linked / sizeof linked[0] : sizeof cases / sizeof cases[0];
    fast_vk.device = *fast_vk.real;
    fast_vk.device.vkCmdDispatch = fast_dispatch;
    fast_vk.device.checked_WaitForFences = publish_wait;
    fast_vk.device.vkDestroyFence = publish_destroy;
    fast_vk.device.vkCmdFillBuffer = trace_fill;
    pub.address = ps_gpu + 8 * page_bytes;
    pub.offset = 8 * page_bytes;
    pub.cancelled = &f->cancelled;
    CHECK(!rl_orbis_direct_allocate(pub.offset, pub.offset + 4 * page_bytes, 4 * page_bytes, page_bytes, 12, fast_vk.io));
    CHECK(publish_map());
    uint32_t before[RL_ORBIS_PAGE / 4], after[RL_ORBIS_PAGE / 4];
    CHECK(rl_orbis_agc_read(ps_gpu, before, sizeof before));
    for (size_t i = 0; i < total; ++i) {
        publish_case test = plan[i].test;
        if ((waves == 1 && (test == PUB_ACTIVE || test == PUB_LOSS)) || (waves == 2 && test == PUB_READBACK))
            continue;
        bool clip_limit = test == PUB_LIMIT || test == PUB_CLIP || test == PUB_FEATURE;
        if ((clip_limit && !d->clip) || ((test == PUB_WRITER || test == PUB_PS_CAP) && !d->input_count))
            continue;
        pub.test = test;
        pub.waits = 0;
        pub.injected = false;
        atomic_store(pub.cancelled, test == PUB_STOPPED);
        trace_draw.poison = test == PUB_FRAGMENT;
        for (unsigned k = 0; k < RL_ORBIS_PAGE / 4; ++k)
            pub.expected[k] = 0x76345200u + k;
        CHECK(rl_orbis_agc_write(pub.address, pub.expected, sizeof pub.expected));
        if (test == PUB_PADDING || (wide && i == 0)) {
            uint32_t old = pub.expected[0];
            pub.expected[0] ^= 1;
            CHECK(!rl_orbis_draw_publish(pub.address, (const uint8_t *)&old, (const uint8_t *)pub.expected, 4, false));
        }
        rl_ps_draw_range ranges[65];
        for (unsigned k = 0; k < f->in.count; ++k)
            ranges[k] = (rl_ps_draw_range){ f->in.span[k].addr, f->in.span[k].bytes, false };
        ranges[f->in.count] = (rl_ps_draw_range){ pub.address, PUBLISH_SIZE, true };
        rl_ps_draw_owner owner;
        CHECK(rl_ps_versions_lock());
        const char *why = rl_ps_draw_own_locked(&owner, ranges, f->in.count + 1);
        rl_ps_versions_unlock();
        CHECK(!why);
        rl_fast_output output = { .mode = RL_PS_ISOLATED_FIXTURE, .owner = &owner,
            .authored_group = test != PUB_GROUP, .authored_vectors = test != PUB_VECTORS,
            .set = { .count = 1, .format = 4, .shader_mask = 15 } };
        output.set.colors[0] = (rl_orbis_color){ .image = { pub.address, FAST_W, FAST_H, PUBLISH_PITCH * 4,
                                                          4, 0, 0, FAST_H + 1 }, .write_mask = 15 };
        if (test == PUB_UNPROVEN)
            output.mode = RL_PS_UNPROVEN;
        if (test == PUB_EXTENT)
            output.set.colors[0].image.width--;
        if (test == PUB_RANGE)
            owner.ranges[0].range.bytes += 4;
        if (test == PUB_OWNER)
            owner.ranges[f->in.count].view ^= 1;
        if (test == PUB_ACTIVE) {
            CHECK_EQ(f->rows[0].reg, 0);
            for (unsigned k = 0; k < 64; ++k)
                f->vectors[1][0].value[k] = 4;
        }
        for (unsigned k = 0; k < f->c.row_count; ++k)
            if (f->rows[k].reg == 7)
                f->vectors[0][k].value[1] = test == PUB_REVERSE ? 2 | 1 << 10 : 2 | 1 << 10 | 3 << 20;
        rl_orbis_fast_launch saved = f->match.launch;
        if (test == PUB_EMPTY) {
            for (unsigned k = 0; k < f->c.user_count; ++k) {
                unsigned reg = f->c.users[k];
                if (reg == 0 || reg == 2 || reg == 8 || reg == 9)
                    f->match.launch.user[k] = 0;
            }
            f->wave[0].vcc_hi = 0;
        }
        unsigned calls = fast_vk.calls;
        rl_fast_pair_input draw = *d;
        draw.raster.provoking_last = test == PUB_LAST;
        draw.primitive_id = test == PUB_ID;
        draw.layer = test == PUB_LAYER;
        draw.sample_shading = test == PUB_SAMPLE;
        uint32_t *writer = d->input_count > 16 ? &f->c.link_extension[0] : &f->c.link_key[3];
        if (test == PUB_SHORT)
            --f->c.publication_words;
        if (test == PUB_WRITER)
            *writer ^= 2;
        if (test == PUB_EVIDENCE)
            --draw.max_outputs;
        bool limits = clip_limit || test == PUB_EXACT || test == PUB_CAP || test == PUB_PS_CAP || test >= PUB_RANGE_LIMIT;
        fast_vk.device.gipa = limits ? publish_resolve : fast_vk.real->gipa;
        why = rl_fast_publish(&draw, &f->in, &output);
        if (test == PUB_SHORT)
            ++f->c.publication_words;
        if (test == PUB_WRITER)
            *writer ^= 2;
        f->match.launch = saved;
        f->wave[0].vcc_hi = 1;
        if (test == PUB_ACTIVE)
            memset(f->vectors[1][0].value, 0, sizeof f->vectors[1][0].value);
        if (test == PUB_COMPUTE_WAIT || test == PUB_DRAW_WAIT)
            rl_vkdev_reap();
        fprintf(stderr, "FAST publish %u/%u: %s\n", waves, (unsigned)test, why ? why : "accepted");
        if (wide && test == PUB_LEFT) {
            bool linked_accepted = !why && pub.waits == 2;
            CHECK(linked_accepted);
        }
        CHECK_EQ(pub.waits, plan[i].waits);
        CHECK_EQ(fast_vk.calls, calls + !!plan[i].waits);
        if (test == PUB_STALE || test == PUB_PADDING || test == PUB_INPUT || test == PUB_ALIAS || test == PUB_REMAP ||
            test == PUB_CANCEL || test == PUB_LOSS || test == PUB_READBACK)
            CHECK(pub.injected);
        if (wide && (test == PUB_LEFT || test == PUB_EXACT)) {
            for (unsigned y = d->clip ? FAST_H / 2 : 0; y < FAST_H; ++y) {
                for (unsigned x = 0; x < FAST_W / 2; ++x) {
                    bool red = !d->input_count || x + y >= FAST_H - 1;
                    uint32_t green = d->profile == RL_FAST_PS_AUTHORED ? 0xff00 : 0;
                    pub.expected[y * PUBLISH_PITCH + x] = 0xff000000u | green | (red ? 255 : 0);
                }
            }
        } else if (test == PUB_LEFT || test == PUB_REVERSE) {
            for (unsigned y = 0; y < FAST_H; ++y)
                for (unsigned x = 0; x < FAST_W; ++x)
                    if (test == PUB_LEFT ? x < FAST_W / 2 : x + y < FAST_H - 1)
                        pub.expected[y * PUBLISH_PITCH + x] = 0xff0000ffu;
        }
        CHECK(rl_orbis_agc_read(pub.address, after, sizeof after));
        bool intact = !memcmp(after, pub.expected, sizeof after);
        if (test == PUB_PADDING) {
            bool stale_picture_discarded = intact && same_reason(why, plan[i].reason);
            CHECK(stale_picture_discarded);
        }
        CHECK(intact && same_reason(why, plan[i].reason));
        if (wide)
            fprintf(stderr, "FAST linked ABI=%u PARAM=%u inputs=%u clip=%u flat=%u: %s\n", f->c.publication_abi,
                    f->c.link_key[2], d->input_count, d->clip, f->c.link_key[6], why ? why : "exact pixels");
        CHECK(rl_orbis_agc_read(ps_gpu, after, sizeof after) && !memcmp(before, after, sizeof before));
    }
}
