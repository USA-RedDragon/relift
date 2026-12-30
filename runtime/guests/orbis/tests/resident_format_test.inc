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

static const uint32_t resident_mrt[] = {
    0x07230203,0x00010000,0,19,0,
    0x20011,1,0x3000e,0,1,0xd000f,4,10,0x6e69616d,0,6,12,13,14,15,16,17,18,0x30010,10,7,
    0x40047,6,30,0,0x40047,12,30,1,0x40047,13,30,2,
    0x40047,14,30,3,0x40047,15,30,4,0x40047,16,30,5,
    0x40047,17,30,6,0x40047,18,30,7,0x20013,1,0x30021,2,1,0x30016,3,32,0x40017,4,3,4,
    0x40020,5,3,4,0x4003b,5,6,3,0x4003b,5,12,3,0x4003b,5,13,3,
    0x4003b,5,14,3,0x4003b,5,15,3,0x4003b,5,16,3,
    0x4003b,5,17,3,0x4003b,5,18,3,0x4002b,3,7,0,0x4002b,3,8,0x3f800000,
    0x7002c,4,9,8,7,7,8,0x50036,1,10,0,2,0x200f8,11,0x3003e,6,9,0x3003e,12,9,0x3003e,13,9,
    0x3003e,14,9,0x3003e,15,9,0x3003e,16,9,
    0x3003e,17,9,0x3003e,18,9,0x100fd,0x10038
};

TEST(pm4_gfx10_resident_mrt)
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
    rl_orbis_draw_programs programs = { rect_vert, resident_mrt, sizeof rect_vert, sizeof resident_mrt, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 32, .height = 32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 0x44444444 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = target_proc;
    programs.device = &device;
    for (unsigned i = 0; i < 8; i++)
        d.color[i] = (rl_orbis_color){ .image = { BASE + 65536 + i * 8192, 32, 32, 256, i & 1 ? 8 : 4, 0, 0, 32 },
            .format = i & 1 ? RL_ORBIS_RGBA16F : RL_ORBIS_RGBA8, .write_mask = 15 };
    static uint8_t cold[4][65536];
    uint8_t *live = (uint8_t *)g_mem + 65536;
    for (unsigned warm = 0; warm < 2; warm++) {
        memset(live, 0x35, 65536);
        target_uploads = 0;
        for (unsigned step = 0; step < 4; step++) {
            if (step == 2)
                live[5 * 8192 + 31 * 256] ^= 1;
            if (step == 1 || step == 3) {
                rl_orbis_color tmp = d.color[0];
                d.color[0] = d.color[2];
                d.color[2] = tmp;
            }
            if ((!warm || !step) && p->draw_spare) {
                p->free_spare(p->draw_spare);
                p->draw_spare = NULL;
                p->published_color = false;
            }
            d.raster.bottom = step + 1;
            CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
            for (unsigned i = 0; i < 8; i++)
                CHECK(live[i * 8192 + step * 256] != 0x35);
            if (!warm)
                memcpy(cold[step], live, 65536);
            else
                CHECK(!memcmp(cold[step], live, 65536));
        }
        if (warm)
            CHECK_EQ(target_uploads, 9);
        else
            CHECK_EQ(target_uploads, 32);
    }
    d.color[1].image.address = d.color[0].image.address;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "overlapping color targets"));
    CHECK(!memcmp(cold[3], live, 65536));
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_resident_depth)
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
    rl_orbis_draw_programs programs = { rect_vert, resident_float, sizeof rect_vert, sizeof resident_float, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 32, .height = 32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = target_proc;
    programs.device = &device;
    enum { START = 0x1000000, TILE = 65536, N = TILE * 4 };
    CHECK_EQ(rl_orbis_map_fixed(START, N, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA00A, (uint32_t[]){ 0, 0 }, 2));
    static uint8_t cold[6][N], live[N];
    d.color[0] = (rl_orbis_color){ .image = { START, 32, 32, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 }, .write_mask = 15 };
    for (unsigned mode = 0; mode < 3; mode++) {
        bool zs = mode == 2;
        d.depth = (rl_orbis_depth){ .test = true, .compare = 7,
            .image = { START + TILE, 32, 32, zs ? 512 : 256, mode ? 4 : 2, zs ? RL_ORBIS_64KB_Z_X : 0, 0, zs ? 128 : 32 } };
        if (zs) {
            d.depth.stencil_test = d.depth.htile_zs = true;
            d.depth.stencil = (rl_orbis_attachment){ START + 2 * TILE, 32, 32, 256, 1, RL_ORBIS_64KB_Z_X, 0, 256 };
            d.depth.htile = (rl_orbis_attachment){ START + 3 * TILE, 0, 0, 32768, 0, 0, 0, 1 };
        }
        for (unsigned warm = 0; warm < 2; warm++) {
            target_uploads = 0;
            memset(live, 0x35, N);
            for (unsigned i = 3 * TILE; i < N; i += 4)
                memcpy(live + i, &(uint32_t){ 0xfffff3ff }, 4);
            CHECK(rl_orbis_write(START, live, N));
            for (unsigned step = 0; step < 6; step++) {
                d.depth.write = step != 3;
                d.depth.stencil_write = zs && d.depth.write;
                d.depth.front = d.depth.back = (rl_orbis_stencil_face){ .compare = 7, .mask = 255,
                    .write_mask = d.depth.stencil_write ? 255 : 0, .pass = 3, .reference = 17 };
                d.raster.bottom = step + 1;
                if (step == 2)
                    CHECK(rl_orbis_write(START + (zs ? 3 * TILE - 1 : TILE + 31 * 256), &(uint8_t){ 9 }, 1));
                if (zs && step == 4)
                    CHECK(rl_orbis_write(START + 3 * TILE, &(uint32_t){ 0xf0 }, 4));
                if ((!warm || !step) && p->draw_spare) {
                    p->free_spare(p->draw_spare);
                    p->draw_spare = NULL;
                    p->published_color = false;
                }
                CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
                CHECK(rl_orbis_read(START, live, N));
                CHECK(live[TILE] != 0x35);
                if (zs)
                    CHECK_EQ(live[2 * TILE], 17);
                if (!warm)
                    memcpy(cold[step], live, N);
                else
                    CHECK(!memcmp(cold[step], live, N));
            }
            if (warm)
                CHECK_EQ(target_uploads, zs ? 5 : 3);
            else
                CHECK_EQ(target_uploads, 12);
        }
    }
    CHECK(rl_orbis_write(START + 3 * TILE, &(uint32_t){ 1 }, 4));
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "unsupported HTILE ZMASK"));
    CHECK(rl_orbis_read(START, live, N));
    CHECK(!memcmp(cold[5], live, 3 * TILE));
    rl_orbis_pm4_free(p);
}

#include "resident_budget.h"

TEST(pm4_gfx10_resident_budget)
{
    enum { MIB = 1024 * 1024 };
    rlvk_memory_properties m = { .memoryHeapCount = 3, .memoryHeaps = {
        { 16ull * 1024 * MIB, 0 }, { 2ull * 1024 * MIB, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT },
        { 4ull * 1024 * MIB, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT } } };
    rl_orbis_target_budget b = rl_orbis_target_limits(&m, 16384, false);
    size_t pixels = 3840 * 2160, padded = 3840 * 2176;
    size_t hdr = pixels * 16 + padded * 8;
    size_t ds = pixels * 10 + padded * 4 + 3840 * 2304;
    CHECK(b.host >= 4 * hdr + ds);
    CHECK(b.device >= padded * 40);
    CHECK(b.item >= padded * 16);
    CHECK_EQ(b.host, 1024u * MIB);
    CHECK_EQ(b.device, 512u * MIB);
    b = rl_orbis_target_limits(&m, 8192, true);
    CHECK_EQ(b.host, 512u * MIB);
    CHECK_EQ(b.device, 256u * MIB);
    m.memoryHeapCount = 2;
    b = rl_orbis_target_limits(&m, 32768, false);
    CHECK_EQ(b.device, 256u * MIB);
    m.memoryHeapCount = 1;
    b = rl_orbis_target_limits(&m, 0, true);
    CHECK_EQ(b.host, 192u * MIB);
    CHECK_EQ(b.device, 64u * MIB);
    CHECK_EQ(b.item, 64u * MIB);
}
