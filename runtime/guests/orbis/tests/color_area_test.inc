/** @file color_area_test.inc
 * @brief Check transfer coordinates, full tile payload, raw edits and clear keys. */
static VkBufferImageCopy area_copy;

static void RLVK_CALL area_readback(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkBuffer buffer,
                                    uint32_t count, const VkBufferImageCopy *regions)
{
    PFN_vkCmdCopyImageToBuffer copy = (PFN_vkCmdCopyImageToBuffer)(uintptr_t)
        pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkCmdCopyImageToBuffer");
    if (count == 1)
        area_copy = regions[0];
    copy(cmd, image, layout, buffer, count, regions);
}

static void *RLVK_CALL area_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCmdCopyImageToBuffer"))
        return (void *)(uintptr_t)area_readback;
    return target_proc(device, name);
}

static const char *area_publish(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    if (locked || addr < BASE + 65536 || addr > BASE + 3 * 65536 || n != 65536 ||
        memcmp((uint8_t *)g_mem + (addr - BASE), before, n) || !rectangle_write(addr, after, n))
        return "unexpected color tile";
    return NULL;
}

TEST(pm4_gfx10_color_area)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    p->read = read_tile;
    p->write = write_tile;
    p->publish = area_publish;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 384, .height = 128,
                    .max_depth = 1, .right = 128, .bottom = 128 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 384, 128, 1536, 4, RL_ORBIS_64KB_R_X, 0, 128 };
    d.color[0].format = RL_ORBIS_RGBA8;
    d.color[0].write_mask = 8;
    d.color[0].dcc_base = BASE + 262144;
    d.color[0].dcc_bytes = 4096;
    uint8_t *keys = (uint8_t *)(g_mem + 65536);
    memset(keys, 0xff, 4096);
    uint32_t *tiles = g_mem + 16384;
    static uint32_t expected[384 * 128];
    for (unsigned i = 0; i < 384 * 128; i++)
        expected[i] = tiles[i] = 0x24123456u + i;
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = area_proc;
    programs.device = &device;
    target_uploads = 0;
    static const unsigned cases[][4] = {
        { 7, 128, 0, 128 }, { 128, 129, 128, 128 }, { 255, 257, 128, 256 }, { 127, 129, 0, 256 },
        { 256, 384, 256, 128 }, { 7, 9, 0, 128 }, { 256, 265, 0, 384 }, { 128, 136, 128, 128 },
        { 0, 384, 0, 384 }, { 256, 257, 256, 128 }, { 7, 9, 0, 128 },
        { 127, 129, 0, 256 }, { 255, 257, 128, 256 }, { 128, 129, 128, 128 }, { 0, 384, 0, 384 }
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        d.raster.left = cases[i][0];
        d.raster.right = cases[i][1];
        d.raster.top = 7;
        d.raster.bottom = 9;
        d.color[0].blend = i == 3;
        if (i == 12)
            expected[0] = tiles[0] = 0x51efbecd;
        if (i == 5)
            expected[32768] = tiles[32768] = 0xabcdef01;
        if (i == 6)
            keys[0] = 0;
        area_copy = (VkBufferImageCopy){ 0 };
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        for (unsigned y = 0; y < 128; y++) {
            for (unsigned x = 0; x < 384; x++) {
                uint64_t off;
                CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 384, x, y, 0, &off));
                if (i == 6 && x < 8 && y < 8)
                    expected[off / 4] = 0;
                if (x >= d.raster.left && x < d.raster.right && y >= 7 && y < 9)
                    expected[off / 4] = (expected[off / 4] & 0xffffff) | (i == 3 ? 0 : 0xff000000u);
            }
        }
        CHECK(!memcmp(tiles, expected, sizeof expected));
        CHECK_EQ(keys[0], 0xff);
        CHECK_EQ(area_copy.imageExtent.width, cases[i][3]);
        CHECK_EQ(area_copy.imageOffset.x, cases[i][2]);
        CHECK_EQ(area_copy.bufferOffset, cases[i][2] * 4);
        CHECK_EQ(area_copy.bufferRowLength, 384);
        CHECK_EQ(area_copy.imageExtent.height, 128);
    }
    CHECK_EQ(target_uploads, 4);
    rl_orbis_pm4_free(p);
}
