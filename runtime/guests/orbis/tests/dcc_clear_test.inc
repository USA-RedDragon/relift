static bool dcc_cpu;

static rlvk_proc RLVK_CALL dcc_proc(rlvk_handle device, const char *name)
{
    if (dcc_cpu && !strcmp(name, "vkCmdClearColorImage"))
        return NULL;
    return target_proc(device, name);
}

static const char *dcc_delta(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    uint8_t *live = (uint8_t *)g_mem + 65536;
    if (locked || addr != BASE + 65536 || n != 65536 || memcmp(live, before, n))
        return "incorrect raw color before DCC publication";
    memcpy(live, after, n);
    return NULL;
}

TEST(pm4_gfx10_uniform_dcc_clear)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { WIDTH = 127, HEIGHT = 125, PITCH = 128, MASK = 0xcb, TILE = 65536 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_tile;
    p->write = write_tile;
    p->publish = dcc_delta;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = WIDTH, .height = HEIGHT,
                    .max_depth = 1, .right = WIDTH, .bottom = HEIGHT }, .depth = { .test = true, .compare = 1 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + TILE, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_R_X, MASK, PITCH };
    d.depth.image = (rl_orbis_attachment){ BASE + 2 * TILE, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_Z_X, MASK, PITCH };
    d.color[0].write_mask = 8;
    uint8_t *color = (uint8_t *)g_mem + TILE, *depth = color + TILE;
    memset(depth, 0x98, TILE);
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 4, PITCH, x, y, MASK, &off));
            float z = (x ^ y) & 1u ? .75f : .25f;
            memcpy(depth + off, &z, sizeof z);
        }
    }
    uint8_t before[TILE];
    memcpy(before, depth, sizeof before);
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = dcc_proc;
    programs.device = &device;
    d.raster.left = 3;
    d.raster.bottom = 115;
    d.color->blend = true;
    d.color->alpha.source = 7;
    d.color->dcc_base = BASE + 3 * TILE;
    d.color->dcc_bytes = 4096;
    uint8_t *keys = depth + TILE;
    uint8_t reference[TILE], expanded[4096];
    memset(expanded, 0x37, sizeof expanded);
    for (unsigned y = 0; y < HEIGHT; y += 8)
        for (unsigned x = 0; x < WIDTH; x += 8)
            expanded[rl_orbis_gfx10_key_offset(x, y, MASK)] = 255;
    const unsigned last = rl_orbis_gfx10_key_offset(120, 120, MASK);
    const uint8_t miss[] = { 0x40, 0x10, 0xff, 0x37 };
    for (unsigned i = 0; i < 20; i++) {
        d.color->swap_rb = !!(i & 4);
        d.color->srgb = !!(i & 8);
        unsigned key = i < 16 ? (i & 3) << 6 : 0;
        for (unsigned pass = 0; pass < (i < 16 ? 3u : 1u); pass++) {
            dcc_cpu = i < 16 && pass == 2;
            if (pass != 1)
                memset(color, 0x27, TILE);
            for (unsigned j = 0; j < sizeof expanded; j++)
                keys[j] = expanded[j] == 255 ? (uint8_t)key : 0x37;
            if (i >= 16)
                keys[last] = miss[i - 16];
            target_uploads = 0;
            if (i == 19) {
                CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
                CHECK(strstr(p->error, "unsupported target DCC compressed key=0x37 blocks=1"));
                CHECK_EQ(target_uploads, 0);
                CHECK_EQ(keys[last], 0x37);
                for (unsigned j = 0; j < TILE; j++)
                    CHECK_EQ(color[j], 0x27);
                break;
            }
            CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
            CHECK_EQ(target_uploads, i < 16 && !dcc_cpu ? 1u : 2u);
            CHECK(!memcmp(keys, expanded, sizeof expanded));
            CHECK(!memcmp(depth, before, TILE));
            if (!pass)
                memcpy(reference, color, TILE);
            else
                CHECK(!memcmp(reference, color, TILE));
            for (unsigned y = 0; y < PITCH; y++) {
                for (unsigned x = 0; x < PITCH; x++) {
                    uint64_t off;
                    CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, PITCH, x, y, MASK, &off));
                    uint32_t pixel = 0x27272727;
                    if (x < WIDTH && y < HEIGHT) {
                        pixel = (key & 128 ? 0xffffffu : 0) | (key & 64 ? 0xff000000u : 0);
                        if (x >= 3 && y < 115 && ((x ^ y) & 1))
                            pixel ^= 0xff000000u;
                        if (i >= 16 && x >= 120 && y >= 120)
                            pixel = i == 16 ? 0xff000000u : 0x27272727;
                    }
                    CHECK_EQ(g_mem[(TILE + off) / 4], pixel);
                }
            }
        }
    }
    rl_orbis_pm4_free(p);
}
