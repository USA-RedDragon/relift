static VkPhysicalDeviceLimits fast_budget;
static bool fast_no_int64;

static void RLVK_CALL fast_properties(VkPhysicalDevice phys, VkPhysicalDeviceProperties2 *info)
{
    const rlvk_dev *v = fast_vk.real;
    PFN_vkGetPhysicalDeviceProperties2 real = (PFN_vkGetPhysicalDeviceProperties2)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties2");
    real(phys, info);
    info->properties.limits = fast_budget;
}

static void RLVK_CALL fast_features(VkPhysicalDevice phys, VkPhysicalDeviceFeatures *info)
{
    const rlvk_dev *v = fast_vk.real;
    PFN_vkGetPhysicalDeviceFeatures real = (PFN_vkGetPhysicalDeviceFeatures)
        v->gipa(v->instance, "vkGetPhysicalDeviceFeatures");
    real(phys, info);
    if (fast_no_int64)
        info->shaderInt64 = 0;
}

static rlvk_proc RLVK_CALL fast_budget_resolve(rlvk_handle instance, const char *name)
{
    if (!strcmp(name, "vkGetPhysicalDeviceProperties2"))
        return (rlvk_proc)fast_properties;
    if (!strcmp(name, "vkGetPhysicalDeviceFeatures"))
        return (rlvk_proc)fast_features;
    return fast_vk.real->gipa(instance, name);
}

TEST(orbis_fast_device_limits)
{
    CHECK(fast_init());
    const rlvk_dev *v = fast_vk.real;
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    VkPhysicalDeviceProperties info;
    props((VkPhysicalDevice)(uintptr_t)v->phys, &info);
    fast_vk.device.gipa = fast_budget_resolve;
    for (unsigned version = 3; version <= 4; ++version) {
        fast_fixture f = { 0 };
        CHECK(fast_load(&f, version));
        unsigned waves = f.match.variant->waves, buffers = f.bank ? 5 : 4;
        fast_budget = info.limits;
        VkPhysicalDeviceLimits *l = &fast_budget;
        const struct {
            uint32_t *limit, exact;
            const char *stop;
        } cases[] = {
            { &l->maxComputeWorkGroupCount[0], 1, "FAST maxComputeWorkGroupCount" },
            { &l->maxComputeWorkGroupCount[1], 1, "FAST maxComputeWorkGroupCount" },
            { &l->maxComputeWorkGroupCount[2], 1, "FAST maxComputeWorkGroupCount" },
            { &l->maxComputeWorkGroupSize[0], waves, "FAST maxComputeWorkGroupSize" },
            { &l->maxComputeWorkGroupSize[1], 1, "FAST maxComputeWorkGroupSize" },
            { &l->maxComputeWorkGroupSize[2], 1, "FAST maxComputeWorkGroupSize" },
            { &l->maxComputeWorkGroupInvocations, waves, "FAST maxComputeWorkGroupInvocations" },
            { &l->maxComputeSharedMemorySize, 512, "FAST maxComputeSharedMemorySize" },
            { &l->maxDrawIndirectCount, 1, "FAST maxDrawIndirectCount" },
            { &l->maxDrawIndexedIndexValue, waves * 64 - 1, "FAST maxDrawIndexedIndexValue" },
            { &l->maxBoundDescriptorSets, f.bank ? 2u : 1u, "FAST maxBoundDescriptorSets" },
            { &l->maxPerStageResources, buffers, "FAST maxPerStageResources" },
            { &l->maxPerStageDescriptorStorageBuffers, buffers, "FAST maxPerStageDescriptorStorageBuffers" },
            { &l->maxDescriptorSetStorageBuffers, buffers, "FAST maxDescriptorSetStorageBuffers" },
            { &l->maxStorageBufferRange, f.bank ? (uint32_t)f.in.bank.count * 4 : f.c.scratch_words * 4,
              "FAST maxStorageBufferRange" }
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            CHECK(*cases[i].limit >= cases[i].exact);
            *cases[i].limit = cases[i].exact - 1;
            CHECK(fast_stop(&f, cases[i].stop, 0));
            *cases[i].limit = cases[i].exact;
        }
        fast_no_int64 = true;
        CHECK(fast_stop(&f, "FAST shaderInt64", 0));
        fast_no_int64 = false;
        rl_fast_token token;
        CHECK(!rl_fast_run(&f.match, &f.in, &token));
        CHECK(token.data && token.words == f.c.publication_words);
        fprintf(stderr, "FAST limits waves=%u buffers=%u exact and one short\n", waves, buffers);
        free(token.data);
        free(f.program);
        free(f.bank);
    }
    fast_finish();
}
