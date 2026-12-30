extern const uint8_t test_trig_cos[];
extern size_t ZSTD_decompress(void *, size_t, const void *, size_t);
#if defined(__APPLE__)
__asm__(".section __DATA,__const\n.balign 16\n_test_trig_cos:\n"
        ".incbin \"../guests/orbis/stage/data/cos-table.zst\"\n.text\n");
#elif defined(_WIN32)
__asm__(".section .rdata,\"dr\"\n.balign 16\ntest_trig_cos:\n"
        ".incbin \"../guests/orbis/stage/data/cos-table.zst\"\n.text\n");
#else
__asm__(".pushsection .rodata\n.balign 16\ntest_trig_cos:\n"
        ".incbin \"../guests/orbis/stage/data/cos-table.zst\"\n.popsection\n");
#endif
extern const uint8_t test_trig_sin[];
#if defined(__APPLE__)
__asm__(".section __DATA,__const\n.balign 16\n_test_trig_sin:\n"
        ".incbin \"../guests/orbis/stage/data/sin-table.zst\"\n.text\n");
#elif defined(_WIN32)
__asm__(".section .rdata,\"dr\"\n.balign 16\ntest_trig_sin:\n"
        ".incbin \"../guests/orbis/stage/data/sin-table.zst\"\n.text\n");
#else
__asm__(".pushsection .rodata\n.balign 16\ntest_trig_sin:\n"
        ".incbin \"../guests/orbis/stage/data/sin-table.zst\"\n.popsection\n");
#endif

#include "trig_frag.inc"
#include "draw_logexp.h"
#include "core.h"

static const uint32_t trig_inputs[96][3] = {
    { 0x00000000u, 0x00000000u, 0x3f800000u },
    { 0x80000000u, 0x80000000u, 0x3f800000u },
    { 0x00000001u, 0x00000000u, 0x3f800000u },
    { 0x80000001u, 0x80000000u, 0x3f800000u },
    { 0x007fffffu, 0x00000000u, 0x3f800000u },
    { 0x807fffffu, 0x80000000u, 0x3f800000u },
    { 0x00800000u, 0x01c90fd5u, 0x3f800000u },
    { 0x377fffffu, 0x38c90fd4u, 0x3f800000u },
    { 0x37800000u, 0x38c90fd5u, 0x3f800000u },
    { 0x37800001u, 0x38c90fd7u, 0x3f800000u },
    { 0x3bffffffu, 0x3d48fb37u, 0x3f7fb10eu },
    { 0x3c000000u, 0x3d48fb28u, 0x3f7fb10fu },
    { 0x3dffffffu, 0x3f3504f3u, 0x3f3504f4u },
    { 0x3e000000u, 0x3f3504f4u, 0x3f3504f3u },
    { 0x3e000001u, 0x3f3504f4u, 0x3f3504f2u },
    { 0x3e7ffffeu, 0x3f800000u, 0x34490fdcu },
    { 0x3e7fffffu, 0x3f800000u, 0x33c90fd9u },
    { 0x3e800000u, 0x3f800000u, 0x00000000u },
    { 0x3e800001u, 0x3f800000u, 0xb4490fe0u },
    { 0x3e800002u, 0x3f800000u, 0xb4c90fe0u },
    { 0x3e800003u, 0x3f800000u, 0xb516cbe8u },
    { 0xbe800000u, 0xbf800000u, 0x00000000u },
    { 0x3effffffu, 0x34490fdcu, 0xbf800000u },
    { 0x3f000000u, 0x00000000u, 0xbf800000u },
    { 0x3f000001u, 0xb4c90fe0u, 0xbf800000u },
    { 0x3f400000u, 0xbf800000u, 0x00000000u },
    { 0xbf400000u, 0x3f800000u, 0x00000000u },
    { 0x3f7fffffu, 0xb4c90fdeu, 0x3f800000u },
    { 0x3f800000u, 0x00000000u, 0x3f800000u },
    { 0x3fa00000u, 0x3f800000u, 0x00000000u },
    { 0xbfa00000u, 0xbf800000u, 0x00000000u },
    { 0x43802000u, 0x3f800000u, 0x00000000u },
    { 0x43804000u, 0x00000000u, 0xbf800000u },
    { 0x4a7fffffu, 0xbf800000u, 0x00000000u },
    { 0x4a800000u, 0x00000000u, 0x3f800000u },
    { 0x4a800001u, 0x00000000u, 0xbf800000u },
    { 0x4affffffu, 0x00000000u, 0xbf800000u },
    { 0x4b000000u, 0x00000000u, 0x3f800000u },
    { 0x7f7fffffu, 0x00000000u, 0x3f800000u },
    { 0xff7fffffu, 0x00000000u, 0x3f800000u },
    { 0x7f800000u, 0xffc00000u, 0xffc00000u },
    { 0xff800000u, 0xffc00000u, 0xffc00000u },
    { 0x7f800001u, 0x7f800001u, 0x7f800001u },
    { 0xff800123u, 0xff800123u, 0xff800123u },
    { 0x7fc00000u, 0x7fc00000u, 0x7fc00000u },
    { 0xffc3579bu, 0xffc3579bu, 0xffc3579bu },
    { 0x7fffffffu, 0x7fffffffu, 0x7fffffffu },
    { 0xffffffffu, 0xffffffffu, 0xffffffffu },
    { 0x3837373au, 0x398fe5b1u, 0x3f7fffffu },
    { 0x3e9e3fe4u, 0x3f6e9017u, 0xbeb9ba79u },
    { 0x38891af1u, 0x39d75d44u, 0x3f7ffffeu },
    { 0x3a343fc3u, 0x3b8d911eu, 0x3f7fff63u },
    { 0x3afd3ee9u, 0x3c46e4d8u, 0x3f7ffb2bu },
    { 0x3b10d322u, 0x3c637ba2u, 0x3f7ff9aeu },
    { 0x3d34ee91u, 0x3e8c4944u, 0x3f7633fcu },
    { 0x3b31681bu, 0x3c8b5404u, 0x3f7ff684u },
    { 0x383f437eu, 0x399637d2u, 0x3f7fffffu },
    { 0x3e3c9cf7u, 0x3f6a6d24u, 0x3ecdb899u },
    { 0x3b9c4590u, 0x3cf56f38u, 0x3f7fe293u },
    { 0x3a8ed520u, 0x3be05bf0u, 0x3f7ffe76u },
    { 0x38361900u, 0x398f04e4u, 0x3f7fffffu },
    { 0x3bed78f8u, 0x3d3a7237u, 0x3f7fbc11u },
    { 0x3d4d20e0u, 0x3e9e7645u, 0x3f736e3au },
    { 0x3c66285bu, 0x3db487dfu, 0x3f7f00e2u },
    { 0x3e800000u, 0x3f800000u, 0x00000000u },
    { 0x3e800001u, 0x3f800000u, 0xb4490fe0u },
    { 0x3f000000u, 0x00000000u, 0xbf800000u },
    { 0x3f000001u, 0xb4c90fe0u, 0xbf800000u },
    { 0x3f800000u, 0x00000000u, 0x3f800000u },
    { 0x3f800001u, 0x35490fe0u, 0x3f800000u },
    { 0x45000000u, 0x00000000u, 0x3f800000u },
    { 0x45400000u, 0x00000000u, 0x3f800000u },
    { 0x4a800000u, 0x00000000u, 0x3f800000u },
    { 0x4a800001u, 0x00000000u, 0xbf800000u },
    { 0x4b000000u, 0x00000000u, 0x3f800000u },
    { 0x4b000001u, 0x00000000u, 0x3f800000u },
    { 0x00000000u, 0x00000000u, 0x3f800000u },
    { 0x00000001u, 0x00000000u, 0x3f800000u },
    { 0x7f800000u, 0xffc00000u, 0xffc00000u },
    { 0x7f800001u, 0x7f800001u, 0x7f800001u },
    { 0xbe800000u, 0xbf800000u, 0x00000000u },
    { 0xbe800001u, 0xbf800000u, 0xb4490fe0u },
    { 0xbf000000u, 0x00000000u, 0xbf800000u },
    { 0xbf000001u, 0x34c90fe0u, 0xbf800000u },
    { 0xbf800000u, 0x00000000u, 0x3f800000u },
    { 0xbf800001u, 0xb5490fe0u, 0x3f800000u },
    { 0xc5000000u, 0x00000000u, 0x3f800000u },
    { 0xc5400000u, 0x00000000u, 0x3f800000u },
    { 0xca800000u, 0x00000000u, 0x3f800000u },
    { 0xca800001u, 0x00000000u, 0xbf800000u },
    { 0xcb000000u, 0x00000000u, 0x3f800000u },
    { 0xcb000001u, 0x00000000u, 0x3f800000u },
    { 0x80000000u, 0x80000000u, 0x3f800000u },
    { 0x80000001u, 0x80000000u, 0x3f800000u },
    { 0xff800000u, 0xffc00000u, 0xffc00000u },
    { 0xff800001u, 0xff800001u, 0xff800001u },
};

static unsigned trig_decodes;
static bool trig_mutate;
static size_t trig_test_decode(void *dst, size_t cap, const void *src, size_t size)
{
    ++trig_decodes;
    size_t result = ZSTD_decompress(dst, cap, src, size);
    if (result == cap && trig_mutate && src == test_trig_sin)
        ((uint32_t *)dst)[0] ^= 1u;
    return result;
}

TEST(pm4_gfx10_trig_pixels)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_draw_reset();
    const rl_orbis_trig_bank bank = { test_trig_cos, test_trig_sin, 1534194, 2957358, trig_test_decode };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    const float corners[][8] = { { -1, -1, 0, 1 }, { 3, -1, 0, 1 }, { -1, 3, 0, 1 } };
    uint32_t abi[2][36] = { { 0 } }, shadow[128] = { 0x3f800000 };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs pair = { rect_vert, trig_frag, sizeof rect_vert, sizeof trig_frag, rl_vkdev(),
                                    .abi = abi, .fragment_shadow = shadow, .logexp_abi = 3, .trig = &bank };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    d.color[0].image = (rl_orbis_attachment){ BASE + 0x8000, 32, 32, 128, 4, 0, 0, 32 };
    d.color[0].format = RL_ORBIS_RGBA8;
    d.color[0].write_mask = 15;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    uint32_t *target = g_mem + 0x8000 / 4;
    memset(target, 0x67, 4096);
    bool invalid;
    rlvk_dev tracked = *rl_vkdev();
    tracked.vkCreateBuffer = logexp_create;
    tracked.vkDestroyBuffer = logexp_destroy;
    logexp_bank *small = logexp_acquire(&tracked, NULL, &invalid);
    CHECK(small && !invalid && logexp_buffer);
    CHECK(logexp_matches(logexp_frag, sizeof logexp_frag, LOGEXP_ABI));
    uint64_t start = rl_clock_ns();
    logexp_bank *large = logexp_acquire(&tracked, &bank, &invalid);
    uint64_t elapsed = rl_clock_ns() - start;
    CHECK(large && !invalid && large != small && large->buffer.size >= TRIG_BYTES);
    CHECK_EQ(logexp_destroys, 0);
    CHECK_EQ(atomic_load(&small->refs), 1);
    CHECK_EQ(atomic_load(&large->refs), 2);
    fprintf(stderr, "SIN/COS first acquisition ns=%llu bytes=%u\n", (unsigned long long)elapsed, TRIG_BYTES);
    logexp_release(small);
    CHECK_EQ(logexp_destroys, 1);
    logexp_release(large);
    logexp_clear();
    logexp_creates = logexp_destroys = 0;
    trig_decodes = 0;
    trig_mutate = true;
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "SIN/COS table decode or checksum failed"));
    CHECK_EQ(trig_decodes, 2);
    for (unsigned i = 0; i < 1024; ++i)
        CHECK_EQ(target[i], 0x67676767);
    p->error[0] = 0;
    trig_mutate = false;
    for (unsigned pass = 0; pass < 4; ++pass) {
        memcpy(shadow, trig_inputs + (pass < 3 ? pass * 32 : 0), 32 * sizeof trig_inputs[0]);
        if (pass == 3)
            shadow[1] ^= 1u;
        memset(target, 0x67, 4096);
        bool drawn = rl_orbis_draw_execute(&pair, p, &k, &d);
        if (!drawn)
            fprintf(stderr, "SIN/COS draw failure: %s\n", p->error);
        CHECK(drawn);
        CHECK_EQ(trig_decodes, 4);
        for (unsigned i = 0; i < 1024; ++i)
            CHECK_EQ(target[i], pass == 3 && !(i % 32) ? 0xff00ff00u : 0xffffffffu);
    }
    pair.vertex = trig_vert;
    pair.vertex_bytes = sizeof trig_vert;
    pair.vertex_trig = true;
    pair.pixel = logexp_frag;
    pair.pixel_bytes = sizeof logexp_frag;
    pair.logexp_abi = 1;
    for (unsigned pass = 0; pass <= 32; ++pass) {
        memcpy(abi[0], trig_inputs + (pass % 32) * 3, 3 * sizeof trig_inputs[0]);
        if (pass == 32)
            abi[0][2] ^= 1u;
        memset(target, 0x67, 4096);
        bool drawn = rl_orbis_draw_execute(&pair, p, &k, &d);
        if (!drawn)
            fprintf(stderr, "NGG SIN/COS draw failure: %s\n", p->error);
        CHECK(drawn);
        CHECK_EQ(trig_decodes, 4);
        for (unsigned i = 0; i < 1024; ++i)
            CHECK_EQ(target[i], pass == 32 ? 0x67676767u : 0xffffffffu);
    }
    rl_orbis_draw_reset();
    rl_orbis_pm4_free(p);
}
