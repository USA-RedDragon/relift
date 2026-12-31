/** @file test_fast_unit_inputs.c
 * @brief Effective user slots are not physical scalar or vertex inputs. */
#include "fast_unit_sources.h"
#include "runner.h"

#include <string.h>

static rl_fast_unit_event input_event(void)
{
    rl_fast_unit_event e = {
        .stages = { 0x82030, true }, .rsrc2 = { 1u << 27, true }, .user_count = 32,
    };
    for (unsigned i = 0; i < 32; ++i)
        e.user[i] = (rl_fast_unit_word){ 0x34000000u + i, true };
    e.user[31].value = 0;
    return e;
}

TEST(fast_unit_inputs_slots)
{
    rl_fast_unit_event e = input_event();
    rl_fast_unit_demands d = { .user_count = 32, .count = 32 };
    for (unsigned i = 0; i < 32; ++i)
        d.item[i] = (rl_fast_unit_demand){ RL_UNIT_USER, 31 - i, 0 };
    rl_fast_unit_sources r = rl_orbis_fast_unit_sources(e, d);
    CHECK(!r.stop && r.count == 32 && r.user_count == 32);
    for (unsigned i = 0; i < 32; ++i) {
        CHECK(r.user[i].written && r.user[i].value == e.user[i].value);
        CHECK(r.item[i].origin == RL_UNIT_WRITTEN && !r.item[i].stop);
        CHECK_EQ(r.item[i].value, e.user[31 - i].value);
    }
    e.user[0] = (rl_fast_unit_word){ 0x34000001, true };
    e.user[1] = (rl_fast_unit_word){ 0x34000000, true };
    r = rl_orbis_fast_unit_sources(e, d);
    CHECK(!r.stop && r.item[31].value == 0x34000001 && r.item[30].value == 0x34000000);
    e.user[31].written = false;
    r = rl_orbis_fast_unit_sources(e, d);
    bool refused_unwritten_zero = r.stop && !strcmp(r.stop, "unit input user unwritten");
    CHECK(refused_unwritten_zero);
    CHECK(!r.user[31].written && r.item[0].origin == RL_UNIT_UNKNOWN);
    CHECK(r.item[31].origin == RL_UNIT_WRITTEN && r.item[31].value == 0x34000001);
}

TEST(fast_unit_inputs_origins)
{
    rl_fast_unit_event e = input_event();
    const uint32_t tag[] = { 0x453, 0x647, 0x938 };
    rl_fast_unit_demands d = { .user_count = 32, .count = 3, .item = {
        { RL_UNIT_USER, 0, 0 }, { RL_UNIT_USER, 1, 0 }, { RL_UNIT_USER, 2, 0 },
    } };
    for (unsigned i = 0; i < 3; ++i) {
        e.user[i].value = tag[i];
        d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_VGPR, 5, i };
        d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_VGPR, 8, i };
    }
    d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_VGPR, 0, 0 };
    d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_VGPR, 0, 1 };
    d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_VGPR, 5, 63 };
    d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_SGPR, 8, 0 };
    d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_SGPR, 3, 0 };
    d.item[d.count++] = (rl_fast_unit_demand){ RL_UNIT_EXECZ, 0, 0 };
    rl_fast_unit_sources r = rl_orbis_fast_unit_sources(e, d);
    CHECK(r.stop && !strcmp(r.stop, "unit input VGPR unknown") && r.count == d.count);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(r.item[i].origin == RL_UNIT_WRITTEN && r.item[i].value == tag[i]);
    for (unsigned i = 3; i + 1 < r.count; ++i)
        CHECK(r.item[i].origin == RL_UNIT_UNKNOWN && r.item[i].stop);
    CHECK(r.item[r.count - 1].origin == RL_UNIT_RDNA2 && !r.item[r.count - 1].value);
    d.count = 1;
    d.item[0] = (rl_fast_unit_demand){ RL_UNIT_EXECZ, 0, 0 };
    r = rl_orbis_fast_unit_sources(e, d);
    CHECK(!r.stop && r.item[0].origin == RL_UNIT_RDNA2 && r.item[0].value == 0);
    e.stages.written = false;
    r = rl_orbis_fast_unit_sources(e, d);
    CHECK(r.stop && !strcmp(r.stop, "unit input merged stages") && r.item[0].origin == RL_UNIT_UNKNOWN);
}

TEST(fast_unit_inputs_bounds)
{
    rl_fast_unit_event e = input_event();
    const struct {
        rl_fast_unit_demand demand;
        const char *why;
    } cases[] = {
        { { RL_UNIT_USER, 32, 0 }, "unit input user range" },
        { { RL_UNIT_SGPR, 106, 0 }, "unit input SGPR range" },
        { { RL_UNIT_VGPR, 256, 0 }, "unit input VGPR range" },
        { { RL_UNIT_VGPR, 8, 64 }, "unit input lane range" },
        { { RL_UNIT_SGPR, 105, 0 }, "unit input SGPR unknown" },
        { { RL_UNIT_VGPR, 255, 63 }, "unit input VGPR unknown" },
        { { RL_UNIT_USER, 0, 1 }, "unit input scalar lane" },
        { { RL_UNIT_EXECZ, 1, 0 }, "unit input flag range" },
        { { RL_UNIT_SPECIAL, 0, 0 }, "unit input special unknown" },
        { { 0, 0, 0 }, "unit input kind" },
    };
    rl_fast_unit_demands d = { .user_count = 32, .count = 1 };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        d.item[0] = cases[i].demand;
        rl_fast_unit_sources r = rl_orbis_fast_unit_sources(e, d);
        CHECK(r.stop && !strcmp(r.stop, cases[i].why) && r.item[0].origin == RL_UNIT_UNKNOWN);
    }
    d.item[0] = (rl_fast_unit_demand){ RL_UNIT_USER, 1, 0 };
    d.user_count = 1;
    rl_fast_unit_sources r = rl_orbis_fast_unit_sources(e, d);
    CHECK(r.stop && !strcmp(r.stop, "unit input user count"));
    e.user_count = 1;
    r = rl_orbis_fast_unit_sources(e, d);
    CHECK(r.stop && !strcmp(r.stop, "unit input user count"));
    e.rsrc2.value = 2;
    r = rl_orbis_fast_unit_sources(e, d);
    CHECK(r.stop && !strcmp(r.stop, "unit input user range") && !r.user[1].written);
    e.rsrc2.written = false;
    r = rl_orbis_fast_unit_sources(e, d);
    CHECK(r.stop && !strcmp(r.stop, "unit input RSRC2 unwritten"));
    d.count = RL_UNIT_DEMAND_LIMIT + 1;
    r = rl_orbis_fast_unit_sources(e, d);
    CHECK(r.stop && !strcmp(r.stop, "unit input demand count") && !r.count);
}
