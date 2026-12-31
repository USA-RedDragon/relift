/** @file rdna_profile_test.inc
 * @brief Check the retired control and the ISA evidence boundary without authorizing a draw. */
#include "rdna_profile.h"

TEST(pm4_rdna_profile_control)
{
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    const char *const settings[] = {
        NULL, "", "*", "all", "1", "TRUE", "AgcFilledNgg", "AgcFastUnitTriangle", "agcrdna2geometry",
        "AgcRdna2GeometryExtra", "xAgcRdna2Geometry", " AgcRdna2Geometry", "other,AgcRdna2Geometry ,more",
    };
    for (unsigned i = 0; i < sizeof settings / sizeof *settings; ++i) {
        CHECK_EQ(window_assumption(settings[i]), 0);
        CHECK(rl_orbis_local_control("AgcFilledNgg") == (settings[i] && !strcmp(settings[i], "AgcFilledNgg")));
    }
    CHECK_EQ(window_assumption("AgcRdna2Geometry"), 0);
    CHECK(!rl_orbis_local_control("AgcFilledNgg"));
    CHECK_EQ(window_assumption("*,other,,AgcRdna2Geometry,AgcFilledNgg"), 0);
    CHECK(rl_orbis_local_control("AgcFilledNgg"));
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
}

TEST(pm4_rdna_profile_facts)
{
    const unsigned facts[] = {
        RL_RDNA_ENTRY_STATE, RL_RDNA_DUMMY_EXEC, RL_RDNA_MERGED_LAYOUT, RL_RDNA_USER_ORDER,
        RL_RDNA_WORKGROUP_LIMIT, RL_RDNA_BARRIER, RL_RDNA_ALLOC_REQUEST, RL_RDNA_ALLOC_FIELDS,
        RL_RDNA_MESSAGE_SENT, RL_RDNA_EXPORT_WAIT, RL_RDNA_EXPORT_ORDER,
    };
    unsigned seen = 0;
    for (unsigned i = 0; i < sizeof facts / sizeof *facts; ++i) {
        CHECK(!(seen & facts[i]));
        seen |= facts[i];
    }
    CHECK_EQ(seen, (1u << 11) - 1);
    const unsigned evidence[] = {
        RL_RDNA_SOURCE_REG_FIELDS, RL_RDNA_SOURCE_FAST_SIZE, RL_RDNA_SOURCE_MESH_CONFIG,
        RL_RDNA_SOURCE_MESH_WAVES, RL_RDNA_SOURCE_THREAD_INDEX, RL_RDNA_SOURCE_GROUP_COUNTS,
        RL_RDNA_SOURCE_USERS8, RL_RDNA_SOURCE_NGG_VGPRS, RL_RDNA_SOURCE_PASSTHROUGH,
        RL_RDNA_SOURCE_OFFSET_PAIR, RL_RDNA_SOURCE_FLAT_ID, RL_RDNA_SOURCE_INDEXED_GROUP,
        RL_RDNA_SOURCE_MESH_ORDER, RL_RDNA_SOURCE_HIDDEN_THREADS, RL_RDNA_SOURCE_WAVE_ZERO_SEND,
        RL_RDNA_SOURCE_VERT_IN_LANE, RL_RDNA_SOURCE_MESH_SEND,
    };
    for (unsigned i = 0; i < sizeof evidence / sizeof *evidence; ++i) {
        CHECK_EQ(evidence[i], 1u << (12 + i));
        CHECK(!(seen & evidence[i]));
    }
}

TEST(pm4_rdna_profile_stops)
{
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        CHECK_EQ(window_assumption(enabled ? "AgcRdna2Geometry" : NULL), 0);
        fast_case point = { 0 };
        CHECK(fast_start(&point, &fast_pin));
        point.e.has_opaque_context = true;
        const char *stop = fast_try(&point, 1);
        CHECK(stop && !strcmp(stop, "FAST opaque context unwritten"));
        rl_orbis_pm4_free(point.p);
        event_fixture triangle = { 0 };
        rl_orbis_pm4 *p = event_prepare(&triangle);
        CHECK(p && !triangle.stop);
        CHECK(fast_fixture_reg(p, 0x2C8A, 0x006C0007));
        stop = rl_orbis_fast_unit_event(p, &triangle.packet, &triangle.draw, &triangle.event);
        CHECK(stop && !strcmp(stop, "unit debug"));
        rl_orbis_pm4_free(p);
    }
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
}
