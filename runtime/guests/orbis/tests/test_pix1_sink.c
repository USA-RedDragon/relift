#include "pix1_sink.h"
#include "runner.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
#include <string.h>

static const uint64_t base = UINT64_C(0x200010000);
static const uint32_t rw = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
static uint8_t expected[RL_ORBIS_PAGE], seen[RL_ORBIS_PAGE], pixels[40];
static rl_ps_colors set;
static rl_ps_draw_owner owner;
static rl_pix1_sink *sink;
static atomic_bool cancelled;

static bool mapping(uint64_t io, uint64_t addr, uint32_t rights)
{
    return rl_orbis_write(io, &addr, sizeof addr) &&
           !rl_orbis_direct_map2_inferred(io, RL_ORBIS_PAGE, rights, RL_ORBIS_MAP_FIXED, 65536, RL_ORBIS_PAGE);
}

static bool observe(rl_ps_draw_owner *out, uint64_t addr, size_t bytes)
{
    if (!rl_ps_versions_lock())
        return false;
    rl_ps_draw_range range = { addr, bytes, true };
    const char *reason = rl_ps_draw_own_locked(out, &range, 1);
    rl_ps_versions_unlock();
    return !reason;
}

static bool current(const rl_ps_draw_owner *o)
{
    const rl_ps_draw_witness *w = &o->ranges[0];
    return rl_orbis_unchanged(w->range.addr, w->range.bytes, w->token);
}

static bool intact(void)
{
    return rl_orbis_agc_read(base, seen, sizeof seen) && !memcmp(seen, expected, sizeof seen);
}

static uint64_t setup(bool warm)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return 0;
    uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    if (!io || rl_orbis_direct_allocate(65536, 131072, 65536, 65536, 12, io) || !mapping(io, base, rw))
        return 0;
    set = (rl_ps_colors){ .count = 1, .format = 4, .shader_mask = 15 };
    set.colors[0] = (rl_orbis_color){ .image = { base, 5, 2, 32, 4, 0, 0, 3 }, .write_mask = 15 };
    for (size_t i = 0; i < sizeof expected; ++i)
        expected[i] = (uint8_t)(i + 1);
    if (!rl_orbis_agc_write(base, expected, sizeof expected))
        return 0;
    if (warm) {
        uint8_t before[4];
        memcpy(before, expected, sizeof before);
        expected[0] ^= 8;
        if (rl_orbis_draw_publish(base, before, expected, sizeof before, false))
            return 0;
    }
    rl_orbis_versions_enable(true);
    return observe(&owner, base, 96) && intact() ? io : 0;
}

static const char *begin(void)
{
    return rl_pix1_sink_begin(&sink, RL_PS_ISOLATED_FIXTURE, &owner, &set, 1, pixels, sizeof pixels);
}

static bool ready(void)
{
    if (begin() || memcmp(pixels, expected, 20) || memcmp(pixels + 20, expected + 32, 20))
        return false;
    pixels[0] ^= 4;
    pixels[39] ^= 2;
    return true;
}

static const char *finish(void)
{
    return rl_pix1_sink_finish(&sink, true, &cancelled, pixels, sizeof pixels);
}

TEST(orbis_pix1_sink_half)
{
    CHECK(setup(true));
    rl_orbis_color *c = &set.colors[0];
    c->format = RL_ORBIS_RGBA16F;
    c->image = (rl_orbis_attachment){ base, 5, 1, 256, 8, 0, 0, 1 };
    CHECK(begin() && !sink && intact() && current(&owner));
    CHECK(observe(&owner, base, 256));
    c->image.bytes_per_pixel = 4;
    CHECK(begin() && !sink && intact() && current(&owner));
    c->image.bytes_per_pixel = 8;
    c->format = RL_ORBIS_RGBA16_UNORM;
    CHECK(begin() && !sink && intact() && current(&owner));
    c->format = RL_ORBIS_RGBA16F;
    CHECK(!begin() && !memcmp(pixels, expected, sizeof pixels));
    pixels[39] ^= 2;
    CHECK(rl_pix1_sink_finish(&sink, true, &cancelled, pixels, sizeof pixels / 2));
    CHECK(!sink && intact() && current(&owner));
    CHECK(!begin());
    pixels[39] ^= 2;
    CHECK(!finish());
    expected[39] ^= 2;
    CHECK(!sink && intact() && !current(&owner));
}

TEST(orbis_pix1_sink_cancel)
{
    CHECK(setup(true));
    rl_ps_draw_owner other;
    rl_ps_draw_range range = { base + 128, 4, true };
    CHECK(rl_ps_versions_lock());
    const char *error = NULL;
    for (unsigned i = 1; !error && i < 4096; ++i)
        error = rl_ps_draw_own_locked(&other, &range, 1);
    rl_ps_versions_unlock();
    CHECK(!error);
    CHECK(current(&owner));
    CHECK(ready());
    atomic_store(&cancelled, true);
    const char *reason = finish();
    CHECK(reason && !strcmp(reason, "PIX1 cancelled"));
    bool cancelled_cache_intact = current(&owner);
    CHECK(cancelled_cache_intact);
    CHECK(intact() && current(&other) && !sink);
    atomic_store(&cancelled, false);
    CHECK(finish() && intact() && current(&owner));
}

TEST(orbis_pix1_sink_pixels)
{
    CHECK(setup(true));
    rl_ps_draw_owner padding, last;
    CHECK(observe(&padding, base + 20, 12));
    CHECK(observe(&last, base + 48, 4));
    CHECK(!begin());
    CHECK(!finish() && intact() && current(&owner) && current(&last));
    CHECK(ready());
    CHECK(!finish() && !sink);
    expected[0] ^= 4;
    expected[51] ^= 2;
    CHECK(intact() && !current(&owner) && !current(&last) && current(&padding));
}

TEST(orbis_pix1_sink_stale)
{
    CHECK(setup(true));
    CHECK(ready());
    CHECK(rl_orbis_agc_write(base + 95, expected + 95, 1));
    rl_ps_draw_owner newer;
    CHECK(observe(&newer, base, 96));
    const char *reason = finish();
    CHECK(reason && !strcmp(reason, "PIX1 stale version"));
    CHECK(intact() && !sink && current(&newer));
    CHECK(begin() && !sink && current(&newer) && intact());
}

TEST(orbis_pix1_sink_inputs)
{
    CHECK(setup(true));
    rl_ps_draw_range ranges[] = { { base, 96, true }, { base + 128, 4, false } };
    CHECK(rl_ps_versions_lock());
    const char *error = rl_ps_draw_own_locked(&owner, ranges, 2);
    rl_ps_versions_unlock();
    CHECK(!error && ready());
    CHECK(rl_orbis_agc_write(base + 128, expected + 128, 4));
    CHECK(finish() && !sink && intact() && current(&owner));
    owner.count = 1;
    CHECK(ready());
    CHECK(rl_ps_versions_lock());
    error = finish();
    rl_ps_versions_unlock();
    CHECK(error && !strcmp(error, "PIX1 writers"));
    CHECK(!sink && intact() && current(&owner));
    owner.ranges[0].view ^= 1;
    CHECK(begin() && !sink && intact() && current(&owner));
    owner.ranges[0].view ^= 1;
    owner.ranges[0].range.target = false;
    CHECK(begin() && !sink && intact() && current(&owner));
}

TEST(orbis_pix1_sink_remap)
{
    uint64_t io = setup(true);
    CHECK(io && ready());
    CHECK_EQ(rl_orbis_munmap(base, RL_ORBIS_PAGE), 0);
    CHECK(mapping(io, base, rw));
    rl_ps_draw_owner fresh;
    CHECK(observe(&fresh, base, 96));
    CHECK(finish() && !sink && current(&fresh) && intact());
    owner = fresh;
    CHECK(ready());
    CHECK_EQ(rl_orbis_munmap(base, RL_ORBIS_PAGE), 0);
    CHECK(mapping(io, base, RL_ORBIS_PROT_GPU_READ));
    CHECK(finish() && !sink && intact());
    CHECK(!observe(&fresh, base, 96));
    CHECK(begin() && !sink && intact());
}

TEST(orbis_pix1_sink_cold)
{
    uint64_t io = setup(false);
    CHECK(io);
    for (unsigned i = 0; i < 2; ++i) {
        const char *reason = begin();
        CHECK(reason && !strcmp(reason, "PIX1 cold backing"));
        CHECK(intact() && current(&owner) && !sink);
    }
    CHECK(mapping(io, base + 65536, rw));
    CHECK(!observe(&owner, base, 96));
    CHECK(begin() && !sink && intact());
}

TEST(orbis_pix1_sink_refusal)
{
    CHECK(setup(true));
    CHECK(rl_pix1_sink_begin(&sink, RL_PS_UNPROVEN, &owner, &set, 1, pixels, sizeof pixels));
    CHECK(rl_pix1_sink_begin(&sink, RL_PS_ISOLATED_FIXTURE, &owner, &set, 2, pixels, sizeof pixels));
    CHECK(rl_pix1_sink_begin(&sink, RL_PS_ISOLATED_FIXTURE, &owner, &set, 1, pixels, sizeof pixels - 1));
    rl_ps_colors good = set;
    for (unsigned i = 0; i < 10; ++i) {
        set = good;
        switch (i) {
        case 0: set.count = 2; break;
        case 1: set.depth = true; break;
        case 2: set.colors[0].dcc_bytes = 4096; break;
        case 3: set.colors[0].image.mode = 1; break;
        case 4: set.colors[0].image.pitch = 16; break;
        case 5: set.colors[0].image.storage_rows = 4; break;
        case 6: set.colors[0].write_mask = 7; break;
        case 7: set.colors[0].blend = true; break;
        case 8: set.colors[0].image.address += 4; break;
        case 9: set.colors[0].image.width = UINT32_MAX; break;
        }
        CHECK(begin() && !sink && intact() && current(&owner));
    }
    set = good;
    CHECK(ready());
    CHECK(rl_pix1_sink_finish(&sink, false, &cancelled, pixels, sizeof pixels));
    CHECK(!sink && intact() && current(&owner));
    CHECK(ready());
    CHECK(rl_pix1_sink_finish(&sink, true, NULL, pixels, sizeof pixels));
    CHECK(!sink && intact() && current(&owner));
    CHECK(ready());
    CHECK(rl_pix1_sink_finish(&sink, true, &cancelled, pixels, sizeof pixels - 1));
    CHECK(!sink && intact() && current(&owner));
}
#endif
