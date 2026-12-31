/** @brief Count only the queries made by draw setup and execution, not core profiling. */
static void (*caps_load)(rlvk_dev *);
static rlvk_gipa_fn caps_next;
static PFN_vkGetPhysicalDeviceProperties caps_properties;
static PFN_vkGetPhysicalDeviceFormatProperties caps_format;
static unsigned caps_resolves, caps_reads, caps_rgba, caps_srgb;
static bool caps_active;
static unsigned caps_fault;

static void RLVK_CALL caps_get(VkPhysicalDevice phys, VkPhysicalDeviceProperties *out)
{
    caps_reads++;
    caps_properties(phys, out);
    if (caps_fault == 3)
        out->limits.maxFramebufferWidth = 1;
}

static void RLVK_CALL caps_get_format(VkPhysicalDevice phys, VkFormat fmt, VkFormatProperties *out)
{
    caps_rgba += fmt == VK_FORMAT_R8G8B8A8_UNORM;
    caps_srgb += fmt == VK_FORMAT_R8G8B8A8_SRGB;
    caps_format(phys, fmt, out);
    if (caps_fault == 4 || fmt == VK_FORMAT_R8G8B8A8_SRGB)
        out->optimalTilingFeatures = 0;
}

static rlvk_proc RLVK_CALL caps_gipa(rlvk_handle instance, const char *name)
{
    if (caps_active && !strcmp(name, "vkGetPhysicalDeviceProperties")) {
        caps_resolves++;
        return caps_fault == 1 ? NULL : (rlvk_proc)caps_get;
    }
    if (caps_active && !strcmp(name, "vkGetPhysicalDeviceFormatProperties")) {
        caps_resolves++;
        return caps_fault == 2 ? NULL : (rlvk_proc)caps_get_format;
    }
    return caps_next(instance, name);
}

static void caps_observe(rlvk_dev *v)
{
    caps_next = v->gipa;
    caps_properties = (PFN_vkGetPhysicalDeviceProperties)caps_next(v->instance, "vkGetPhysicalDeviceProperties");
    caps_format = (PFN_vkGetPhysicalDeviceFormatProperties)caps_next(v->instance, "vkGetPhysicalDeviceFormatProperties");
    if (caps_properties && caps_format)
        v->gipa = caps_gipa;
    caps_active = true;
    caps_load(v);
    caps_active = false;
}

static bool caps_hook(void *user, rl_vkdev_build *b)
{
    (void)user;
    caps_load = b->load_extra;
    b->load_extra = caps_observe;
    return caps_load != NULL;
}

TEST(pm4_draw_device_caps)
{
    CHECK(rl_orbis_draw_require());
    rl_vkdev_require("draw capability observer", RLVK_API_VERSION_1_1, RLVK_QUEUE_GRAPHICS_BIT, caps_hook, NULL);
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK(rl_vkdev()->gipa == caps_gipa);
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    p->read = read_tile;
    p->write = write_tile;
    p->publish = merge_tile;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 128, .height = 128,
                    .max_depth = 1, .right = 128, .bottom = 128 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 };
    d.color[0].write_mask = 8;
    uint32_t *tile = g_mem + 16384;
    memset(tile, 0, 65536);
    tile[0] = 13;
    tile[1] = 37;
    tile[2] = 7;
    caps_active = true;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(tile[2], 0xff000007);
    d.color[0].blend = true;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(tile[2], 7);
    CHECK(caps_reads == 1 && caps_rgba == 1);
    d.color[0].srgb = true;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "CB_COLOR0 lacks Vulkan color attachment support"));
    CHECK_EQ(caps_srgb, 1);
    CHECK_EQ(caps_resolves, 2);
    d.color[0].srgb = false;
    rlvk_dev other = *rl_vkdev();
    programs.device = &other;
    const char *errors[] = {
        "Vulkan missing vkGetPhysicalDeviceProperties", "Vulkan missing vkGetPhysicalDeviceFormatProperties",
        "unsupported framebuffer or viewport exceeds Vulkan device limits", "CB_COLOR0 lacks Vulkan color attachment support",
    };
    for (unsigned i = 0; i < 4; i++) {
        caps_fault = i + 1;
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(strstr(p->error, errors[i]));
        CHECK_EQ(tile[2], 7);
    }
    caps_active = false;
    caps_fault = 0;
    rl_orbis_pm4_free(p);
}
