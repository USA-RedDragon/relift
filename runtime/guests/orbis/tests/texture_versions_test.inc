#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
static unsigned texture_uploads;

static void RLVK_CALL texture_copy(VkCommandBuffer cmd, VkBuffer buffer, VkImage image, VkImageLayout layout,
                                    uint32_t count, const VkBufferImageCopy *regions)
{
    if (regions[0].imageExtent.width != 32)
        ++texture_uploads;
    count_target_upload(cmd, buffer, image, layout, count, regions);
}

static rlvk_proc RLVK_CALL texture_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCmdCopyBufferToImage"))
        return (rlvk_proc)texture_copy;
    return pipeline_device->vkGetDeviceProcAddr(device, name);
}

static bool texture_map(uint64_t io, uint64_t va, uint64_t offset, size_t bytes, unsigned prot)
{
    return rl_orbis_write(io, &va, sizeof va) &&
           !rl_orbis_direct_map2_inferred(io, bytes, prot, RL_ORBIS_MAP_FIXED, offset, RL_ORBIS_PAGE);
}

static void texture_versions(void)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { SIDE = 128, BYTES = SIDE * SIDE * 4, RO = RL_ORBIS_PROT_GPU_READ, RW = RO | RL_ORBIS_PROT_GPU_WRITE };
    const uint64_t src = UINT64_C(0x200010000), alt = src + BYTES, dst = alt + BYTES, alias = dst + BYTES;
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(io);
    for (unsigned i = 1; i <= 3; i++) {
        CHECK_EQ(rl_orbis_direct_allocate(i * BYTES, (i + 1) * BYTES, BYTES, RL_ORBIS_PAGE, 12, io), 0);
        CHECK(texture_map(io, src + (i - 1) * BYTES, i * BYTES, BYTES, RW));
    }
    static uint32_t blank[SIDE * SIDE], pixels[SIDE * SIDE];
    for (unsigned i = 0; i < SIDE * SIDE; i++)
        pixels[i] = 0xff332211;
    CHECK(!rl_orbis_draw_publish(src, (const uint8_t *)blank, (const uint8_t *)pixels, BYTES, false));
    for (unsigned i = 0; i < SIDE * SIDE; i++)
        pixels[i] = 0xff665544;
    CHECK(!rl_orbis_draw_publish(alt, (const uint8_t *)blank, (const uint8_t *)pixels, BYTES, false));
    CHECK_EQ(rl_orbis_munmap(src, BYTES), 0);
    CHECK(texture_map(io, src, BYTES, BYTES, RO));
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = texture_proc;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    p->ordered_memory = true;
    CHECK_EQ(setenv("RELIFT_ORBIS_VERSIONS", "1", 1), 0);
    p->versioned_input = rl_orbis_versions_start();
    CHECK(p->versioned_input);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_VERSIONS"), 0);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    uint32_t abi[2][36] = { { 0 } };
    rl_orbis_texture t = { .image = { src, SIDE, SIDE, 4 * SIDE, 4, 0, 0, SIDE }, .combined = true,
        .depth = 1, .mip_levels = 1, .clamp_x = 2, .clamp_y = 2, .sampled_format = VK_FORMAT_R8G8B8A8_UNORM };
    rl_orbis_draw_programs programs = { mip_diagonal_vert, mip_smooth_frag, sizeof mip_diagonal_vert,
                                        sizeof mip_smooth_frag, &device, .abi = abi, .texture = &t };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { dst, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    const uint32_t expected[] = { 0xff332211, 0xff332211, 0xff332277, 0xff332277, 0xff772233, 0xff772233,
                                  0xff332277, 0xff332277, 0xff665544, 0xff665544, 0xff665544, 0xff665544,
                                  0xff665544, 0xff665544, 0xff665588, 0xff665588, 0xff665544, 0xff665544 };
    for (unsigned step = 0; step < sizeof expected / sizeof *expected; ++step) {
        if (step == 2) {
            CHECK(texture_map(io, alias, BYTES, BYTES, RW));
            CHECK(rl_orbis_agc_write(alias, (uint8_t[]){ 0x77 }, 1));
            CHECK_EQ(rl_orbis_munmap(alias, BYTES), 0);
        } else if (step == 4 || step == 6) {
            t.remap = step == 4;
            t.selectors = 6 | (5 << 3) | (4 << 6) | (7 << 9);
        } else if (step == 8) {
            CHECK_EQ(rl_orbis_munmap(src, BYTES), 0);
            CHECK_EQ(rl_orbis_munmap(alt, BYTES), 0);
            CHECK(texture_map(io, src, 2 * BYTES, BYTES, RO));
        } else if (step == 10) {
            t.image.mode = RL_ORBIS_64KB_R_X;
        } else if (step == 12) {
            CHECK(texture_map(io, alias, 2 * BYTES, BYTES, RW));
        } else if (step == 14) {
            CHECK_EQ(rl_orbis_munmap(alias, BYTES), 0);
            CHECK_EQ(rl_orbis_munmap(src, BYTES), 0);
            CHECK(texture_map(io, src, 2 * BYTES, BYTES, RW));
            for (unsigned i = 0; i < SIDE * SIDE; i++)
                blank[i] = 0xff665588;
            CHECK(rl_orbis_agc_write(src, blank, BYTES));
            memset(blank, 0, BYTES);
            CHECK_EQ(rl_orbis_munmap(src, BYTES), 0);
            CHECK(texture_map(io, src, 2 * BYTES, BYTES, RO));
        } else if (step == 16) {
            CHECK_EQ(rl_orbis_munmap(src, BYTES), 0);
            CHECK(texture_map(io, src, 2 * BYTES, BYTES, RW));
            CHECK(texture_map(io, alt, BYTES, BYTES, RW));
            CHECK(rl_orbis_agc_write(alt, pixels, BYTES));
            rl_orbis_pm4_draw producer = d;
            t.image.mode = 0;
            producer.color[0].image = t.image;
            producer.raster.x = -64;
            producer.raster.y = 192;
            producer.raster.width = 256;
            producer.raster.height = -256;
            producer.raster.right = producer.raster.bottom = SIDE;
            t.image.address = alt;
            CHECK(rl_orbis_draw_execute(&programs, p, &k, &producer));
            t.image.address = src;
            CHECK_EQ(rl_orbis_munmap(src, BYTES), 0);
            CHECK(texture_map(io, src, 2 * BYTES, BYTES, RO));
            CHECK(rl_orbis_agc_read(src, blank, BYTES));
            CHECK_EQ(blank[0], 0xff665544);
            memset(blank, 0, BYTES);
        }
        texture_uploads = 0;
        CHECK(rl_orbis_agc_write(dst, blank, 4096));
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        uint32_t result[1024];
        CHECK(rl_orbis_agc_read(dst, result, sizeof result));
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(result[32 * y + x], inside ? expected[step] : 0);
            }
        CHECK_EQ(texture_uploads, !(step & 1) || step == 13);
    }
    rl_orbis_texture original = t;
    t.image = (rl_orbis_attachment){ src + 16384, 128, 64, 512, 4, 0, 0, 64 };
    t.extra_mips[0] = (rl_orbis_attachment){ src + 8192, 64, 32, 256, 4, 0, 0, 32 };
    t.mip_levels = 2;
    t.min_lod = t.max_lod = 1;
    for (unsigned step = 0; step < 5; step++) {
        if (step == 3) {
            CHECK(texture_map(io, alias, 2 * BYTES, BYTES, RW));
            for (unsigned i = 0; i < 2048; i++)
                pixels[i] = 0xff113355;
            CHECK(rl_orbis_agc_write(alias + 8192, pixels, 8192));
            CHECK_EQ(rl_orbis_munmap(alias, BYTES), 0);
        }
        texture_uploads = 0;
        CHECK(rl_orbis_agc_write(dst, blank, 4096));
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        uint32_t result[1024];
        CHECK(rl_orbis_agc_read(dst, result, sizeof result));
        CHECK_EQ(result[16 * 32 + 16], step < 3 ? 0xff665544 : 0xff113355);
        CHECK_EQ(texture_uploads, step < 2 || step == 3);
    }
    t = original;
    CHECK_EQ(rl_orbis_munmap(src, BYTES), 0);
    CHECK_EQ(rl_orbis_direct_release(2 * BYTES, BYTES), 0);
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "guest texture read failed"));
    rl_orbis_pm4_free(p);
    rl_orbis_versions_enable(false);
}

TEST(orbis_texture_versions)
{
    texture_versions();
}
#endif
