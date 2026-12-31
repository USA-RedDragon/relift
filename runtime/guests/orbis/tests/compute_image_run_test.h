#include "compute.h"
#include "compute_image_run.h"
#include "vkdev.h"
#include "vkg_types.h"

void orbis_ci_test_device(const rlvk_dev *v);

#define CI_FETCH 1
#define CI_WRITE 0
static const uint32_t ci_load_code[] = {
#include "compute_image_run_spv.inc"
};
#undef CI_WRITE
#define CI_WRITE 1
static const uint32_t ci_both_code[] = {
#include "compute_image_run_spv.inc"
};
#undef CI_FETCH
#define CI_FETCH 0
static const uint32_t ci_store_code[] = {
#include "compute_image_run_spv.inc"
};
#undef CI_WRITE
#undef CI_FETCH

enum ci_case { CI_OK, CI_FAULT, CI_FORMAT, CI_WAIT, CI_CANCEL, CI_LIMIT, CI_SHORT, CI_EARLY, CI_READBACK, CI_CAPS };
static struct {
    const rlvk_dev *real;
    rlvk_dev proxy;
    enum ci_case action;
    void (*intervene)(void);
    unsigned dispatches, waits, sampled, stored, destroyed, invalidations, queries;
    bool cancelled, mismatch;
} ci_probe;

static void RLVK_CALL ci_dispatch(rlvk_handle cmd, uint32_t x, uint32_t y, uint32_t z)
{
    ++ci_probe.dispatches;
    if (x != 33 || y != 17 || z != 1)
        ci_probe.mismatch = true;
    ci_probe.real->vkCmdDispatch(cmd, x, y, z);
}

static rlvk_result RLVK_CALL ci_create(rlvk_handle dev, const rlvk_image_create_info *info,
                                        const void *alloc, rlvk_handle *out)
{
    if (info->usage == (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
        ++ci_probe.sampled;
    else if (info->usage == (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT))
        ++ci_probe.stored;
    else
        ci_probe.mismatch = true;
    if (info->format != VK_FORMAT_R32_UINT || info->extent.width != 33 || info->extent.height != 17 ||
        info->extent.depth != 1 || info->arrayLayers != 1 || info->mipLevels != 1 || info->samples != 1)
        ci_probe.mismatch = true;
    return ci_probe.real->vkCreateImage(dev, info, alloc, out);
}

static void RLVK_CALL ci_destroy(rlvk_handle dev, rlvk_handle image, const void *alloc)
{
    if (image)
        ++ci_probe.destroyed;
    ci_probe.real->vkDestroyImage(dev, image, alloc);
}

static rlvk_result RLVK_CALL ci_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                     uint32_t all, uint64_t timeout)
{
    ++ci_probe.waits;
    rlvk_result r = ci_probe.real->checked_WaitForFences(dev, n, fences, all, timeout);
    if (r == RLVK_SUCCESS && ci_probe.intervene)
        ci_probe.intervene();
    if (ci_probe.action == CI_CANCEL)
        ci_probe.cancelled = true;
    return r == RLVK_SUCCESS && ci_probe.action == CI_WAIT ? RLVK_TIMEOUT : r;
}

static bool ci_cancelled(void)
{
    return ci_probe.cancelled;
}

static void RLVK_CALL ci_format(VkPhysicalDevice phys, VkFormat format, VkFormatProperties *out)
{
    const rlvk_dev *v = ci_probe.real;
    PFN_vkGetPhysicalDeviceFormatProperties get = (PFN_vkGetPhysicalDeviceFormatProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceFormatProperties");
    get(phys, format, out);
    out->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
}

static VkResult RLVK_CALL ci_caps(VkPhysicalDevice phys, VkFormat format, VkImageType type, VkImageTiling tiling,
                                   VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *out)
{
    const rlvk_dev *v = ci_probe.real;
    PFN_vkGetPhysicalDeviceImageFormatProperties get = (PFN_vkGetPhysicalDeviceImageFormatProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceImageFormatProperties");
    ++ci_probe.queries;
    if (format != VK_FORMAT_R32_UINT || type != VK_IMAGE_TYPE_2D || tiling != VK_IMAGE_TILING_OPTIMAL || flags ||
        (usage != (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) &&
         usage != (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT)))
        ci_probe.mismatch = true;
    VkResult result = get(phys, format, type, tiling, usage, flags, out);
    if (result == VK_SUCCESS && ci_probe.action == CI_CAPS && (usage & VK_IMAGE_USAGE_STORAGE_BIT))
        out->maxExtent.width = 32;
    return result;
}

static rlvk_result RLVK_CALL ci_invalidate(rlvk_handle dev, uint32_t n, const rlvk_mapped_memory_range *ranges)
{
    if (++ci_probe.invalidations == 2)
        return RLVK_ERROR_OUT_OF_HOST_MEMORY;
    return ci_probe.real->vkInvalidateMappedMemoryRanges(dev, n, ranges);
}

static rlvk_proc RLVK_CALL ci_resolve(rlvk_handle instance, const char *name)
{
    if (ci_probe.action == CI_FORMAT && !strcmp(name, "vkGetPhysicalDeviceFormatProperties"))
        return (rlvk_proc)ci_format;
    if (!strcmp(name, "vkGetPhysicalDeviceImageFormatProperties"))
        return (rlvk_proc)ci_caps;
    return ci_probe.real->gipa(instance, name);
}

static uint64_t ci_clock(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t)) {
        ci_probe.mismatch = true;
        return 0;
    }
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + t.tv_nsec;
}

static bool ci_pixel(const rl_orbis_gfx10_level *l, unsigned x, unsigned y, uint64_t *offset)
{
    bool ok = l->view.mode == RL_ORBIS_64KB_R_X ?
        rl_orbis_gfx10_offset(l->view.mode, 4, l->pitch / 4, x, y, l->view.pipe_bank_xor, offset) :
        rl_orbis_gfx10_4kb_s_2d_offset(4, l->pitch / 4, x, y, offset);
    return ok && *offset <= l->slice_stride - 4;
}

static void ci_trial(bool load, bool store, bool reverse, enum ci_case action, const char *stop, unsigned sample)
{
    static uint8_t original[2][65536], snapshot[2][65536], expected[65536], after[65536];
    rl_ci_plan p = ci_plan();
    p.user[0] = (uint32_t)(ci_table >> 8);
    if (reverse) {
        uint32_t temp[8];
        memcpy(temp, p.user, sizeof temp);
        memcpy(p.user, p.user + 8, sizeof temp);
        memcpy(p.user + 8, temp, sizeof temp);
    }
    if (!load)
        p.sites[0] = p.sites[1];
    p.count = (unsigned)load + store;
    rl_ci_witness w;
    CHECK(rl_ps_versions_lock());
    const char *why = rl_ci_check_locked(&p, &w);
    rl_ps_versions_unlock();
    CHECK(!why);
    memset(original, 0xa5, sizeof original);
    memset(expected, 0xa5, sizeof expected);
    for (unsigned y = 0; y < 17; ++y) {
        for (unsigned x = 0; x < 33; ++x) {
            uint32_t value = w.input[16] + y * 33 + x;
            uint64_t offset;
            if (load) {
                CHECK(ci_pixel(&w.level[0], x, y, &offset));
                uint32_t source = value ^ (action == CI_FAULT && x == 32 && y == 16);
                memcpy(original[0] + offset, &source, 4);
            }
            if (store && !(x & 1)) {
                CHECK(ci_pixel(&w.level[1], x, y, &offset));
                memcpy(expected + offset, &value, 4);
            }
        }
    }
    for (unsigned i = 0; i < 2; ++i)
        if (w.level[i].slice_stride)
            CHECK(rl_orbis_agc_write(w.level[i].view.address, original[i], w.level[i].slice_stride));
    CHECK(rl_ps_versions_lock());
    why = rl_ci_check_locked(&p, &w);
    bool copied = !why;
    for (unsigned i = 0; copied && i < 2; ++i)
        if (w.level[i].slice_stride)
            copied = rl_orbis_compute_view_read_locked(w.level[i].view.address, snapshot[i], w.level[i].slice_stride);
    rl_ps_versions_unlock();
    CHECK(copied);
    memset(&ci_probe, 0, sizeof ci_probe);
    ci_probe.real = rl_vkdev();
    CHECK(ci_probe.real);
    ci_probe.proxy = *ci_probe.real;
    ci_probe.proxy.vkCmdDispatch = ci_dispatch;
    ci_probe.proxy.vkCreateImage = ci_create;
    ci_probe.proxy.vkDestroyImage = ci_destroy;
    ci_probe.proxy.checked_WaitForFences = ci_wait;
    ci_probe.proxy.gipa = ci_resolve;
    if (action == CI_READBACK) {
        for (unsigned i = 0; i < ci_probe.proxy.mem.memoryTypeCount; ++i)
            ci_probe.proxy.mem.memoryTypes[i].propertyFlags &= ~RLVK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        ci_probe.proxy.vkInvalidateMappedMemoryRanges = ci_invalidate;
    }
    ci_probe.action = action;
    ci_probe.cancelled = action == CI_EARLY;
    rl_ci_request request = {
        .witness = &w, .grid = { 33, 17, 1 }, .local_size = 1,
        .spv = !load ? ci_store_code : store ? ci_both_code : ci_load_code,
        .spv_bytes = !load ? sizeof ci_store_code : store ? sizeof ci_both_code : sizeof ci_load_code,
        .input_words = w.input_words, .sampled = load, .storage = store,
        .snapshot = { load ? snapshot[0] : NULL, store ? snapshot[1] : NULL },
        .bytes = { w.level[0].slice_stride, w.level[1].slice_stride },
        .cancelled = ci_cancelled, .cpu_ns = ci_clock
    };
    if (action == CI_LIMIT)
        request.grid[0] = 0;
    if (action == CI_SHORT)
        --request.bytes[1];
    rl_ci_result result;
    orbis_ci_test_device(&ci_probe.proxy);
    why = rl_ci_run(&request, &result);
    orbis_ci_test_device(NULL);
    if (!same_reason(why, stop))
        fprintf(stderr, "CI execution: expected %s got %s\n", stop ? stop : "success", why ? why : "success");
    CHECK(same_reason(why, stop));
    unsigned submitted = action == CI_OK || action == CI_FAULT || action == CI_WAIT || action == CI_CANCEL ||
                         action == CI_READBACK;
    CHECK_EQ(ci_probe.dispatches, submitted);
    CHECK_EQ(ci_probe.waits, submitted);
    CHECK(!ci_probe.mismatch);
    if (action == CI_WAIT) {
        CHECK_EQ(ci_probe.destroyed, 0);
        rl_vkdev_reap();
    }
    CHECK_EQ(ci_probe.destroyed, ci_probe.sampled + ci_probe.stored);
    if (action == CI_READBACK)
        CHECK_EQ(ci_probe.invalidations, 2);
    if (submitted) {
        CHECK_EQ(ci_probe.queries, p.count);
        CHECK_EQ(ci_probe.sampled, load);
        CHECK_EQ(ci_probe.stored, store);
    }
    if (stop || !store) {
        CHECK(!result.bytes);
        CHECK_EQ(result.size, 0);
    } else {
        CHECK(result.bytes && result.bytes != snapshot[1]);
        CHECK_EQ(result.size, w.level[1].slice_stride);
        bool exact_padded_bytes = !memcmp(result.bytes, expected, result.size);
        free(result.bytes);
        CHECK(exact_padded_bytes);
        if (load && sample)
            fprintf(stderr, "CI_RUN %u %u %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
                    reverse, sample, result.gather, result.upload, result.wait, result.scatter);
    }
    CHECK(rl_ps_versions_lock());
    bool unchanged = !rl_ci_recheck_locked(&w);
    for (unsigned i = 0; unchanged && i < 2; ++i) {
        size_t size = w.level[i].slice_stride;
        if (size)
            unchanged = !memcmp(original[i], snapshot[i], size) &&
                rl_orbis_compute_view_read_locked(w.level[i].view.address, after, size) && !memcmp(after, original[i], size);
    }
    rl_ps_versions_unlock();
    CHECK(unchanged);
}

TEST(orbis_ci_private_bytes)
{
    CHECK(ci_setup());
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    fprintf(stderr, "CI_DEVICE %s\n", rl_vkdev()->name);
    for (unsigned mode = 0; mode < 2; ++mode) {
        ci_trial(true, false, mode, CI_OK, NULL, 0);
        ci_trial(false, true, mode, CI_OK, NULL, 0);
        for (unsigned i = 0; i <= 8; ++i)
            ci_trial(true, true, mode, CI_OK, NULL, i);
    }
}

TEST(orbis_ci_private_rollback)
{
    CHECK(ci_setup());
    CHECK(rl_orbis_compute_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    ci_trial(true, true, false, CI_FORMAT, "image_storage_format", 0);
    ci_trial(true, true, false, CI_LIMIT, "image_limits", 0);
    ci_trial(true, true, false, CI_CAPS, "image_limits", 0);
    ci_trial(true, true, false, CI_READBACK, "image_readback", 0);
    ci_trial(true, true, false, CI_SHORT, "image_snapshot", 0);
    ci_trial(true, true, false, CI_EARLY, "image_cancelled", 0);
    ci_trial(true, true, false, CI_FAULT, "image_witness_mismatch", 0);
    ci_trial(true, true, false, CI_CANCEL, "image_cancelled", 0);
    ci_trial(true, true, false, CI_WAIT, "image_fence", 0);
    ci_trial(true, true, false, CI_OK, NULL, 0);
}
