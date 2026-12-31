#ifndef RELIFT_ORBIS_TEST_PIXHOST_H
#define RELIFT_ORBIS_TEST_PIXHOST_H

static VkPhysicalDeviceLimits pixhost_limits(unsigned k)
{
    VkPhysicalDeviceLimits l = typed_limits;
    l.maxBoundDescriptorSets = 2;
    l.maxPerStageDescriptorSamplers = l.maxPerStageDescriptorSampledImages = k;
    l.maxDescriptorSetSamplers = l.maxDescriptorSetSampledImages = k;
    l.maxSamplerAllocationCount = k;
    l.maxPerStageDescriptorStorageBuffers = l.maxDescriptorSetStorageBuffers = 4;
    l.maxPerStageResources = k + 5;
    l.maxFragmentCombinedOutputResources = 5;
    l.maxFragmentOutputAttachments = 1;
    l.maxStorageBufferRange = k < 4 ? 212 : k * 56;
    return l;
}

static void pixhost_export(unsigned k, const rl_pix1_packed *out, const uint32_t *memory,
                           const rl_pix1_binding *bindings)
{
    const char *root = getenv("RELIFT_PIXHOST_DIR");
    if (!root)
        return;
    char dir[900], path[1024];
    int n = snprintf(dir, sizeof dir, "%s/%u", root, k);
    CHECK(n > 0 && (size_t)n < sizeof dir);
    for (unsigned j = 0; j < k; ++j)
        typed_binding(dir, j, bindings + j);
    n = snprintf(path, sizeof path, "%s/tables", dir);
    CHECK(n > 0 && (size_t)n < sizeof path);
    FILE *file = fopen(path, "wbx");
    CHECK(file);
    CHECK_EQ(fwrite(out->header, 4, out->header_words, file), out->header_words);
    CHECK_EQ(fwrite(memory, 1, out->memory_bytes, file), out->memory_bytes);
    CHECK_EQ(fwrite(out->directory, 4, out->directory_words, file), out->directory_words);
    CHECK_EQ(fwrite(&out->fault, 4, 1, file), 1);
    CHECK_EQ(fclose(file), 0);
}

static void pixhost_cube_array(desc_fixture *f)
{
    rl_ps_desc_image images[2];
    rl_ps_desc_pin pins[2];
    rl_pix1_pair pairs[] = { typed_pair(3), typed_pair(1) };
    rl_pix1_typed_use uses[] = { { view_tag(39, 3, 1), 3 }, { view_tag(39, 5, 2), 5 } };
    uint32_t classes[] = { 3, 5 }, slots[] = { 0, 1 }, kinds[] = { RL_PIX1_SAMPLE, RL_PIX1_SAMPLE };
    rl_pix1_exact_layout m = { .views = { 2, 2, uses, classes }, .exact_slots = slots,
        .sampler_kinds = kinds, .colors = 1 };
    uint32_t memory, copy = 0xa1228234;
    rl_pix1_range range = { 65536, 4, 9, &copy };
    rl_pix1_source s = { .users = { [24] = 65536, 4 << 16, 1, 1 << 12 }, .written = UINT32_MAX,
        .range_capacity = 1, .range_count = 1, .ranges = &range, .use_count = 2, .pair_count = 2,
        .pairs = pairs, .slot_capacity = 2, .max_storage_bytes = 4096 };
    for (unsigned i = 0; i < 2; ++i) {
        pairs[i].use_id = i + 1;
        pairs[i].image[0] = (DESC_TEX + i * 65536) >> 8;
        pairs[i].image[4] = i ? 1 : 5;
        CHECK(typed_prepare(f, uses[i], pairs + i, images + i, pins + i));
        memcpy(s.users + 12 * i, pairs[i].image, sizeof pairs[i].image);
        memcpy(s.users + 12 * i + 8, pairs[i].sampler, sizeof pairs[i].sampler);
    }
    VkPhysicalDeviceLimits limits = pixhost_limits(2);
    rl_pix1_context ctx = typed_ctx;
    ctx.limits = &limits;
    rl_pix1_binding bindings[2];
    rl_pix1_packed out;
    CHECK(!rl_pix1_pack_exact(&s, &m, &ctx, pins, &memory, 4, &out, bindings));
    CHECK_EQ(memory, copy);
    CHECK(bindings[0].pin == pins && bindings[1].pin == pins + 1);
    pixhost_export(2, &out, &memory, bindings);
}

TEST(orbis_pixhost_boundaries)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    pixhost_cube_array(&f);
    const unsigned sizes[] = { 1, 64, 65, 127, 128 };
    for (unsigned n = 0; n < sizeof sizes / sizeof *sizes; ++n) {
        unsigned k = sizes[n];
        rl_ps_desc_image images[129];
        rl_ps_desc_pin pins[129];
        rl_pix1_pair pairs[129];
        rl_pix1_typed_use uses[129];
        uint32_t classes[128], slots[129], kinds[129];
        for (unsigned i = 0; i <= k; ++i) {
            unsigned j = i == k ? k - 1 : i;
            uses[i] = typed_use(0);
            classes[j] = 1;
            slots[i] = j;
            kinds[i] = RL_PIX1_SAMPLE;
            pairs[i] = typed_pair(0);
            pairs[i].use_id = i + 1;
            pairs[i].image[0] = 768 - j;
            pairs[i].view += j;
            CHECK(typed_prepare(&f, uses[i], pairs + i, images + i, pins + i));
        }
        uint32_t memory[12], copy[12];
        memcpy(copy, pairs[0].image, sizeof pairs[0].image);
        memcpy(copy + 8, pairs[0].sampler, sizeof pairs[0].sampler);
        rl_pix1_range range = { 65536, sizeof copy, 7, copy };
        rl_pix1_source s = { .users = { 65536 }, .written = 3, .ranges = &range, .range_count = 1,
            .range_capacity = 1, .slot_capacity = k, .use_count = k + 1, .pair_count = k + 1,
            .pairs = pairs, .max_storage_bytes = 8192 };
        rl_pix1_exact_layout m = { .views = { k + 1, k, uses, classes }, .exact_slots = slots,
            .sampler_kinds = kinds, .colors = 1 };
        VkPhysicalDeviceLimits limits = pixhost_limits(k);
        rl_pix1_context ctx = typed_ctx;
        ctx.limits = &limits;
        rl_pix1_packed out;
        rl_pix1_binding bindings[128];
        CHECK(!rl_pix1_pack_exact(&s, &m, &ctx, pins, memory, sizeof memory, &out, bindings));
        CHECK_EQ(out.header_words, 53);
        CHECK_EQ(out.header[45], k);
        CHECK_EQ(out.memory_bytes, sizeof copy);
        CHECK(!memcmp(memory, copy, sizeof copy));
        CHECK_EQ(out.slot_count, k);
        CHECK_EQ(out.directory_words, 14 * k);
        CHECK_EQ(out.fault, 0);
        for (unsigned j = 0; j < k; ++j) {
            const uint32_t *row = out.directory + j * 14;
            CHECK_EQ(row[0], j + 1);
            CHECK_EQ(row[1], 1);
            CHECK_EQ(row[2], 768 - j);
            CHECK(!memcmp(row + 3, copy + 1, 11 * sizeof *copy));
            CHECK_EQ(out.slots[j].view, pairs[j].view);
            CHECK_EQ(out.slots[j].version, pairs[j].version);
            CHECK(bindings[j].pin == pins + j);
        }
        pixhost_export(k, &out, memory, bindings);
    }
    rl_orbis_pm4_free(f.p);
}

TEST(orbis_pixhost_mixed)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, 2 * 65536, RL_ORBIS_PROT_READ), 0);
    desc_fixture f;
    desc_init(&f);
    rl_ps_desc_image images[8];
    rl_ps_desc_pin pins[8];
    rl_pix1_pair pairs[8];
    rl_pix1_typed_use uses[8];
    uint32_t classes[] = { 1, 1, 5, 2, 3, 257, 1 };
    uint32_t slots[] = { 0, 0, 1, 2, 3, 4, 5, 6 };
    uint32_t kinds[] = { RL_PIX1_SAMPLE, RL_PIX1_SAMPLE, RL_PIX1_SAMPLE, RL_PIX1_SAMPLE,
                         RL_PIX1_SAMPLE, RL_PIX1_SAMPLE, RL_PIX1_COMPARE, RL_PIX1_FETCH };
    const unsigned shapes[] = { 0, 0, 0, 1, 2, 3, 4, 0 };
    for (unsigned i = 0; i < 8; ++i) {
        uses[i] = typed_use(shapes[i]);
        pairs[i] = typed_pair(shapes[i]);
        pairs[i].use_id = i + 1;
        if (i == 7) {
            uses[i].op = view_tag(0, 1, 1);
            pairs[i].sampler[0] = 0;
            pairs[i].view = 500;
        }
        CHECK(typed_prepare(&f, uses[i], pairs + i, images + i, pins + i));
    }
    rl_pix1_source s = { .slot_capacity = 7, .use_count = 8, .pair_count = 8,
        .pairs = pairs, .max_storage_bytes = 4096 };
    rl_pix1_exact_layout m = { .views = { 8, 7, uses, classes }, .exact_slots = slots,
        .sampler_kinds = kinds, .colors = 1 };
    VkPhysicalDeviceLimits limits = pixhost_limits(7);
    rl_pix1_context ctx = typed_ctx;
    ctx.limits = &limits;
    rl_pix1_binding bindings[7], before[7];
    rl_pix1_packed out, old;
    uint32_t memory;
    CHECK(!rl_pix1_pack_exact(&s, &m, &ctx, pins, &memory, 4, &out, bindings));
    for (unsigned j = 0; j < 7; ++j) {
        unsigned i = j ? j + 1 : 0;
        CHECK_EQ(out.directory[14 * j], i + 1);
        CHECK(bindings[j].pin == pins + i);
        CHECK_EQ(bindings[j].class_id, classes[j]);
        CHECK_EQ(bindings[j].sampler.compareEnable, j == 5);
    }
    memset(&out, 0xa5, sizeof out);
    memset(bindings, 0x5a, sizeof bindings);
    memcpy(&old, &out, sizeof old);
    memcpy(before, bindings, sizeof before);
    memory = 99;
#define PIXHOST_REFUSE(reason) do { \
        const char *why = rl_pix1_pack_exact(&s, &m, &ctx, pins, &memory, 4, &out, bindings); \
        CHECK(why && !strcmp(why, reason)); \
        CHECK(!memcmp(&out, &old, sizeof out) && !memcmp(bindings, before, sizeof before)); \
        CHECK_EQ(memory, 99); \
    } while (0)
    for (unsigned j = 0; j < 7; ++j) {
        unsigned id = classes[j];
        classes[j] = id == 1 ? 257 : 1;
        PIXHOST_REFUSE("PIX1 exact view class");
        classes[j] = id;
    }
    for (unsigned i = 0; i < 8; ++i) {
        unsigned kind = kinds[i];
        kinds[i] = kind == RL_PIX1_SAMPLE ? RL_PIX1_COMPARE : RL_PIX1_SAMPLE;
        PIXHOST_REFUSE("PIX1 exact sampler kind");
        kinds[i] = kind;
    }
    m.views.slot_views = NULL;
    PIXHOST_REFUSE("PIX1 missing view class");
    m.views.slot_views = classes;
    classes[0] = 4;
    PIXHOST_REFUSE("PIX1 missing view class");
    classes[0] = 1;
    uses[0] = (rl_pix1_typed_use){ view_tag(39, 0, 1), 0 };
    classes[0] = 0;
    PIXHOST_REFUSE("PIX1 explicit 1D owner required");
    uses[0] = typed_use(0);
    classes[0] = 1;
    slots[0] = 1;
    PIXHOST_REFUSE("PIX1 exact slot order");
    slots[0] = 0;
    pairs[1].use_id = 1;
    PIXHOST_REFUSE("PIX1 exact use ID");
    pairs[1].use_id = 2;
    images[6].texture.depth_compare = false;
    PIXHOST_REFUSE("PIX1 exact sampler kind");
    images[6].texture.depth_compare = true;
    pins[3].pair.sampler = pins[6].pair.sampler;
    PIXHOST_REFUSE("PIX1 sampler alias");
    pins[3].pair.sampler = pairs[3].view + 100;
    pairs[3].view = pins[3].pair.view = pairs[0].view;
    PIXHOST_REFUSE("PIX1 view alias");
    pairs[3].view = pins[3].pair.view = typed_pair(1).view;
    ++images[1].source.version;
    PIXHOST_REFUSE("PIX1 descriptor changed");
    --images[1].source.version;
    ++pairs[1].image[0];
    PIXHOST_REFUSE("PIX1 descriptor changed");
    --pairs[1].image[0];
    ++pins[1].pair.sampler;
    PIXHOST_REFUSE("PIX1 exact alias");
    --pins[1].pair.sampler;
    ++images[1].texture.image.width;
    PIXHOST_REFUSE("PIX1 exact alias");
    --images[1].texture.image.width;
    pairs[7].sampler[3] = 1;
    PIXHOST_REFUSE("PIX1 fetch sampler");
    pairs[7].sampler[3] = 0;
    m.views.slot_count = s.slot_capacity = 129;
    PIXHOST_REFUSE("PIX1 exact slot count");
    m.views.slot_count = s.slot_capacity = 7;
    --s.pair_count;
    PIXHOST_REFUSE("PIX1 exact use count");
    ++s.pair_count;
#define PIXHOST_LIMIT(field) do { \
        --limits.field; \
        PIXHOST_REFUSE("PIX1 " #field); \
        ++limits.field; \
    } while (0)
    PIXHOST_LIMIT(maxBoundDescriptorSets);
    PIXHOST_LIMIT(maxPerStageDescriptorSamplers);
    PIXHOST_LIMIT(maxPerStageDescriptorSampledImages);
    PIXHOST_LIMIT(maxDescriptorSetSamplers);
    PIXHOST_LIMIT(maxDescriptorSetSampledImages);
    PIXHOST_LIMIT(maxSamplerAllocationCount);
    PIXHOST_LIMIT(maxPerStageDescriptorStorageBuffers);
    PIXHOST_LIMIT(maxDescriptorSetStorageBuffers);
    PIXHOST_LIMIT(maxPerStageResources);
    PIXHOST_LIMIT(maxFragmentCombinedOutputResources);
    PIXHOST_LIMIT(maxFragmentOutputAttachments);
    PIXHOST_LIMIT(maxColorAttachments);
    PIXHOST_LIMIT(maxStorageBufferRange);
    m.other_images = UINT32_MAX;
    PIXHOST_REFUSE("PIX1 maxDescriptorSetSampledImages");
    m.other_images = 0;
    m.math_bytes = 4;
    PIXHOST_REFUSE("PIX1 maxPerStageDescriptorStorageBuffers");
#undef PIXHOST_LIMIT
#undef PIXHOST_REFUSE
    rl_orbis_pm4_free(f.p);
}

#endif
