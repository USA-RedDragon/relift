/** @file rdna_profile_test.inc
 * @brief Exercise the shared switch without authorizing a draw. */
#include "rdna_profile.h"

TEST(pm4_rdna_profile_control)
{
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    const char *const denied[] = {
        NULL, "", "*", "all", "1", "TRUE", "AgcFilledNgg", "AgcFastUnitTriangle", "agcrdna2geometry",
        "AgcRdna2GeometryExtra", "xAgcRdna2Geometry", " AgcRdna2Geometry", "other,AgcRdna2Geometry ,more",
    };
    for (unsigned i = 0; i < sizeof denied / sizeof *denied; ++i) {
        CHECK_EQ(window_assumption(denied[i]), 0);
        CHECK(!rl_orbis_rdna_profile_get());
        CHECK(!rl_orbis_rdna_profile_valid(NULL));
        CHECK(!rl_orbis_rdna_profile_require(NULL, RL_RDNA_DUMMY_EXEC));
    }
    CHECK_EQ(window_assumption("AgcRdna2Geometry"), 0);
    const rl_orbis_rdna_profile *profile = rl_orbis_rdna_profile_get();
    CHECK(profile && rl_orbis_rdna_profile_valid(profile));
    CHECK(!rl_orbis_rdna_profile_valid(NULL));
    const rl_orbis_rdna_profile *foreign = (const void *)&profile;
    CHECK(!rl_orbis_rdna_profile_valid(foreign));
    CHECK(!rl_orbis_rdna_profile_require(foreign, RL_RDNA_MERGED_LAYOUT));
    CHECK(!rl_orbis_rdna_profile_require(profile, 0));
    CHECK(!rl_orbis_rdna_profile_require(profile, RL_RDNA_SOURCE_USERS8 | RL_RDNA_USER_ORDER));
    CHECK(!rl_orbis_rdna_profile_require(profile, UINT32_MAX));
    for (unsigned bit = 11; bit < 32; ++bit)
        CHECK(!rl_orbis_rdna_profile_require(profile, 1u << bit));
    CHECK_EQ(window_assumption("*,other,,AgcRdna2Geometry,more"), 0);
    CHECK(rl_orbis_rdna_profile_get() == profile);
    CHECK_EQ(window_assumption("*"), 0);
    CHECK(!rl_orbis_rdna_profile_valid(profile));
    CHECK(!rl_orbis_rdna_profile_require(profile, RL_RDNA_DUMMY_EXEC));
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
}

TEST(pm4_rdna_profile_facts)
{
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    CHECK_EQ(window_assumption("other,AgcRdna2Geometry"), 0);
    const rl_orbis_rdna_profile *profile = rl_orbis_rdna_profile_get();
    const unsigned facts[] = {
        RL_RDNA_ENTRY_STATE, RL_RDNA_DUMMY_EXEC, RL_RDNA_MERGED_LAYOUT, RL_RDNA_USER_ORDER,
        RL_RDNA_WORKGROUP_LIMIT, RL_RDNA_BARRIER, RL_RDNA_ALLOC_REQUEST, RL_RDNA_ALLOC_FIELDS,
        RL_RDNA_MESSAGE_SENT, RL_RDNA_EXPORT_WAIT, RL_RDNA_EXPORT_ORDER,
    };
    unsigned seen = 0;
    for (unsigned i = 0; i < sizeof facts / sizeof *facts; ++i) {
        CHECK(!(seen & facts[i]));
        seen |= facts[i];
        CHECK(rl_orbis_rdna_profile_require(profile, seen));
        CHECK(rl_orbis_rdna_profile_require(profile, facts[i]));
    }
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
}

TEST(pm4_rdna_profile_stops)
{
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        CHECK_EQ(window_assumption(enabled ? "AgcRdna2Geometry" : NULL), 0);
        CHECK((rl_orbis_rdna_profile_get() != NULL) == (enabled != 0));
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
