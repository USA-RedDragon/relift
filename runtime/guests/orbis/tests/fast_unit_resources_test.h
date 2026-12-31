/** @file fast_unit_resources_test.h
 * @brief Include after the authored unit and store pins. No worker-two dispatch. */
#include "fast_unit_resources.h"

static bool ul_stop(const char *actual, const char *expected)
{
    if (actual && !strcmp(actual, expected))
        return true;
    fprintf(stderr, "unit limits expected %s, got %s\n", expected, actual ? actual : "accepted");
    return false;
}

TEST(orbis_fast_unit_extents)
{
    rl_fast_inputs in = { .count = 1, .span = { { 0, 64 } } };
    rl_fast_bindings one, two;
    const rl_fast_variant *v = store_build.candidate.variants;
    CHECK(!rl_fast_unit_sizes(&store_build, v, &in, &one));
    CHECK(!rl_fast_unit_sizes(&store_build, v + 1, &in, &two));
    CHECK(one.bytes[3] == 33088 && one.bytes[0] == 1904 && two.bytes[0] == 3616);
    CHECK(one.bytes[1] == 64 && two.bytes[1] == 64 && one.bytes[2] == 3652 && two.bytes[2] == 3652);
    CHECK(one.count == 4 && two.count == 4);
    CHECK(one.max_index == 2 && two.max_index == 2);
    VkPhysicalDeviceLimits l = { .maxComputeWorkGroupCount = { 1, 1, 1 },
        .maxComputeWorkGroupSize = { 2, 1, 1 }, .maxComputeWorkGroupInvocations = 2,
        .maxDrawIndirectCount = 1, .maxDrawIndexedIndexValue = 2, .maxBoundDescriptorSets = 1,
        .maxPerStageResources = 4, .maxPerStageDescriptorStorageBuffers = 4,
        .maxDescriptorSetStorageBuffers = 4, .maxStorageBufferRange = one.bytes[3] };
    VkPhysicalDeviceFloatControlsProperties fp = { .shaderSignedZeroInfNanPreserveFloat32 = 1,
        .shaderRoundingModeRTEFloat32 = 1, .shaderDenormFlushToZeroFloat32 = 1 };
    CHECK(!rl_fast_compute_limits(&one, v, true, &l, &fp));
    CHECK(ul_stop(rl_fast_compute_limits(&one, v + 1, true, &l, &fp), "FAST resource variant"));
    ++one.count;
    CHECK(ul_stop(rl_fast_compute_limits(&one, v, true, &l, &fp), "FAST binding count"));
    --one.count;
    CHECK(rl_orbis_compute_require());
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    const rlvk_dev *dev = rl_vkdev();
    CHECK(dev && strstr(dev->name, "llvmpipe"));
    CHECK(!rl_fast_compute_support(dev, &one, v, true));
    CHECK(!rl_fast_compute_support(dev, &two, v + 1, true));
    fprintf(stderr, "UNITLIMITS_DEVICE %s: both store variants, no dispatch\n", dev->name);
    bool short_scratch = ul_stop(rl_fast_compute_limits(&two, v + 1, true, &l, &fp), "FAST maxStorageBufferRange");
    CHECK(short_scratch);
    CHECK(two.bytes[3] == one.bytes[3] + 64 * 9 * 4);
    l.maxStorageBufferRange = two.bytes[3];
    CHECK(!rl_fast_compute_limits(&two, v + 1, true, &l, &fp));
    struct { uint32_t *value; const char *why; } cases[] = {
        { &l.maxComputeWorkGroupCount[0], "FAST maxComputeWorkGroupCount" },
        { &l.maxComputeWorkGroupCount[1], "FAST maxComputeWorkGroupCount" },
        { &l.maxComputeWorkGroupCount[2], "FAST maxComputeWorkGroupCount" },
        { &l.maxComputeWorkGroupSize[0], "FAST maxComputeWorkGroupSize" },
        { &l.maxComputeWorkGroupSize[1], "FAST maxComputeWorkGroupSize" },
        { &l.maxComputeWorkGroupSize[2], "FAST maxComputeWorkGroupSize" },
        { &l.maxComputeWorkGroupInvocations, "FAST maxComputeWorkGroupInvocations" },
        { &l.maxDrawIndirectCount, "FAST maxDrawIndirectCount" },
        { &l.maxDrawIndexedIndexValue, "FAST maxDrawIndexedIndexValue" },
        { &l.maxBoundDescriptorSets, "FAST maxBoundDescriptorSets" },
        { &l.maxPerStageResources, "FAST maxPerStageResources" },
        { &l.maxPerStageDescriptorStorageBuffers, "FAST maxPerStageDescriptorStorageBuffers" },
        { &l.maxDescriptorSetStorageBuffers, "FAST maxDescriptorSetStorageBuffers" },
        { &l.maxStorageBufferRange, "FAST maxStorageBufferRange" }
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        --*cases[i].value;
        CHECK(ul_stop(rl_fast_compute_limits(&two, v + 1, true, &l, &fp), cases[i].why));
        ++*cases[i].value;
    }
    v = unit_build.candidate.variants;
    CHECK(!rl_fast_unit_sizes(&unit_build, v, &in, &one));
    CHECK(!rl_fast_unit_sizes(&unit_build, v + 1, &in, &two));
    CHECK(one.bytes[0] == 1640 && two.bytes[0] == 3088 && one.bytes[2] == 901 * 4);
    CHECK(one.bytes[3] == 7696 * 4 && two.bytes[3] == one.bytes[3]);
    rl_fast_unit_pin pin = unit_build;
    rl_fast_candidate *c = &pin.candidate;
    v = c->variants;
    c->math_required = true;
    CHECK(ul_stop(rl_fast_unit_sizes(&pin, v, &in, &one), "FAST unit missing math table"));
    CHECK(!one.count && !one.bytes[3]);
    c->math_abi = 3;
    in.bank = c->reader;
    CHECK(ul_stop(rl_fast_unit_sizes(&pin, v, &in, &one), "FAST unit unsupported math table"));
    in.bank = (rl_fast_words){ 0 };
    pin = unit_build;
    c->rsrc1 ^= 1u << 23;
    CHECK(ul_stop(rl_fast_unit_sizes(&pin, v, &in, &one), "FAST unit float mode"));
    pin = unit_build;
    c->scratch_words = UINT32_MAX;
    CHECK(ul_stop(rl_fast_unit_sizes(&pin, v, &in, &one), "FAST scratch size"));
    pin = unit_build;
    c->publication_words = UINT32_MAX;
    CHECK(ul_stop(rl_fast_unit_sizes(&pin, v, &in, &one), "FAST publication size"));
    pin = unit_build;
    ++c->variants[0].entry.words;
    CHECK(ul_stop(rl_fast_unit_sizes(&pin, v, &in, &one), "FAST entry layout"));
    pin = unit_build;
    in.span[0].bytes = 65;
    CHECK(ul_stop(rl_fast_unit_sizes(&pin, v, &in, &one), "FAST span"));
}
TEST(orbis_fast_unit_float_controls)
{
    rl_fast_variant v = unit_build.candidate.variants[0];
    const uint32_t *p = v.compute.data;
    size_t words = v.compute.count, at = 5;
    while (at < words && (p[at] & 65535) != 15)
        at += p[at] >> 16;
    CHECK(at + 2 < words);
    uint32_t entry = p[at + 2];
    uint32_t controls[] = { 0x20011, 4466, 0x20011, 4467, 0x20011, 4465,
        0x40010, entry, 4461, 32, 0x40010, entry, 4462, 32, 0x40010, entry, 4460, 32 };
    size_t extra = sizeof controls / sizeof *controls;
    uint32_t *copy = malloc((words + extra) * sizeof *copy);
    CHECK(copy);
    memcpy(copy, p, 5 * sizeof *copy);
    memcpy(copy + 5, controls, sizeof controls);
    size_t written = 5 + extra;
    for (size_t i = 5; i < words;) {
        unsigned op = p[i] & 65535, n = p[i] >> 16;
        CHECK(n && n <= words - i);
        if (!(op == 17 && n == 2 && p[i + 1] >= 4464 && p[i + 1] <= 4467) &&
            !(op == 16 && n == 4 && p[i + 2] >= 4459 && p[i + 2] <= 4462)) {
            memcpy(copy + written, p + i, n * sizeof *copy);
            written += n;
        }
        i += n;
    }
    v.compute = (rl_fast_words){ copy, written };
    VkPhysicalDeviceFloatControlsProperties fp = { .shaderSignedZeroInfNanPreserveFloat32 = 1,
        .shaderRoundingModeRTEFloat32 = 1, .shaderDenormFlushToZeroFloat32 = 1 };
    CHECK(!rl_fast_reflect(&v, 4, true, &fp));
    fp.shaderRoundingModeRTEFloat32 = 0;
    CHECK(ul_stop(rl_fast_reflect(&v, 4, true, &fp), "FAST shaderRoundingModeRTEFloat32"));
    fp.shaderRoundingModeRTEFloat32 = 1;
    fp.shaderSignedZeroInfNanPreserveFloat32 = 0;
    CHECK(ul_stop(rl_fast_reflect(&v, 4, true, &fp), "FAST shaderSignedZeroInfNanPreserveFloat32"));
    fp.shaderSignedZeroInfNanPreserveFloat32 = 1;
    fp.shaderDenormFlushToZeroFloat32 = 0;
    CHECK(ul_stop(rl_fast_reflect(&v, 4, true, &fp), "FAST shaderDenormFlushToZeroFloat32"));
    fp.shaderDenormFlushToZeroFloat32 = 1;
    copy[5 + 9] = 64;
    CHECK(ul_stop(rl_fast_reflect(&v, 4, true, &fp), "FAST unit float controls"));
    copy[5 + 9] = 32;
    ++copy[5 + 7];
    CHECK(ul_stop(rl_fast_reflect(&v, 4, true, &fp), "FAST unit float controls"));
    copy[5 + 1] = 12;
    CHECK(ul_stop(rl_fast_reflect(&v, 4, true, &fp), "FAST unit Int64Atomics"));
    free(copy);
}

TEST(orbis_fast_unit_raster_budget)
{
    rl_fast_candidate c = unit_build.candidate;
    rl_fast_pair pair = { .candidate = &c, .variant = c.variants, .reader = c.reader,
        .width = 7, .height = 5, .profile = RL_FAST_PS_CATALOG };
    uint8_t seed[7 * 5 * 4] = { 1 };
    rl_fast_target t = { seed, sizeof seed, true, true };
    rl_fast_picture_sizes picture;
    CHECK(!rl_fast_unit_picture(&pair, &t, &picture));
    CHECK(picture.reader == 901 * 4 && picture.target == sizeof seed && picture.abi == 144 && picture.dummy == 4);
    c.reader.count = SIZE_MAX;
    pair.reader = c.reader;
    CHECK(ul_stop(rl_fast_unit_picture(&pair, &t, &picture), "FAST unit reader extent"));
    pair.reader = c.reader = unit_build.candidate.reader;
    --t.bytes;
    CHECK(ul_stop(rl_fast_unit_picture(&pair, &t, &picture), "FAST target seed"));
    ++t.bytes;
    pair.width = pair.height = UINT32_MAX;
    CHECK(ul_stop(rl_fast_unit_picture(&pair, &t, &picture), "FAST unit target overflow"));
    pair.width = 7;
    pair.height = 5;
    pair.count = 1;
    c.link_key[5] = c.link_key[2] = 1;
    c.publication_abi = 2;
    c.publication_words = 1422;
    CHECK(!rl_fast_unit_picture(&pair, &t, &picture));
    CHECK(picture.reader == 1422 * 4);
    VkPhysicalDeviceLimits l = { .maxVertexOutputComponents = 8, .maxFragmentInputComponents = 4,
        .maxBoundDescriptorSets = 2, .maxPerStageDescriptorStorageBuffers = 2, .maxDescriptorSetStorageBuffers = 3,
        .maxPerStageResources = 3, .maxStorageBufferRange = picture.reader, .maxColorAttachments = 1,
        .maxFragmentOutputAttachments = 1, .maxFragmentCombinedOutputResources = 3,
        .maxFramebufferWidth = 7, .maxFramebufferHeight = 5, .maxImageDimension2D = 7,
        .maxViewportDimensions = { 7, 5 }, .viewportBoundsRange = { -7, 7 } };
    CHECK(!rl_fast_raster_limits(&pair, picture.reader, &l));
    struct { uint32_t *value; const char *why; } cases[] = {
        { &l.maxVertexOutputComponents, "FAST maxVertexOutputComponents" },
        { &l.maxFragmentInputComponents, "FAST maxFragmentInputComponents" },
        { &l.maxBoundDescriptorSets, "FAST graphics descriptors" },
        { &l.maxPerStageDescriptorStorageBuffers, "FAST graphics descriptors" },
        { &l.maxDescriptorSetStorageBuffers, "FAST graphics descriptors" },
        { &l.maxPerStageResources, "FAST graphics descriptors" },
        { &l.maxStorageBufferRange, "FAST maxStorageBufferRange" },
        { &l.maxColorAttachments, "FAST fragment outputs" },
        { &l.maxFragmentOutputAttachments, "FAST fragment outputs" },
        { &l.maxFragmentCombinedOutputResources, "FAST fragment outputs" },
        { &l.maxFramebufferWidth, "FAST framebuffer limits" },
        { &l.maxFramebufferHeight, "FAST framebuffer limits" },
        { &l.maxViewportDimensions[0], "FAST framebuffer limits" },
        { &l.maxViewportDimensions[1], "FAST framebuffer limits" },
        { &l.maxImageDimension2D, "FAST framebuffer limits" }
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        --*cases[i].value;
        CHECK(ul_stop(rl_fast_raster_limits(&pair, picture.reader, &l), cases[i].why));
        ++*cases[i].value;
    }
    l.viewportBoundsRange[1] = 6;
    CHECK(ul_stop(rl_fast_raster_limits(&pair, picture.reader, &l), "FAST framebuffer limits"));
}
