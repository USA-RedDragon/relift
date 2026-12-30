#include "ps_refill_colors.h"

static rl_ps_colors ps_set(unsigned count)
{
    static const unsigned formats[] = { RL_ORBIS_RGBA8, RL_ORBIS_R32F, RL_ORBIS_RG8, RL_ORBIS_RG16F,
                                        RL_ORBIS_RGBA16F, RL_ORBIS_RGBA8, RL_ORBIS_R8, RL_ORBIS_RGBA8 };
    static const unsigned sizes[] = { 4, 4, 2, 4, 8, 4, 1, 4 };
    static const unsigned spi[] = { 4, 1, 4, 4, 4, 9, 1, 4 };
    static const unsigned masks[] = { 5, 1, 2, 1, 10, 15, 1, 0 };
    rl_ps_colors set = { .count = count };
    for (unsigned i = 0; i < count; ++i) {
        unsigned channels = i == 1 || i == 6 ? 1 : i == 2 || i == 3 ? 3 : 15;
        set.format |= spi[i] << (4 * i);
        set.shader_mask |= channels << (4 * i);
        set.colors[i] = (rl_orbis_color){ .image = { .address = ps_color + i * 2048, .width = 5, .height = 3,
                                                     .pitch = 64, .bytes_per_pixel = sizes[i], .storage_rows = 3 },
                                          .format = formats[i], .write_mask = masks[i] };
    }
    return set;
}

static const char *ps_begin_set(rl_ps_refill *r, const rl_ps_colors *set)
{
    rl_ps_site s = ps_site(RL_ORBIS_PAGE - 4, 2);
    return rl_ps_refill_targets(r, RL_PS_ISOLATED_FIXTURE, &s, 1, set);
}

static bool ps_page_is(const uint8_t *expected)
{
    uint8_t got[RL_ORBIS_PAGE];
    return rl_orbis_agc_read(ps_color - 128, got, sizeof got) && !memcmp(got, expected, sizeof got);
}

static bool ps_seeded(rl_ps_refill *r, unsigned count, const uint8_t *expected)
{
    static const unsigned widths[] = { 20, 20, 10, 20, 40, 20, 5, 20 };
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *pixels = rl_ps_refill_pixels(r, i);
        if (!pixels)
            return false;
        for (unsigned y = 0; y < 3; ++y)
            if (memcmp(pixels + y * widths[i], expected + 128 + i * 2048 + y * 64, widths[i]))
                return false;
    }
    return !rl_ps_refill_pixels(r, count);
}

static bool ps_repeat_set(rl_ps_refill *r)
{
    rl_ps_request q = ps_request(r, 0);
    return rl_ps_refill_step(r, &q, &ps_clean) == RL_PS_REPEAT;
}

TEST(orbis_ps_refill_mrt_pixels)
{
    ps_frame frame;
    CHECK(ps_color_setup(&frame));
    static const unsigned counts[] = { 1, 2, 6, 8 };
    static const unsigned byte_masks[] = { 5, 15, 2, 3, 0xcc, 15, 1, 0 };
    for (unsigned k = 0; k < 4; ++k) {
        uint8_t expected[RL_ORBIS_PAGE];
        for (unsigned i = 0; i < sizeof expected; ++i)
            expected[i] = (uint8_t)(i + k);
        CHECK(rl_orbis_agc_write(ps_color - 128, expected, sizeof expected));
        rl_ps_colors set = ps_set(counts[k]);
        rl_ps_refill r;
        CHECK(!ps_begin_set(&r, &set));
        CHECK(!rl_ps_refill_pixels(&r, 0));
        CHECK(ps_repeat_set(&r));
        set.colors[0].write_mask = 15;
        CHECK(ps_seeded(&r, counts[k], expected) && ps_page_is(expected));
        for (unsigned i = 0; i < counts[k]; ++i)
            memset(rl_ps_refill_pixels(&r, i), 0x30 + i, 15 * set.colors[i].image.bytes_per_pixel);
        CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
        CHECK(ps_page_is(expected));
        CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_COMMITTED);
        for (unsigned i = 0; i < counts[k]; ++i) {
            unsigned bpp = set.colors[i].image.bytes_per_pixel;
            for (unsigned y = 0; y < 3; ++y)
                for (unsigned x = 0; x < 5 * bpp; ++x)
                    if (byte_masks[i] & (1u << (x % bpp)))
                        expected[128 + i * 2048 + 64 * y + x] = (uint8_t)(0x30 + i);
        }
        CHECK(ps_page_is(expected));
        CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
        rl_ps_refill_end();
    }
}

TEST(orbis_ps_refill_mrt_reject)
{
    ps_frame frame;
    uint64_t io = ps_color_setup(&frame);
    CHECK(io);
    rl_ps_colors set = ps_set(2);
    rl_ps_refill r;
    rl_ps_site site = ps_site(0, 1);
    CHECK(same_reason(rl_ps_refill_targets(&r, RL_PS_UNPROVEN, &site, 1, &set), "PS retry writers"));
    set.count = 9;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry target count"));
    set.count = 2;
    set.depth = true;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry depth"));
    set.depth = false;
    set.colors[1].blend = true;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry blend"));
    set = ps_set(2);
    set.format = 0x14u << 4;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry color format"));
    set = ps_set(2);
    set.colors[1].format = RL_ORBIS_PACKED;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry color format"));
    set = ps_set(2);
    set.colors[1].write_mask = 2;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry color mask"));
    set = ps_set(2);
    set.colors[1].image.mode = 1;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry tiled"));
    set = ps_set(2);
    set.colors[1].dcc_bytes = 1;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry compression"));
    set = ps_set(2);
    set.colors[1].extra_layers = 1;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry layers"));
    set = ps_set(2);
    set.colors[1].image.pitch = 19;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry color layout"));
    set = ps_set(2);
    set.colors[1].image.address = ps_color + 188;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry target overlap"));
    set = ps_set(2);
    rl_ps_site s = ps_site(0, 2);
    s.base = set.colors[1].image.address - 4;
    CHECK(!rl_ps_refill_targets(&r, RL_PS_ISOLATED_FIXTURE, &s, 1, &set));
    rl_ps_request q = ps_request(&r, 0);
    CHECK(ps_stop(&r, &q, &ps_clean, "PS read target alias"));
    CHECK(ps_frame_is(&frame));
    uint64_t alias = ps_color - 128 + 2 * page_bytes;
    CHECK_EQ(ps_map(io, alias, 4 * page_bytes, 1, ps_rw), 0);
    set.colors[1].image.address = alias + 128;
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry color target"));
    CHECK_EQ(rl_orbis_munmap(alias, page_bytes), 0);
}

static void *ps_mrt_writer(void *arg)
{
    uint8_t byte = 0xe3;
    return rl_orbis_agc_write(*(uint64_t *)arg, &byte, 1) ? NULL : arg;
}

TEST(orbis_ps_refill_mrt_writer)
{
    ps_frame frame;
    CHECK(ps_color_setup(&frame));
    uint8_t expected[RL_ORBIS_PAGE];
    memset(expected, 0x45, sizeof expected);
    CHECK(rl_orbis_agc_write(ps_color - 128, expected, sizeof expected));
    rl_ps_colors set = ps_set(2);
    rl_ps_refill r;
    CHECK(!ps_begin_set(&r, &set));
    CHECK(ps_repeat_set(&r));
    memset(rl_ps_refill_pixels(&r, 0), 0xb0, 60);
    memset(rl_ps_refill_pixels(&r, 1), 0xb1, 60);
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    CHECK(!rl_ps_refill_pixels(&r, 0));
    pthread_t writer;
    void *result;
    uint64_t at = set.colors[1].image.address;
    CHECK_EQ(pthread_create(&writer, NULL, ps_mrt_writer, &at), 0);
    CHECK_EQ(pthread_join(writer, &result), 0);
    CHECK(!result);
    expected[128 + 2048] = 0xe3;
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_RESTART);
    CHECK(ps_page_is(expected));
    CHECK(ps_discarded(&r) && ps_seeded(&r, 2, expected));
    memset(rl_ps_refill_pixels(&r, 0), 0xd0, 60);
    CHECK(ps_repeat_set(&r));
    CHECK(ps_seeded(&r, 2, expected));
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    CHECK(rl_orbis_agc_write(at, expected + 128 + 2048, 1));
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(same_reason(r.stop, "PS retry version changed") && ps_page_is(expected));
    rl_ps_refill_end();
}

TEST(orbis_ps_refill_mrt_last)
{
    ps_frame frame;
    CHECK(ps_color_setup(&frame));
    uint8_t expected[RL_ORBIS_PAGE];
    memset(expected, 0x65, sizeof expected);
    CHECK(rl_orbis_agc_write(ps_color - 128, expected, sizeof expected));
    rl_ps_colors set = ps_set(8);
    for (unsigned i = 0; i < 2; ++i) {
        rl_ps_refill r;
        CHECK(!ps_begin_set(&r, &set));
        CHECK(ps_repeat_set(&r));
        memset(rl_ps_refill_pixels(&r, 0), 0xe2, 60);
        CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
        CHECK(rl_ps_versions_lock());
        rl_versions_write_locked(i ? r.entries[0].va + 7 : set.colors[7].image.address + 191, 1);
        rl_ps_versions_unlock();
        CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_RESTART);
        CHECK(ps_page_is(expected));
        CHECK(ps_discarded(&r) && ps_seeded(&r, 8, expected));
        memset(rl_ps_refill_pixels(&r, 0), 0xc0, 60);
        CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
        CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_COMMITTED);
        for (unsigned y = 0; y < 3; ++y)
            for (unsigned x = 0; x < 20; x += 2)
                expected[128 + 64 * y + x] = 0xc0;
        CHECK(ps_page_is(expected));
        rl_ps_refill_end();
    }
}

TEST(orbis_ps_refill_mrt_rights)
{
    ps_frame frame;
    uint64_t io = ps_color_setup(&frame);
    CHECK(io);
    rl_ps_colors set = ps_set(2);
    uint64_t other = ps_color - 128 + page_bytes;
    set.colors[1].image.address = other;
    CHECK_EQ(ps_map(io, other, page_bytes, 1, ps_rw), 0);
    rl_ps_refill r;
    CHECK(!ps_begin_set(&r, &set));
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(same_reason(r.stop, "PS retry color not repeated"));
    rl_ps_refill_end();
    CHECK(!ps_begin_set(&r, &set));
    CHECK(ps_repeat_set(&r));
    memset(rl_ps_refill_pixels(&r, 0), 0xd0, 60);
    CHECK_EQ(rl_ps_refill_step(&r, &ps_empty, &ps_clean), RL_PS_COMPLETE);
    CHECK_EQ(rl_orbis_munmap(other, page_bytes), 0);
    CHECK_EQ(ps_map(io, other, page_bytes, 1, RL_ORBIS_PROT_GPU_READ), 0);
    CHECK_EQ(rl_ps_refill_commit(&r), RL_PS_STOP);
    CHECK(same_reason(r.stop, "PS retry color target"));
    CHECK(ps_frame_is(&frame));
    rl_ps_refill_end();
    CHECK(same_reason(ps_begin_set(&r, &set), "PS retry color target"));
}
