#include "ps_spans.h"
#include "runner.h"
#include "surface_gfx10.h"
#include "unchanged.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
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
#endif
