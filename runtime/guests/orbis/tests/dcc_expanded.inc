static unsigned expanded_reads, expanded_writes;
static uint8_t expanded_pixels[640 * 640 * 4];

static bool expanded_read(uint64_t address, void *dst, size_t bytes)
{
    if (address >= BASE + 65536) {
        memset(dst, 0, bytes);
        return true;
    }
    if (address != BASE + 4096 * expanded_reads || bytes != 4096)
        return false;
    expanded_reads++;
    return read_mem(address, dst, bytes);
}

static bool expanded_write(uint64_t address, const void *src, size_t bytes)
{
    if (address >= BASE + 65536) {
        uint64_t offset = address - (BASE + 65536);
        if (offset > sizeof expanded_pixels || bytes > sizeof expanded_pixels - offset)
            return false;
        memcpy(expanded_pixels + offset, src, bytes);
        return true;
    }
    if (address != BASE + 4096 * expanded_writes || bytes != 4096)
        return false;
    expanded_writes++;
    return rectangle_write(address, src, bytes);
}

TEST(pm4_gfx10_dcc_page_proof)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { WIDTH = 513, HEIGHT = 513, PITCH = 640 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = expanded_read;
    p->write = expanded_write;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = WIDTH, .height = HEIGHT,
                    .max_depth = 1, .right = 64, .bottom = 64 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color->image = (rl_orbis_attachment){ BASE + 65536, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_R_X, 0, PITCH };
    d.color->write_mask = 8;
    d.color->dcc_base = BASE;
    d.color->dcc_bytes = 4 * 4096;
    uint8_t *keys = (uint8_t *)g_mem;
    memset(keys, 255, d.color->dcc_bytes);
    expanded_reads = expanded_writes = 0;
    keys[4095] = 0x37;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "unsupported target DCC compressed key=0x37 blocks=1"));
    CHECK(strstr(p->error, "key=0xff blocks=4224"));
    CHECK_EQ(expanded_reads, 4);
    CHECK_EQ(expanded_writes, 0);
    CHECK_EQ(keys[4095], 0x37);
    keys[4095] = 255;
    keys[4 * 4096 - 1] = 0x37;
    expanded_reads = 0;
    p->error[0] = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(expanded_reads, 4);
    CHECK_EQ(expanded_writes, 4);
    for (unsigned y = 0; y < PITCH; ++y) {
        for (unsigned x = 0; x < PITCH; ++x) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, PITCH, x, y, 0, &off));
            for (unsigned c = 0; c < 4; ++c)
                CHECK_EQ(expanded_pixels[off + c], c == 3 && x < 64 && y < 64 ? 255 : 0);
        }
    }
    for (unsigned i = 0; i < 4 * 4096; ++i)
        CHECK_EQ(keys[i], i == 4 * 4096 - 1 ? 0x37 : 255);
    rl_orbis_pm4_free(p);
}
