/** @file resident_format_test.inc
 * @brief Match cold draws after each publication, including an edit outside the scissor. */
static const uint32_t resident_float[] = {
    0x07230203,0x00010000,0,12,0,
    0x20011,1,0x3000e,0,1,0x6000f,4,10,0x6e69616d,0,6,0x30010,10,7,
    0x40047,6,30,0,0x20013,1,0x30021,2,1,0x30016,3,32,0x40017,4,3,4,
    0x40020,5,3,4,0x4003b,5,6,3,0x4002b,3,7,0,0x4002b,3,8,0x3f800000,
    0x7002c,4,9,8,7,7,8,0x50036,1,10,0,2,0x200f8,11,0x3003e,6,9,0x100fd,0x10038
};
static const uint32_t resident_uint[] = {
    0x07230203,0x00010000,0,12,0,
    0x20011,1,0x3000e,0,1,0x6000f,4,10,0x6e69616d,0,6,0x30010,10,7,
    0x40047,6,30,0,0x20013,1,0x30021,2,1,0x40015,3,32,0,0x40017,4,3,4,
    0x40020,5,3,4,0x4003b,5,6,3,0x4002b,3,7,0,0x4002b,3,8,1,
    0x7002c,4,9,8,7,7,8,0x50036,1,10,0,2,0x200f8,11,0x3003e,6,9,0x100fd,0x10038
};
static const uint32_t resident_sint[] = {
    0x07230203,0x00010000,0,12,0,
    0x20011,1,0x3000e,0,1,0x6000f,4,10,0x6e69616d,0,6,0x30010,10,7,
    0x40047,6,30,0,0x20013,1,0x30021,2,1,0x40015,3,32,1,0x40017,4,3,4,
    0x40020,5,3,4,0x4003b,5,6,3,0x4002b,3,7,0,0x4002b,3,8,1,
    0x7002c,4,9,8,7,7,8,0x50036,1,10,0,2,0x200f8,11,0x3003e,6,9,0x100fd,0x10038
};

TEST(pm4_gfx10_resident_formats)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    CHECK(submit_setup());
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    p->ordered_memory = true;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs;
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 61, .height = 49,
                    .max_depth = 1, .right = 49, .bottom = 49 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = target_proc;
    static const struct { unsigned format, bytes, mask, type; } cases[] = {
        { RL_ORBIS_R8, 1, 1, 0 }, { RL_ORBIS_RG8, 2, 3, 0 }, { RL_ORBIS_A8, 1, 8, 0 },
        { RL_ORBIS_RG16F, 4, 3, 0 }, { RL_ORBIS_RG16_UINT, 4, 3, 1 }, { RL_ORBIS_R32F, 4, 1, 0 },
        { RL_ORBIS_RG32F, 8, 3, 0 }, { RL_ORBIS_RA32F, 8, 9, 0 }, { RL_ORBIS_RGBA16F, 8, 15, 0 },
        { RL_ORBIS_RGBA16_UNORM, 8, 15, 0 }, { RL_ORBIS_RGBA16_SNORM, 8, 15, 0 },
        { RL_ORBIS_RGBA16_UINT, 8, 15, 1 }, { RL_ORBIS_RGBA16_SINT, 8, 15, 2 }, { RL_ORBIS_RGBA8, 4, 15, 0 },
        { RL_ORBIS_RGBA32F, 16, 15, 0 },
    };
    static uint8_t cold[4][65536];
    static uint8_t live[65536];
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        unsigned bytes = cases[i].bytes, type = cases[i].type;
        const uint32_t *frag = type == 1 ? resident_uint : type == 2 ? resident_sint : resident_float;
        programs = (rl_orbis_draw_programs){ rect_vert, frag, sizeof rect_vert,
            type ? sizeof resident_uint : sizeof resident_float, &device, .abi = abi };
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ bytes == 16 ? 9 : 4 }, 1));
        for (unsigned tiled = 0; tiled < 2; tiled++) {
            unsigned rows = bytes == 1 ? 256 : bytes >= 8 ? 64 : 128;
            d.color[0] = (rl_orbis_color){ .image = { submit_target, 61, 49, tiled ? 65536 / rows : 1024, bytes,
                tiled ? RL_ORBIS_64KB_R_X : 0, 0, tiled ? rows : 49 }, .format = cases[i].format, .write_mask = cases[i].mask };
            for (unsigned warm = 0; warm < 2; warm++) {
                target_uploads = 0;
                memset(live, 0x35, 65536);
                CHECK(rl_orbis_write(submit_target, live, sizeof live));
                for (unsigned step = 0; step < 4; step++) {
                    d.raster.left = step & 1 ? 24 : 0;
                    d.raster.right = d.raster.left + 21;
                    if (step == 2)
                        CHECK(rl_orbis_write(submit_target + (tiled ? 65535 : 48 * 1024 + 60 * bytes), &(uint8_t){ 7 }, 1));
                    if ((!warm || !step) && p->draw_spare) {
                        p->free_spare(p->draw_spare);
                        p->draw_spare = NULL;
                        p->published_color = false;
                    }
                    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
                    CHECK(rl_orbis_read(submit_target, live, sizeof live));
                    CHECK(live[0] != 0x35);
                    if (!warm)
                        memcpy(cold[step], live, 65536);
                    else
                        CHECK(!memcmp(cold[step], live, 65536));
                }
                if (warm)
                    CHECK_EQ(target_uploads, 2);
                else
                    CHECK_EQ(target_uploads, 4);
            }
        }
    }
    rl_orbis_pm4_free(p);
}
