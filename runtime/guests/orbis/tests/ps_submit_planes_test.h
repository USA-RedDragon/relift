#include "ps_draw_submit.h"

static unsigned submit_planes(const rl_ps_colors *set, const rl_orbis_depth *z, rl_ps_draw_range ranges[12])
{
    ranges[0] = (rl_ps_draw_range){ linear, 4096, true };
    ranges[1] = (rl_ps_draw_range){ tiled, ZOFF, true };
    ranges[2] = (rl_ps_draw_range){ tiled + ZOFF, SOFF - ZOFF, z->write };
    ranges[3] = (rl_ps_draw_range){ tiled + SOFF, SECOND - SOFF, z->stencil_write };
    ranges[4] = (rl_ps_draw_range){ tiled + SECOND, HT, z->write || z->stencil_write };
    for (unsigned i = 1; i < set->count; ++i)
        ranges[4 + i] = (rl_ps_draw_range){ set->colors[i].image.address, 4096, true };
    return 4 + set->count;
}

static rl_ps_spans *submit_collect_planes(rl_orbis_pm4 *p, const rl_ps_colors *set, const rl_orbis_depth *z)
{
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_ps_spans *s = NULL;
    if (rl_ps_spans_begin_htile(&s, RL_PS_ISOLATED_FIXTURE, set, z, p, &k))
        return NULL;
    bool ok = htile_collect(s, z, true);
    for (unsigned i = 1; ok && i < set->count; ++i) {
        uint8_t tight[HP];
        memset(tight, 0x80 + i, sizeof tight);
        ok = !rl_ps_spans_collect(s, i, tight, sizeof tight);
    }
    if (ok)
        return s;
    rl_ps_spans_free(s);
    return NULL;
}

TEST(orbis_ps_submit_planes)
{
    rl_ps_colors set;
    rl_orbis_depth z;
    CHECK(setup(&set));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA00A, (uint32_t[]){ 0x42, 0 }, 2));
    atomic_bool cancelled = false;
    atomic_uint pending = 0;
    static uint8_t reference[PAD], metadata[RL_ORBIS_PAGE];
    for (unsigned mode = 0; mode < 3; ++mode) {
        CHECK(htile_targets(&set, &z, true, 0xf0));
        z.write = mode == 0;
        z.stencil_write = mode != 2;
        if (!z.stencil_write)
            z.front.pass = z.back.pass = 0;
        set.count = 8;
        set.format = 0x44444444;
        set.shader_mask = 0x1111111f;
        for (unsigned i = 1; i < set.count; ++i) {
            uint64_t addr = tiled + SECOND + HT + (i - 1) * 4096;
            set.colors[i] = (rl_orbis_color){ .image = { addr, HW, HH, 256, 1, 0, 0, HH },
                                              .format = RL_ORBIS_R8, .write_mask = 1 };
        }
        rl_ps_spans *s = submit_collect_planes(p, &set, &z);
        CHECK(s);
        CHECK(!rl_ps_spans_commit(s, &cancelled));
        rl_ps_spans_free(s);
        CHECK(rl_orbis_agc_read(tiled, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, metadata, sizeof metadata));
        CHECK(memcmp(reference, expected, ZOFF));
        CHECK(memcmp(metadata, keys, 4096));
        CHECK((memcmp(reference + ZOFF, expected + ZOFF, SOFF - ZOFF) != 0) == z.write);
        CHECK((memcmp(reference + SOFF, expected + SOFF, SECOND - SOFF) != 0) == z.stencil_write);
        CHECK((memcmp(reference + SECOND, expected + SECOND, HT) != 0) == (z.write || z.stencil_write));
        for (unsigned i = 1; i < set.count; ++i)
            CHECK_EQ(reference[SECOND + HT + (i - 1) * 4096], 0x80 + i);
        CHECK(dcc_initial());
        rl_ps_draw_range ranges[12];
        unsigned count = submit_planes(&set, &z, ranges);
        CHECK_EQ(count, 12);
        rl_ps_submit submit = {0};
        CHECK(!rl_ps_submit_begin(&submit, RL_PS_ISOLATED_FIXTURE, ranges, count, &pending, &cancelled));
        s = submit_collect_planes(p, &set, &z);
        CHECK(s && dcc_intact());
        CHECK(!rl_ps_submit_recheck(&submit, RL_PS_COMPLETE));
        CHECK(!rl_ps_submit_publish(&submit, rl_ps_spans_publish_locked, s));
        CHECK_EQ(submit.action, RL_PS_COMMITTED);
        rl_ps_spans_free(s);
        CHECK(rl_orbis_agc_read(tiled, actual, PAD) && !memcmp(actual, reference, PAD));
        CHECK(rl_orbis_agc_read(linear, observed, sizeof observed) && !memcmp(observed, metadata, sizeof metadata));
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_ps_submit_missing)
{
    rl_ps_colors set;
    rl_orbis_depth z;
    CHECK(setup(&set));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA00A, (uint32_t[]){ 0x42, 0 }, 2));
    atomic_bool cancelled = false;
    atomic_uint pending = 0;
    for (unsigned mode = 0; mode < 7; ++mode) {
        CHECK(htile_targets(&set, &z, true, 0xf0));
        z.write = mode < 2;
        rl_ps_draw_range ranges[12];
        unsigned count = submit_planes(&set, &z, ranges);
        if (mode < 3) {
            unsigned omit = (unsigned[]){ 0, 4, 2 }[mode];
            --count;
            memmove(ranges + omit, ranges + omit + 1, (count - omit) * sizeof *ranges);
        } else if (mode == 3) {
            ranges[2].target = true;
        } else if (mode == 4) {
            --ranges[4].bytes;
        } else if (mode == 6) {
            ranges[count++] = (rl_ps_draw_range){ tiled + SECOND + HT, 4, true };
        }
        rl_ps_submit submit = {0};
        CHECK(!rl_ps_submit_begin(&submit, RL_PS_ISOLATED_FIXTURE, ranges, count, &pending, &cancelled));
        rl_ps_spans *s = submit_collect_planes(p, &set, &z);
        CHECK(s && dcc_intact());
        CHECK(!rl_ps_submit_recheck(&submit, RL_PS_COMPLETE));
        if (mode == 5)
            CHECK(rl_orbis_agc_write(tiled + ZOFF, expected + ZOFF, 4));
        const char *why = rl_ps_submit_publish(&submit, rl_ps_spans_publish_locked, s);
        if (!mode) {
            CHECK(why && !strcmp(why, "PS spans DCC target"));
        } else if (mode == 1 || mode == 4) {
            CHECK(why && !strcmp(why, "PS spans HTILE target"));
        } else if (mode == 5) {
            CHECK(!why && submit.action == RL_PS_RESTART);
            CHECK(rl_ps_submit_recheck(&submit, RL_PS_STOP));
        } else if (mode == 6) {
            CHECK(why && !strcmp(why, "PS spans unused target"));
        } else {
            CHECK(why && !strcmp(why, "PS spans input"));
        }
        CHECK(dcc_intact());
        rl_ps_spans_free(s);
    }
    rl_orbis_pm4_free(p);
}
