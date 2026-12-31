#include "ps_spans.h"
#include "runner.h"
#include "surface_gfx10.h"
#include "unchanged.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
#include "draw.h"
#include "vkdev.h"
#include "rectangle.vert.inc"
#include "blend.frag.inc"
#include <pthread.h>
#include <string.h>

enum { PAD = 6 * 65536, W = 131, H = 129, TIGHT = W * H * 4 };
static const uint64_t linear = UINT64_C(0x200010000), tiled = UINT64_C(0x200100000);
static const uint32_t rights = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
static uint8_t expected[PAD], actual[PAD], pixels[TIGHT], rows[40], pitch[96];

static bool map_span(uint64_t io, uint64_t va, uint64_t offset, size_t bytes, uint32_t prot)
{
    return rl_orbis_write(io, &va, sizeof va) &&
           !rl_orbis_direct_map2_inferred(io, bytes, prot, RL_ORBIS_MAP_FIXED, offset, RL_ORBIS_PAGE);
}

static uint64_t setup(rl_ps_colors *set)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    if (!io || rl_orbis_direct_allocate(65536, 2 * PAD + 65536, 2 * PAD, 65536, 12, io) ||
        !map_span(io, linear, 65536, RL_ORBIS_PAGE, rights) || !map_span(io, tiled, 65536 + PAD, PAD, rights))
        return 0;
    rl_orbis_versions_enable(true);
    *set = (rl_ps_colors){ .count = 2, .format = 0x44, .shader_mask = 0xff };
    set->colors[0] = (rl_orbis_color){ .image = { linear, 5, 2, 32, 4, 0, 0, 3 }, .write_mask = 15 };
    set->colors[1] = (rl_orbis_color){ .image = { tiled, W, H, 384 * 4, 4, RL_ORBIS_64KB_R_X, 0xc5, 256 }, .write_mask = 15 };
    memset(expected, 0x71, sizeof expected);
    memset(pitch, 0x35, sizeof pitch);
    memset(rows, 0x35, sizeof rows);
    memset(pixels, 0x71, sizeof pixels);
    if (!rl_orbis_agc_write(linear, pitch, sizeof pitch) || !rl_orbis_agc_write(tiled, expected, sizeof expected))
        return 0;
    return io;
}

static bool intact(void)
{
    return rl_orbis_agc_read(linear, actual, sizeof pitch) && !memcmp(actual, pitch, sizeof pitch) &&
           rl_orbis_agc_read(tiled, actual, sizeof expected) && !memcmp(actual, expected, sizeof expected);
}

static bool collect(rl_ps_spans *s)
{
    return !rl_ps_spans_collect(s, 1, pixels, sizeof pixels) && !rl_ps_spans_collect(s, 0, rows, sizeof rows);
}

static void *invalidate_second(void *unused)
{
    (void)unused;
    return rl_orbis_agc_write(tiled, expected, 1) ? NULL : expected;
}

TEST(orbis_ps_spans_second)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    rl_ps_spans *s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    rows[0] ^= 1;
    pixels[0] ^= 2;
    CHECK(collect(s));
    CHECK(intact());
    pthread_t writer;
    void *result;
    CHECK_EQ(pthread_create(&writer, NULL, invalidate_second, NULL), 0);
    CHECK_EQ(pthread_join(writer, &result), 0);
    CHECK(!result);
    atomic_bool cancel = false;
    const char *reason = rl_ps_spans_commit(s, &cancel);
    CHECK(reason && !strcmp(reason, "PS spans version"));
    CHECK(intact());
    CHECK(rl_ps_spans_commit(s, &cancel));
    rl_ps_spans_free(s);
}

TEST(orbis_ps_spans_pixels)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    rl_ps_spans *s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    rl_ps_spans *untouched = NULL;
    rl_ps_colors region = { .count = 1, .format = 4, .shader_mask = 15 };
    region.colors[0] = (rl_orbis_color){ .image = { linear + 8, 1, 1, 24, 4, 0, 0, 1 }, .write_mask = 15 };
    CHECK(!rl_ps_spans_begin(&untouched, RL_PS_ISOLATED_FIXTURE, &region));
    CHECK(!rl_ps_spans_collect(untouched, 0, rows + 8, 4));
    rows[2] ^= 4;
    rows[4] ^= 8;
    rows[39] ^= 1;
    for (unsigned i = 0; i < TIGHT; ++i)
        pixels[i] = (uint8_t)(i * 17 + i / 257);
    CHECK(collect(s));
    CHECK(intact());
    memcpy(pitch, rows, 20);
    memcpy(pitch + 32, rows + 20, 20);
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 384, x, y, 0xc5, &off));
            CHECK(off <= PAD - 4);
            memcpy(expected + off, pixels + (y * W + x) * 4, 4);
        }
    }
    memset(rows, 0, sizeof rows);
    memset(pixels, 0, sizeof pixels);
    atomic_bool cancel = false;
    CHECK(!rl_ps_spans_commit(s, &cancel));
    CHECK(!rl_ps_spans_commit(untouched, &cancel));
    rl_ps_spans_free(untouched);
    CHECK(intact());
    CHECK(rl_ps_spans_commit(s, &cancel));
    rl_ps_spans_free(s);
}

TEST(orbis_ps_spans_empty)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    rl_ps_spans *s = NULL, *witness = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!rl_ps_spans_begin(&witness, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(collect(s) && collect(witness));
    atomic_bool cancel = false;
    CHECK(!rl_ps_spans_commit(s, &cancel));
    CHECK(!rl_ps_spans_commit(witness, &cancel));
    CHECK(intact());
    rl_ps_spans_free(s);
    rl_ps_spans_free(witness);
}

TEST(orbis_ps_spans_mapping)
{
    rl_ps_colors set;
    uint64_t io = setup(&set);
    CHECK(io);
    rl_ps_spans *s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    rows[0] ^= 3;
    pixels[0] ^= 5;
    CHECK(collect(s));
    CHECK_EQ(rl_orbis_munmap(tiled, PAD), 0);
    CHECK(map_span(io, tiled, 65536 + PAD, PAD, rights));
    atomic_bool cancel = false;
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(collect(s));
    CHECK_EQ(rl_orbis_munmap(tiled, PAD), 0);
    CHECK(map_span(io, tiled, 65536 + PAD, PAD, RL_ORBIS_PROT_GPU_READ));
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!s && intact());
    CHECK_EQ(rl_orbis_munmap(tiled, PAD), 0);
    CHECK(map_span(io, tiled, 65536 + PAD, PAD, rights));
    uint64_t alias = tiled + PAD;
    CHECK(map_span(io, alias, 65536, RL_ORBIS_PAGE, rights));
    set.colors[1] = set.colors[0];
    set.colors[1].image.address = alias;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!s && intact());
    CHECK_EQ(rl_orbis_munmap(alias, RL_ORBIS_PAGE), 0);
    set.colors[1].image.address = linear + 32;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!s && intact());
}

TEST(orbis_ps_spans_abort)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    rl_ps_spans *s = NULL;
    CHECK(rl_ps_spans_begin(&s, RL_PS_UNPROVEN, &set));
    set.depth = true;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    set.depth = false;
    set.colors[1].dcc_bytes = 4096;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    set.colors[1].dcc_bytes = 0;
    set.colors[1].image.storage_rows = H;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    set.colors[1].image.storage_rows = 256;
    CHECK(!s && intact());
    rows[1] ^= 1;
    pixels[7] ^= 2;
    atomic_bool cancel = false;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!rl_ps_spans_collect(s, 0, rows, sizeof rows));
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!rl_ps_spans_collect(s, 0, rows, sizeof rows));
    CHECK(rl_ps_spans_collect(s, 1, pixels, sizeof pixels - 1));
    CHECK(rl_ps_spans_collect(s, 1, pixels, sizeof pixels));
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(collect(s));
    atomic_store(&cancel, true);
    CHECK(rl_ps_spans_commit(s, &cancel));
    atomic_store(&cancel, false);
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(intact());
    rl_ps_spans_free(s);
}

enum { DW = 513, DH = 9, DX = 0xc5, DB = DW * DH * 4, SECOND = 5 * 65536, KB = 8192 };
static uint8_t keys[RL_ORBIS_PAGE], observed[RL_ORBIS_PAGE];

static bool dcc_initial(void)
{
    return rl_orbis_agc_write(tiled, expected, PAD) && rl_orbis_agc_write(linear, keys, sizeof keys);
}

static bool dcc_intact(void)
{
    return rl_orbis_agc_read(tiled, actual, PAD) && !memcmp(actual, expected, PAD) &&
           rl_orbis_agc_read(linear, observed, sizeof observed) && !memcmp(observed, keys, sizeof keys);
}

static bool dcc_targets(rl_ps_colors *set, uint8_t key)
{
    set->colors[0] = (rl_orbis_color){ .image = { tiled, DW, DH, 640 * 4, 4, RL_ORBIS_64KB_R_X, DX, 128 },
                                       .write_mask = 8, .dcc_base = linear, .dcc_bytes = KB };
    set->colors[1] = (rl_orbis_color){ .image = { tiled + SECOND, 13, 9, 512, 4, RL_ORBIS_64KB_R_X, DX, 128 },
                                       .write_mask = 15, .dcc_base = linear + KB, .dcc_bytes = 4096 };
    for (unsigned i = 0; i < PAD; ++i)
        expected[i] = (uint8_t)(i * 13 + i / 251);
    memset(keys, 0x37, sizeof keys);
    for (unsigned y = 0; y < DH; y += 8) {
        for (unsigned x = 0; x < DW; x += 8)
            keys[(x / 512) * 4096 + rl_orbis_gfx10_key_offset(x, y, DX)] = key;
        for (unsigned x = 0; x < 13; x += 8)
            keys[KB + rl_orbis_gfx10_key_offset(x, y, DX)] = 0x40;
    }
    return dcc_initial();
}

static void span_rectangle(rl_orbis_pm4 *p, uint32_t abi[2][36], float z)
{
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    const float corners[][8] = {
        { -1, -1, z, 1, 1, 0, 0, 1 }, { 1, -1, z, 1, 1, 0, 0, 1 }, { -1, 1, z, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
}

TEST(orbis_ps_spans_dcc_draw)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    set.count = 1;
    set.format = 4;
    set.shader_mask = 15;
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    uint32_t abi[2][36] = { { 0 } };
    span_rectangle(p, abi, .5f);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = DW, .height = DH,
                    .max_depth = 1, .right = 64, .bottom = 6 } };
    static uint8_t reference[PAD], metadata[RL_ORBIS_PAGE];
    const uint8_t states[] = { 0xff, 0, 0x40, 0x80, 0xc0, 0x10 };
    for (unsigned i = 0; i < sizeof states; ++i) {
        CHECK(dcc_targets(&set, states[i]));
        d.color[0] = set.colors[0];
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(rl_orbis_agc_read(tiled, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, metadata, sizeof metadata));
        CHECK(metadata[4096 + rl_orbis_gfx10_key_offset(512, 8, DX)] == 0xff);
        CHECK(metadata[4096 + rl_orbis_gfx10_key_offset(520, 8, DX)] == 0x37);
        CHECK(dcc_initial());
        rl_ps_spans *s = NULL;
        CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
        CHECK(rl_ps_spans_seed(s, 0, pixels, DB));
        memset(pixels, 0x42, DB);
        CHECK(rl_ps_spans_seed(s, 0, pixels, DB));
        for (unsigned y = 0; y < 6; ++y)
            for (unsigned x = 0; x < 64; ++x)
                pixels[4 * (y * DW + x) + 3] = 255;
        CHECK(!rl_ps_spans_collect(s, 0, pixels, DB));
        CHECK(dcc_intact());
        atomic_bool cancel = false;
        CHECK(!rl_ps_spans_commit(s, &cancel));
        rl_ps_spans_free(s);
        CHECK(rl_orbis_agc_read(tiled, actual, PAD) && !memcmp(actual, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, observed, sizeof observed) && !memcmp(observed, metadata, sizeof metadata));
    }
    rl_orbis_pm4_free(p);
}

static bool dcc_collect(rl_ps_spans *s)
{
    uint8_t other[13 * 9 * 4];
    if (!rl_ps_spans_seed(s, 1, other, sizeof other) || !rl_ps_spans_seed(s, 0, pixels, DB))
        return false;
    other[0] ^= 1;
    pixels[0] ^= 1;
    return !rl_ps_spans_collect(s, 1, other, sizeof other) && !rl_ps_spans_collect(s, 0, pixels, DB);
}

TEST(orbis_ps_spans_dcc_stale)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    CHECK(dcc_targets(&set, 0x10));
    rl_ps_spans *s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(dcc_collect(s) && dcc_intact());
    unsigned last = KB + rl_orbis_gfx10_key_offset(8, 8, DX);
    keys[last] = 0x80;
    CHECK(rl_orbis_agc_write(linear + last, keys + last, 1));
    atomic_bool cancel = false;
    const char *reason = rl_ps_spans_commit(s, &cancel);
    CHECK(reason && !strcmp(reason, "PS spans version"));
    CHECK(dcc_intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(dcc_collect(s));
    atomic_store(&cancel, true);
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(dcc_intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(dcc_collect(s));
    atomic_store(&cancel, false);
    CHECK(!rl_ps_spans_commit(s, &cancel));
    CHECK(rl_orbis_agc_read(linear, observed, sizeof observed));
    CHECK(observed[last] == 255 && observed[rl_orbis_gfx10_key_offset(0, 0, DX)] == 255);
    uint64_t off;
    CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 640, 0, 0, DX, &off));
    CHECK(rl_orbis_agc_read(tiled, actual, PAD));
    CHECK(actual[off] == (uint8_t)(expected[off] ^ 1));
    CHECK(actual[SECOND + off] == 1);
    rl_ps_spans_free(s);
}

TEST(orbis_ps_spans_dcc_keys_only)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    CHECK(dcc_targets(&set, 0));
    set.count = 1;
    memset(expected, 0, SECOND);
    CHECK(dcc_initial());
    rl_ps_spans *s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!rl_ps_spans_seed(s, 1, pixels, DB));
    CHECK(!rl_ps_spans_seed(s, 0, pixels, DB - 1));
    CHECK(rl_ps_spans_seed(s, 0, pixels, DB));
    CHECK(!rl_ps_spans_collect(s, 0, pixels, DB));
    CHECK(!rl_ps_spans_seed(s, 0, pixels, DB));
    CHECK(dcc_intact());
    atomic_bool cancel = false;
    CHECK(!rl_ps_spans_commit(s, &cancel));
    rl_ps_spans_free(s);
    for (unsigned i = 0; i < KB; ++i)
        if (!keys[i])
            keys[i] = 255;
    CHECK(dcc_intact());
    s = NULL;
    CHECK(!rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    pixels[0] ^= 1;
    CHECK(!rl_ps_spans_collect(s, 0, pixels, DB));
    CHECK(rl_orbis_agc_write(linear, keys, 1));
    const char *reason = rl_ps_spans_commit(s, &cancel);
    CHECK(reason && !strcmp(reason, "PS spans version"));
    CHECK(dcc_intact());
    rl_ps_spans_free(s);
}

TEST(orbis_ps_spans_dcc_stop)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    CHECK(dcc_targets(&set, 0));
    rl_ps_spans *s = NULL;
    uint64_t base = set.colors[1].dcc_base;
    set.colors[1].dcc_base = linear + 4096;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!s && dcc_intact());
    set.colors[1].dcc_base = tiled;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!s && dcc_intact());
    set.colors[1].dcc_base = base;
    set.colors[0].dcc_bytes = 4096;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!s && dcc_intact());
    set.colors[0].dcc_bytes = KB;
    set.colors[1].format = RL_ORBIS_R32F;
    CHECK(rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set));
    CHECK(!s && dcc_intact());
    set.colors[1].format = RL_ORBIS_RGBA8;
    const uint8_t bad[] = { 0x20, 0x37 };
    for (unsigned i = 0; i < sizeof bad; ++i) {
        keys[KB + rl_orbis_gfx10_key_offset(8, 8, DX)] = bad[i];
        CHECK(dcc_initial());
        const char *reason = rl_ps_spans_begin(&s, RL_PS_ISOLATED_FIXTURE, &set);
        CHECK(reason && !strcmp(reason, "PS spans unsupported DCC key"));
        CHECK(!s && dcc_intact());
    }
}

enum { ZOFF = 2 * 65536, SOFF = 4 * 65536, SAMPLES = W * DH };

static bool depth_targets(rl_ps_colors *set, rl_orbis_depth *z, unsigned b, bool swizzled, bool stencil)
{
    *set = (rl_ps_colors){ .count = 1, .format = 4, .shader_mask = 15, .depth = true };
    set->colors[0] = (rl_orbis_color){ .image = { tiled, W, DH, 1024, 4, RL_ORBIS_64KB_R_X, DX, 128 },
                                       .write_mask = 8, .dcc_base = linear, .dcc_bytes = 4096 };
    *z = (rl_orbis_depth){ .test = true, .write = true, .compare = 7,
        .image = { tiled + ZOFF, W, DH, swizzled ? 256 * b : (W * b + 255) & ~255u, b,
                   swizzled ? RL_ORBIS_64KB_Z_X : 0, swizzled ? 0x42 : 0, swizzled ? 128 : DH } };
    if (stencil) {
        z->stencil_test = z->stencil_write = true;
        z->stencil = (rl_orbis_attachment){ tiled + SOFF, W, DH, 256, 1, RL_ORBIS_64KB_Z_X, 0xcf, 256 };
        z->front = z->back = (rl_orbis_stencil_face){ .compare = 7, .pass = 3, .reference = 0xa6, .mask = 255, .write_mask = 255 };
    }
    memset(expected, 0x71, sizeof expected);
    for (unsigned i = ZOFF; i < SOFF; ++i)
        expected[i] = (uint8_t)(0x30 + (i * 3 + i / 251) % 15);
    memset(expected + SOFF, 0x59, 65536);
    memset(keys, 0x37, sizeof keys);
    for (unsigned y = 0; y < DH; y += 8)
        for (unsigned x = 0; x < W; x += 8)
            keys[rl_orbis_gfx10_key_offset(x, y, DX)] = 0;
    return dcc_initial();
}

static bool depth_collect(rl_ps_spans *s, const rl_orbis_depth *z)
{
    uint8_t depth[4 * SAMPLES], stencil[SAMPLES];
    unsigned b = z->image.bytes_per_pixel;
    if (!rl_ps_spans_seed(s, 0, pixels, 4 * SAMPLES) ||
        !rl_ps_spans_seed(s, RL_PS_SPANS_DEPTH, depth, b * SAMPLES) ||
        (z->stencil_test && !rl_ps_spans_seed(s, RL_PS_SPANS_STENCIL, stencil, SAMPLES)))
        return false;
    uint32_t value = b == 2 ? 0xffff : 0x3f800000;
    for (unsigned y = 1; y < 6; ++y) {
        for (unsigned x = 3; x < W - 1; ++x) {
            unsigned i = y * W + x;
            pixels[4 * i + 3] = 255;
            memcpy(depth + b * i, &value, b);
            if (z->stencil_write)
                stencil[i] = z->front.reference;
        }
    }
    return !rl_ps_spans_collect(s, 0, pixels, 4 * SAMPLES) &&
           (!z->write || !rl_ps_spans_collect(s, RL_PS_SPANS_DEPTH, depth, b * SAMPLES)) &&
           (!z->stencil_write || !rl_ps_spans_collect(s, RL_PS_SPANS_STENCIL, stencil, SAMPLES));
}

TEST(orbis_ps_spans_depth_draw)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    uint32_t abi[2][36] = { { 0 } };
    span_rectangle(p, abi, 1);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_RECTANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = W, .height = DH,
                    .max_depth = 1, .left = 3, .top = 1, .right = W - 1, .bottom = 6 } };
    static uint8_t reference[PAD], metadata[RL_ORBIS_PAGE];
    for (unsigned i = 0; i < 8; ++i) {
        CHECK(depth_targets(&set, &d.depth, i == 0 || i == 2 ? 2 : 4, i >= 2, i >= 4));
        if (i == 5)
            d.depth.front.reference = d.depth.back.reference = 0x59;
        if (i == 6) {
            d.depth.front.pass = d.depth.back.pass = 0;
            d.depth.stencil_write = false;
        }
        if (i == 7)
            d.depth.write = false;
        d.color[0] = set.colors[0];
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(rl_orbis_agc_read(tiled, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, metadata, sizeof metadata));
        CHECK(memcmp(reference, expected, ZOFF));
        CHECK(metadata[rl_orbis_gfx10_key_offset(128, 8, DX)] == 255);
        CHECK((memcmp(reference + ZOFF, expected + ZOFF, SOFF - ZOFF) != 0) == d.depth.write);
        CHECK((memcmp(reference + SOFF, expected + SOFF, 65536) != 0) == (i == 4 || i == 7));
        CHECK(dcc_initial());
        rl_ps_spans *s = NULL;
        CHECK(!rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &d.depth));
        CHECK(depth_collect(s, &d.depth) && dcc_intact());
        atomic_bool cancel = false;
        CHECK(!rl_ps_spans_commit(s, &cancel));
        rl_ps_spans_free(s);
        CHECK(rl_orbis_agc_read(tiled, actual, PAD) && !memcmp(actual, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, observed, sizeof observed) && !memcmp(observed, metadata, sizeof metadata));
    }
    rl_orbis_pm4_free(p);
}

static void *change_aspect(void *arg)
{
    size_t at = *(size_t *)arg;
    return rl_orbis_agc_write(tiled + at, expected + at, 1) ? NULL : expected;
}

TEST(orbis_ps_spans_depth_stale)
{
    rl_ps_colors set;
    rl_orbis_depth z;
    CHECK(setup(&set));
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(depth_targets(&set, &z, 4, true, true));
        if (i == 1) {
            z.stencil_write = false;
            z.front.pass = z.back.pass = 0;
        }
        rl_ps_spans *s = NULL;
        CHECK(!rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &z));
        CHECK(depth_collect(s, &z) && dcc_intact());
        uint64_t off;
        CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 1, 256, 5, 2, 0xcf, &off));
        size_t at = i == 2 ? ZOFF : SOFF + off;
        expected[at] ^= 7;
        pthread_t writer;
        void *result;
        CHECK_EQ(pthread_create(&writer, NULL, change_aspect, &at), 0);
        CHECK_EQ(pthread_join(writer, &result), 0);
        CHECK(!result);
        atomic_bool cancel = false;
        const char *reason = rl_ps_spans_commit(s, &cancel);
        CHECK(reason && !strcmp(reason, "PS spans version"));
        CHECK(dcc_intact());
        rl_ps_spans_free(s);
    }
}

TEST(orbis_ps_spans_depth_stop)
{
    rl_ps_colors set;
    rl_orbis_depth z;
    CHECK(setup(&set));
    CHECK(depth_targets(&set, &z, 4, true, true));
    rl_ps_spans *s = NULL;
    z.htile = (rl_orbis_attachment){ .address = tiled + SECOND, .pitch = 32768, .storage_rows = 1 };
    const char *reason = rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &z);
    CHECK(reason && !strcmp(reason, "PS spans HTILE"));
    CHECK(!s && dcc_intact());
    z.htile = (rl_orbis_attachment){ 0 };
    z.stencil.address = z.image.address;
    CHECK(rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &z));
    CHECK(!s && dcc_intact());
    z.stencil.address = tiled + SOFF;
    z.image.bytes_per_pixel = 2;
    CHECK(rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &z));
    CHECK(!s && dcc_intact());
    z.image.bytes_per_pixel = 4;
    z.stencil.mode = RL_ORBIS_64KB_R_X;
    CHECK(rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &z));
    CHECK(!s && dcc_intact());
    z.stencil.mode = RL_ORBIS_64KB_Z_X;
    atomic_bool cancel = false;
    CHECK(!rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &z));
    CHECK(rl_ps_spans_seed(s, RL_PS_SPANS_DEPTH, pixels, 4 * SAMPLES));
    memcpy(actual, pixels, 4 * SAMPLES);
    memset(pixels, 0, 4 * SAMPLES);
    CHECK(rl_ps_spans_seed(s, RL_PS_SPANS_DEPTH, pixels, 4 * SAMPLES));
    CHECK(!memcmp(actual, pixels, 4 * SAMPLES));
    CHECK(!rl_ps_spans_collect(s, 0, pixels, 4 * SAMPLES));
    memset(pixels, 0, 4 * SAMPLES);
    CHECK(!rl_ps_spans_collect(s, RL_PS_SPANS_DEPTH, pixels, 4 * SAMPLES));
    CHECK(rl_ps_spans_collect(s, RL_PS_SPANS_STENCIL, pixels, SAMPLES - 1));
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(dcc_intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(!rl_ps_spans_begin_depth(&s, RL_PS_ISOLATED_FIXTURE, &set, &z));
    CHECK(depth_collect(s, &z));
    atomic_store(&cancel, true);
    CHECK(rl_ps_spans_commit(s, &cancel));
    CHECK(dcc_intact());
    rl_ps_spans_free(s);
}

enum { HW = 136, HH = 16, HP = HW * HH, HT = 32768 };

static bool htile_targets(rl_ps_colors *set, rl_orbis_depth *z, bool stencil, uint32_t key)
{
    if (!depth_targets(set, z, 4, true, stencil))
        return false;
    set->colors[0].image.width = z->image.width = HW;
    set->colors[0].image.height = z->image.height = HH;
    z->image.pipe_bank_xor = 0;
    if (stencil) {
        z->stencil.width = HW;
        z->stencil.height = HH;
        z->stencil.pipe_bank_xor = 0;
    }
    z->htile_zs = z->zrange_precision = stencil;
    z->htile = (rl_orbis_attachment){ .address = tiled + SECOND, .pitch = HT, .storage_rows = 1 };
    for (unsigned i = SECOND; i < SECOND + HT; i += 4)
        memcpy(expected + i, &key, 4);
    return dcc_initial();
}

static bool htile_collect(rl_ps_spans *s, const rl_orbis_depth *z, bool cleared)
{
    uint32_t depth[HP];
    uint8_t stencil[HP];
    if (!rl_ps_spans_seed(s, 0, pixels, 4 * HP) ||
        !rl_ps_spans_seed(s, RL_PS_SPANS_DEPTH, (uint8_t *)depth, sizeof depth) ||
        rl_ps_spans_seed(s, RL_PS_SPANS_STENCIL, stencil, sizeof stencil) != z->stencil_test)
        return false;
    for (unsigned y = 0; y < HH; ++y) {
        for (unsigned x = 0; x < HW; ++x) {
            unsigned i = y * HW + x;
            if (cleared && (depth[i] || (z->stencil_test && stencil[i] != 0x42)))
                return false;
            if (y >= 1 && y < 6 && x >= 3 && x < HW - 1) {
                pixels[4 * i + 3] = 255;
                depth[i] = 0x3f800000;
                stencil[i] = z->front.reference;
            }
        }
    }
    return (!z->stencil_write || !rl_ps_spans_collect(s, RL_PS_SPANS_STENCIL, stencil, sizeof stencil)) &&
           !rl_ps_spans_collect(s, 0, pixels, 4 * HP) &&
           (!z->write || !rl_ps_spans_collect(s, RL_PS_SPANS_DEPTH, (uint8_t *)depth, sizeof depth));
}

TEST(orbis_ps_spans_htile_draw)
{
    rl_ps_colors set;
    CHECK(setup(&set));
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    uint32_t abi[2][36] = { { 0 } };
    span_rectangle(p, abi, 1);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_RECTANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = HW, .height = HH,
                    .max_depth = 1, .left = 3, .top = 1, .right = HW - 1, .bottom = 6 } };
    static uint8_t reference[PAD], metadata[RL_ORBIS_PAGE];
    const uint32_t initial[] = { 0xfffc000f, 0, 0xfffff3ff, 0xf0, 0xf0, 0xf0, 0xfffffff0 };
    const uint32_t first[] = { 0xfffc000f, 0xfffc000f, 0xfffff3ff, 0xfffff3ff, 0xfffff0ff, 0x3f0, 0xfffffff0 };
    for (unsigned i = 0; i < sizeof initial / sizeof *initial; ++i) {
        CHECK(htile_targets(&set, &d.depth, i >= 2 && i <= 5, initial[i]));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA00A, (uint32_t[]){ 0x42, i == 6 ? 0x3f800000 : 0 }, 2));
        if (i == 4) {
            d.depth.stencil_write = false;
            d.depth.front.pass = d.depth.back.pass = 0;
        }
        if (i == 5)
            d.depth.write = false;
        d.color[0] = set.colors[0];
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(rl_orbis_agc_read(tiled, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, metadata, sizeof metadata));
        CHECK(memcmp(reference, expected, ZOFF));
        CHECK(metadata[rl_orbis_gfx10_key_offset(128, 8, DX)] == 255);
        CHECK(!memcmp(reference + SECOND, &first[i], 4));
        if (i == 3) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 4, 256, 0, 0, 0, &off));
            CHECK(!memcmp(reference + ZOFF + off, (uint32_t[]){ 0 }, 4));
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 1, 256, 0, 0, 0, &off));
            CHECK(reference[SOFF + off] == 0x42);
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 4, 256, 128, 8, 0, &off));
            CHECK(!memcmp(reference + ZOFF + off, expected + ZOFF + off, 4));
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 1, 256, 128, 8, 0, &off));
            CHECK(reference[SOFF + off] == 0x59);
        }
        CHECK((memcmp(reference + ZOFF, expected + ZOFF, SOFF - ZOFF) != 0) == (d.depth.write && i != 6));
        CHECK((memcmp(reference + SOFF, expected + SOFF, SECOND - SOFF) != 0) == d.depth.stencil_write);
        CHECK(dcc_initial());
        rl_ps_spans *s = NULL;
        CHECK(!rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &d.depth, p, &k));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA00A, (uint32_t[]){ 0, 0x3f000000 }, 2));
        CHECK(htile_collect(s, &d.depth, i == 1 || (i >= 3 && i <= 5)) && dcc_intact());
        atomic_bool cancel = false;
        CHECK(!rl_ps_spans_commit(s, &cancel));
        rl_ps_spans_free(s);
        CHECK(rl_orbis_agc_read(tiled, actual, PAD) && !memcmp(actual, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, observed, sizeof observed) && !memcmp(observed, metadata, sizeof metadata));
    }
    rl_orbis_pm4_free(p);
}

static bool htile_unchanged(void)
{
    return rl_orbis_agc_read(tiled + SECOND, actual, HT) && !memcmp(actual, expected + SECOND, HT);
}

TEST(orbis_ps_spans_htile_stale)
{
    rl_ps_colors set;
    rl_orbis_depth z;
    CHECK(setup(&set));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA00A, (uint32_t[]){ 0x42, 0 }, 2));
    const size_t stale[] = { SECOND + HT - 1, SOFF, ZOFF, 0, SECOND };
    for (unsigned i = 0; i <= sizeof stale / sizeof *stale; ++i) {
        CHECK(htile_targets(&set, &z, true, 0xf0));
        rl_ps_spans *s = NULL;
        CHECK(!rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k));
        CHECK(htile_collect(s, &z, true) && dcc_intact());
        atomic_bool cancel = i == sizeof stale / sizeof *stale;
        if (!cancel) {
            size_t at = stale[i];
            expected[at] ^= 7;
            CHECK(rl_orbis_agc_write(tiled + at, expected + at, 1));
        }
        const char *reason = rl_ps_spans_commit(s, &cancel);
        CHECK(reason && !strcmp(reason, cancel ? "PS spans cancelled" : "PS spans version"));
        CHECK(htile_unchanged());
        CHECK(dcc_intact());
        rl_ps_spans_free(s);
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_ps_spans_htile_stop)
{
    rl_ps_colors set;
    rl_orbis_depth z;
    CHECK(setup(&set));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA00A, (uint32_t[]){ 0x42, 0 }, 2));
    rl_ps_spans *s = NULL;
    static const struct { uint32_t key; const char *reason; } bad[] = {
        { 0xf1, "unsupported HTILE ZMASK=1" }, { 0x1f0, "unsupported HTILE SMEM=1" },
        { 0, "unsupported HTILE stencil pretest or reserved bits" },
        { 0xfffc00f0, "unsupported HTILE depth clear or DB_DEPTH_CLEAR mismatch" },
        { 0xff, "unsupported HTILE expanded depth range" }, { 0xf0, "unsupported HTILE DB_STENCIL_CLEAR" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        CHECK(htile_targets(&set, &z, true, bad[i].key));
        z.htile_tc = true;
        p->error[0] = 0;
        const char *reason = rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k);
        CHECK(reason && !strcmp(reason, bad[i].reason));
        CHECK(!s && dcc_intact());
    }
    p->error[0] = 0;
    CHECK(htile_targets(&set, &z, true, 0xf0));
    z.htile.address = z.image.address;
    const char *reason = rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k);
    CHECK(reason && !strcmp(reason, "HTILE metadata overlaps depth or stencil"));
    z.htile.address = tiled + SECOND;
    z.htile.pitch -= 4;
    reason = rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k);
    CHECK(reason && !strcmp(reason, "invalid HTILE layout"));
    z.htile.pitch = HT;
    z.stencil.pipe_bank_xor = 1;
    reason = rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k);
    CHECK(reason && !strcmp(reason, "unsupported HTILE pipe/bank XOR"));
    z.stencil.pipe_bank_xor = 0;
    z.image.height--;
    reason = rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k);
    CHECK(reason && !strcmp(reason, "unsupported HTILE partial edge block"));
    CHECK(!s && dcc_intact());
    CHECK(htile_targets(&set, &z, false, 0));
    CHECK(!rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k));
    CHECK(!rl_ps_spans_seed(s, RL_PS_SPANS_STENCIL, pixels, 0));
    CHECK(rl_ps_spans_collect(s, RL_PS_SPANS_STENCIL, pixels, 0));
    atomic_bool cancel = false;
    CHECK(rl_ps_spans_commit(s, &cancel) && dcc_intact());
    rl_ps_spans_free(s);
    s = NULL;
    CHECK(htile_targets(&set, &z, true, 0xf0));
    CHECK(!rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, &set, &z, p, &k));
    CHECK(!rl_ps_spans_collect(s, RL_PS_SPANS_DEPTH, pixels, 4 * HP));
    CHECK(rl_ps_spans_collect(s, RL_PS_SPANS_STENCIL, pixels, HP - 1));
    CHECK(rl_ps_spans_commit(s, &cancel) && dcc_intact());
    rl_ps_spans_free(s);
    rl_orbis_pm4_free(p);
}

#include "ps_submit_planes_test.h"
#endif
