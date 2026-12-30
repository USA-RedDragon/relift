enum { BATCH_BASE = 0x1000000 };
static _Thread_local bool texture_owner;
static unsigned texture_reads, texture_fallbacks;
static bool fail_texture;

static bool batch_texture_read(uint64_t address, void *dst, size_t size)
{
    if (!texture_owner)
        return false;
    if (address < BATCH_BASE)
        return read_mem(address, dst, size);
    if (size != 65536) {
        texture_fallbacks++;
        return false;
    }
    if (address != BATCH_BASE + texture_reads * 65536 || (++texture_reads == 36 && fail_texture))
        return false;
    memset(dst, (int)texture_reads, size);
    return true;
}

static void texture_sequence(bool lose, bool batches)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = target_proc;
    device.vkDestroyImage = drop_target_image;
    target_uploads = target_drops = 0;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    p->publish = merge_tile;
    uint32_t abi[2][36] = { { 0 } };
    rl_orbis_texture t = { .image = { BASE + 65536, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 },
        .combined = true, .depth = 1, .sampled_format = VK_FORMAT_R8G8B8A8_UNORM, .clamp_x = 2, .clamp_y = 2 };
    rl_orbis_draw_programs programs = { mip_diagonal_vert, mip_smooth_frag, sizeof mip_diagonal_vert,
        sizeof mip_smooth_frag, &device, .abi = abi, .texture = &t };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 },
        .color[0] = { .image = { BASE, 32, 32, 128, 4, 0, 0, 32 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    memset(g_mem, 0, sizeof g_mem);
    uint32_t *tile = g_mem + 16384;
    tile[0] = 0xff112233;
    const unsigned center = 16 * 32 + 16;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[center], tile[0]);
    CHECK_EQ(target_uploads, 2);
    if (batches) {
        rl_orbis_texture samples[2];
        memcpy(&samples[0], &t, sizeof t);
        t.image = (rl_orbis_attachment){ BATCH_BASE, 1024, 1024, 4096, 4, RL_ORBIS_64KB_R_X, 0, 1024 };
        memcpy(&samples[1], &t, sizeof t);
        programs.texture = samples;
        programs.texture_count = 2;
        programs.fragment_shadow = (uint32_t[128]){ 0 };
        p->read = batch_texture_read;
        texture_owner = fail_texture = true;
        texture_reads = texture_fallbacks = 0;
        CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(strstr(p->error, "guest texture read failed"));
        CHECK(p->read == batch_texture_read);
        CHECK_EQ(texture_reads, 36);
        CHECK_EQ(texture_fallbacks, 1);
        CHECK_EQ(target_uploads, 2);
        CHECK_EQ(target_drops, 2);
        p->error[0] = 0;
        programs.texture = &t;
        programs.texture_count = 0;
        programs.fragment_shadow = NULL;
        fail_texture = false;
        for (unsigned i = 0; i < 2; i++) {
            texture_reads = 0;
            g_mem[center] = 0;
            CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
            CHECK(p->read == batch_texture_read);
            CHECK_EQ(texture_reads, 64);
            CHECK_EQ(texture_fallbacks, 1);
            CHECK_EQ(g_mem[center], 0x01010101);
            CHECK_EQ(target_uploads, 4 + i);
        }
        texture_owner = false;
        rl_orbis_pm4_free(p);
        CHECK_EQ(target_drops, target_uploads);
        return;
    }
    if (lose) {
        device.checked_WaitForFences = lose_pipeline_fence;
        CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(strstr(p->error, "vkWaitForFences failed"));
        CHECK(rl_vkdev_lost());
        rl_orbis_pm4_free(p);
        CHECK_EQ(target_drops, 1);
        rl_vkdev_reap();
        CHECK_EQ(target_drops, 3);
        return;
    }
    g_mem[center] = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[center], tile[0]);
    CHECK_EQ(target_uploads, 3);
    tile[0] = 0xff445566;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[center], tile[0]);
    CHECK_EQ(target_uploads, 5);
    t.remap = true;
    t.selectors = 6 | (5 << 3) | (4 << 6) | (7 << 9);
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[center], 0xff665544);
    CHECK_EQ(target_uploads, 7);
    t.remap = false;
    t.dcc_base = BASE + 131072;
    memset(g_mem + 32768, 0xff, 4096);
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[center], tile[0]);
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(target_uploads, 10);
    g_mem[32768] = 0xffffff40;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[center], 0xff000000);
    CHECK_EQ(target_uploads, 12);
    rl_orbis_texture linear = { .image = d.color[0].image, .combined = true, .depth = 1,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM, .clamp_x = 2, .clamp_y = 2 };
    programs.texture = &linear;
    d.color[0].image.address = BASE + 4096;
    abi[0][0] = 0x3f800000;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[1024 + center], 0xff000000);
    programs.texture = &t;
    d.color[0].image.address = BASE;
    abi[0][0] = 0;
    t.dcc_base = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[center], tile[0]);
    programs.texture = &linear;
    d.color[0].image.address = BASE + 4096;
    abi[0][0] = 0x3f800000;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(g_mem[1024 + center], tile[0]);
    unsigned uploads = target_uploads;
    for (unsigned i = 1; i <= 16; i++) {
        linear.max_lod = (float)i;
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(g_mem[1024 + center], tile[0]);
    }
    linear.max_lod = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(target_uploads, uploads + 34);
    CHECK_EQ(target_drops + 16, target_uploads);
    rl_orbis_pm4_free(p);
    CHECK_EQ(target_drops, target_uploads);
}

TEST(pm4_gfx10_resident_texture)
{
    texture_sequence(false, false);
}

TEST(pm4_gfx10_resident_texture_loss)
{
    texture_sequence(true, false);
}
TEST(pm4_gfx10_resident_texture_batches)
{
    texture_sequence(false, true);
}
