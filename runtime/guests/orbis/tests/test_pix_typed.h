#ifndef RELIFT_ORBIS_TEST_PIX_TYPED_H
#define RELIFT_ORBIS_TEST_PIX_TYPED_H

#include "pix_typed.h"

static const VkPhysicalDeviceLimits typed_limits = {
    .maxBoundDescriptorSets = 2, .maxColorAttachments = 1,
    .maxPerStageDescriptorSampledImages = 16, .maxPerStageDescriptorSamplers = 16,
    .maxDescriptorSetSampledImages = 16, .maxDescriptorSetSamplers = 16, .maxSamplerAllocationCount = 16,
    .maxPerStageDescriptorStorageBuffers = 4, .maxDescriptorSetStorageBuffers = 4,
    .maxPerStageResources = 21, .maxFragmentCombinedOutputResources = 5, .maxStorageBufferRange = 4096,
    .sampledImageColorSampleCounts = VK_SAMPLE_COUNT_1_BIT, .sampledImageDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT,
    .maxImageDimension1D = 64, .maxImageDimension2D = 64, .maxImageDimension3D = 64, .maxImageArrayLayers = 32,
};

static const rl_pix1_context typed_ctx = {
    .limits = &typed_limits, .rgba = UINT64_MAX, .depth = UINT64_MAX, .epoch = 11, .attempt = 2,
};

static const struct {
    uint32_t id, format, layout, slices, control;
    VkImageViewType type;
    unsigned layers;
} typed_cases[] = {
    { 1, 56, 0x90000fac, 0, 0x08000092, VK_IMAGE_VIEW_TYPE_2D, 1 },
    { 5, 56, 0xd0000fac, 0x00020003, 0x08000092, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 2 },
    { 2, 56, 0xa0000fac, 1, 0x08000092, VK_IMAGE_VIEW_TYPE_3D, 1 },
    { 3, 56, 0xb0500fac, 0x00060011, 0x18000012, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 12 },
    { 257, 22, 0x90000804, 0, 0x08001092, VK_IMAGE_VIEW_TYPE_2D, 1 },
    { 257, 22, 0x90000804, 0, 0x08004092, VK_IMAGE_VIEW_TYPE_2D, 1 },
};

static rl_pix1_typed_use typed_use(unsigned n)
{
    unsigned id = typed_cases[n].id;
    return (rl_pix1_typed_use){ view_tag(id == 257 ? 47 : 39, id & 255, id == 257 ? 1 : 15), id };
}

static rl_pix1_pair typed_pair(unsigned n)
{
    return (rl_pix1_pair){ .use_id = n + 1, .view = 101 + n, .version = 7,
        .image = { (DESC_TEX + 4096 * n) >> 8, typed_cases[n].format << 20, 0x80000000,
                   typed_cases[n].layout, typed_cases[n].slices }, .sampler = { typed_cases[n].control } };
}

static bool typed_prepare(desc_fixture *f, rl_pix1_typed_use use, const rl_pix1_pair *pair,
                          rl_ps_desc_image *image, rl_ps_desc_pin *pin)
{
    uint32_t *t = f->bytes.entries[0].data;
    memcpy(t, pair->image, sizeof pair->image);
    memcpy(t + 8, pair->sampler, sizeof pair->sampler);
    f->uses[0].op = use.op;
    if (!desc_prepare(f, 0))
        return false;
    *image = f->images[0];
    *pin = image->source;
    pin->image = image;
    pin->pair = (rl_ps_desc_pair){ pair->view, pair->view + 100 };
    return true;
}

/** @brief Optional same-host Vulkan ABI fixture for the private draw gate.
 * Write the three create infos (null handles and pNext) and layout.
 * No owner pin, pointer or guest data leaves the test. */
static void typed_binding(const char *dir, unsigned j, const rl_pix1_binding *b)
{
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/slot%u", dir, j);
    CHECK(n > 0 && (size_t)n < sizeof path);
    FILE *file = fopen(path, "wbx");
    CHECK(file);
    CHECK_EQ(fwrite(&b->image, sizeof b->image, 1, file), 1);
    CHECK_EQ(fwrite(&b->view, sizeof b->view, 1, file), 1);
    CHECK_EQ(fwrite(&b->sampler, sizeof b->sampler, 1, file), 1);
    CHECK_EQ(fwrite(&b->layout, sizeof b->layout, 1, file), 1);
    CHECK_EQ(fclose(file), 0);
}

static void typed_byte_fixture(desc_fixture *f)
{
    const char *dir = getenv("RELIFT_PIX_STACK_DIR");
    if (!dir)
        return;
    rl_ps_desc_image images[2];
    rl_ps_desc_pin pins[2];
    rl_pix1_typed_use uses[] = { { view_tag(39, 3, 1), 3 }, { view_tag(39, 5, 2), 5 } };
    uint32_t classes[] = { 3, 5 };
    rl_pix1_views views = { 2, 2, uses, classes };
    rl_pix1_pair pairs[] = { typed_pair(1), typed_pair(3) };
    const uint32_t copy = 0xa1228234;
    rl_pix1_range range = { 65536, 4, 9, &copy };
    rl_pix1_source s = { .users = { [24] = 65536, 4 << 16, 1, 1 << 12 }, .written = UINT32_MAX,
        .range_capacity = 1, .range_count = 1, .ranges = &range, .use_count = 2, .pair_count = 2,
        .pairs = pairs, .slot_capacity = 2, .max_storage_bytes = 4096 };
    for (unsigned i = 0; i < 2; ++i) {
        unsigned j = 1 - i;
        pairs[i].use_id = j + 1;
        pairs[i].image[0] = (DESC_TEX + j * 65536) >> 8;
        pairs[i].image[4] = j ? 1 : 5;
        CHECK(typed_prepare(f, uses[j], pairs + i, images + i, pins + i));
        memcpy(s.users + 12 * j, pairs[i].image, sizeof pairs[i].image);
        memcpy(s.users + 12 * j + 8, pairs[i].sampler, sizeof pairs[i].sampler);
    }
    rl_pix1_packed packed;
    rl_pix1_binding bindings[2];
    uint32_t memory;
    CHECK(!rl_pix1_pack_typed(&s, &views, &typed_ctx, pins, &memory, sizeof memory, &packed, bindings));
    CHECK_EQ(packed.header_words, 53);
    CHECK_EQ(packed.directory_words, 28);
    CHECK_EQ(packed.memory_bytes, sizeof memory);
    CHECK_EQ(memory, copy);
    for (unsigned j = 0; j < 2; ++j) {
        CHECK_EQ(packed.directory[14 * j], j + 1);
        CHECK(bindings[j].pin == pins + (1 - j));
        typed_binding(dir, j, bindings + j);
    }
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/tables", dir);
    CHECK(n > 0 && (size_t)n < sizeof path);
    FILE *file = fopen(path, "wbx");
    CHECK(file);
    CHECK_EQ(fwrite(packed.header, 4, packed.header_words, file), packed.header_words);
    CHECK_EQ(fwrite(&memory, 4, 1, file), 1);
    CHECK_EQ(fwrite(packed.directory, 4, packed.directory_words, file), packed.directory_words);
    CHECK_EQ(fwrite(&packed.fault, 4, 1, file), 1);
    CHECK_EQ(fclose(file), 0);
}

static void typed_export(unsigned j, const rl_pix1_binding *b)
{
    const char *dir = getenv("RELIFT_PIX_TYPED_DIR");
    if (!dir)
        return;
    typed_binding(dir, j, b);
    char path[1024];
    rl_orbis_texture shape = { .line = b->class_id == 0, .volume = b->class_id == 2,
        .array = b->class_id == 3 || b->class_id == 5, .depth_compare = b->class_id == 257 };
    uint32_t frag[192];
    size_t bytes = desc_fragment(frag, &shape, RL_PS_SAMPLE_2D_LZ, 3 + j + (j >= 4), false);
    int n = snprintf(path, sizeof path, "%s/slot%u.spv", dir, j);
    CHECK(n > 0 && (size_t)n < sizeof path);
    FILE *file = fopen(path, "wbx");
    CHECK(file);
    CHECK_EQ(fwrite(frag, bytes, 1, file), 1);
    CHECK_EQ(fclose(file), 0);
}

TEST(orbis_pix_typed_wire)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    rl_ps_desc_image images[6];
    rl_ps_desc_pin pins[6];
    rl_pix1_typed_use uses[6];
    rl_pix1_pair pairs[6];
    uint32_t classes[] = { 1, 5, 2, 3, 257, 1, 5, 2, 3, 257 };
    const unsigned order[] = { 3, 4, 2, 5, 1, 0 };
    uint32_t directory[140] = { 0 };
    for (unsigned i = 0; i < 6; ++i) {
        unsigned n = order[i];
        uses[n] = typed_use(n);
        pairs[i] = typed_pair(n);
        CHECK(typed_prepare(&f, uses[n], pairs + i, images + i, pins + i));
        uint32_t *row = directory + (n == 5 ? 9 : n) * 14;
        row[0] = n + 1;
        row[1] = 1;
        row[2] = (DESC_TEX + n * 4096) >> 8;
        row[3] = typed_cases[n].format << 20;
        row[4] = 0x80000000;
        row[5] = typed_cases[n].layout;
        row[6] = typed_cases[n].slices;
        row[10] = typed_cases[n].control;
    }
    rl_pix1_source s = { .use_count = 6, .pair_count = 6, .pairs = pairs, .slot_capacity = 10, .max_storage_bytes = 560 };
    rl_pix1_views views = { 6, 10, uses, classes };
    rl_pix1_binding bindings[12];
    rl_pix1_packed packed;
    uint32_t memory = UINT32_MAX, header[48] = { [42] = 2, 48, 1, 10 };
    CHECK(!rl_pix1_pack_typed(&s, &views, &typed_ctx, pins, &memory, 4, &packed, bindings));
    CHECK_EQ(memory, 0);
    CHECK_EQ(packed.fault, 0);
    CHECK_EQ(packed.header_words, 48);
    CHECK_EQ(packed.directory_words, 140);
    CHECK_EQ(packed.slot_count, 6);
    CHECK(!memcmp(header, packed.header, sizeof header));
    CHECK(!memcmp(directory, packed.directory, sizeof directory));
    CHECK(!rl_pix1_inert(&typed_ctx, 257, bindings + 10));
    CHECK(!rl_pix1_inert(&typed_ctx, 0, bindings + 11));
    for (unsigned j = 0; j < 12; ++j) {
        rl_pix1_binding *b = bindings + j;
        unsigned n = j == 9 ? 5 : j % 5;
        bool active = j < 5 || j == 9;
        bool depth = j == 4 || j == 9 || j == 10;
        unsigned layers = active ? typed_cases[n].layers : j == 8 ? 6 : 1;
        CHECK_EQ(b->class_id, j == 11 ? 0 : j == 10 ? 257 : classes[j]);
        CHECK_EQ(b->pin != NULL, active);
        if (j < 10) {
            CHECK_EQ(packed.slots[j].view, active ? 101 + n : 0);
            CHECK_EQ(packed.slots[j].version, active ? 7 : 0);
        }
        CHECK_EQ(b->view.viewType, j == 11 ? VK_IMAGE_VIEW_TYPE_1D : typed_cases[n].type);
        CHECK_EQ(b->image.extent.depth, j == 2 ? 2 : 1);
        CHECK_EQ(b->image.arrayLayers, layers);
        CHECK_EQ(b->view.subresourceRange.layerCount, layers);
        CHECK_EQ(b->view.subresourceRange.aspectMask, depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
        CHECK_EQ(b->view.format, depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM);
        CHECK_EQ(b->image.format, b->view.format);
        CHECK_EQ(b->sampler.compareEnable, depth);
        CHECK_EQ(b->sampler.compareOp, j == 4 ? VK_COMPARE_OP_LESS : j == 9 ? VK_COMPARE_OP_GREATER : VK_COMPARE_OP_NEVER);
        CHECK_EQ(b->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        typed_export(j, b);
    }
    CHECK_EQ(bindings[1].pin->image->texture.first_layer, 2);
    CHECK_EQ(bindings[3].pin->image->texture.first_layer, 6);
    CHECK_EQ(bindings[3].pin->image->texture.face_stride, 4096);
    VkPhysicalDeviceLimits limits = typed_limits;
    rl_pix1_context ctx = typed_ctx;
    ctx.limits = &limits;
    limits.maxPerStageDescriptorSamplers = 10;
    limits.maxStorageBufferRange = 560;
    CHECK(!rl_pix1_pack_typed(&s, &views, &ctx, pins, &memory, 4, &packed, bindings));
#define TYPED_SHORT(field) do { \
        --limits.field; \
        memory = 99; \
        const char *stop = rl_pix1_pack_typed(&s, &views, &ctx, pins, &memory, 4, &packed, bindings); \
        CHECK(stop && !strcmp(stop, "PIX1 " #field) && memory == 99); \
        ++limits.field; \
    } while (0)
    TYPED_SHORT(maxPerStageDescriptorSamplers);
    TYPED_SHORT(maxStorageBufferRange);
    TYPED_SHORT(sampledImageDepthSampleCounts);
    TYPED_SHORT(sampledImageColorSampleCounts);
#undef TYPED_SHORT
    typed_byte_fixture(&f);
    rl_orbis_pm4_free(f.p);
}

TEST(orbis_pix_typed_refusals)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    rl_ps_desc_image image;
    rl_ps_desc_pin pin;
    rl_pix1_binding b;
    rl_pix1_pair pair = typed_pair(0);
    rl_pix1_typed_use use = typed_use(0);
    CHECK(typed_prepare(&f, use, &pair, &image, &pin));
    CHECK(!rl_pix1_recipe(&typed_ctx, use, &pair, &pin, &b));
    const struct { unsigned n, index; uint32_t value; const char *why; } bad[] = {
        { 0, 6, 1u << 21, "PIX1 compression" }, { 0, 6, 1, "PIX1 metadata" },
        { 0, 5, 1u << 20, "PIX1 metadata" }, { 0, 7, 1, "PIX1 metadata" },
        { 0, 3, 0x90010fac, "PIX1 several levels" }, { 0, 5, 16, "PIX1 several levels" },
        { 0, 4, 127, "PIX1 typed layout" }, { 0, 3, 0xd0000fac, "PIX1 typed layout" },
        { 4, 1, 56u << 20, "PIX1 typed layout" }, { 4, 3, 0x90000fac, "PIX1 typed layout" },
        { 4, 8, 0x08001096, "PIX1 address mode" }, { 4, 8, 0x08009092, "PIX1 typed sampler" },
        { 0, 8, 0x08001092, "PIX1 typed sampler" }, { 0, 9, 1, "PIX1 typed sampler" },
        { 0, 9, 0xf01000, "PIX1 typed sampler" }, { 0, 11, 1, "PIX1 typed sampler" },
        { 1, 4, 0x00040003, "PIX1 slice range" }, { 1, 4, 0x00022003, "PIX1 typed layout" },
        { 2, 4, 8192, "PIX1 typed layout" }, { 2, 10, 5u << 20, "PIX1 typed sampler" },
        { 3, 4, 0x00060010, "PIX1 partial cube" }, { 3, 4, 0x00050011, "PIX1 partial cube" },
        { 3, 8, 0x08000012, "PIX1 cube sampler" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        rl_pix1_pair changed = typed_pair(bad[i].n);
        unsigned index = bad[i].index;
        if (index < 8)
            changed.image[index] = bad[i].value;
        else
            changed.sampler[index - 8] = bad[i].value;
        const char *why = rl_pix1_recipe(&typed_ctx, typed_use(bad[i].n), &changed, &pin, &b);
        CHECK(why && !strcmp(why, bad[i].why));
    }
    rl_pix1_context ctx = typed_ctx;
    ++ctx.epoch;
    const char *why = rl_pix1_recipe(&ctx, use, &pair, &pin, &b);
    CHECK(why && !strcmp(why, "PIX1 typed pin"));
    image.texture.array = true;
    why = rl_pix1_recipe(&typed_ctx, use, &pair, &pin, &b);
    CHECK(why && !strcmp(why, "PIX1 prepared view"));
    ctx = typed_ctx;
    ctx.depth &= ~VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT;
    why = rl_pix1_inert(&ctx, 257, &b);
    CHECK(why && !strcmp(why, "PIX1 format features"));
    VkPhysicalDeviceLimits small = typed_limits;
    small.maxImageArrayLayers = 5;
    ctx.limits = &small;
    why = rl_pix1_inert(&ctx, 3, &b);
    CHECK(why && !strcmp(why, "PIX1 image limits"));
    why = rl_pix1_inert(NULL, 3, &b);
    CHECK(why && !strcmp(why, "PIX1 typed input"));
    why = rl_pix1_inert(&ctx, 4, &b);
    CHECK(why && !strcmp(why, "PIX1 static class"));
    const unsigned codes[] = { 0, 1, 14, 36, 39, 71, 44, 47, 79 };
    for (unsigned i = 0; i < sizeof codes / sizeof *codes; ++i) {
        unsigned n = i >= 6 ? 4 : 0;
        use = typed_use(n);
        use.op = view_tag(codes[i], 1, 1);
        pair = typed_pair(n);
        if (i < 3)
            pair.sampler[0] = 0;
        CHECK(typed_prepare(&f, use, &pair, &image, &pin));
        CHECK(!rl_pix1_recipe(&typed_ctx, use, &pair, &pin, &b));
        if (i < 3) {
            pair.sampler[0] = 1;
            why = rl_pix1_recipe(&typed_ctx, use, &pair, &pin, &b);
            CHECK(why && !strcmp(why, "PIX1 fetch sampler"));
        }
    }
    for (unsigned i = 0; i < 8; ++i) {
        pair = typed_pair(4);
        pair.sampler[0] = 0x08000092 | (i << 12);
        use = typed_use(4);
        CHECK(typed_prepare(&f, use, &pair, &image, &pin));
        CHECK(!rl_pix1_recipe(&typed_ctx, use, &pair, &pin, &b));
        CHECK(b.sampler.compareEnable && (unsigned)b.sampler.compareOp == i);
    }
    pair = typed_pair(0);
    pair.sampler[0] = 0x92;
    pair.sampler[2] = 5u << 20;
    use = typed_use(0);
    CHECK(typed_prepare(&f, use, &pair, &image, &pin));
    CHECK(!rl_pix1_recipe(&typed_ctx, use, &pair, &pin, &b));
    CHECK_EQ(b.sampler.magFilter, VK_FILTER_LINEAR);
    ctx.rgba &= ~VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    why = rl_pix1_recipe(&ctx, use, &pair, &pin, &b);
    CHECK(why && !strcmp(why, "PIX1 format features"));
    for (unsigned i = 0; i < 3; ++i) {
        rl_pix1_typed_use line = { view_tag(i == 0 ? 0 : i == 1 ? 36 : 39, 0, 15), 0 };
        why = rl_pix1_recipe(&typed_ctx, line, &pair, &pin, &b);
        CHECK(why && !strcmp(why, "PIX1 explicit 1D owner required"));
    }
    for (unsigned i = 0; i < 2; ++i) {
        unsigned n = i ? 2 : 1;
        pair = typed_pair(n);
        pair.sampler[0] = 0x92;
        pair.sampler[2] = i ? 5u << 20 : 0x02500000;
        why = rl_pix1_recipe(&typed_ctx, typed_use(n), &pair, &pin, &b);
        CHECK(why && !strcmp(why, "PIX1 typed sampler"));
    }
    pair = typed_pair(3);
    pair.image[0] |= 1;
    memcpy(f.bytes.entries[0].data, pair.image, sizeof pair.image);
    memcpy(f.bytes.entries[0].data + 8, pair.sampler, sizeof pair.sampler);
    f.uses[0].op = typed_use(3).op;
    CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, &image));
    CHECK(strstr(f.p->error, "cube layout requires aligned"));
    f.p->error[0] = 0;
    f.bytes.entries[0].data[0] &= ~15u;
    f.bytes.entries[0].data[1] |= 1u << 30;
    CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, &image));
    CHECK(strstr(f.p->error, "cube requires square"));
    f.p->error[0] = 0;
    f.bytes.entries[0].data[1] = (2u << 30) | (56u << 20);
    f.bytes.entries[0].data[2] |= 2u << 14;
    CHECK(!rl_ps_desc_prepare(&f.plan, 0, f.p, &f.packet, &f.draw, &image));
    CHECK(strstr(f.p->error, "cube requires power-of-two"));
    rl_orbis_pm4_free(f.p);
}

TEST(orbis_pix_typed_placement)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    rl_ps_desc_image images[2];
    rl_ps_desc_pin pins[2];
    rl_pix1_typed_use uses[3] = { typed_use(0), typed_use(1), typed_use(1) };
    rl_pix1_pair pairs[2] = { typed_pair(1), typed_pair(1) };
    for (unsigned i = 0; i < 2; ++i)
        CHECK(typed_prepare(&f, uses[1], pairs + i, images + i, pins + i));
    rl_pix1_binding bindings[2];
    rl_pix1_packed packed;
    uint32_t memory = 0, classes[] = { 1, 5 };
    rl_pix1_source s = { .use_count = 3, .pair_count = 2, .pairs = pairs, .slot_capacity = 2, .max_storage_bytes = 512 };
    rl_pix1_views views = { 3, 2, uses, classes };
    CHECK(!rl_pix1_pack_typed(&s, &views, &typed_ctx, pins, &memory, 4, &packed, bindings));
    CHECK_EQ(packed.slot_count, 1);
    CHECK_EQ(packed.directory[0], 0);
    CHECK_EQ(packed.directory[14], 2);
    CHECK(!bindings[0].pin && bindings[1].pin == pins);
    const char *errors[] = { "PIX1 typed profile", "PIX1 slot classes", "PIX1 explicit 1D owner required",
        "PIX1 static class", "PIX1 typed operation", "PIX1 use ID", "PIX1 duplicate use", "PIX1 view capacity",
        "PIX1 short buffer", "PIX1 view alias" };
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; ++i) {
        views.slot_count = i == 0 ? 1 : 2;
        classes[0] = i == 1 ? 5 : 1;
        uses[0] = typed_use(0);
        if (i == 2)
            uses[0] = (rl_pix1_typed_use){ view_tag(0, 0, 15), 0 };
        if (i == 3)
            uses[0].class_id = 257;
        if (i == 4)
            uses[0].op = view_tag(32, 1, 15);
        pairs[1].use_id = i == 5 ? 0 : i == 7 ? 3 : 2;
        pins[1].pair.sampler = pins[0].pair.sampler + (i == 6);
        if (i == 9) {
            pairs[1] = typed_pair(0);
            pairs[1].view = pairs[0].view;
            CHECK(typed_prepare(&f, uses[0], pairs + 1, images + 1, pins + 1));
        }
        memory = 42;
        packed.fault = 99;
        bindings[0].class_id = 77;
        const char *why = rl_pix1_pack_typed(&s, &views, &typed_ctx, pins, &memory, i == 8 ? 3 : 4, &packed, bindings);
        CHECK(why && !strcmp(why, errors[i]));
        CHECK_EQ(memory, 42);
        CHECK_EQ(packed.fault, 99);
        CHECK_EQ(bindings[0].class_id, 77);
    }
    rl_orbis_pm4_free(f.p);
}

#endif
