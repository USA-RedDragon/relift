/**
 * @file test_pm4.c
 * @brief The PM4 front end on synthetic command streams the tests assemble
 * from the packet values of pm4.h: register writes into each space of both
 * profiles, indirect buffers and their nesting limit, the failures that
 * name an unknown opcode, a type 0 packet and an out-of-range register, and
 * the draw and dispatch callbacks with the register file at the packet.
 * Guest memory is a host buffer behind the front end's read hook.
 */
#include "pm4.h"
#include "pm4_shadow.h"
#include "pm4_pair.h"
#include "fragment_cache.h"
#include "unchanged.h"
#include "orbis_int.h"
#include "surface_gfx10.h"
#include "draw.h"
#include "graphics.h"
#include "orbis_int.h"
#include "compute.h"
#include "vkdev.h"
#include "vkg_types.h"
#include "vkacct_native.h"
#include "runner.h"
#include "test_pixel_vm.h"
#include "pixel_rg.h"

TEST(pm4_linked_rg_masks)
{
    rl_orbis_color color = { .format = RL_ORBIS_RG8, .write_mask = 3 };
    rl_orbis_graphics ps = { .requirements = RL_ORBIS_PS_PERSP_PARAM0, .shader_mask = 3 };
    CHECK(rl_orbis_rg_target(&ps, &color, 4, 3));
    CHECK(!rl_orbis_rg_target(&ps, &color, 4, 15));
    CHECK(!rl_orbis_rg_target(&ps, &color, 5, 3));
    color.write_mask = 1;
    CHECK(!rl_orbis_rg_target(&ps, &color, 4, 3));
    color.write_mask = 3;
    color.blend = true;
    CHECK(!rl_orbis_rg_target(&ps, &color, 4, 3));
    color.blend = false;
    color.format = RL_ORBIS_RGBA8;
    CHECK(!rl_orbis_rg_target(&ps, &color, 4, 3));
    color.format = RL_ORBIS_RG16F;
    CHECK(!rl_orbis_rg_target(&ps, &color, 4, 3));
    ps.requirements |= RL_ORBIS_PS_PARAM0_ZW;
    CHECK(!rl_orbis_rg_target(&ps, &color, 4, 3));
    ps.requirements |= RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP;
    CHECK(rl_orbis_rg_target(&ps, &color, 4, 3));
    ps.requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_DISCARD;
    CHECK(rl_orbis_rg_target(&ps, &color, 4, 3));
    ps.requirements = RL_ORBIS_PS_PERSP_PARAM0;
    ps.shader_mask = 0;
    color.format = RL_ORBIS_RGBA8;
    color.write_mask = 15;
    color.blend = true;
    CHECK(rl_orbis_rg_target(&ps, &color, 4, 15));
    ps.shader_mask = 3;
    ps.requirements = RL_ORBIS_PS_NO_LIVE_INPUTS;
    CHECK(!rl_orbis_rg_target(&ps, &color, 4, 3));
    ps.shader_mask = 0;
    CHECK(rl_orbis_rg_target(&ps, &color, 4, 15));
}

#include <stdlib.h>
#include <string.h>

enum { BASE = 0x10000, WORDS = 0x14000 };

static uint32_t g_mem[WORDS];

static bool read_mem(uint64_t addr, void *dst, size_t n)
{
    if (addr < BASE || addr - BASE > sizeof g_mem || n > sizeof g_mem - (addr - BASE))
        return false;
    memcpy(dst, (const uint8_t *)g_mem + (addr - BASE), n);
    return true;
}

static uint32_t hdr(uint32_t opcode, uint32_t body)
{
    return (3u << 30) | ((body - 1) << 16) | (opcode << 8);
}

typedef struct seen {
    unsigned draws, dispatches;
    rl_orbis_pm4_draw draw;
    rl_orbis_pm4_dispatch dispatch;
    uint32_t sh_at_draw, ctx_at_draw;
} seen;

static bool on_draw(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    (void)k;
    seen *s = user;
    s->draws++;
    s->draw = *d;
    s->sh_at_draw = rl_orbis_pm4_reg(p, 0x2C0C);
    s->ctx_at_draw = rl_orbis_pm4_reg(p, 0xA0A0);
    return true;
}

static bool on_dispatch(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    (void)packet;
    (void)p;
    seen *s = user;
    s->dispatches++;
    s->dispatch = *d;
    return true;
}

static rl_orbis_pm4 *make(const rl_orbis_pm4_profile *prof, seen *s)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(prof, (rl_orbis_pm4_callbacks){ .user = s, .draw = on_draw, .dispatch = on_dispatch });
    if (p)
        p->read = read_mem;
    return p;
}

TEST(pm4_set_reg_packets_write_each_space_of_both_profiles)
{
    memset(g_mem, 0, sizeof g_mem);
    uint32_t w[] = {
        hdr(RL_PM4_SET_SH_REG, 3), 0x0C, 0x11, 0x22,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0xA0, 0x33,
        hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x240, 0x44,
        0x80000000u,
        hdr(RL_PM4_NOP, 2), 0xdead, 0xbeef,
    };
    memcpy(g_mem, w, sizeof w);
    const rl_orbis_pm4_profile *profs[] = { &rl_orbis_pm4_gfx7, &rl_orbis_pm4_gfx10 };
    for (unsigned i = 0; i < 2; i++) {
        seen s = { 0 };
        rl_orbis_pm4 *p = make(profs[i], &s);
        CHECK(p != NULL);
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof w / 4));
        CHECK_EQ(rl_orbis_pm4_reg(p, 0x2C0C), 0x11);
        CHECK_EQ(rl_orbis_pm4_reg(p, 0x2C0D), 0x22);
        CHECK_EQ(rl_orbis_pm4_reg(p, 0xA0A0), 0x33);
        CHECK_EQ(rl_orbis_pm4_reg(p, 0xC240), 0x44);
        CHECK_EQ(p->packets, 4);
        rl_orbis_pm4_free(p);
    }
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx7, &s);
    uint32_t c[] = { hdr(RL_PM4_SET_CONFIG_REG, 2), 0x10, 0x55 };
    memcpy(g_mem, c, sizeof c);
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2010), 0x55);
    rl_orbis_pm4_free(p);
    p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(!rl_orbis_pm4_run(p, BASE, 3));
    CHECK(strstr(p->error, "opcode 0x68 in profile gfx10.3") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_loads_direct_indirect_register_pairs_without_partial_invalid_writes)
{
    const struct { uint32_t opcode, space, limit; const char *name; } cases[] = {
        { 0x9f, 0xa000, 0x2000, "LOAD_CONTEXT_REG_INDEX" },
        { 0x63, 0x2c00, 0x0400, "LOAD_SH_REG_INDEX" },
        { 0x64, 0xc000, 0x4000, "LOAD_UCONFIG_REG_INDEX" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        uint32_t second = i == 2 ? 0x243 : 0x0a;
        uint32_t w[] = { hdr(cases[i].opcode, 4), BASE + 32, 0, 0x80000000u, 2, 0, 0, 0,
                         0x08, 0x11223344, second, 0xaabbccdd };
        memcpy(g_mem, w, sizeof w);
        seen s = { 0 };
        rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
        CHECK(p != NULL);
        p->index_type_invalid = true;
        bool ok = rl_orbis_pm4_run(p, BASE, 5);
        if (!ok)
            fprintf(stderr, "%s\n", p->error);
        CHECK(ok);
        CHECK_EQ(rl_orbis_pm4_reg(p, cases[i].space + 8), 0x11223344);
        CHECK_EQ(rl_orbis_pm4_reg(p, cases[i].space + 9), 0);
        CHECK_EQ(rl_orbis_pm4_reg(p, cases[i].space + second), 0xaabbccdd);
        CHECK_EQ(p->index_type_invalid, i != 2);
        rl_orbis_pm4_free(p);

        g_mem[10] = cases[i].limit;
        p = make(&rl_orbis_pm4_gfx10, &s);
        CHECK(p != NULL);
        CHECK(!rl_orbis_pm4_run(p, BASE, 5));
        CHECK(strstr(p->error, cases[i].name) != NULL);
        CHECK(strstr(p->error, "register offset") != NULL);
        CHECK_EQ(rl_orbis_pm4_reg(p, cases[i].space + 8), 0);
        rl_orbis_pm4_free(p);

        g_mem[1] = BASE + sizeof g_mem;
        p = make(&rl_orbis_pm4_gfx10, &s);
        CHECK(p != NULL);
        CHECK(!rl_orbis_pm4_run(p, BASE, 5));
        CHECK(strstr(p->error, cases[i].name) != NULL && strstr(p->error, "unreadable") != NULL);
        rl_orbis_pm4_free(p);
    }
}

TEST(pm4_a_register_write_outside_its_range_fails_naming_it)
{
    uint32_t w[] = { hdr(RL_PM4_SET_SH_REG, 3), 0x3FF, 1, 2 };
    memcpy(g_mem, w, sizeof w);
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(!rl_orbis_pm4_run(p, BASE, 4));
    CHECK(strstr(p->error, "SET_SH_REG of 2 registers from 0xbffc") != NULL);
    CHECK(strstr(p->error, "at 0x10000") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_unknown_opcodes_and_type_0_packets_fail_at_their_address)
{
    uint32_t w[] = { hdr(RL_PM4_NOP, 1), 0, hdr(0x47, 1), 0 };
    memcpy(g_mem, w, sizeof w);
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(!rl_orbis_pm4_run(p, BASE, 4));
    CHECK(strstr(p->error, "opcode 0x47 in profile gfx10.3 at 0x10008") != NULL);
    g_mem[0] = 0x00001234u;
    CHECK(!rl_orbis_pm4_run(p, BASE, 1));
    CHECK(strstr(p->error, "type 0 packet") != NULL);
    g_mem[0] = hdr(RL_PM4_NOP, 8);
    CHECK(!rl_orbis_pm4_run(p, BASE, 4));
    CHECK(strstr(p->error, "past the buffer's end") != NULL);
    CHECK(!rl_orbis_pm4_run(p, 0x9000, 1));
    CHECK(strstr(p->error, "not mapped") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_indirect_buffers_run_chain_and_stop_past_two_levels)
{
    memset(g_mem, 0, sizeof g_mem);
    uint64_t ib1 = BASE + 0x100, ib2 = BASE + 0x200, ib3 = BASE + 0x300;
    uint32_t ring[] = { hdr(RL_PM4_INDIRECT_BUFFER, 3), (uint32_t)ib1, 0, 7 };
    uint32_t one[] = { hdr(RL_PM4_SET_SH_REG, 2), 0x0C, 1, hdr(RL_PM4_INDIRECT_BUFFER, 3), (uint32_t)ib2, 0, 3 };
    uint32_t two[] = { hdr(RL_PM4_SET_SH_REG, 2), 0x0D, 2 };
    memcpy(g_mem, ring, sizeof ring);
    memcpy(g_mem + 0x40, one, sizeof one);
    memcpy(g_mem + 0x80, two, sizeof two);
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx7, &s);
    CHECK(rl_orbis_pm4_run(p, BASE, 4));
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2C0C), 1);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2C0D), 2);
    uint32_t deep[] = { hdr(RL_PM4_INDIRECT_BUFFER, 3), (uint32_t)ib3, 0, 4 };
    memcpy(g_mem + 0x80, deep, sizeof deep);
    g_mem[0x46] = 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, 4));
    CHECK(strstr(p->error, "nests deeper than 2 levels at 0x10200") != NULL);
    uint32_t chained[] = { hdr(RL_PM4_INDIRECT_BUFFER, 3), (uint32_t)ib2, 0, 3u | (1u << 20), hdr(0x47, 1), 0 };
    uint32_t tail[] = { hdr(RL_PM4_SET_SH_REG, 2), 0x0E, 3 };
    memcpy(g_mem, chained, sizeof chained);
    memcpy(g_mem + 0x80, tail, sizeof tail);
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2C0E), 3);
    rl_orbis_pm4_free(p);
}

TEST(pm4_chained_buffers_jump_in_place_and_a_self_chain_stops)
{
    memset(g_mem, 0, sizeof g_mem);
    enum { SEGMENTS = 1000 };
    for (uint32_t i = 0; i < SEGMENTS; i++) {
        uint32_t *w = g_mem + i * 4;
        w[0] = hdr(RL_PM4_INDIRECT_BUFFER, 3);
        w[1] = (uint32_t)(BASE + (i + 1) * 16);
        w[2] = 0;
        w[3] = (i + 1 < SEGMENTS ? 4u : 3u) | (1u << 20);
    }
    uint32_t tail[] = { hdr(RL_PM4_SET_SH_REG, 2), 0x0C, 0x77 };
    memcpy(g_mem + SEGMENTS * 4, tail, sizeof tail);
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(rl_orbis_pm4_run(p, BASE, 4));
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2C0C), 0x77);
    CHECK_EQ(p->hops, SEGMENTS);
    uint32_t self[] = { hdr(RL_PM4_INDIRECT_BUFFER, 3), BASE, 0, 4u | (1u << 20) };
    memcpy(g_mem, self, sizeof self);
    CHECK(!rl_orbis_pm4_run(p, BASE, 4));
    CHECK(strstr(p->error, "chains more than 65536 times in one submit at 0x10000") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_draw_reports_independent_state_without_addresses)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x204, 1, 1 << 16,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x202, 0xCC0010,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x8E, 0xFF,
        hdr(RL_PM4_SET_CONTEXT_REG, 4), 0x31B, (2 << 26) | (5 << 13) | 3, (1 << 28) | (1 << 13) | 40, 2 << 12,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B0, 4 << 28,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B8, 27 << 14,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 2, (1u << 30) | (1 << 26) | (4 << 13) | 9,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x32B, 1 << 28,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 3,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x10, (1 << 29) | (3 << 16) | (31 << 4) | 7,
        hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x242, 55,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 2, 0xDEADBEEF, 0xFACECAFE, 3, 64,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 0);
    CHECK(strstr(p->detail, "topology=55") && strstr(p->detail, "target0.format=10 tiling=27") &&
          strstr(p->detail, "depth.format=3 tiling=31") && strstr(p->detail, "blend0.enable=0"));
    const char *fields[] = { "USE_OPAQUE", "INDEX_BASE_HI", "MAX_SIZE", "VGT_PRIMITIVE_TYPE", "VTX_WINDOW_OFFSET_ENABLE",
                             "UCP_ENA", "CB_COLOR0_INFO.DCC_ENABLE", "FAST_CLEAR", "CB_COLOR1_INFO.DCC_ENABLE",
                             "STENCIL_ENABLE", "HTILE", "NUM_SAMPLES",
                             "DCC_ENABLE layout=27 format=10 type=0 samples=4 layers=3..5 mip=2 max_mip=4",
                             "HTILE) layout=31 format=3 samples=2 layers=9..2052 mip=1 max_mip=3" };
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
        CHECK(strstr(p->error, fields[i]) != NULL);
    CHECK(!strstr(p->error, " at 0x") && !strstr(p->error, "deadbeef") && !strstr(p->error, "facecafe"));
    rl_orbis_pm4_packet pkt = { .opcode = RL_PM4_DRAW_INDEX_2 };
    rl_orbis_pm4_detail(p, "%20000s", "test");
    rl_orbis_pm4_fail(p, &pkt, "%20000s", "test");
    CHECK(strstr(p->detail, "\n[report cut]\n") && strstr(p->error, "\n[report cut]\n"));
    CHECK(rl_orbis_pm4_run(p, BASE, 0));
    CHECK(!p->detail[0] && !p->error[0]);
    rl_orbis_pm4_free(p);

    p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    uint32_t draw[] = { hdr(RL_PM4_DRAW_INDEX_2, 5), 3, 0, 0, 3, 64 };
    memcpy(g_mem, draw, sizeof draw);
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof draw / 4));
    CHECK(strstr(p->detail, "GE_CNTL=unset") && strstr(p->detail, "VGT_SHADER_STAGES_EN=unset") &&
          strstr(p->detail, "VGT_GS_ONCHIP_CNTL=unset") && strstr(p->detail, "GE_MAX_OUTPUT_PER_SUBGROUP=unset") &&
          strstr(p->detail, "GE_INDX_OFFSET=unset") && strstr(p->detail, "VGT_MULTI_PRIM_IB_RESET_EN=unset"));
    uint32_t setup[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2D5, (1u << 25) | (1u << 22),
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x291, 32 | (9 << 11) | (9 << 22),
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1FF, 32,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2A5, 0,
        hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x243, 1,
        hdr(0x64, 4), BASE + 80, 0, 0x80000000u, 2,
        0x25B, (1 << 18) | (32 << 9) | 9, 0x24A, 0,
    };
    memcpy(g_mem, setup, sizeof setup);
    CHECK(rl_orbis_pm4_run(p, BASE, 20));
    memcpy(g_mem, draw, sizeof draw);
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof draw / 4));
    CHECK(strstr(p->detail, "GE_CNTL=0x00044009 written") && strstr(p->detail, "GS_W32_EN=1") &&
          strstr(p->detail, "PRIMGEN_PASSTHRU_EN=1") && strstr(p->detail, "VERT_GRP_SIZE=32 PRIM_GRP_SIZE=9") &&
          strstr(p->detail, "ES_VERTS_PER_SUBGRP=32 GS_PRIMS_PER_SUBGRP=9 GS_INST_PRIMS_IN_SUBGRP=9") &&
          strstr(p->detail, "GE_MAX_OUTPUT_PER_SUBGROUP=0x00000020 written") &&
          strstr(p->detail, "VGT_MULTI_PRIM_IB_RESET_EN=0x00000000 written") &&
          strstr(p->detail, "GE_INDX_OFFSET=0x00000000 written") && strstr(p->detail, "VGT_INDX_OFFSET=unset") &&
          strstr(p->detail, "index_count=3") && strstr(p->detail, "index_width=32"));
    CHECK(!strstr(p->error, "GS_W32_EN=") && !strstr(p->error, "index_count="));
    rl_orbis_pm4_free(p);
}

static bool write_window(rl_orbis_pm4 *p)
{
    const uint32_t words[] = { hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x81, 0x80000000, 0x40004000 };
    memcpy(g_mem + WORDS - 4, words, sizeof words);
    return p && rl_orbis_pm4_run(p, BASE + (WORDS - 4) * 4, 4);
}

#include "fast_launch_test.inc"
#include "fast_unit_launch_test.h"
#include "fast_unit_event_test.h"

TEST(pm4_gfx10_direct_draws_validate_before_callbacks)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    uint32_t words[] = { hdr(0x2F, 1), 7, hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 6, 2 };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, 5));
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xC24D), 7);
    CHECK_EQ(s.draws, 1);
    const struct {
        uint32_t w[6];
        const char *reason;
    } bad[] = {
        { { hdr(0x2F, 2), 8, 0 }, "NUM_INSTANCES" },
        { { hdr(0x2F, 1) | 1, 8 }, "NUM_INSTANCES" },
        { { hdr(RL_PM4_DRAW_INDEX_AUTO, 2) | 1, 3, 2 }, "predicate" },
        { { hdr(RL_PM4_DRAW_INDEX_AUTO, 3), 3, 2, 0 }, "DRAW_INDEX_AUTO" },
        { { hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 0 }, "SOURCE_SELECT" },
        { { hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 66 }, "USE_OPAQUE" },
        { { hdr(RL_PM4_DRAW_INDEX_2, 5), 3, 0, 0x10000, 3, 0 }, "INDEX_BASE_HI" },
        { { hdr(RL_PM4_DRAW_INDEX_2, 5), 3, 0, 0, 4, 0 }, "MAX_SIZE" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        memcpy(g_mem, bad[i].w, sizeof bad[i].w);
        CHECK(!rl_orbis_pm4_run(p, BASE, 6));
        CHECK(strstr(p->error, bad[i].reason) != NULL);
        CHECK((strstr(p->error, "at 0x10000") != NULL) == (i < 2));
        CHECK_EQ(rl_orbis_pm4_reg(p, 0xC24D), 7);
        CHECK_EQ(s.draws, 1);
    }
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_rectangle_pair)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    uint32_t words[] = {
        hdr(0x7A, 2), 0x10000242, 4,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x29B, 2,
        hdr(0x2F, 1), 1,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 1);
    CHECK_EQ(s.draw.primitive, RL_ORBIS_PRIM_TRIANGLES);
    g_mem[2] = 7;
    g_mem[5] = 3;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 2);
    CHECK_EQ(s.draw.primitive, 7);
    CHECK_EQ(s.draw.count, 3);
    const uint32_t other[][2] = { { 7, 2 }, { 17, 3 }, { 7, 0x103 }, { 0x107, 3 } };
    for (unsigned i = 0; i < sizeof other / sizeof *other; ++i) {
        g_mem[2] = other[i][0];
        g_mem[5] = other[i][1];
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
        CHECK(strstr(p->error, "unsupported VGT_PRIMITIVE_TYPE") != NULL);
    }
    g_mem[2] = 7;
    g_mem[5] = 3;
    g_mem[9] = 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "rectangle requires") != NULL);
    CHECK_EQ(s.draws, 2);
    rl_orbis_pm4_free(p);
}

static int window_assumption(const char *value);

static bool multi_release(uint64_t addr, const void *src, size_t n)
{
    if (addr != BASE + 0x608 || n != 4)
        return false;
    memcpy(g_mem + 0x608 / 4, src, n);
    return true;
}

TEST(pm4_gfx10_multi_counted_release)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    p->ordered_memory = true;
    p->write = multi_release;
    enum { ARGS = BASE + 0x400, COUNT = BASE + 0x600, DONE = COUNT + 8 };
    uint32_t words[] = {
        0xc0021100, 1, ARGS, 0,
        0xc0012600, BASE + 0x800, 0, 0xc0001300, 9,
        0xc0017904, 0x342, 0xc6000005,
        0xc0083800, 4, 0x280, 0x280, 0x40000280, 2, COUNT, 0, 24, 0,
        0xc0017904, 0x342, 0xc6000000,
        0xc0064900, 0x514, 0x20000000, DONE, 0, 0xcafe, 0, 0,
    };
    const uint32_t records[] = { 0xbad, 3, 1, 0, 0, 0, 0xbad, 6, 2, 3, 0, 0, 0xbad, 6, 3, 8, 9, 9 };
    memcpy(g_mem, words, sizeof words);
    memcpy(g_mem + (ARGS - BASE) / 4, records, sizeof records);
    g_mem[(COUNT - BASE) / 4] = 3;
    CHECK_EQ(window_assumption("sceAgcDcbDrawIndexIndirectMulti,sceAgcDcbDrawIndirectMulti"), 0);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 2);
    CHECK_EQ(s.draw.count, 6);
    CHECK_EQ(s.draw.instances, 2);
    CHECK_EQ(s.draw.index_addr, BASE + 0x806);
    CHECK_EQ(g_mem[(DONE - BASE) / 4], 0xcafe);
    g_mem[(COUNT - BASE) / 4] = 0;
    g_mem[(DONE - BASE) / 4] = 0;
    g_mem[2] = BASE + sizeof g_mem;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 2);
    CHECK_EQ(g_mem[(DONE - BASE) / 4], 0xcafe);
    g_mem[(COUNT - BASE) / 4] = 1;
    const struct { unsigned at, value; } bad[] = {
        { 23, 0x343 }, { 24, 0xc6000001 }, { 12, 0xc0083801 }, { 16, 0xc0000280 },
        { 18, COUNT + 2 }, { 19, 0x10000 }, { 20, 16 }, { 13, 3 }, { 21, 2 },
        { 2, BASE + sizeof g_mem }, { 17, UINT32_MAX },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        memcpy(g_mem, words, sizeof words);
        g_mem[bad[i].at] = bad[i].value;
        g_mem[(DONE - BASE) / 4] = 0;
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
        CHECK_EQ(g_mem[(DONE - BASE) / 4], 0);
        CHECK_EQ(s.draws, 2);
    }
    memcpy(g_mem, words, sizeof words);
    g_mem[12] = 0xc0082c00;
    g_mem[16] = 0x280;
    g_mem[18] = 0;
    g_mem[21] = 2;
    g_mem[(ARGS - BASE) / 4 + 9] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 4);
    CHECK_EQ(s.draw.opcode, RL_PM4_DRAW_INDEX_AUTO);
    CHECK_EQ(s.draw.instances, 2);
    CHECK_EQ(g_mem[(DONE - BASE) / 4], 0xcafe);
    CHECK_EQ(window_assumption(NULL), 0);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_single_instance_index_packing)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    uint32_t words[] = {
        hdr(0x2F, 1), 2,
        hdr(0x7A, 2), 0x10000242, 4,
        hdr(0x7A, 2), 0x20000243, 0x4000,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 6, BASE + 0x400, 0, 6, 0,
        hdr(0x26, 2), BASE + 0x400, 0,
        hdr(0x13, 1), 6,
        hdr(RL_PM4_DRAW_INDEX_OFFSET_2, 4), 6, 3, 3, 0,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "VGT_INDEX_TYPE[14]") != NULL);
    CHECK_EQ(s.draws, 0);
    g_mem[1] = 1;
    CHECK(rl_orbis_pm4_run(p, BASE, 2));
    memcpy(g_mem, words + 2, 6 * sizeof *words);
    memcpy(g_mem + 6, words, 2 * sizeof *words);
    CHECK(!rl_orbis_pm4_run(p, BASE, 14));
    CHECK(strstr(p->error, "VGT_INDEX_TYPE[14]") != NULL);
    CHECK_EQ(s.draws, 0);
    memcpy(g_mem, words, sizeof words);
    g_mem[1] = 1;
    const unsigned strides[] = { 2, 4, 1 };
    for (unsigned i = 0; i < 3; ++i) {
        g_mem[7] = 0x4000 | i;
        CHECK(rl_orbis_pm4_run(p, BASE, 14));
        CHECK_EQ(s.draw.index_stride, strides[i]);
        CHECK_EQ(s.draw.instances, 1);
        CHECK_EQ(s.draw.index_addr, BASE + 0x400);
        CHECK(rl_orbis_pm4_run(p, BASE + 14 * 4, sizeof words / 4 - 14));
        CHECK_EQ(s.draw.index_addr, BASE + 0x400 + 3 * strides[i]);
        CHECK_EQ(rl_orbis_pm4_reg(p, 0xC243), g_mem[7]);
    }
    g_mem[7] = 0x4003;
    CHECK(!rl_orbis_pm4_run(p, BASE, 14));
    g_mem[7] = 0x4400;
    CHECK(!rl_orbis_pm4_run(p, BASE, 14));
    CHECK_EQ(s.draws, 6);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_direct_draws_decode_input_assembly)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    uint32_t words[] = {
        hdr(0x2F, 1), 4,
        hdr(RL_PM4_SET_UCONFIG_REG, 3), 0x242, 6, 1,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 20, BASE + 0x400, 1, 9, 0,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 1);
    CHECK_EQ(s.draw.primitive, RL_ORBIS_PRIM_TRIANGLE_STRIP);
    CHECK_EQ(s.draw.instances, 4);
    CHECK_EQ(s.draw.index_stride, 4);
    CHECK_EQ(s.draw.index_addr, (UINT64_C(1) << 32) + BASE + 0x400);
    g_mem[5] = 3;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "VGT_INDEX_TYPE") != NULL);
    g_mem[5] = 1;
    g_mem[8] += 2;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "alignment") != NULL);
    g_mem[5] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    g_mem[4] = 9;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "VGT_PRIMITIVE_TYPE") != NULL);
    CHECK_EQ(s.draws, 2);
    const uint32_t indexed[] = {
        hdr(0x7A, 2), 0x10000242, 4,
        hdr(0x7A, 2), 0x20000243, 2,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 9, 0xFFFFFFF7, 0xFFFF, 9, 0,
    };
    memcpy(g_mem, indexed, sizeof indexed);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof indexed / 4));
    CHECK_EQ(s.draw.primitive, RL_ORBIS_PRIM_TRIANGLES);
    CHECK_EQ(s.draw.index_stride, 1);
    g_mem[8]++;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof indexed / 4));
    CHECK(strstr(p->error, "overflow") != NULL);
    g_mem[4] = 0x10000243;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof indexed / 4));
    CHECK(strstr(p->error, "SET_UCONFIG_REG_INDEX") != NULL);
    g_mem[0] = hdr(RL_PM4_DRAW_INDEX_AUTO, 2);
    g_mem[1] = 3;
    g_mem[2] = 2;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    CHECK_EQ(s.draw.index_stride, 0);
    CHECK(!rl_orbis_pm4_run(p, BASE + 24, 6));
    CHECK(strstr(p->error, "VGT_INDEX_TYPE") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_raster_state_at_draw)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 4), 0x204, 1u << 19, 6, 0x3F,
        hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x10F, 0x42000000, 0x42000000, 0xC1800000, 0x41800000, 0x3F000000, 0x3E800000,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x0C, 0, 0x00200040,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x81, 0x80010002, 0x001C003A,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x90, 0x80030001, 0x0020003F,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x94, 0x80000006, 0x001F0030,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x292, 2,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    const rl_orbis_raster *r = &s.draw.raster;
    CHECK(r->cull_back && !r->cull_front && r->clockwise && r->dx_clip && r->viewport_enabled);
    CHECK(r->x == 0 && r->width == 64 && r->y == 32 && r->height == -32);
    CHECK(r->min_depth == 0.25f && r->max_depth == 0.75f);
    CHECK_EQ(r->left, 6);
    CHECK_EQ(r->top, 3);
    CHECK_EQ(r->right, 48);
    CHECK_EQ(r->bottom, 28);
    CHECK(!r->provoking_last);
    g_mem[3] |= 1u << 19;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(r->provoking_last);
    g_mem[3] = 6;
    g_mem[7] = 0x7FC00000;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "VPORT_XSCALE") != NULL);
    CHECK_EQ(s.draws, 2);
    g_mem[2] = 0;
    g_mem[8] = 0x7F7FFFFF;
    g_mem[7] = 0x7F7FFFFF;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "transform overflow") != NULL);
    g_mem[7] = words[7];
    g_mem[8] = words[8];
    g_mem[sizeof words / 4 - 4] = 1;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "PA_SC_MODE_CNTL_0.MSAA_ENABLE"));
    g_mem[sizeof words / 4 - 4] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(!r->dx_clip && r->min_depth == -0.25f && r->max_depth == 0.75f);
    CHECK_EQ(r->left, 2);
    CHECK_EQ(r->right, 58);
    g_mem[2] = 1u << 16;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "CLIP_DISABLE") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_zrange_precision)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 2,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x10, 0x80000183u,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(s.draw.depth.zrange_precision);
    g_mem[5] &= ~(1u << 31);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(!s.draw.depth.zrange_precision);
    g_mem[5] |= 1u << 29;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "HTILE") != NULL);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_color_setup_at_draw)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p && write_window(p));
    const uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1C5, 4,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x202, 0xCC0010,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(!rl_orbis_pm4_run(p, BASE, 6));
    CHECK(strstr(p->error, "unwritten CB_COLOR_CONTROL"));
    CHECK(!rl_orbis_pm4_run(p, BASE + 24, 6));
    CHECK(strstr(p->error, "unwritten CB_TARGET_MASK"));
    CHECK_EQ(s.draws, 0);
    rl_orbis_pm4_free(p);

    p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p && write_window(p));
    g_mem[1] = 0x8E;
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    g_mem[2] = 0xF0;
    CHECK(!rl_orbis_pm4_run(p, BASE, 6));
    CHECK(strstr(p->error, "unwritten CB_COLOR_CONTROL"));
    g_mem[8] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE + 24, 6));
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    CHECK_EQ(s.draws, 3);
    CHECK_EQ(s.draw.color[1].write_mask, 0);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_attachment_state_at_draw)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x202, 0xCC0010,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x8E, 0xF,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x318, 0x12345678,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x390, 0x65,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x31C, 10 << 2,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B0, (63 << 14) | 31,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B8, 1 << 24,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1E0, (1 << 30) | (5 << 8) | 4,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0x36,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x10, 3,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 7, (31 << 16) | 63,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x12, 0x500,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x14, 0x500,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x31D, 0,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    size_t count = sizeof words / 4;
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, count));
    const rl_orbis_color *c = &s.draw.color[0];
    CHECK_EQ(c->image.address, UINT64_C(0x651234567800));
    CHECK_EQ(c->image.width, 64);
    CHECK_EQ(c->image.height, 32);
    CHECK_EQ(c->image.pitch, 256);
    CHECK_EQ(c->write_mask, 15);
    CHECK(c->blend && !c->srgb && !c->swap_rb);
    CHECK_EQ(c->rgb.source, 4);
    CHECK_EQ(c->alpha.destination, 5);
    CHECK(s.draw.depth.test && s.draw.depth.write);
    CHECK_EQ(s.draw.depth.compare, 3);
    CHECK_EQ(s.draw.depth.image.address, 0x50000);
    CHECK_EQ(s.draw.depth.image.pitch, 256);
    const struct {
        unsigned offset, bit;
        const char *field;
    } bad[] = {
        { 41, 12, "CB_COLOR0_ATTRIB.NUM_SAMPLES" }, { 41, 15, "CB_COLOR0_ATTRIB.NUM_FRAGMENTS" },
        { 14, 18, "CB_COLOR0_INFO.ROUND_MODE" },
        { 14, 15, "INFO[15]" }, { 14, 28, "DCC_ENABLE" }, { 14, 13, "FAST_CLEAR" }, { 14, 14, "COMPRESSION" },
        { 20, 14, "COLOR_SW_MODE" }, { 20, 31, "ATTRIB3[31]" }, { 14, 31, "INFO[31]" },
        { 2, 1, "CB_COLOR_CONTROL[1]" }, { 23, 3, "COLOR_SRCBLEND" }, { 26, 0, "STENCIL_ENABLE" },
        { 29, 29, "HTILE" }, { 29, 2, "NUM_SAMPLES" }, { 38, 2, "DB_Z_WRITE_BASE" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        memcpy(g_mem, words, sizeof words);
        g_mem[bad[i].offset] |= 1u << bad[i].bit;
        CHECK(!rl_orbis_pm4_run(p, BASE, count));
        CHECK(strstr(p->error, bad[i].field) != NULL);
    }
    CHECK_EQ(s.draws, 1);
    for (unsigned op = 2; op <= 3; op++) {
        for (unsigned shift = 0; shift <= 16; shift += 16) {
            memcpy(g_mem, words, sizeof words);
            g_mem[23] = (3u << 29) | (((op << 5) | 0x101) << shift);
            CHECK(rl_orbis_pm4_run(p, BASE, count));
            for (unsigned bit = 0; bit <= 8; bit += 8) {
                g_mem[23] ^= 1u << (shift + bit);
                CHECK(!rl_orbis_pm4_run(p, BASE, count));
                CHECK(strstr(p->error, shift ? "ALPHA_MIN/MAX" : "COLOR_MIN/MAX") != NULL);
                g_mem[23] ^= 1u << (shift + bit);
            }
        }
    }
    memcpy(g_mem, words, sizeof words);
    g_mem[14] |= (6 << 8) | (1 << 11);
    g_mem[17] = (64 << 14) | 2;
    g_mem[23] |= (1 << 29) | (1 << 16);
    g_mem[29] = 1;
    CHECK(rl_orbis_pm4_run(p, BASE, count));
    CHECK(c->srgb && c->swap_rb);
    CHECK_EQ(c->image.width, 65);
    CHECK_EQ(c->image.pitch, 512);
    CHECK_EQ(c->image.height, 3);
    CHECK_EQ(c->alpha.source, 1);
    CHECK_EQ(c->alpha.destination, 0);
    CHECK_EQ(s.draw.depth.image.bytes_per_pixel, 2);
    g_mem[8] = 0x123456CF;
    g_mem[20] |= 27 << 14;
    g_mem[29] |= (24 << 4) | (1u << 31);
    CHECK(rl_orbis_pm4_run(p, BASE, count));
    CHECK_EQ(c->image.address, UINT64_C(0x651234560000));
    CHECK_EQ(c->image.pipe_bank_xor, 0xCF);
    CHECK_EQ(c->image.storage_rows, 128);
    CHECK(s.draw.depth.zrange_precision);
    g_mem[29] = 0x80000183u;
    CHECK(rl_orbis_pm4_run(p, BASE, count));
    CHECK_EQ(s.draw.depth.image.bytes_per_pixel, 4);
    CHECK_EQ(c->image.pitch, 512);
    CHECK_EQ(s.draw.depth.image.pitch, 512);
    g_mem[8] |= 0x10;
    CHECK(!rl_orbis_pm4_run(p, BASE, count));
    CHECK(strstr(p->error, "pipe/bank") != NULL);
    g_mem[20] = 1 << 24;
    g_mem[8] = UINT32_MAX;
    g_mem[11] = 255;
    CHECK(!rl_orbis_pm4_run(p, BASE, count));
    CHECK(strstr(p->error, "attachment address overflow") != NULL);
    rl_orbis_pm4_free(p);
}

#include "rectangle.vert.inc"
#include "rectangle.frag.inc"
#include "dual.vert.inc"
#include "dual.frag.inc"

static bool rectangle_write(uint64_t addr, const void *src, size_t n)
{
    if (addr < BASE || addr - BASE > sizeof g_mem || n > sizeof g_mem - (addr - BASE))
        return false;
    memcpy((uint8_t *)g_mem + (addr - BASE), src, n);
    return true;
}

#include "blend.frag.inc"

static const rlvk_dev *aniso_device;
static VkSamplerCreateInfo aniso_info;
static unsigned aniso_calls;
static VkResult aniso_create_result;

static VkResult RLVK_CALL aniso_sampler(VkDevice device, const VkSamplerCreateInfo *info,
                                       const VkAllocationCallbacks *alloc, VkSampler *sampler)
{
    aniso_info = *info;
    aniso_calls++;
    PFN_vkCreateSampler create = (PFN_vkCreateSampler)
        rl_vkacct_native(aniso_device->vkGetDeviceProcAddr(aniso_device->device, "vkCreateSampler"));
    aniso_create_result = create(device, info, alloc, sampler);
    return aniso_create_result == VK_SUCCESS ? VK_ERROR_INITIALIZATION_FAILED : aniso_create_result;
}

static rlvk_proc RLVK_CALL aniso_sampler_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCreateSampler"))
        return (rlvk_proc)aniso_sampler;
    return aniso_device->vkGetDeviceProcAddr(device, name);
}

static void RLVK_CALL aniso_limit(VkPhysicalDevice device, VkPhysicalDeviceProperties *properties)
{
    PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
        aniso_device->gipa(aniso_device->instance, "vkGetPhysicalDeviceProperties");
    get(device, properties);
    properties->limits.maxSamplerAnisotropy = 2;
}

static rlvk_proc RLVK_CALL aniso_instance_proc(rlvk_handle instance, const char *name)
{
    if (!strcmp(name, "vkGetPhysicalDeviceProperties"))
        return (rlvk_proc)aniso_limit;
    return aniso_device->gipa(instance, name);
}

TEST(pm4_gfx10_anisotropy_sampler_request)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    aniso_device = rl_vkdev();
    rlvk_dev observed = *aniso_device;
    observed.vkGetDeviceProcAddr = aniso_sampler_proc;
    aniso_calls = 0;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    const rl_orbis_texture texture = {
        .image = { BASE + 0x4000, 8, 8, 256, 4, 0, 0, 8 },
        .combined = true, .mag_linear = true, .min_linear = true, .mip_linear = true,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM, .depth = 1, .selectors = 0xFAC,
        .clamp_x = 2, .clamp_y = 2, .anisotropy = 4, .max_lod = 4095 / 256.0f,
    };
    rl_orbis_draw_programs programs = { rect_vert, rect_frag, sizeof rect_vert, sizeof rect_frag,
                                       &observed, .texture = &texture };
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true,
                    .width = 16, .height = 16, .max_depth = 1, .right = 16, .bottom = 16 },
        .color[0] = { .image = { BASE, 16, 16, 64, 4, 0, 0, 16 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    memset(g_mem, 0x55, 1024);
    CHECK(!rl_orbis_draw_execute(&programs, p, &packet, &draw));
    if (aniso_calls) {
        CHECK_EQ(aniso_calls, 1);
        CHECK_EQ(aniso_create_result, VK_SUCCESS);
        CHECK(strstr(p->error, "Vulkan sampled image or sampler creation failed"));
        CHECK(aniso_info.anisotropyEnable && aniso_info.maxAnisotropy == 4);
        CHECK(aniso_info.magFilter == VK_FILTER_LINEAR && aniso_info.minFilter == VK_FILTER_LINEAR);
        CHECK(aniso_info.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR);
        CHECK(aniso_info.minLod == 0 && aniso_info.maxLod == 4095 / 256.0f);
    } else {
        CHECK(strstr(p->error, "requires Vulkan samplerAnisotropy"));
    }
    const unsigned calls = aniso_calls;
    observed.gipa = aniso_instance_proc;
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_execute(&programs, p, &packet, &draw));
    CHECK(strstr(p->error, "requires Vulkan samplerAnisotropy"));
    CHECK_EQ(aniso_calls, calls);
    rl_orbis_texture views[] = { texture, texture };
    views[0].anisotropy = 1;
    programs.texture = views;
    programs.abi = (uint32_t[2][36]){ { 0 } };
    programs.texture_version = 7;
    programs.texture_count = 2;
    programs.fragment_shadow = (uint32_t[128]){ 0 };
    p->error[0] = 0;
    CHECK(!rl_orbis_draw_execute(&programs, p, &packet, &draw));
    CHECK(strstr(p->error, "requires Vulkan samplerAnisotropy"));
    CHECK_EQ(aniso_calls, calls);
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(g_mem[i], 0x55555555u);
    fprintf(stderr, "4x sampler request and host limit on %s: %s\n", aniso_device->name,
            calls ? "real driver accepted exact create info; injected limit refused" : "named host capability refusal");
    rl_orbis_pm4_free(p);
}

static unsigned dcc_writes, dcc_pages, dcc_events;

static bool dcc_interrupt(void *user, const rl_orbis_pm4 *p, uint64_t addr, uint64_t value)
{
    (void)user;
    (void)p;
    const uint8_t *keys = (const uint8_t *)(g_mem + 32768);
    return addr == BASE + 2048 && value == 0x11223344 && g_mem[512] == value &&
           keys[0] == 255 && keys[1] == 255 && keys[256] == 255 && keys[257] == 255 &&
           ++dcc_events == dcc_writes;
}

static bool dcc_read(uint64_t addr, void *dst, size_t n)
{
    if (addr < 0x4000000)
        return read_mem(addr, dst, n);
    if (addr != 0x4000000 + 4096 * dcc_pages || n != 4096 || ++dcc_pages == 40)
        return false;
    memset(dst, 0, n);
    return true;
}

static bool dcc_write(uint64_t addr, const void *src, size_t n)
{
    if (addr == BASE + 131072 && n == 4096)
        dcc_writes++;
    return rectangle_write(addr, src, n);
}

/** @brief blend_frag has no UNORM8 specialization. Vulkan fundamentals-fpfixedconv
 * permits 127 or 128 for 0.5. Alpha is half on every hit; SRC_ALPHA over
 * cleared black also makes saturated red half, independently. */
static bool rectangle_pixel(uint32_t got, uint32_t expected, bool hit, bool red_half)
{
    if (!hit || expected >> 24 != 128)
        return got == expected;
    if (red_half && (expected & 255) == 128 && (got & 255) == 127)
        expected--;
    return got == expected || got == (expected ^ 0xFF000000u);
}

TEST(pm4_gfx10_rectangle_unorm8_ties)
{
    CHECK(rectangle_pixel(0x806020FF, 0x806020FF, true, false));
    CHECK(rectangle_pixel(0x7F6020FF, 0x806020FF, true, false));
    CHECK(!rectangle_pixel(0x7E6020FF, 0x806020FF, true, false));
    CHECK(!rectangle_pixel(0x816020FF, 0x806020FF, true, false));
    CHECK(!rectangle_pixel(0x7F6020FE, 0x806020FF, true, false));
    CHECK(!rectangle_pixel(0x7F6020FF, 0x806020FF, false, false));
    CHECK(rectangle_pixel(0x7F20007F, 0x80200080, true, true));
    CHECK(rectangle_pixel(0x8020007F, 0x80200080, true, true));
    CHECK(rectangle_pixel(0x7F200080, 0x80200080, true, true));
    CHECK(!rectangle_pixel(0x8020007E, 0x80200080, true, true));
    CHECK(!rectangle_pixel(0x80200081, 0x80200080, true, true));
    CHECK(!rectangle_pixel(0x8020007F, 0x80200080, true, false));
}

static void rectangle_blend(bool dcc)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const float corners[][8] = {
        { -.5f, -.5f, .5f, 1, 2, -.5f, .25f, .5f },
        { .5f, -.5f, .5f, 1, 2, -.5f, .25f, .5f },
        { -.5f, .5f, .5f, 1, 2, -.5f, .25f, .5f },
    };
    uint32_t abi[2][36] = { { 0 } };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_callbacks cb = { .user = &programs, .draw = rl_orbis_draw_execute };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    const uint32_t words[] = {
        hdr(0x2F, 1), 1,
        hdr(0x7A, 2), 0x10000242, 7,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x29B, 3,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2D5, 0x02002010,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x1B3, 2, 2,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1B6, 2,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1C5, 4,
        hdr(RL_PM4_SET_CONTEXT_REG, 4), 0x204, 1u << 19, 0, 0x43F,
        hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x10F, 0x41000000, 0x41000000, 0x41000000, 0x41000000, 0x3F800000, 0,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x0C, 0, 0x00100010,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x81, 0x80000000, 0x00100010,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x90, 0x80000000, 0x00100010,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x202, 0xCC0010,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x8E, 15, 15,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x318, (BASE + 65536) >> 8,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x31C, 0x8028,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B0, (15 << 14) | 15,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B8, 0x4DC6C000,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1E0, 0x65010501,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    uint32_t *meta = g_mem + 32768;
    if (dcc) {
        p->write = dcc_write;
        p->cb.interrupt = dcc_interrupt;
        dcc_events = 0;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA325, (uint32_t[]){ (BASE + 131072) >> 8 }, 1));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA3A8, (uint32_t[]){ 0 }, 1));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA31E, (uint32_t[]){ 0x180028 }, 1));
        memset(meta, 255, 4096);
        meta[1024] = 0x13572468;
        dcc_writes = 0;
    }
    const uint32_t blends[] = { 0x65010501, 0x65010504, 0x20010001 };
    const uint32_t results[] = { 0x806020FF, 0x8040209F, 0x804000FF };
    const uint32_t cleared[] = { 0x804000FF, 0x80200080, 0x804000FF };
    const uint32_t completion[] = {
        hdr(0x46, 1), 0x2e,
        hdr(0x49, 7), 0x514, 0x22000000, BASE + 2048, 0, 0x11223344, 0, 0,
    };
    const size_t length = sizeof words / 4 + (dcc ? sizeof completion / 4 : 0);
    for (unsigned pass = 0; pass < (dcc ? 8u : 3u); pass++) {
        bool mixed = dcc && pass < 2;
        unsigned i = mixed ? 2 : (dcc ? pass - 2 : pass) % 3;
        bool clear = pass >= 5;
        uint8_t *keys = (uint8_t *)meta;
        uint8_t padding = mixed ? 0x37 : clear ? 0 : 255;
        if (dcc) {
            memset(meta, padding, 4096);
            memcpy(g_mem + sizeof words / 4, completion, sizeof completion);
            g_mem[512] = 0;
        }
        memcpy(g_mem, words, sizeof words);
        g_mem[sizeof words / 4 - 4] = blends[i];
        if (dcc)
            g_mem[sizeof words / 4 - 13] = 0x10008028;
        uint32_t *tile = g_mem + 16384;
        for (unsigned j = 0; j < 16384; j++)
            tile[j] = 0x0040403F;
        if (mixed) {
            keys[0] = pass ? 0x40 : 0;
            keys[257] = pass ? 0x80 : 0xc0;
            keys[256] = 0xff;
            keys[1] = 0x10;
            uint64_t origin;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, 8, 8, 0, &origin));
            tile[origin / 4] = 0x12345678;
        }
        if (!rl_orbis_pm4_run(p, BASE, length)) {
            if (strstr(p->error, "rectangle requires geometryShader and stage stores")) {
                t_skip("rectangle requires geometryShader and stage stores");
                rl_orbis_pm4_free(p);
                return;
            }
            fprintf(stderr, "rectangle clamp: %s\n", p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 128; ++y)
            for (unsigned x = 0; x < 128; ++x) {
                uint64_t offset;
                CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, x, y, 0, &offset));
                bool hit = x >= 4 && x < 12 && y >= 4 && y < 12;
                uint32_t expected = hit ? results[i] : 0x0040403Fu;
                if (clear && x < 16 && y < 16)
                    expected = hit ? cleared[i] : 0;
                if (mixed && !hit && x < 16 && y < 16) {
                    const uint32_t colors[] = { pass ? 0xff000000 : 0, pass ? 0x00ffffff : UINT32_MAX, 0x0040403F, 0x12345678 };
                    expected = colors[(y / 8) * 2 + x / 8];
                }
                if (!rectangle_pixel(tile[offset / 4], expected, hit, clear && i == 1))
                    CHECK_EQ(tile[offset / 4], expected);
            }
        if (dcc) {
            CHECK_EQ(dcc_writes, pass + 1);
            CHECK_EQ(dcc_events, pass + 1);
            for (unsigned j = 0; j < 4096; j++)
                CHECK_EQ(keys[j], (j & ~257u) ? padding : 255);
            CHECK_EQ(meta[1024], 0x13572468);
            g_mem[512] = 0;
            keys[257] = i ? 0x37 : 0x20;
            uint32_t saved = tile[0];
            CHECK(!rl_orbis_pm4_run(p, BASE, length));
            CHECK(strstr(p->error, i ? "unsupported target DCC compressed" : "unsupported target DCC register clear"));
            CHECK_EQ(dcc_writes, pass + 1);
            CHECK_EQ(dcc_events, pass + 1);
            CHECK_EQ(keys[257], i ? 0x37 : 0x20);
            CHECK_EQ(tile[0], saved);
            CHECK_EQ(g_mem[512], 0);
        }
        fprintf(stderr, "rectangle clamp: %s %#x dcc=%u 64 hits, tile padding preserved\n", rl_vkdev()->name, blends[i], dcc);
    }
    if (dcc) {
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA325, (uint32_t[]){ (BASE + 65536) >> 8 }, 1));
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
        CHECK(strstr(p->error, "DCC metadata overlaps"));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA325, (uint32_t[]){ 0x40000 }, 1));
        g_mem[sizeof words / 4 - 10] = (3839 << 14) | 2159;
        p->read = dcc_read;
        dcc_pages = 0;
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
        CHECK(strstr(p->error, "DCC metadata unreadable"));
        CHECK_EQ(dcc_pages, 40);
        CHECK_EQ(dcc_writes, 8);
    }
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_rectangle_blend_clamp)
{
    rectangle_blend(false);
}

/** @brief AMD PAL c5e800072a32 gfx10SwizzlePattern.h:5874-5878, matched
 * Mesa d31140da:5859-5863. Slice zero, input coordinate masks per output bit. */
TEST(pm4_gfx10_color_key_pages)
{
    static const unsigned low[5][8] = {
        { 64, 64 << 10, 128, 128 << 10, 256, 256 << 10, 512, 512 << 10 },
        { 16 << 10, 64, 64 << 10, 128, 128 << 10, 256, 256 << 10, 512 },
        { 8, 16 << 10, 64, 64 << 10, 128, 128 << 10, 256, 256 << 10 },
        { 4 << 10, 8, 16 << 10, 64, 64 << 10, 128, 128 << 10, 256 },
        { 4, 4 << 10, 8, 16 << 10, 64, 64 << 10, 128, 128 << 10 },
    };
    static const unsigned block[][2] = { {16, 16}, {16, 8}, {8, 8}, {8, 4}, {4, 4} };
    for (unsigned n = 0; n < 5; n++) {
        unsigned bytes = 1u << n, w = block[n][0] * 64, h = block[n][1] * 64;
        CHECK_EQ(rl_orbis_gfx10_color_keys(w, h, bytes), 4096);
        CHECK_EQ(rl_orbis_gfx10_color_keys(w + 1, h + 1, bytes), 16384);
        unsigned seen[4096] = {0};
        for (unsigned y = 0; y < h; y += block[n][1]) {
            for (unsigned x = 0; x < w; x += block[n][0]) {
                unsigned expected = 0xb00, xy = x | (y << 10);
                for (unsigned i = 0; i < 8; i++)
                    if (xy & low[n][i])
                        expected |= 1u << i;
                if (!!(x & 8) != !!(y & 8)) expected ^= 0x100;
                if (!!(x & 16) != !!(y & 16)) expected ^= 0x200;
                if (!!(x & 64) != !!(y & 32)) expected ^= 0x400;
                if (!!(x & 32) != !!(y & 64)) expected ^= 0x800;
                seen[expected]++;
                CHECK_EQ(rl_orbis_gfx10_color_key(x + w, y + h, 0xcb, bytes), expected);
            }
        }
        for (unsigned i = 0; i < 4096; i++)
            CHECK_EQ(seen[i], n ? 1 : (i & 256) ? 2 : 0);
    }
    CHECK_EQ(rl_orbis_gfx10_color_keys(128, 128, 3), 0);
}

TEST(pm4_gfx10_rectangle_dcc_expanded)
{
    rl_shadow_enable(false);
    rectangle_blend(true);
    if (t_stopped())
        return;
    CHECK(rl_shadow_get().reads[SH_METADATA]);
    CHECK(rl_shadow_get().writes[SH_METADATA]);
}

#include "mip-diagonal.inc"
#include "checked-row.inc"
#include "multi-image-snapshot-test.inc"

TEST(pm4_gfx10_inline_sampler_clamp_key)
{
    rl_shadow_enable(false);
    const uint32_t code[] = { 0xbf810000u };
    rl_orbis_graphics row = { .code = code, .code_bytes = sizeof code, .spv = mip_lifted_frag,
        .spv_bytes = sizeof mip_lifted_frag, .stage = 1, .user_sgprs = 2, .ps_input_addr = 2,
        .color_format = 4, .wave_size = 64, .requirements = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_DX10_CLAMP };
    rl_orbis_program program = { .gfx10 = true, .graphics = &row, .graphics_count = 1 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    memcpy(g_mem, code, sizeof code);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    const uint32_t modes[] = { 0xC0000, 0x2C0000 };
    for (unsigned i = 0; i < 2; i++) {
        row.rsrc1_mode = modes[i];
        row.dx10_clamp_key = i + 1;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8, 0, modes[i], 4 }, 4));
        rl_orbis_graphics_pair pair;
        const char *error = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(error && strstr(error, "no AOT code match: vertex"));
        CHECK(pair.diagnostic_pixel == &row);
        CHECK(strstr(error, "DX10_CLAMP key") == NULL);
        CHECK(rl_shadow_get().reads[SH_SHADER]);
        CHECK_EQ(row.logexp_abi, 0);
        CHECK(strstr(error, "LOG/EXP") == NULL);
        row.logexp_abi = 2;
        error = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(error && strstr(error, "no AOT code match: vertex"));
        CHECK(strstr(error, "LOG/EXP") == NULL);
        row.logexp_abi = 3;
        error = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(error && strstr(error, "invalid AOT LOG/EXP catalog ABI"));
        row.logexp_abi = 0;
        row.dx10_clamp_key = 2 - i;
        error = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(error && strstr(error, "DX10_CLAMP key"));
    }
    rl_orbis_pm4_free(p);
}


static void triangle_mip_pixels(bool lifted)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *device = rl_vkdev();
    bool barycentric = false;
    for (uint32_t i = 0; i < device->ndevice_exts; i++)
        barycentric |= !strcmp(device->device_exts[i], "VK_KHR_fragment_shader_barycentric");
    if (lifted && !barycentric) {
        CHECK(!getenv("RELIFT_P4_EXACT_REQUIRE"));
        fprintf(stderr, "lifted mip sampling unavailable: VK_KHR_fragment_shader_barycentric\n");
        return;
    }
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    uint32_t abi[2][36] = { { 0 } };
    rl_orbis_texture texture = {
        .image = { BASE + 0x4000, 16, 16, 256, 4, 0, 0, 16 },
        .extra_mips = { { BASE + 0x5000, 8, 8, 256, 4, 0, 0, 8 }, { BASE + 0x5800, 4, 4, 256, 4, 0, 0, 4 } },
        .mip_levels = 3, .combined = true, .clamp_x = 2, .clamp_y = 2, .depth = 1,
        .sampled_format = VK_FORMAT_R8G8B8A8_UNORM, .max_lod = 2,
    };
    const uint32_t *pixel = lifted ? mip_lifted_frag : mip_smooth_frag;
    size_t bytes = lifted ? sizeof mip_lifted_frag : sizeof mip_smooth_frag;
    rl_orbis_draw_programs programs = { mip_diagonal_vert, pixel, sizeof mip_diagonal_vert, bytes,
                                        device, .abi = abi, .texture = &texture };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 6, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    const unsigned target = 0x8000;
    draw.color[0].image = (rl_orbis_attachment){ BASE + target, 32, 32, 32 * 4, 4, 0, 0, 32 };
    draw.color[0].format = RL_ORBIS_RGBA8;
    draw.color[0].write_mask = 15;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    static const uint32_t colors[] = { 0xFF000010u, 0xFF000030u, 0xFF000050u };
    const struct { float scale; unsigned level; } cases[] = { {1, 0}, {2, 1}, {4, 2} };
    memset(g_mem, 0, sizeof g_mem);
    for (unsigned m = 0; m < 3; m++) {
        const rl_orbis_attachment *a = m == 0 ? &texture.image : &texture.extra_mips[m - 1];
        for (unsigned y = 0; y < a->height; y++)
            for (unsigned x = 0; x < a->width; x++)
                g_mem[(a->address - BASE) / 4 + 64 * y + x] = colors[m];
    }
    for (unsigned j = 0; j < sizeof cases / sizeof *cases; j++) {
        memcpy(abi[0], &cases[j].scale, sizeof cases[j].scale);
        memset(g_mem + target / 4, 0, 4096);
        if (!rl_orbis_draw_execute(&programs, p, &k, &draw)) {
            fprintf(stderr, "mip diagonal %u: %s\n", j, p->error);
            CHECK(false);
        }
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                bool inside = x >= 8 && x < 24 && y >= 8 && y < 24;
                CHECK_EQ(g_mem[target / 4 + 32 * y + x], inside ? colors[cases[j].level] : 0);
            }
    }
    fprintf(stderr, "%s mip diagonal: three levels, 256 exact pixels per case on %s\n",
            lifted ? "lifted" : "smooth derivative witness", device->name);
    rl_orbis_pm4_free(p);
}

#include "test_ps_desc_image.h"
#include "test_ps_desc_views.h"
#include "test_pix_typed.h"
#include "test_pixhost.h"
#include "test_checked_sampler_bind.h"
#include "test_fast_images.h"
#include "inline_surface_test.inc"
#include "vsharp_sampler_test.inc"
#include "indexed_bc1_test.inc"
#include "indexed_mipdraw_test.inc"
#include "indexed_r8_test.inc"
#include "rectangle_offset_test.inc"
#include "layered_sampler_test.inc"
#include "indexed_pair_test.inc"
#include "pixel_discard_test.inc"
#include "pixel_discard_lod_test.inc"
#include "pixel_discard_center_test.inc"
#include "pixel_discard_color_test.inc"
#include "pixel_discard_flat_test.inc"

#include "ngg_repack.inc"

static void RLVK_CALL ngg_limit(VkPhysicalDevice device, VkPhysicalDeviceProperties *properties)
{
    const rlvk_dev *v = rl_vkdev();
    PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)(uintptr_t)
        v->gipa(v->instance, "vkGetPhysicalDeviceProperties");
    get(device, properties);
    properties->limits.maxComputeSharedMemorySize = 511;
}

static rlvk_proc RLVK_CALL ngg_instance_proc(rlvk_handle instance, const char *name)
{
    if (!strcmp(name, "vkGetPhysicalDeviceProperties"))
        return (rlvk_proc)ngg_limit;
    return rl_vkdev()->gipa(instance, name);
}

/** @brief A fragment reads the first LOG word and both ends of EXP. Each
 * channel is one iff the corresponding table word matches the fixed ABI. */
static const uint32_t logexp_frag[] = {
    0x07230203, 0x00010300, 0, 38, 0,
    0x20011, 1, 0x3000e, 0, 1, 0x6000f, 4, 20, 0x6e69616d, 0, 12, 0x30010, 20, 7,
    0x40047, 6, 6, 4, 0x30047, 7, 2, 0x50048, 7, 0, 35, 0,
    0x40047, 9, 34, 1, 0x40047, 9, 33, 2, 0x30047, 9, 24, 0x40047, 12, 30, 0,
    0x20013, 1, 0x30021, 2, 1, 0x40015, 3, 32, 0, 0x30016, 4, 32,
    0x4002b, 3, 5, 8020, 0x4001c, 6, 3, 5, 0x3001e, 7, 6, 0x40020, 8, 12, 7,
    0x4003b, 8, 9, 12, 0x40017, 10, 4, 4, 0x40020, 11, 3, 10, 0x4003b, 11, 12, 3,
    0x40020, 13, 12, 3, 0x4002b, 3, 14, 0, 0x4002b, 3, 15, 3796, 0x4002b, 3, 16, 8019,
    0x4002b, 4, 17, 0, 0x4002b, 4, 18, 0x3f800000, 0x20014, 19,
    0x4002b, 3, 34, 15, 0x4002b, 3, 35, 268435456, 0x4002b, 3, 36, 602541984,
    0x50036, 1, 20, 0, 2, 0x200f8, 21,
    0x60041, 13, 22, 9, 14, 14, 0x4003d, 3, 23, 22, 0x500aa, 19, 24, 23, 34, 0x600a9, 4, 25, 24, 18, 17,
    0x60041, 13, 26, 9, 14, 15, 0x4003d, 3, 27, 26, 0x500aa, 19, 28, 27, 35, 0x600a9, 4, 29, 28, 18, 17,
    0x60041, 13, 30, 9, 14, 16, 0x4003d, 3, 31, 30, 0x500aa, 19, 32, 31, 36, 0x600a9, 4, 33, 32, 18, 17,
    0x70050, 10, 37, 25, 29, 33, 18, 0x3003e, 12, 37, 0x100fd, 0x10038,
};

static rlvk_handle logexp_buffer;
static rlvk_size logexp_range;

static void RLVK_CALL logexp_update(rlvk_handle dev, uint32_t n, const rlvk_write_descriptor_set *writes,
                                     uint32_t copies, const void *copy)
{
    for (uint32_t i = 0; i < n; i++)
        if (writes[i].dstBinding == 2 && writes[i].pBufferInfo && writes[i].pBufferInfo->buffer == logexp_buffer)
            logexp_range = writes[i].pBufferInfo->range;
    rl_vkdev()->vkUpdateDescriptorSets(dev, n, writes, copies, copy);
}

static unsigned logexp_creates, logexp_destroys, logexp_failures;
static bool logexp_fail, logexp_reset, logexp_lost, logexp_freed_early;

static rlvk_result RLVK_CALL logexp_create(rlvk_handle device, const rlvk_buffer_create_info *info,
                                           const void *alloc, rlvk_handle *out)
{
    if (info->size != (8020 + 31464) * 4)
        return rl_vkdev()->vkCreateBuffer(device, info, alloc, out);
    if (logexp_fail) {
        logexp_failures++;
        return RLVK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    rlvk_result result = rl_vkdev()->vkCreateBuffer(device, info, alloc, out);
    if (!result) {
        logexp_buffer = *out;
        logexp_creates++;
    }
    return result;
}

static void RLVK_CALL logexp_destroy(rlvk_handle device, rlvk_handle buffer, const void *alloc)
{
    if (buffer && buffer == logexp_buffer) {
        logexp_destroys++;
        logexp_buffer = 0;
    }
    rl_vkdev()->vkDestroyBuffer(device, buffer, alloc);
}

static rlvk_result RLVK_CALL logexp_wait(rlvk_handle device, uint32_t count, const rlvk_handle *fences,
                                         uint32_t all, uint64_t timeout)
{
    if (logexp_reset) {
        rl_orbis_draw_reset();
        logexp_freed_early = !logexp_buffer;
    }
    rlvk_result result = rl_vkdev()->checked_WaitForFences(device, count, fences, all, timeout);
    return !result && logexp_lost ? RLVK_ERROR_DEVICE_LOST : result;
}

#include "trig_pixels.inc"

TEST(pm4_gfx10_pixel_logexp_table)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    static rlvk_dev device;
    device = *rl_vkdev();
    device.vkCreateBuffer = logexp_create;
    device.vkUpdateDescriptorSets = logexp_update;
    device.vkDestroyBuffer = logexp_destroy;
    device.checked_WaitForFences = logexp_wait;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    const float corners[][8] = { { -1, -1, 0, 1 }, { 3, -1, 0, 1 }, { -1, 3, 0, 1 } };
    uint32_t abi[2][36] = { { 0 } }, shadow[128] = { 0x3f800000 };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs pair = { rect_vert, logexp_frag, sizeof rect_vert, sizeof logexp_frag, &device,
                                    .abi = abi, .fragment_shadow = shadow };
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
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "LOG/EXP table ABI"));
    p->error[0] = 0;
    pair.logexp_abi = 1;
    pair.pixel = blend_frag;
    pair.pixel_bytes = sizeof blend_frag;
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "LOG/EXP table ABI"));
    p->error[0] = 0;
    uint32_t altered[sizeof logexp_frag / 4];
    pair.pixel = altered;
    pair.pixel_bytes = sizeof altered;
    for (unsigned i = 5; i < sizeof altered / 4; i += logexp_frag[i] >> 16) {
        uint32_t op = logexp_frag[i];
        if ((op != 0x4002b || logexp_frag[i + 3] != 8020) && op != 0x30047 && op != 0x40047 && op != 0x50048)
            continue;
        if (op == 0x40047 && logexp_frag[i + 2] == 30)
            continue;
        memcpy(altered, logexp_frag, sizeof altered);
        altered[i + (op >> 16) - 1] ^= 1;
        CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
        CHECK(strstr(p->error, "LOG/EXP table ABI"));
        p->error[0] = 0;
    }
    memcpy(altered, logexp_frag, sizeof altered);
    for (unsigned i = 5; i < sizeof altered / 4; i += altered[i] >> 16) {
        if (altered[i] != 0x4002b)
            continue;
        switch (altered[i + 2]) {
        case 5: altered[i + 3] = 8020 + 31464; break;
        case 15: altered[i + 3] = 8020; break;
        case 16: altered[i + 3] = 8020 + 31464 - 1; break;
        case 35: altered[i + 3] = 0x02000000; break;
        case 36: altered[i + 3] = 0x0000ff9a; break;
        }
    }
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "LOG/EXP table ABI"));
    p->error[0] = 0;
    pair.pixel = logexp_frag;
    pair.logexp_abi = 2;
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "LOG/EXP table ABI"));
    p->error[0] = 0;
    pair.logexp_abi = 1;
    logexp_fail = true;
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    fprintf(stderr, "LOG/EXP injection: %u hits, %s\n", logexp_failures, p->error);
    CHECK_EQ(logexp_failures, 1);
    CHECK(strstr(p->error, "LOG/EXP table allocation or upload failed"));
    p->error[0] = 0;
    logexp_fail = false;
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(target[i], 0x67676767);
    for (unsigned round = 0; round < 6; round++) {
        memset(target, 0, 4096);
        bool extended_table = (round & 1) != 0;
        pair.pixel = extended_table ? altered : logexp_frag;
        pair.logexp_abi = extended_table ? 2 : 1;
        logexp_range = 0;
        logexp_reset = round == 2;
        bool drawn = rl_orbis_draw_execute(&pair, p, &k, &d);
        if (!drawn)
            fprintf(stderr, "LOG/EXP round %u failed: %s\n", round, p->error);
        CHECK(drawn);
        for (unsigned i = 0; i < 1024; i++)
            CHECK_EQ(target[i], 0xffffffffu);
        CHECK(!logexp_freed_early);
        CHECK_EQ(logexp_range, (extended_table ? 8020 + 31464 : 8020) * 4);
        CHECK_EQ(logexp_creates, 1 + (round >= 3));
        CHECK_EQ(logexp_destroys, round >= 2);
    }
    memset(target, 0x67, 4096);
    logexp_lost = true;
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "vkWaitForFences failed"));
    CHECK(rl_vkdev_lost());
    rl_orbis_draw_reset();
    CHECK_EQ(logexp_destroys, 1);
    rl_vkdev_reap();
    CHECK_EQ(logexp_destroys, 2);
    p->error[0] = 0;
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "device unavailable or lost"));
    CHECK_EQ(logexp_creates, 2);
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(target[i], 0x67676767);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_ngg_compute_repack)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    const float corners[][8] = {
        { -1, -1, 0, 1, 1, 0, 0, 1 }, { 1, 1, 0, 1, 1, 0, 0, 1 }, { -1, 1, 0, 1, 1, 0, 0, 1 },
    };
    uint32_t abi[2][36] = { { 0 } };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs pair = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1,
        .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    d.color[0].image = (rl_orbis_attachment){ BASE + 0x8000, 32, 32, 128, 4, 0, 0, 32 };
    d.color[0].format = RL_ORBIS_RGBA8;
    d.color[0].write_mask = 15;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    uint32_t *target = g_mem + 0x8000 / 4, expected[1024];
    memset(target, 0, sizeof expected);
    CHECK(rl_orbis_draw_execute(&pair, p, &k, &d));
    memcpy(expected, target, sizeof expected);
    unsigned hits = 0;
    for (unsigned i = 0; i < 1024; i++)
        hits += expected[i] != 0;
    CHECK(hits == 496 || hits == 528);
    memset(target, 0, sizeof expected);
    memset(abi, 0, sizeof abi);
    pair.vertex = ngg_repack;
    pair.vertex_bytes = sizeof ngg_repack;
    pair.ngg_vertices = 6;
    d.count = 6;
    if (!rl_orbis_draw_execute(&pair, p, &k, &d)) {
        fprintf(stderr, "NGG draw failed: %s\n", p->error);
        CHECK(false);
    }
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(target[i], expected[i]);
    rlvk_dev limited = *rl_vkdev();
    limited.gipa = ngg_instance_proc;
    pair.device = &limited;
    memset(target, 0x5a, sizeof expected);
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "maxComputeSharedMemorySize"));
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(target[i], 0x5a5a5a5a);
    fprintf(stderr, "NGG compute: 1024 exact pixels, %u covered, limit refused on %s\n", hits, rl_vkdev()->name);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_triangle_mips_smooth)
{
    rl_shadow_enable(false);
    triangle_mip_pixels(false);
    if (t_stopped())
        return;
    CHECK(rl_shadow_get().reads[SH_TEXTURE]);
    CHECK(rl_shadow_get().writes[SH_TARGET]);
}

TEST(pm4_gfx10_triangle_mips_lifted)
{
    triangle_mip_pixels(true);
}

static float rectangle_sample(unsigned word)
{
    float value;
    memcpy(&value, &g_mem[word], sizeof value);
    return value;
}

static unsigned tile_reads, tile_writes;

static bool read_tile(uint64_t addr, void *dst, size_t n)
{
    tile_reads++;
    return read_mem(addr, dst, n);
}

static bool write_tile(uint64_t addr, const void *src, size_t n)
{
    tile_writes++;
    return rectangle_write(addr, src, n);
}

static const char *merge_tile(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    if (locked || addr != BASE + 65536 || n != 65536)
        return "unexpected tile";
    tile_writes++;
    uint8_t *live = (uint8_t *)g_mem + 65536;
    live[0] = 13;
    live[4] = 37;
    for (size_t i = 0; i < n; i++)
        if (before[i] != after[i])
            live[i] = after[i];
    return NULL;
}

static unsigned tile_stages;

static rlvk_result RLVK_CALL count_stage(rlvk_handle device, const rlvk_buffer_create_info *info,
                                         const void *alloc, rlvk_handle *out)
{
    if (info->usage == (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        tile_stages++;
    return rl_vkdev()->vkCreateBuffer(device, info, alloc, out);
}

#include "tag.frag.inc"

static bool tagged_layout(const uint32_t *raw, unsigned mask)
{
    uint16_t offset[128 * 128];
    for (unsigned tile = 0; tile < 4; ++tile) {
        memset(offset, 0xFF, sizeof offset);
        for (unsigned i = 0; i < 128 * 128; ++i) {
            uint32_t word = raw[tile * 128 * 128 + i];
            unsigned x = word & 255, y = (word >> 8) & 255;
            if ((word >> 16) != (0xFF00u | (x ^ y)) || x / 128 + 2 * (y / 128) != tile)
                return false;
            unsigned idx = (y % 128) * 128 + x % 128;
            if (offset[idx] != UINT16_MAX)
                return false;
            offset[idx] = (uint16_t)((i * 4) ^ (mask << 8));
        }
        uint64_t fold = UINT64_C(14695981039346656037);
        for (unsigned i = 0; i < 128 * 128; ++i)
            fold = (fold ^ offset[i]) * UINT64_C(1099511628211);
        if (fold != UINT64_C(0x6986008f7247e325))
            return false;
    }
    return true;
}

TEST(pm4_gfx10_host_addrlib_tagged_render)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = { { -1, -1, .5f, 1 }, { 1, -1, .5f, 1 }, { -1, 1, .5f, 1 } };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, tag_frag, sizeof rect_vert, sizeof tag_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_callbacks cb = { .user = &programs, .draw = rl_orbis_draw_execute };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    const unsigned masks[] = { 0, 0xCF };
    for (unsigned arm = 0; arm < 2; ++arm) {
        const uint32_t words[] = {
            hdr(0x2F, 1), 1,
            hdr(0x7A, 2), 0x10000242, RL_ORBIS_PRIM_RECTANGLES,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x29B, 3,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x292, 0,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2D5, 0x02002010,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x1B3, 2, 2,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1B6, 2,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1C5, 4,
            hdr(RL_PM4_SET_CONTEXT_REG, 4), 0x204, 1u << 19, 0, 0x43F,
            hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x10F, 0x43000000, 0x43000000, 0x43000000, 0x43000000, 0x3F800000, 0,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x0C, 0, 0x01000100,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x81, 0x80000000, 0x01000100,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x90, 0x80000000, 0x01000100,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x202, 0xCC0010,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x8E, 15, 15,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x318, ((BASE + 65536) >> 8) | masks[arm],
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x31C, 0x28,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B0, (255 << 14) | 255,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B8, 0x4DC6C000,
            hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        };
        uint32_t *raw = g_mem + 16384;
        memset(raw, 0, 256 * 256 * 4);
        memcpy(g_mem, words, sizeof words);
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
        CHECK(tagged_layout(raw, masks[arm]));
        CHECK(!tagged_layout(raw, masks[arm] ^ 1));
        uint32_t first = raw[0];
        raw[0] = raw[1];
        raw[1] = first;
        CHECK(!tagged_layout(raw, masks[arm]));
        fprintf(stderr, "host addrlib model only, not PS5 evidence: %s 65536 tags xor=%#x\n", rl_vkdev()->name, masks[arm]);
    }
    rl_orbis_pm4_free(p);
}

static unsigned pipeline_creates, pipeline_destroys, pipeline_modules, prepass_creates;
static const rlvk_dev *pipeline_device;

static VkResult RLVK_CALL count_pipeline(VkDevice device, VkPipelineCache cache, uint32_t count,
                                         const VkGraphicsPipelineCreateInfo *info, const VkAllocationCallbacks *alloc,
                                         VkPipeline *out)
{
    PFN_vkCreateGraphicsPipelines create = (PFN_vkCreateGraphicsPipelines)
        rl_vkacct_native(pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkCreateGraphicsPipelines"));
    pipeline_creates += count;
    return create(device, cache, count, info, alloc, out);
}

static VkResult RLVK_CALL count_prepass(VkDevice device, VkPipelineCache cache, uint32_t count,
                                        const VkComputePipelineCreateInfo *info, const VkAllocationCallbacks *alloc,
                                        VkPipeline *out)
{
    PFN_vkCreateComputePipelines create = (PFN_vkCreateComputePipelines)
        rl_vkacct_native(pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkCreateComputePipelines"));
    prepass_creates += count;
    return create(device, cache, count, info, alloc, out);
}

static VkResult RLVK_CALL count_draw_module(VkDevice device, const VkShaderModuleCreateInfo *info,
                                            const VkAllocationCallbacks *alloc, VkShaderModule *out)
{
    PFN_vkCreateShaderModule create = (PFN_vkCreateShaderModule)(uintptr_t)
        pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkCreateShaderModule");
    pipeline_modules++;
    return create(device, info, alloc, out);
}

static rlvk_proc RLVK_CALL pipeline_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCreateComputePipelines"))
        return (rlvk_proc)count_prepass;
    if (!strcmp(name, "vkCreateShaderModule"))
        return (rlvk_proc)count_draw_module;
    if (!strcmp(name, "vkCreateGraphicsPipelines"))
        return (rlvk_proc)count_pipeline;
    return pipeline_device->vkGetDeviceProcAddr(device, name);
}

static void RLVK_CALL count_destroy_pipeline(rlvk_handle device, rlvk_handle handle, const void *alloc)
{
    pipeline_destroys++;
    pipeline_device->vkDestroyPipeline(device, handle, alloc);
}

static rlvk_result RLVK_CALL lose_pipeline_fence(rlvk_handle device, uint32_t count, const rlvk_handle *fences,
                                                  uint32_t all, uint64_t timeout)
{
    rlvk_result result = pipeline_device->checked_WaitForFences(device, count, fences, all, timeout);
    return result ? result : RLVK_ERROR_DEVICE_LOST;
}

static void pipeline_pixels(rl_orbis_pm4 *p, rl_orbis_draw_programs *programs, rl_orbis_pm4_draw d, unsigned creates)
{
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    uint32_t *tile = g_mem + 16384;
    for (unsigned arm = 0; arm < 2; arm++) {
        memset(tile, 17 + arm, 1024);
        CHECK(rl_orbis_draw_execute(programs, p, &k, &d));
        CHECK_EQ(pipeline_creates, creates);
        for (unsigned i = 0; i < 256; i++) {
            uint32_t pixel = (17 + arm) * 0x01010101u;
            if (!d.raster.discard && i % 16 >= d.raster.left && i % 16 < d.raster.right &&
                !(d.depth.test && d.depth.compare == VK_COMPARE_OP_NEVER))
                pixel = (pixel & 0xffffffu) | (d.color[0].blend ? 0 : 0xff000000u);
            CHECK_EQ(tile[i], pixel);
        }
    }
}

TEST(pm4_gfx10_packed_prepass_cache)
{
#include "vertex_waves.inc"
#include "flat_spv.inc"
    (void)packed_code;
    (void)projected_code;
    (void)projected_spv;
    (void)FlatVertex;
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = pipeline_proc;
    device.vkDestroyPipeline = count_destroy_pipeline;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    uint32_t abi[2][36] = { { [32] = 3 } };
    uint32_t vs[sizeof packed_spv / 4];
    memcpy(vs, packed_spv, sizeof vs);
    rl_orbis_draw_programs programs = { vs, FlatPixel, sizeof vs, sizeof FlatPixel, &device, .abi = abi, .packed_wave = 32 };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 16, .height = 16,
                    .max_depth = 1, .right = 16, .bottom = 16 } };
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 16, 16, 64, 4, 0, 0, 16 };
    d.color[0].write_mask = 8;
    pipeline_pixels(p, &programs, d, 1);
    CHECK_EQ(prepass_creates, 1);
    CHECK_EQ(pipeline_modules, 3);
    vs[3] ^= 1;
    pipeline_pixels(p, &programs, d, 2);
    vs[3] ^= 1;
    pipeline_pixels(p, &programs, d, 2);
    CHECK_EQ(prepass_creates, 2);
    CHECK_EQ(pipeline_modules, 6);
    CHECK_EQ(pipeline_destroys, 0);
    device.checked_WaitForFences = lose_pipeline_fence;
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    memset(g_mem + 16384, 0x67, 1024);
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "vkWaitForFences failed"));
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(g_mem[16384 + i], 0x67676767);
    rl_orbis_pm4_free(p);
    CHECK_EQ(pipeline_destroys, 2);
    rl_vkdev_reap();
    CHECK_EQ(pipeline_destroys, 4);
}

static unsigned stage_allocations, stage_writes, stage_pool_drops, stage_layout_drops;

static rlvk_result RLVK_CALL allocate_stages(rlvk_handle device, const rlvk_descriptor_set_allocate_info *info,
                                             rlvk_handle *sets)
{
    stage_allocations++;
    return pipeline_device->vkAllocateDescriptorSets(device, info, sets);
}

static void RLVK_CALL write_stages(rlvk_handle device, uint32_t n, const rlvk_write_descriptor_set *writes,
                                   uint32_t copies, const void *copy)
{
    stage_writes += n;
    pipeline_device->vkUpdateDescriptorSets(device, n, writes, copies, copy);
}

static void RLVK_CALL drop_stage_pool(rlvk_handle device, rlvk_handle pool, const void *alloc)
{
    stage_pool_drops++;
    pipeline_device->vkDestroyDescriptorPool(device, pool, alloc);
}

static void RLVK_CALL drop_stage_layout(rlvk_handle device, rlvk_handle layout, const void *alloc)
{
    stage_layout_drops++;
    pipeline_device->vkDestroyDescriptorSetLayout(device, layout, alloc);
}

TEST(pm4_gfx10_pipeline_cache)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 16, .height = 16,
                    .max_depth = 1, .right = 16, .bottom = 16 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 16, 16, 64, 4, 0, 0, 16 };
    d.color[0].write_mask = 8;
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = pipeline_proc;
    device.vkDestroyPipeline = count_destroy_pipeline;
    programs.device = &device;
    stage_allocations = stage_writes = stage_pool_drops = stage_layout_drops = 0;
    device.vkAllocateDescriptorSets = allocate_stages;
    device.vkUpdateDescriptorSets = write_stages;
    device.vkDestroyDescriptorPool = drop_stage_pool;
    device.vkDestroyDescriptorSetLayout = drop_stage_layout;
    uint32_t vs[sizeof rect_vert / 4], ps[sizeof blend_frag / 4], shadow[128] = { 0 };
    memcpy(vs, rect_vert, sizeof vs);
    memcpy(ps, blend_frag, sizeof ps);
    programs.vertex = vs;
    programs.pixel = ps;
    pipeline_pixels(p, &programs, d, 1);
    CHECK_EQ(pipeline_creates, 1);
    CHECK_EQ(pipeline_modules, 3);
    CHECK_EQ(stage_allocations, 1);
    CHECK_EQ(stage_writes, 8);
    CHECK_EQ(stage_pool_drops, 0);
    vs[2] ^= 1;
    pipeline_pixels(p, &programs, d, 2);
    vs[2] ^= 1;
    ps[2] ^= 1;
    pipeline_pixels(p, &programs, d, 3);
    ps[2] ^= 1;
    programs.vertex = rect_vert;
    programs.pixel = blend_frag;
    pipeline_pixels(p, &programs, d, 3);
    programs.fragment_shadow = shadow;
    pipeline_pixels(p, &programs, d, 4);
    CHECK_EQ(stage_allocations, 2);
    CHECK_EQ(stage_writes, 42);
    programs.fragment_shadow = NULL;
    rl_orbis_texture texture = { .combined = true, .internal_zero = true, .depth = 1, .sampled_format = VK_FORMAT_R8G8B8A8_UNORM,
        .image = { .width = 1, .height = 1, .pitch = 4, .bytes_per_pixel = 4 } };
    programs.texture = &texture;
    pipeline_pixels(p, &programs, d, 5);
    CHECK_EQ(stage_allocations, 3);
    CHECK_EQ(stage_writes, 52);
    programs.texture = NULL;
    rl_orbis_pm4_draw changed = d;
    changed.color[0].swap_rb = true;
    pipeline_pixels(p, &programs, changed, 6);
    CHECK_EQ(stage_allocations, 4);
    CHECK_EQ(stage_pool_drops, 3);
    changed = d;
    changed.color[0].blend = true;
    pipeline_pixels(p, &programs, changed, 7);
    changed = d;
    changed.color[0].constants[2] = .5f;
    pipeline_pixels(p, &programs, changed, 8);
    changed = d;
    changed.color[0].rgb.source = 1;
    pipeline_pixels(p, &programs, changed, 9);
    changed = d;
    changed.raster.max_depth = .5f;
    pipeline_pixels(p, &programs, changed, 10);
    changed = d;
    changed.raster.clockwise = true;
    pipeline_pixels(p, &programs, changed, 11);
    changed = d;
    changed.raster.bias_constant = 1;
    pipeline_pixels(p, &programs, changed, 12);
    changed = d;
    changed.raster.discard = true;
    pipeline_pixels(p, &programs, changed, 13);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0 }, 1));
    changed.primitive = RL_ORBIS_PRIM_TRIANGLES;
    pipeline_pixels(p, &programs, changed, 14);
    CHECK_EQ(stage_allocations, 5);
    changed.primitive = RL_ORBIS_PRIM_TRIANGLE_STRIP;
    pipeline_pixels(p, &programs, changed, 15);
    changed.restart = true;
    pipeline_pixels(p, &programs, changed, 16);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    pipeline_pixels(p, &programs, d, 16);
    CHECK_EQ(pipeline_destroys, 0);
    changed = d;
    changed.raster.left = 1;
    pipeline_pixels(p, &programs, changed, 17);
    CHECK_EQ(pipeline_destroys, 1);
    pipeline_pixels(p, &programs, d, 17);
    programs.vertex = vs;
    vs[2] ^= 1;
    pipeline_pixels(p, &programs, d, 18);
    CHECK_EQ(pipeline_destroys, 2);
    changed = d;
    changed.depth.test = true;
    changed.depth.image = (rl_orbis_attachment){ BASE + 131072, 16, 16, 64, 4, 0, 0, 16 };
    pipeline_pixels(p, &programs, changed, 19);
    changed.depth.compare = VK_COMPARE_OP_ALWAYS;
    pipeline_pixels(p, &programs, changed, 20);
    changed.depth.stencil_test = true;
    changed.depth.stencil = (rl_orbis_attachment){ BASE + 196608, 16, 16, 16, 1, 0, 0, 16 };
    changed.depth.front.compare = changed.depth.back.compare = VK_COMPARE_OP_ALWAYS;
    pipeline_pixels(p, &programs, changed, 21);
    changed.depth.front.reference = 1;
    pipeline_pixels(p, &programs, changed, 22);
    changed.depth.back.reference = 2;
    pipeline_pixels(p, &programs, changed, 23);
    CHECK_EQ(stage_allocations, 6);
    CHECK_EQ(stage_pool_drops, 5);
    CHECK_EQ(stage_layout_drops, 10);
    device.checked_WaitForFences = lose_pipeline_fence;
    memset(g_mem + 16384, 0x67, 1024);
    unsigned destroyed = pipeline_destroys;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &changed));
    CHECK(strstr(p->error, "vkWaitForFences failed"));
    CHECK(rl_vkdev_lost());
    CHECK_EQ(pipeline_creates, 23);
    CHECK_EQ(pipeline_destroys, destroyed);
    p->error[0] = 0;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "device unavailable or lost"));
    for (unsigned i = 0; i < 256; i++)
        CHECK_EQ(g_mem[16384 + i], 0x67676767);
    rl_orbis_pm4_free(p);
    CHECK_EQ(pipeline_destroys, pipeline_creates - 1);
    CHECK_EQ(stage_allocations, 6);
    CHECK_EQ(stage_pool_drops, 5);
    CHECK_EQ(stage_layout_drops, 10);
    rl_vkdev_reap();
    CHECK_EQ(pipeline_destroys, pipeline_creates);
    CHECK_EQ(stage_pool_drops, 6);
    CHECK_EQ(stage_layout_drops, 12);
}

static unsigned target_uploads, target_drops;

static void RLVK_CALL count_target_upload(VkCommandBuffer cmd, VkBuffer buffer, VkImage image, VkImageLayout layout,
                                          uint32_t count, const VkBufferImageCopy *regions)
{
    PFN_vkCmdCopyBufferToImage copy = (PFN_vkCmdCopyBufferToImage)(uintptr_t)
        pipeline_device->vkGetDeviceProcAddr(pipeline_device->device, "vkCmdCopyBufferToImage");
    target_uploads++;
    copy(cmd, buffer, image, layout, count, regions);
}

static rlvk_proc RLVK_CALL target_proc(rlvk_handle device, const char *name)
{
    if (!strcmp(name, "vkCmdCopyBufferToImage"))
        return (rlvk_proc)count_target_upload;
    return pipeline_device->vkGetDeviceProcAddr(device, name);
}

static void RLVK_CALL drop_target_image(rlvk_handle device, rlvk_handle image, const void *alloc)
{
    target_drops++;
    pipeline_device->vkDestroyImage(device, image, alloc);
}

#include "submit_spare_test.inc"
#include "draw_procs_test.inc"
#include "draw_caps_test.inc"
#include "sample_kept_test.inc"
#include "texture_versions_test.inc"
#include "material_versions_test.inc"
#include "dcc_clear_test.inc"
#include "dcc_expanded.inc"

static void target_sequence(bool lose)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    p->read = read_tile;
    p->write = write_tile;
    p->publish = merge_tile;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 128, .height = 128,
                    .max_depth = 1, .right = 128, .bottom = 128 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 };
    d.color[0].write_mask = 8;
    uint32_t *tile = g_mem + 16384;
    memset(tile, 0, 65536);
    tile[0] = 13;
    tile[1] = 37;
    tile[2] = 7;
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    device.vkGetDeviceProcAddr = target_proc;
    device.vkDestroyImage = drop_target_image;
    programs.device = &device;
    target_uploads = target_drops = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(tile[2], 0xff000007);
    d.color[0].blend = true;
    if (lose) {
        device.checked_WaitForFences = lose_pipeline_fence;
        CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(strstr(p->error, "vkWaitForFences failed"));
        CHECK(rl_vkdev_lost());
        CHECK_EQ(tile[2], 0xff000007);
        rl_orbis_pm4_free(p);
        CHECK_EQ(target_drops, 0);
        rl_vkdev_reap();
        CHECK_EQ(target_drops, 1);
        return;
    }
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(tile[2], 7);
    CHECK_EQ(target_uploads, 1);
    CHECK_EQ(target_drops, 0);
    uint32_t words[] = {
        hdr(0x46, 1), 0x407,
        hdr(RL_PM4_SET_BASE, 3) | 2, 1, BASE + 65536, 0,
        hdr(RL_PM4_DISPATCH_INDIRECT, 2) | 2, 0, 1,
        hdr(0x49, 7), 0x514, 2u << 29, BASE + 65552, 0, 0x1234, 0x5678, 0,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / sizeof *words));
    CHECK_EQ(s.dispatches, 1);
    CHECK_EQ(s.dispatch.x, 13);
    CHECK_EQ(s.dispatch.y, 37);
    CHECK_EQ(s.dispatch.z, 7);
    CHECK_EQ(tile[4], 0x1234);
    tile[16383] = 0x13579b;
    d.color[0].blend = false;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(target_uploads, 2);
    CHECK_EQ(tile[4], 0xff001234);
    CHECK_EQ(tile[5], 0xff005678);
    CHECK_EQ(tile[16383], 0xff13579b);
    tile[16382] = 0x7f112233;
    d.color[0].blend = true;
    d.color[0].alpha.source = 7;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(target_uploads, 3);
    CHECK_EQ(tile[16382], 0x80112233);
    d.color[0].blend = false;
    d.color[0].swap_rb = true;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(target_uploads, 4);
    CHECK_EQ(target_drops, 0);
    uint8_t *keys = (uint8_t *)(g_mem + 32768);
    d.color[0].dcc_base = BASE + 131072;
    d.color[0].dcc_bytes = 4096;
    memset(keys, 0xff, 4096);
    keys[4095] = 0x37;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(target_uploads, 4);
    keys[0] = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(target_uploads, 5);
    CHECK_EQ(tile[2], 0xff000000);
    CHECK_EQ(keys[0], 0xff);
    CHECK_EQ(keys[4095], 0x37);
    rl_orbis_pm4_free(p);
    CHECK_EQ(target_drops, 2);
    CHECK_EQ(tile[16383], 0xff13579b);
}

#include "color_area_test.inc"
#include "resident_format_test.inc"
#include "resident_reclaim_test.inc"

TEST(pm4_gfx10_resident_color)
{
    target_sequence(false);
}

TEST(pm4_gfx10_resident_loss)
{
    target_sequence(true);
}

TEST(pm4_gfx10_tile_alpha)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_tile;
    p->write = write_tile;
    p->publish = merge_tile;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 128, .height = 128,
                    .max_depth = 1, .right = 128, .bottom = 128 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 128, 128, 512, 4, RL_ORBIS_64KB_R_X, 0, 128 };
    d.color[0].write_mask = 8;
    uint32_t *tile = g_mem + 16384;
    for (unsigned i = 0; i < 16384; i++)
        tile[i] = i | (i == 1 ? 0xff000000u : 0);
    rlvk_dev device = *rl_vkdev();
    device.vkCreateBuffer = count_stage;
    programs.device = &device;
    tile_reads = tile_writes = tile_stages = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    fprintf(stderr, "alpha tile: %u reads %u writes\n", tile_reads, tile_writes);
    CHECK_EQ(tile_writes, 1);
    CHECK_EQ(tile_reads, 1);
    for (unsigned i = 0; i < 16384; i++)
        CHECK_EQ(tile[i], 0xff000000u | (i == 0 ? 13 : i == 1 ? 37 : i));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(tile_writes, 1);
    for (unsigned tail = 1; tail <= 4; tail++) {
        unsigned width = 124 + tail, height = 129 - tail;
        d.color[0].image.width = d.raster.right = width;
        d.color[0].image.height = d.raster.bottom = height;
        d.color[0].image.pipe_bank_xor = 0xcf;
        uint64_t last;
        CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, width - 1, height - 1, 0xcf, &last));
        tile[last / 4] &= 0xffffff;
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(tile_writes, 1 + tail);
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(tile_writes, 1 + tail);
        for (unsigned i = 0; i < 16384; i++)
            CHECK_EQ(tile[i], 0xff000000u | (i == 0 ? 13 : i == 1 ? 37 : i));
    }
    rl_orbis_pm4_free(p);
    CHECK_EQ(tile_stages, 1);
}

static uint64_t unreadable_depth_page;

static bool read_depth_with_gap(uint64_t addr, void *dst, size_t n)
{
    if (addr < unreadable_depth_page + RL_ORBIS_PAGE && addr + n > unreadable_depth_page) {
        tile_reads++;
        return false;
    }
    return read_tile(addr, dst, n);
}

static unsigned depth_publications;

static const char *count_depth_publish(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    if (addr == 0x420000 && n == 65536 && locked)
        depth_publications++;
    return rl_orbis_compute_publish(addr, before, after, n, locked);
}

static bool read_then_change_tile(uint64_t addr, void *out, size_t n)
{
    if (!rl_orbis_agc_read(addr, out, n))
        return false;
    if (n == 65536 && (addr == 0x400000 || addr == 0x420000)) {
        uint8_t value = 0x79;
        return rl_orbis_write(addr, &value, 1) && rl_orbis_write(addr + n - 1, &value, 1);
    }
    return true;
}

static unsigned pair_order;

static bool pair_read(uint64_t addr, void *dst, size_t n)
{
    pair_order = pair_order * 10 + (n == 4096 ? 1 : 2);
    return rl_orbis_agc_read(addr, dst, n);
}

static bool pair_write(uint64_t addr, const void *src, size_t n)
{
    pair_order = pair_order * 10 + 4;
    return rl_orbis_agc_write(addr, src, n);
}

static const char *pair_publish(uint64_t addr, const uint8_t *before, const uint8_t *after, size_t n, bool locked)
{
    pair_order = pair_order * 10 + 3;
    return rl_orbis_compute_publish(addr, before, after, n, locked);
}

static void *pair_alias_write(void *arg)
{
    uint64_t out = *(uint64_t *)arg, alias = UINT64_C(0x200040000);
    uint8_t byte = 73;
    if (!rl_orbis_write(out, &alias, sizeof alias) ||
        rl_orbis_direct_map2_inferred(out, RL_ORBIS_PAGE, 3, RL_ORBIS_MAP_FIXED, RL_ORBIS_PAGE, RL_ORBIS_PAGE) ||
        !rl_orbis_write(alias, &byte, 1) || rl_orbis_munmap(alias, RL_ORBIS_PAGE))
        return arg;
    return NULL;
}

#if defined(__linux__)
static _Thread_local unsigned input_hits;
static _Thread_local uint64_t alias_out;
static _Thread_local bool alias_done;
bool __real_rl_orbis_unchanged(uint64_t, size_t, uint64_t);
bool __wrap_rl_orbis_unchanged(uint64_t, size_t, uint64_t);

bool __wrap_rl_orbis_unchanged(uint64_t addr, size_t bytes, uint64_t version)
{
    bool hit = __real_rl_orbis_unchanged(addr, bytes, version);
    if (hit) {
        ++input_hits;
        if (alias_out) {
            pthread_t mapper;
            void *result;
            alias_done = !pthread_create(&mapper, NULL, pair_alias_write, &alias_out) &&
                         !pthread_join(mapper, &result) && !result;
            alias_out = 0;
        }
    }
    return hit;
}
#endif

static void shadow_pair_draw(bool player)
{
    (void)player;
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { WIDTH = 7, HEIGHT = 5, PITCH = 128, MASK = 0, TILE = 65536 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    p->ordered_memory = true;
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    uint64_t out = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), base = UINT64_C(0x200010000);
    CHECK(out && rl_orbis_write(out, &base, sizeof base));
    CHECK_EQ(rl_orbis_direct_allocate(RL_ORBIS_PAGE, 9 * RL_ORBIS_PAGE, TILE, RL_ORBIS_PAGE, 12, out + 8), 0);
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE, 0x30, RL_ORBIS_MAP_FIXED, RL_ORBIS_PAGE, RL_ORBIS_PAGE), 0);
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = WIDTH, .height = HEIGHT,
                    .max_depth = 1, .right = WIDTH, .bottom = HEIGHT } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ base, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_R_X, MASK, PITCH };
    d.color[0].write_mask = 8;
    static uint8_t zero[TILE], expected[TILE], actual[TILE];
    CHECK(rl_orbis_agc_write(base, zero, TILE));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(rl_orbis_agc_read(base, expected, TILE));
    CHECK(memcmp(expected, zero, TILE));
    CHECK_EQ(rl_shadow_get().producers, 0);
#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
    if (player) {
        CHECK_EQ(setenv("RELIFT_ORBIS_VERSIONS", "1", 1), 0);
        p->versioned_input = rl_orbis_versions_start();
        CHECK(p->versioned_input);
        CHECK_EQ(unsetenv("RELIFT_ORBIS_VERSIONS"), 0);
        uint64_t other = base + 2 * TILE;
        CHECK_EQ(rl_orbis_direct_allocate(5 * RL_ORBIS_PAGE, 9 * RL_ORBIS_PAGE, TILE, RL_ORBIS_PAGE, 12, out + 8), 0);
        CHECK(rl_orbis_write(out, &other, sizeof other));
        CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE, 0x30, RL_ORBIS_MAP_FIXED, 5 * RL_ORBIS_PAGE, RL_ORBIS_PAGE), 0);
        actual[0] = 91;
        CHECK(!rl_orbis_draw_publish(other, zero, actual, TILE, false));
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(input_hits, 0);
        alias_out = out;
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(alias_done);
        CHECK_EQ(input_hits, 1);
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(input_hits, 1);
        expected[0] = 73;
        CHECK(rl_orbis_agc_read(base, actual, TILE));
        CHECK(!memcmp(actual, expected, TILE));
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(input_hits, 2);
        CHECK_EQ(rl_orbis_munmap(base, TILE), 0);
        CHECK(rl_orbis_write(out, &base, sizeof base));
        CHECK_EQ(rl_orbis_direct_map2_inferred(out, TILE, 0x30, RL_ORBIS_MAP_FIXED, 5 * RL_ORBIS_PAGE, RL_ORBIS_PAGE), 0);
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(input_hits, 2);
        expected[0] = 91;
        CHECK(rl_orbis_agc_read(base, actual, TILE));
        CHECK(!memcmp(actual, expected, TILE));
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(input_hits, 3);
        CHECK_EQ(setenv("RELIFT_ORBIS_CALLS", "capture", 1), 0);
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(input_hits, 3);
        CHECK_EQ(unsetenv("RELIFT_ORBIS_CALLS"), 0);
        rl_orbis_versions_enable(false);
        rl_orbis_pm4_free(p);
        return;
    }
#endif
    unsigned skips = 0;
    p->isolated_input_skips = &skips;
    rl_orbis_versions_enable(true);
    CHECK(rl_orbis_agc_write(base, zero, TILE));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(skips, 0);
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(skips, 1);
    CHECK(rl_orbis_agc_read(base, actual, TILE));
    CHECK(!memcmp(actual, expected, TILE));
    CHECK(rl_orbis_agc_write(base, zero, TILE));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(skips, 1);
    CHECK(rl_orbis_agc_read(base, actual, TILE));
    CHECK(!memcmp(actual, expected, TILE));
    p->isolated_input_skips = NULL;
    rl_orbis_versions_enable(false);
    CHECK(rl_orbis_agc_write(base, zero, TILE));
    rl_shadow_enable(false);
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(rl_shadow_get().chains, 1);
    CHECK_EQ(rl_shadow_get().producers, 2);
    CHECK(rl_orbis_agc_read(base, actual, TILE));
    CHECK(!memcmp(actual, expected, TILE));
    CHECK_EQ(rl_shadow_get().last, SH_UNKNOWN);
    CHECK_EQ(rl_shadow_get().reads[SH_TARGET], 2);
    CHECK(rl_shadow_get().writes[SH_TARGET]);
    uint64_t generation = rl_orbis_fragment_arm(d.color);
    CHECK(generation && rl_orbis_fragment_current(d.color, generation));
    pthread_t mapper;
    CHECK_EQ(pthread_create(&mapper, NULL, pair_alias_write, &out), 0);
    void *result;
    CHECK_EQ(pthread_join(mapper, &result), 0);
    CHECK(!result);
    CHECK(!rl_orbis_fragment_current(d.color, generation));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(rl_orbis_agc_read(base, actual, TILE));
    CHECK_EQ(actual[0], 73);
    CHECK(!memcmp(actual + 1, expected + 1, TILE - 1));
    uint64_t meta = base + TILE;
    CHECK(rl_orbis_write(out, &meta, sizeof meta));
    CHECK_EQ(rl_orbis_direct_allocate(5 * RL_ORBIS_PAGE, 9 * RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PAGE, 12, out + 8), 0);
    CHECK_EQ(rl_orbis_direct_map2_inferred(out, RL_ORBIS_PAGE, 0x30, RL_ORBIS_MAP_FIXED, 5 * RL_ORBIS_PAGE, RL_ORBIS_PAGE), 0);
    d.color->dcc_base = meta;
    d.color->dcc_bytes = 4096;
    uint8_t keys[4096], saved[4096];
    char error[sizeof p->error];
    for (unsigned arm = 0; arm < 2; arm++) {
        memset(keys, 0, sizeof keys);
        keys[0] = 255;
        CHECK(rl_orbis_agc_write(base, zero, TILE));
        CHECK(rl_orbis_agc_write(meta, keys, sizeof keys));
        if (arm)
            rl_pair_enable(true);
        rl_shadow_stats start = rl_shadow_get();
        for (unsigned draw = 0; draw < 2; draw++) {
            CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
            CHECK_EQ(rl_shadow_get().writes[SH_METADATA] - start.writes[SH_METADATA], draw + 1);
        }
        CHECK_EQ(rl_shadow_get().reads[SH_TARGET] - start.reads[SH_TARGET], 2);
        CHECK(rl_orbis_agc_read(base, actual, TILE));
        CHECK(!memcmp(actual, expected, TILE));
        CHECK(rl_orbis_agc_read(meta, saved, sizeof saved));
        CHECK(!memcmp(saved, keys, sizeof saved));
        if (arm) {
            CHECK_EQ(rl_pair_last().first.active, 1);
            CHECK_EQ(rl_pair_last().fail, 0);
            rl_pair_report();
        }
        keys[0] = 32;
        CHECK(rl_orbis_agc_write(meta, keys, sizeof keys));
        CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(strstr(p->error, "register clear"));
        if (!arm)
            memcpy(error, p->error, sizeof error);
        else
            CHECK(!strcmp(error, p->error));
        memset(p->error, 0, sizeof p->error);
        CHECK_EQ(rl_shadow_get().writes[SH_METADATA] - start.writes[SH_METADATA], 2);
        CHECK(rl_orbis_agc_write(base, zero, TILE));
        CHECK(rl_orbis_agc_write(meta, saved, sizeof saved));
        p->read = pair_read;
        p->write = pair_write;
        p->publish = pair_publish;
        pair_order = 0;
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK_EQ(pair_order, 1234);
        p->read = rl_orbis_agc_read;
        p->write = rl_orbis_agc_write;
        p->publish = rl_orbis_compute_publish;
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_shadow_pair)
{
    shadow_pair_draw(false);
}

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
TEST(orbis_player_alias_remap)
{
    shadow_pair_draw(true);
}
#endif

TEST(pm4_gfx10_tiled_depth_writeback)
{
    rl_shadow_enable(false);
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { WIDTH = 7, HEIGHT = 5, PITCH = 128, MASK = 0, TILE = 65536 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    p->publish = count_depth_publish;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = WIDTH, .height = HEIGHT,
                    .max_depth = 1, .right = WIDTH, .bottom = HEIGHT }, .depth = { .test = true, .write = true, .compare = 1 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ 0x400000, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_R_X, MASK, PITCH };
    d.depth.image = (rl_orbis_attachment){ 0x420000, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_Z_X, MASK, PITCH };
    d.color[0].write_mask = 8;
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(0x400000, TILE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(0x420000, RL_ORBIS_PAGE, rw), 0);
    static float initial[TILE / 4], expected[TILE / 4], actual[TILE / 4];
    for (unsigned i = 0; i < TILE / 4; i++)
        initial[i] = expected[i] = .75f;
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 4, PITCH, x, y, MASK, &off));
            CHECK(off < RL_ORBIS_PAGE);
            expected[off / 4] = .5f;
        }
    }
    depth_publications = 0;
    CHECK(rl_orbis_write(0x420000, initial, RL_ORBIS_PAGE));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(rl_orbis_read(0x420000, actual, RL_ORBIS_PAGE));
    CHECK(!memcmp(actual, expected, RL_ORBIS_PAGE));
    CHECK_EQ(depth_publications, 0);
    CHECK(rl_orbis_write(0x420000, initial, RL_ORBIS_PAGE));
    CHECK_EQ(rl_orbis_protect(0x420000, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "guest depth target write failed"));
    char refusal[sizeof p->error];
    memcpy(refusal, p->error, sizeof refusal);
    p->error[0] = '\0';
    p->publish = NULL;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(!strcmp(p->error, refusal));
    CHECK(rl_orbis_read(0x420000, actual, RL_ORBIS_PAGE));
    CHECK(!memcmp(actual, initial, RL_ORBIS_PAGE));
    p->error[0] = '\0';
    p->publish = count_depth_publish;
    CHECK_EQ(rl_orbis_protect(0x420000, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(0x420000 + RL_ORBIS_PAGE, TILE - RL_ORBIS_PAGE, rw), 0);
    CHECK(rl_orbis_write(0x420000, initial, TILE));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(rl_orbis_read(0x420000, actual, TILE));
    CHECK(!memcmp(actual, expected, TILE));
    CHECK_EQ(depth_publications, 1);
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(depth_publications, 1);
    p->read = read_then_change_tile;
    CHECK(rl_shadow_get().reads[SH_DEPTH]);
    CHECK(rl_shadow_get().writes[SH_DEPTH]);
    p->publish = rl_orbis_compute_publish;
    CHECK(rl_orbis_write(0x420000, initial, TILE));
    static uint8_t color[TILE];
    CHECK(rl_orbis_write(0x400000, color, TILE));
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    ((uint8_t *)expected)[0] = ((uint8_t *)expected)[TILE - 1] = 0x79;
    color[0] = color[TILE - 1] = 0x79;
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, PITCH, x, y, MASK, &off));
            CHECK(off <= TILE - 4);
            color[off + 3] = 0xff;
        }
    }
    CHECK(rl_orbis_read(0x400000, actual, TILE));
    CHECK_EQ(((uint8_t *)actual)[0], 0x79);
    CHECK(!memcmp(actual, color, TILE));
    CHECK(rl_orbis_read(0x420000, actual, TILE));
    CHECK(!memcmp(actual, expected, TILE));
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_odd_tiled_depth_load)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    enum { WIDTH = 127, HEIGHT = 125, PITCH = 128, MASK = 0xcb, TILE = 65536 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_tile;
    p->write = write_tile;
    p->publish = merge_tile;
    uint32_t abi[2][36] = { { 0 } };
    const float corners[][8] = {
        { -1, -1, .5f, 1, 1, 0, 0, 1 }, { 1, -1, .5f, 1, 1, 0, 0, 1 }, { -1, 1, .5f, 1, 1, 0, 0, 1 },
    };
    memcpy(abi[0], corners, sizeof corners);
    rl_orbis_draw_programs programs = { rect_vert, blend_frag, sizeof rect_vert, sizeof blend_frag, rl_vkdev(), .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = WIDTH, .height = HEIGHT,
                    .max_depth = 1, .right = WIDTH, .bottom = HEIGHT }, .depth = { .test = true, .compare = 1 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    d.color[0].image = (rl_orbis_attachment){ BASE + TILE, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_R_X, MASK, PITCH };
    d.depth.image = (rl_orbis_attachment){ BASE + 2 * TILE, WIDTH, HEIGHT, 4 * PITCH, 4, RL_ORBIS_64KB_Z_X, MASK, PITCH };
    d.color[0].write_mask = 8;
    uint8_t *color = (uint8_t *)g_mem + TILE, *depth = color + TILE;
    memset(color, 0x27, TILE);
    memset(depth, 0x98, TILE);
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 4, PITCH, x, y, MASK, &off));
            float z = (x ^ y) & 1u ? .75f : .25f;
            memcpy(depth + off, &z, sizeof z);
        }
    }
    uint8_t before[TILE];
    memcpy(before, depth, sizeof before);
    tile_reads = tile_writes = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(tile_writes, 1);
    CHECK(!memcmp(depth, before, sizeof before));
    for (unsigned y = 0; y < PITCH; y++) {
        for (unsigned x = 0; x < PITCH; x++) {
            uint64_t off;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, PITCH, x, y, MASK, &off));
            CHECK_EQ(color[off + 3], x < WIDTH && y < HEIGHT && ((x ^ y) & 1u) ? 255 : 0x27);
        }
    }
    CHECK_EQ(tile_reads, 2);
    uint8_t color_after[TILE];
    memcpy(color_after, color, sizeof color_after);
    enum { SMALL_W = 7, SMALL_H = 5 };
    d.raster.width = d.raster.right = d.color[0].image.width = d.depth.image.width = SMALL_W;
    d.raster.height = d.raster.bottom = d.color[0].image.height = d.depth.image.height = SMALL_H;
    p->read = read_depth_with_gap;
    unreadable_depth_page = BASE + 2 * TILE;
    tile_reads = tile_writes = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(tile_reads, 2 + SMALL_H * ((SMALL_W + 1) / 2));
    CHECK_EQ(tile_writes, 0);
    CHECK(!memcmp(depth, before, sizeof before));
    CHECK(!memcmp(color, color_after, sizeof color_after));

    uint64_t off;
    CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 4, PITCH, SMALL_W - 1, SMALL_H - 1, MASK, &off));
    unreadable_depth_page = (BASE + 2 * TILE + off) & ~(uint64_t)(RL_ORBIS_PAGE - 1);
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "guest depth target read failed"));
    char refusal[sizeof p->error];
    memcpy(refusal, p->error, sizeof refusal);
    p->error[0] = '\0';
    p->publish = NULL;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(!strcmp(p->error, refusal));
    CHECK_EQ(tile_writes, 0);
    CHECK(!memcmp(depth, before, sizeof before));
    CHECK(!memcmp(color, color_after, sizeof color_after));
    rl_orbis_pm4_free(p);
}

enum { GLOBAL_BYTES = 1536 * 16, GLOBAL_START = BASE + sizeof g_mem - GLOBAL_BYTES };
static unsigned global_available, global_copies, global_submits;

static bool read_global_tail(uint64_t addr, void *dst, size_t n)
{
    if (addr != GLOBAL_START)
        return read_mem(addr, dst, n);
    global_copies++;
    return n == GLOBAL_BYTES && n <= global_available && read_mem(addr, dst, n) &&
           !memcmp(dst, (uint8_t *)g_mem + (GLOBAL_START - BASE), n);
}

static rlvk_result RLVK_CALL global_submit(rlvk_handle queue, uint32_t count, const rlvk_submit_info *info, rlvk_handle fence)
{
    global_submits++;
    return rl_vkdev()->checked_QueueSubmit(queue, count, info, fence);
}

TEST(pm4_gfx10_rectangle_partial_vertex_wait)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
#include "ngg_wait.inc"
    enum { ATTR = BASE + 0x8000, DESC = BASE + 0x8010, VERT = BASE + 0x9000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(ATTR, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    p->ordered_memory = true;
    const uint32_t user[] = { DESC, 0, ATTR, 0 };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C8C, user, 4));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 0x4444 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    memset(g_mem, 0, sizeof g_mem);
    const uint32_t attrs[] = { 74u << 7, 1 | (77u << 7), 2 | (64u << 7) };
    const uint32_t desc[][4] = {
        { VERT, 12u << 16, 3, 0x11000000 },
        { VERT + 60, 16u << 16, 3, 0x11000000 },
        { VERT + 36, 8u << 16, 3, 0x11000000 },
    };
    const float vertex[] = {
        -.75f,.75f,.5f, .25f,.75f,.5f, -.75f,-.25f,.5f,
        .25f,.75f, .25f,.75f, .25f,.75f,
        1,.5f,.25f,1, 1,.5f,.25f,1, 1,.5f,.25f,1,
    };
    CHECK(rectangle_write(ATTR, attrs, sizeof attrs));
    CHECK(rectangle_write(DESC, desc, sizeof desc));
    CHECK(rectangle_write(VERT, vertex, sizeof vertex));
    uint32_t abi[2][36] = { { DESC, 0, ATTR, 0 }, { 0 } };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1,
        .primitive = RL_ORBIS_PRIM_RECTANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    for (unsigned i = 0; i < 4; i++) {
        uint32_t bytes = i < 2 ? 8 : 4;
        d.color[i].image = (rl_orbis_attachment){ BASE + 8192 * i, 32, 32, 32 * bytes, bytes, 0, 0, 32 };
        d.color[i].format = i < 2 ? RL_ORBIS_RG32F : RL_ORBIS_R32F;
        d.color[i].write_mask = i < 2 ? 3 : 1;
    }
    uint32_t raw_bytes = 0;
    if (!rl_orbis_draw_window(p, &k, &d, &graphics[0], abi[0], &raw_bytes))
        fprintf(stderr, "partial-wait table: %s\n", p->error);
    CHECK_EQ(raw_bytes, sizeof vertex);
    rl_orbis_draw_programs programs = { graphics[0].spv, rect_frag, graphics[0].spv_bytes, sizeof rect_frag,
                                       rl_vkdev(), abi, .raw_bytes = raw_bytes };
    if (!rl_orbis_draw_execute(&programs, p, &k, &d)) {
        fprintf(stderr, "partial-wait rectangle: %s\n", p->error);
        CHECK(false);
    }
    for (unsigned i = 0; i < 1024; i++) {
        bool inside = i % 32 >= 4 && i % 32 < 20 && i / 32 >= 4 && i / 32 < 20;
        CHECK(rectangle_sample(2 * i) == (inside ? 1.0f : 0.0f));
        CHECK(rectangle_sample(2 * i + 1) == (inside ? .5f : 0.0f));
        CHECK(rectangle_sample(2048 + 2 * i) == (inside ? .25f : 0.0f));
        CHECK(rectangle_sample(2048 + 2 * i + 1) == (inside ? 1.0f : 0.0f));
        CHECK(rectangle_sample(4096 + i) == (inside ? 1.0f : 0.0f));
        CHECK(rectangle_sample(6144 + i) == (inside ? .5f : 0.0f));
    }
    fprintf(stderr, "NGG partial wait rectangle device: %s\n", rl_vkdev_active_name());
    rlvk_dev device = *rl_vkdev();
    device.checked_QueueSubmit = global_submit;
    programs.device = &device;
    programs.global_address = GLOBAL_START;
    programs.raw_appendix_bytes = GLOBAL_BYTES;
    p->read = read_global_tail;
    for (unsigned i = 0; i < GLOBAL_BYTES / 4; i++)
        g_mem[(GLOBAL_START - BASE) / 4 + i] = 0x12340000u + i;
    global_available = GLOBAL_BYTES;
    global_copies = global_submits = 0;
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK_EQ(global_copies, 1);
    CHECK_EQ(global_submits, 1);
    memset(g_mem, 0x55, 32768);
    global_available--;
    CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
    CHECK(strstr(p->error, "NGG GLOBAL unreadable snapshot"));
    CHECK_EQ(global_copies, 2);
    CHECK_EQ(global_submits, 1);
    for (unsigned i = 0; i < 32768 / 4; i++)
        CHECK_EQ(g_mem[i], 0x55555555u);
    rl_orbis_pm4_free(p);
}

static void rectangle_pixels(bool dual)
{
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = rectangle_write;
    uint32_t abi[2][36] = { { 0 } };
    rl_orbis_draw_programs programs = { rect_vert, rect_frag, sizeof rect_vert, sizeof rect_frag, rl_vkdev(), .abi = abi };
    if (dual)
        programs = (rl_orbis_draw_programs){ dual_vert, dual_frag, sizeof dual_vert, sizeof dual_frag, rl_vkdev(),
                                              .abi = abi, .rectangle_param1 = true };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .y = 32, .width = 32, .height = -32,
                    .max_depth = 1, .right = 32, .bottom = 32 } };
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 0x4444 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ 3 }, 1));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ 2, 2 }, 2));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA2D5, (uint32_t[]){ 0x02002000 }, 1));
    for (unsigned i = 0; i < 4; i++) {
        uint32_t bytes = i < 2 ? 8 : 4;
        d.color[i].image = (rl_orbis_attachment){ BASE + 8192 * i, 32, 32, 32 * bytes, bytes, 0, 0, 32 };
        d.color[i].format = i < 2 ? RL_ORBIS_RG32F : RL_ORBIS_R32F;
        d.color[i].write_mask = i < 2 ? 3 : 1;
    }
    d.color[2].blend = true;
    d.color[2].rgb = (rl_orbis_equation){ 1, 1, 0 };
    static const unsigned order[][3] = { {0,1,2}, {0,2,1}, {1,0,2}, {1,2,0}, {2,0,1}, {2,1,0} };
    double peak = 0;
    for (unsigned n = 0; n < 108; n++) {
        unsigned shape = n / 36, weight = n / 18 % 2, perm = n / 3 % 6, cull = n % 3;
        double left = shape == 2 ? -4 : shape == 1 ? 4.5 : 4, top = shape == 1 ? 4.5 : 4;
        double width = shape == 2 ? 24 : 16;
        double w = weight ? 4.0 / 3 : 1, h = weight ? 2 : 1;
        float vertex[3][8] = {
            { (float)(left / 16 - 1), (float)(1 - top / 16), .5f, 1, 0, 0, 1, .25f },
            { (float)(((left + width) / 16 - 1) * w), (float)((1 - top / 16) * w), (float)(w / 2), (float)w, 1, 0, 0, .5f },
            { (float)((left / 16 - 1) * h), (float)(-top / 16 * h), (float)(h / 2), (float)h, 0, 1, 0, 1 },
        };
        for (unsigned j = 0; j < 3; j++)
            memcpy(abi[0] + 8 * j, vertex[order[perm][j]], sizeof vertex[0]);
        d.raster.cull_back = cull == 1;
        d.raster.cull_front = cull == 2;
        bool front = perm == 1 || perm == 2 || perm == 5;
        bool culled = cull == (front ? 2u : 1u);
        memset(g_mem, 0, sizeof g_mem);
        if (!rl_orbis_draw_execute(&programs, p, &k, &d)) {
            if (!n && strstr(p->error, "rectangle requires geometryShader and stage stores")) {
                t_skip("rectangle requires geometryShader and stage stores");
                rl_orbis_pm4_free(p);
                return;
            }
            fprintf(stderr, "rectangle case %u: %s\n", n, p->error);
            CHECK(false);
        }
        for (unsigned i = 0; i < 1024; i++) {
            double u = (i % 32 + .5 - left) / width, v = (i / 32 + .5 - top) / 16;
            bool covered = !culled && u >= 0 && u < 1 && v >= 0 && v < 1;
            CHECK(rectangle_sample(4096 + i) == (covered ? 1.0f : 0.0f));
            if (!covered)
                continue;
            double a = 1 - u - v, b = u / w, c = v / h;
            double numerators[] = { b, c, a, a / 4 + b / 2 + c };
            if (dual) {
                numerators[0] += 3 * a + b + c;
                numerators[1] += c - a / 2;
            }
            for (unsigned j = 0; j < 4; j++) {
                double error = rectangle_sample(2048 * (j / 2) + 2 * i + j % 2) - numerators[j] / (a + b + c);
                if (error < 0)
                    error = -error;
                if (error > peak)
                    peak = error;
                CHECK(error <= 1e-5);
            }
            CHECK(rectangle_sample(6144 + i) > .49999f && rectangle_sample(6144 + i) < .50001f);
        }
    }
    float valid[][8] = {
        { -.75f, .75f, .5f, 1, 0, 0, 1, .25f },
        { .25f, .75f, .5f, 1, 1, 0, 0, .5f },
        { -.75f, -.25f, .5f, 1, 0, 1, 0, 1 },
    };
    d.raster.cull_front = false;
    memcpy(abi[0], valid, sizeof valid);
    if (!dual) {
        uint32_t selected[sizeof rect_vert / 4];
        memcpy(selected, rect_vert, sizeof selected);
        unsigned locations = 0;
        for (size_t i = 5; i < sizeof selected / 4; i += selected[i] >> 16) {
            CHECK(selected[i] >> 16);
            if (selected[i] == 0x40047 && selected[i + 2] == 30) {
                CHECK_EQ(selected[i + 3], 0);
                selected[i + 3] = 1;
                locations++;
            }
        }
        CHECK_EQ(locations, 1);
        programs.vertex = selected;
        programs.rectangle_offset_one = true;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA191, (uint32_t[]){ 1 }, 1));
        memset(g_mem, 0, sizeof g_mem);
        CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
        for (unsigned i = 0; i < 1024; i++) {
            unsigned x = i % 32, y = i / 32;
            bool inside = x >= 4 && x < 20 && y >= 4 && y < 20;
            CHECK(rectangle_sample(2 * i) == (inside ? (x - 3.5f) / 16 : 0));
            CHECK(rectangle_sample(2 * i + 1) == (inside ? (y - 3.5f) / 16 : 0));
        }
        fprintf(stderr, "rectangle PARAM1.xy -> ATTR0.xy exact 256 pixels and padding\n");
        programs.vertex = rect_vert;
        programs.rectangle_offset_one = false;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA191, (uint32_t[]){ 0 }, 1));
    }
    d.count = 6;
    d.instances = 2;
    memset(g_mem, 0, sizeof g_mem);
    CHECK(rl_orbis_draw_execute(&programs, p, &k, &d));
    for (unsigned i = 0; i < 1024; i++) {
        bool inside = i % 32 >= 4 && i % 32 < 20 && i / 32 >= 4 && i / 32 < 20;
        CHECK(rectangle_sample(4096 + i) == (inside ? 4.0f : 0.0f));
    }
    static const char *const reason[] = { "input W", "input W", "fourth W", "fourth W", "skewed", "skewed",
                                          "provoking 1", "wire 1", "attr 0x400", "ena 0x4", "output 2", "skewed" };
    for (unsigned i = 0; i < sizeof reason / sizeof *reason; i++) {
        float corners[4][8] = { { 0 } };
        memcpy(corners, valid, sizeof valid);
        if (i < 2)
            corners[i][3] = -(float)i;
        else if (i < 4)
            for (unsigned v = 1; v < 3; v++)
                for (unsigned c = 0; c < 4; c++)
                    corners[v][c] *= (i == 2 ? 2 : 4);
        else if (i == 4)
            corners[1][1] -= .125f;
        else if (i == 5)
            memcpy(corners[1], corners[0], sizeof corners[0]);
        else if (i == 11)
            corners[3][1] = .125f;
        d.raster.provoking_last = i == 6;
        d.raster.wireframe = i == 7;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA191, (uint32_t[]){ i == 8 ? 0x400 : 0 }, 1));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1B3, (uint32_t[]){ i == 9 ? 4 : 2 }, 1));
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA29B, (uint32_t[]){ i == 10 ? 2 : 3 }, 1));
        memcpy(abi[0], corners, sizeof corners);
        memset(g_mem, 0, sizeof g_mem);
        p->error[0] = 0;
        CHECK(!rl_orbis_draw_execute(&programs, p, &k, &d));
        CHECK(strstr(p->error, reason[i]) != NULL);
        for (unsigned j = 0; j < WORDS; j++)
            CHECK_EQ(g_mem[j], 0);
    }
    fprintf(stderr, "rectangle: %s %u params 108 cases peak %.10g\n", rl_vkdev()->name, 1 + (unsigned)dual, peak);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_rectangle_pixels)
{
    rectangle_pixels(false);
}

TEST(pm4_gfx10_rectangle_dual)
{
    rectangle_pixels(true);
}

static bool write_mem(uint64_t addr, const void *src, size_t n)
{
    if (addr < BASE || addr - BASE > sizeof g_mem || n > sizeof g_mem - (addr - BASE))
        return false;
    if (addr < BASE + 65536 && ((addr - BASE) % 256 + n > 64))
        return false;
    if (addr >= BASE + 65536 && n > 64)
        return false;
    for (size_t i = 0; i < n; i++)
        if (((uint8_t *)g_mem)[addr - BASE + i] == ((const uint8_t *)src)[i])
            return false;
    memcpy((uint8_t *)g_mem + (addr - BASE), src, n);
    return true;
}

static rlvk_result RLVK_CALL fail_submit(rlvk_handle queue, uint32_t count, const rlvk_submit_info *info, rlvk_handle fence)
{
    (void)queue;
    (void)count;
    (void)info;
    (void)fence;
    return RLVK_ERROR_OUT_OF_DEVICE_MEMORY;
}

/** @brief Interleave the same ABI with a no-set pipeline and an extra storage
 * image at binding 8. FlatPixel does not write storage; the sentinels must survive. */
TEST(pm4_gfx10_stage_pairs)
{
#include "flat_spv.inc"
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    pipeline_device = rl_vkdev();
    rlvk_dev device = *pipeline_device;
    stage_allocations = stage_writes = stage_pool_drops = stage_layout_drops = 0;
    device.vkAllocateDescriptorSets = allocate_stages;
    device.vkUpdateDescriptorSets = write_stages;
    device.vkDestroyDescriptorPool = drop_stage_pool;
    device.vkDestroyDescriptorSetLayout = drop_stage_layout;
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = read_mem;
    p->write = rectangle_write;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA1C5, (uint32_t[]){ 4 }, 1));
    uint32_t abi[2][36] = { { 0 } };
    rl_orbis_draw_programs pair = { FlatVertex, FlatPixel, sizeof FlatVertex, sizeof FlatPixel, &device, .abi = abi };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .raster = { .viewport_enabled = true, .dx_clip = true, .w0_format = true, .width = 16, .height = 16,
                    .max_depth = 1, .right = 16, .bottom = 16 } };
    d.color[0].image = (rl_orbis_attachment){ BASE + 65536, 16, 16, 64, 4, 0, 0, 16 };
    d.color[0].format = RL_ORBIS_RGBA8;
    uint32_t *tile = g_mem + 16384;
    for (unsigned i = 0; i < 5; i++) {
        bool store = i == 3;
        d.color[0].write_mask = store ? 0 : 15;
        pair.abi = i == 1 ? NULL : abi;
        pair.fragment_store = store ? &d.color[0].image : NULL;
        memset(tile, 0x67, 1024);
        if (!rl_orbis_draw_execute(&pair, p, &k, &d)) {
            fprintf(stderr, "stage pair %u: %s\n", i, p->error);
            CHECK(store && (strstr(p->error, "storage draw requires fragmentStoresAndAtomics") ||
                            strstr(p->error, "storage draw requires vertexPipelineStoresAndAtomics") ||
                            strstr(p->error, "storage draw requires shaderInt64 and Vulkan 1.2") ||
                            strstr(p->error, "Vulkan lacks RGBA8 fragment storage image or transfers")));
            rl_orbis_pm4_free(p);
            return;
        }
        for (unsigned x = 0; x < 256; x++)
            CHECK_EQ(tile[x], store ? 0x67676767u : 0xffff00ffu);
        CHECK_EQ(stage_allocations, i < 3 ? 1 : 2);
        CHECK_EQ(stage_pool_drops, i < 3 ? 0 : 1);
    }
    CHECK_EQ(stage_writes, 17);
    device.checked_QueueSubmit = fail_submit;
    memset(tile, 0x39, 1024);
    CHECK(!rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK(strstr(p->error, "Vulkan vkQueueSubmit failed (-2)"));
    CHECK_EQ(stage_allocations, 2);
    CHECK_EQ(stage_pool_drops, 2);
    for (unsigned x = 0; x < 256; x++)
        CHECK_EQ(tile[x], 0x39393939u);
    device.checked_QueueSubmit = pipeline_device->checked_QueueSubmit;
    p->error[0] = 0;
    CHECK(rl_orbis_draw_execute(&pair, p, &k, &d));
    CHECK_EQ(stage_allocations, 3);
    CHECK_EQ(stage_pool_drops, 2);
    rl_orbis_pm4_free(p);
    CHECK_EQ(stage_pool_drops, 3);
    CHECK_EQ(stage_layout_drops, 6);
    fprintf(stderr, "stage pair: storage, no ABI, failed submit and shutdown verified\n");
}

TEST(pm4_gfx10_index_offset_and_parser_order)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    p->write = write_mem;
    uint32_t words[] = {
        hdr(0x7A, 2), 0x20000243, 1,
        hdr(0x26, 2), BASE + 0x400, 1,
        hdr(0x13, 1), 5,
        hdr(RL_PM4_WRITE_DATA, 4), (1u << 20) | (5u << 8), BASE + 15 * 4, 0, hdr(0x35, 4),
        hdr(0x42, 1), 0,
        ~hdr(0x35, 4), 5, 2, 3, 0,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(s.draws, 1);
    CHECK_EQ(s.draw.opcode, 0x35);
    CHECK_EQ(s.draw.index_addr, (UINT64_C(1) << 32) + BASE + 0x408);
    CHECK_EQ(s.draw.count, 3);
    CHECK_EQ(s.draw.index_stride, 4);
    g_mem[8] = hdr(RL_PM4_NOP, 4);
    g_mem[7] = 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "INDEX_BUFFER_SIZE") != NULL);
    g_mem[7] = 5;
    g_mem[16] = 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "MAX_SIZE") != NULL);
    g_mem[16] = 5;
    g_mem[17] = UINT32_MAX;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "INDEX_BUFFER_SIZE") != NULL);
    g_mem[14] = 1;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "PFP_SYNC_ME") != NULL);
    g_mem[5] = 0x10000;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "INDEX_BASE") != NULL);
    CHECK_EQ(s.draws, 1);
    rl_orbis_pm4_free(p);
}

static int window_assumption(const char *value)
{
#ifdef _WIN32
    return _putenv_s("RELIFT_ORBIS_ASSUME", value ? value : "");
#else
    return value ? setenv("RELIFT_ORBIS_ASSUME", value, 1) : unsetenv("RELIFT_ORBIS_ASSUME");
#endif
}

#include "rdna_profile_test.inc"

TEST(pm4_gfx10_measured_initial_context)
{
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    const uint32_t words[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1C5, 4,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, words, sizeof words);
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p && write_window(p));
    CHECK_EQ(window_assumption(NULL), 0);
    rl_orbis_agc_initial_context(p);
    CHECK(!rl_orbis_pm4_run(p, BASE, 6));
    CHECK(strstr(p->error, "unwritten CB_COLOR_CONTROL"));
    CHECK_EQ(window_assumption("AgcInitialContextExtra"), 0);
    rl_orbis_agc_initial_context(p);
    CHECK(!rl_orbis_pm4_run(p, BASE, 6));
    CHECK(strstr(p->error, "unwritten CB_COLOR_CONTROL"));
    CHECK_EQ(s.draws, 0);
    rl_orbis_pm4_free(p);

    p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p);
    CHECK_EQ(window_assumption("other,AgcInitialContext,more"), 0);
    rl_orbis_agc_initial_context(p);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0xA202), 0xCC0010);
    CHECK(p->written[RL_PM4_CONTEXT][0x202]);
    CHECK(p->written[RL_PM4_CONTEXT][0x8E]);
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    CHECK_EQ(s.draws, 1);
    CHECK_EQ(s.draw.color[0].write_mask, 0);
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    CHECK(!rl_orbis_gfx10_route(p, &k, &s.draw, 0, 13));
    CHECK(strstr(p->error, "missing viewport transform 13"));
    rl_orbis_pm4_free(p);
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
}

TEST(pm4_gfx10_keep_explicit_index_type_after_auto)
{
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    const uint32_t words[] = {
        hdr(0x7A, 2), 0x20000243, 0x400,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 6, BASE + 0x400, 0, 6, 0,
        hdr(RL_PM4_DRAW_INDEX_OFFSET_2, 4), 6, 0, 6, 0,
    };
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    memcpy(g_mem, words, sizeof words);
    CHECK_EQ(window_assumption(NULL), 0);
    CHECK(!rl_orbis_pm4_run(p, BASE, 12));
    CHECK(strstr(p->error, "not restored after DRAW_INDEX_AUTO"));
    CHECK_EQ(window_assumption("RELIFT_ORBIS_KEEP_INDEX_TYPE_EXTRA"), 0);
    CHECK(!rl_orbis_pm4_run(p, BASE, 12));
    CHECK_EQ(window_assumption("other,RELIFT_ORBIS_KEEP_INDEX_TYPE,more"), 0);
    CHECK(rl_orbis_pm4_run(p, BASE, 12));
    CHECK_EQ(s.draw.index_stride, 2);
    CHECK(rl_orbis_pm4_run(p, BASE + 24, 6));
    CHECK(p->index_type_invalid);
    CHECK(!rl_orbis_pm4_run(p, BASE + 48, 5));
    CHECK(strstr(p->error, "not restored after DRAW_INDEX_AUTO"));
    g_mem[2] = 1;
    CHECK(rl_orbis_pm4_run(p, BASE, 12));
    CHECK_EQ(s.draw.index_stride, 4);
    g_mem[2] = 3;
    CHECK(!rl_orbis_pm4_run(p, BASE, 12));
    CHECK(strstr(p->error, "unsupported VGT_INDEX_TYPE"));
    rl_orbis_pm4_free(p);
    p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    memcpy(g_mem, words, sizeof words);
    CHECK(!rl_orbis_pm4_run(p, BASE + 12, 9));
    CHECK(strstr(p->error, "not restored after DRAW_INDEX_AUTO"));
    rl_orbis_pm4_free(p);
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
}

TEST(pm4_gfx10_initial_context_indexed_triangle)
{
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(p != NULL);
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    const uint32_t words[] = {
        hdr(0x2F, 1), 1,
        hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x242, RL_ORBIS_PRIM_TRIANGLES,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1C5, 4,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 3, BASE + 0x400, 0, 3, 0,
    };
    const uint32_t automatic[] = { hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2 };
    memcpy(g_mem, words, sizeof words);
    CHECK_EQ(window_assumption("AgcInitialContext,window-scissor"), 0);
    rl_orbis_agc_initial_context(p);
    bool indexed = rl_orbis_pm4_run(p, BASE, sizeof words / 4);
    if (!indexed)
        fprintf(stderr, "%s\n", p->error);
    CHECK_EQ(window_assumption("RELIFT_ORBIS_KEEP_INDEX_TYPE"), 0);
    memcpy(g_mem, automatic, sizeof automatic);
    bool automatic_ok = rl_orbis_pm4_run(p, BASE, sizeof automatic / 4);
    memcpy(g_mem, words, sizeof words);
    bool reused = rl_orbis_pm4_run(p, BASE, sizeof words / 4);
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
    CHECK(indexed);
    CHECK(automatic_ok);
    CHECK(!reused);
    CHECK(strstr(p->error, "VGT_INDEX_TYPE not restored after DRAW_INDEX_AUTO"));
    CHECK_EQ(s.draws, 2);
    CHECK_EQ(s.draw.primitive, RL_ORBIS_PRIM_TRIANGLES);
    CHECK_EQ(s.draw.instances, 1);
    CHECK_EQ(s.draw.color[0].write_mask, 0);
    CHECK_EQ(s.draw.raster.right, 16384);
    CHECK_EQ(s.draw.raster.bottom, 16384);
    rl_orbis_pm4_free(p);
}

static void window_draws(rl_orbis_pm4_callbacks cb, const uint32_t *words, size_t count, const uint32_t *reference)
{
    size_t pos = 0;
    while (pos + 4 <= count && !(words[pos] == hdr(RL_PM4_SET_CONTEXT_REG, 3) && words[pos + 1] == 0x81))
        pos++;
    CHECK(pos + 4 <= count);
    const char *env = getenv("RELIFT_ORBIS_ASSUME");
    char *saved = env ? strdup(env) : NULL;
    CHECK(!env || saved);
    for (unsigned arm = 0; arm < 4; ++arm) {
        rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
        CHECK(p != NULL);
        p->read = read_mem;
        p->write = write_mem;
        memcpy(g_mem, words, pos * 4);
        size_t n = pos;
        g_mem[n++] = hdr(RL_PM4_SET_CONTEXT_REG, 2);
        g_mem[n++] = 0x80;
        g_mem[n++] = 5;
        if (arm) {
            g_mem[n++] = hdr(RL_PM4_SET_CONTEXT_REG, 2);
            g_mem[n++] = arm == 1 ? 0x81 : 0x82;
            g_mem[n++] = arm == 2 ? 0x0010000A : 0;
        }
        memcpy(g_mem + n, words + pos + 4, (count - pos - 4) * 4);
        n += count - pos - 4;
        for (unsigned i = 0; i < 1024; ++i)
            g_mem[1024 + i] = 0xFF200000u | i;
        CHECK_EQ(window_assumption(arm ? "window-scissor-extra" : NULL), 0);
        CHECK(!rl_orbis_pm4_run(p, BASE, n));
        CHECK(strstr(p->error, arm == 1 ? "PA_SC_WINDOW_SCISSOR_BR" : "PA_SC_WINDOW_SCISSOR_TL"));
        CHECK_EQ(window_assumption("other,window-scissor,more"), 0);
        CHECK(rl_orbis_pm4_run(p, BASE, n));
        CHECK_EQ(p->written[RL_PM4_CONTEXT][0x81], arm == 1);
        CHECK_EQ(p->written[RL_PM4_CONTEXT][0x82], arm >= 2);
        CHECK_EQ(rl_orbis_pm4_reg(p, 0xA081), 0);
        CHECK_EQ(rl_orbis_pm4_reg(p, 0xA082), arm == 2 ? 0x0010000A : 0);
        for (unsigned i = 0; i < 1024; ++i) {
            bool clipped = arm == 3 || (arm == 1 && i % 64 < 5) || (arm == 2 && i % 64 >= 10);
            CHECK_EQ(g_mem[1024 + i], clipped ? (0xFF200000u | i) : reference[i]);
        }
        rl_orbis_pm4_free(p);
    }
    CHECK_EQ(window_assumption(saved), 0);
    free(saved);
}

static bool htile_write(uint64_t addr, const void *src, size_t n)
{
    if (addr < 0x40000)
        return write_mem(addr, src, n);
    if (addr >= 0x48000 || n > 0x48000 - addr || ((addr | n) & 3))
        return false;
    for (size_t i = 0; i < n; i += 4) {
        uint32_t old, key;
        if (!read_mem(addr + i, &old, 4))
            return false;
        memcpy(&key, (const uint8_t *)src + i, 4);
        if (key == old || ((key & 15) && g_mem[16384] != 0x3F800000))
            return false;
    }
    memcpy((uint8_t *)g_mem + (addr - BASE), src, n);
    return true;
}

static void htile_draws(rl_orbis_pm4_callbacks cb, const uint32_t *setup, unsigned count, const uint32_t *reference)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = htile_write;
    memcpy(g_mem, setup, count * 4);
    CHECK(rl_orbis_pm4_run(p, BASE, count - 3));
    uint32_t packet[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0x16,
        hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x10, 0xAF800183, 0x20000000, 0x200, 0x300, 0x200, 0x300,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x10B, 0x30, 0x01FFFFA5,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2AF, 0x40002,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 5, 0x400,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 7, 0x000F000F,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 10, 0x35, 0x3F800000,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    const unsigned offsets[] = { 0, 65, 64, 1 };
    uint32_t *keys = g_mem + 49152;
    uint8_t *s8 = (uint8_t *)(g_mem + 32768);
    for (unsigned trial = 0; trial < 6; trial++) {
        bool stencil = trial >= 3, read_only = trial == 2;
        memcpy(g_mem, packet, sizeof packet);
        if (stencil) {
            g_mem[2] = 0x717;
            g_mem[6] = 0x08000181;
        }
        if (read_only || trial == 5)
            g_mem[2] &= ~4u;
        memset(g_mem + 1024, 0, 4096);
        for (unsigned i = 0; i < 16384; i++)
            g_mem[16384 + i] = 0x3E800000;
        memset(s8, 0xEA, 65536);
        memset(keys, 0x99, 32768);
        for (unsigned i = 0; i < 4; i++) {
            bool raw = (trial == 1 && i == 1) || (trial == 4 && i == 2);
            keys[offsets[i]] = stencil ? (raw ? 0xFFFFF3FF : 0xFFFC00F0) : (raw ? 0xFFFC000F : 0xFFFFFFF0);
        }
        bool ok = rl_orbis_pm4_run(p, BASE, sizeof packet / 4);
        if (!ok)
            fprintf(stderr, "HTILE trial %u: %s\n", trial, p->error);
        CHECK(ok);
        for (unsigned y = 0; y < 16; y++) {
            for (unsigned x = 0; x < 16; x++) {
                unsigned tile = (x / 8) + 2 * (y / 8);
                bool raw = (trial == 1 && tile == 1) || (trial == 4 && tile == 2);
                bool pass = !raw && x >= 2 && x < 14 && y >= 3 && y < 13;
                uint64_t z, s;
                CHECK(rl_orbis_gfx10_offset(24, 4, 128, x, y, 0, &z));
                CHECK(rl_orbis_gfx10_offset(24, 1, 256, x, y, 0, &s));
                CHECK_EQ(g_mem[1024 + y * 64 + x], pass ? reference[y * 64 + x] : 0);
                CHECK_EQ(g_mem[16384 + z / 4], raw || read_only || trial == 5 ? 0x3E800000 : pass ? 0x3F000000 : 0x3F800000);
                CHECK_EQ(s8[s], !stencil || raw ? 0xEA : pass ? 0xA5 : 0x35);
                CHECK_EQ(keys[offsets[tile]], read_only ? 0xFFFFFFF0 : trial == 5 ? 0xFFFC03F0 : stencil ? 0xFFFFF3FF : 0xFFFC000F);
            }
        }
        for (unsigned i = 2; i < 8192; i++)
            if (i != 64 && i != 65)
                CHECK_EQ(keys[i], 0x99999999);
    }
    memcpy(g_mem, packet, sizeof packet);
    for (unsigned i = 0; i < 4; i++)
        keys[offsets[i]] = 0xFFFC000F;
    g_mem[2] = 0x76;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(keys[offsets[i]], 0xFFFC000F);
    for (unsigned y = 0; y < 16; y++) {
        for (unsigned x = 0; x < 16; x++) {
            uint64_t z;
            CHECK(rl_orbis_gfx10_offset(24, 4, 128, x, y, 0, &z));
            bool pass = x >= 2 && x < 14 && y >= 3 && y < 13;
            CHECK_EQ(g_mem[16384 + z / 4], pass ? 0x3F000000 : 0x3E800000);
        }
    }
    g_mem[2] = 0x16;
    g_mem[5] = 0xA2800983;
    g_mem[27] = 0;
    for (unsigned i = 0; i < 4; i++)
        keys[offsets[i]] = 0;
    memset(g_mem + 1024, 0, 4096);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    for (unsigned i = 0; i < 4; i++)
        CHECK_EQ(keys[offsets[i]], 0);
    g_mem[27] = 0x3F800000;
    g_mem[5] = packet[5];
    g_mem[2] = 0x717;
    g_mem[6] = 0x08000181;
    for (unsigned i = 0; i < 4; i++)
        keys[offsets[i]] = 0xFFFC00F0;
    keys[1] = 0xFFFC00F3;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    CHECK(strstr(p->error, "HTILE ZMASK"));
    keys[1] = 0xFFFC01F0;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    CHECK(strstr(p->error, "HTILE SMEM"));
    keys[1] = 0xFFFC03FF;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    CHECK(strstr(p->error, "HTILE expanded depth range"));
    keys[1] = 0xF0;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    CHECK(strstr(p->error, "HTILE depth clear"));
    g_mem[20] = 0x600;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    CHECK(strstr(p->error, "HTILE metadata unreadable"));
    g_mem[20] = 0x200;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof packet / 4));
    CHECK(strstr(p->error, "HTILE metadata overlaps"));
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(g_mem[1024 + i], 0);
    rl_orbis_pm4_free(p);
}

TEST(pm4_gfx10_vulkan_scissored_draw)
{
static const uint32_t fullscreen[] = {
        0x07230203u, 0x00010300u, 0x00070000u, 0x00000019u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0003000Eu,
        0x00000000u, 0x00000001u, 0x0007000Fu, 0x00000000u, 0x00000001u, 0x6E69616Du, 0x00000000u, 0x00000002u,
        0x00000003u, 0x00040047u, 0x00000002u, 0x0000000Bu, 0x0000002Au, 0x00040047u, 0x00000003u, 0x0000000Bu,
        0x00000000u, 0x00020013u, 0x00000004u, 0x00030021u, 0x00000005u, 0x00000004u, 0x00040015u, 0x00000006u,
        0x00000020u, 0x00000001u, 0x00020014u, 0x00000007u, 0x00030016u, 0x00000008u, 0x00000020u, 0x00040017u,
        0x00000009u, 0x00000008u, 0x00000004u, 0x00040020u, 0x0000000Au, 0x00000001u, 0x00000006u, 0x00040020u,
        0x0000000Bu, 0x00000003u, 0x00000009u, 0x0004003Bu, 0x0000000Au, 0x00000002u, 0x00000001u, 0x0004003Bu,
        0x0000000Bu, 0x00000003u, 0x00000003u, 0x0004002Bu, 0x00000006u, 0x0000000Cu, 0x00000001u, 0x0004002Bu,
        0x00000006u, 0x0000000Du, 0x00000002u, 0x0004002Bu, 0x00000008u, 0x0000000Eu, 0xBF800000u, 0x0004002Bu,
        0x00000008u, 0x0000000Fu, 0x40400000u, 0x0004002Bu, 0x00000008u, 0x00000010u, 0x3F000000u, 0x0004002Bu,
        0x00000008u, 0x00000011u, 0x3F800000u, 0x00050036u, 0x00000004u, 0x00000001u, 0x00000000u, 0x00000005u,
        0x000200F8u, 0x00000012u, 0x0004003Du, 0x00000006u, 0x00000013u, 0x00000002u, 0x000500AAu, 0x00000007u,
        0x00000014u, 0x00000013u, 0x0000000Cu, 0x000500AAu, 0x00000007u, 0x00000015u, 0x00000013u, 0x0000000Du,
        0x000600A9u, 0x00000008u, 0x00000016u, 0x00000014u, 0x0000000Fu, 0x0000000Eu, 0x000600A9u, 0x00000008u,
        0x00000017u, 0x00000015u, 0x0000000Fu, 0x0000000Eu, 0x00070050u, 0x00000009u, 0x00000018u, 0x00000016u,
        0x00000017u, 0x00000010u, 0x00000011u, 0x0003003Eu, 0x00000003u, 0x00000018u, 0x000100FDu, 0x00010038u,
    };
    static const uint32_t position[] = {
0x07230203u, 0x00010300u, 0x00070000u, 0x00000014u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0003000Eu,
        0x00000000u, 0x00000001u, 0x0007000Fu, 0x00000004u, 0x00000001u, 0x6E69616Du, 0x00000000u, 0x00000002u,
        0x00000003u, 0x00030010u, 0x00000001u, 0x00000007u, 0x00040047u, 0x00000002u, 0x0000001Eu, 0x00000000u,
        0x00040047u, 0x00000003u, 0x0000000Bu, 0x0000000Fu, 0x00020013u, 0x00000004u, 0x00030021u, 0x00000005u,
        0x00000004u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u,
        0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x00040020u, 0x00000009u, 0x00000001u, 0x00000007u,
        0x0004003Bu, 0x00000008u, 0x00000002u, 0x00000003u, 0x0004003Bu, 0x00000009u, 0x00000003u, 0x00000001u,
        0x0004002Bu, 0x00000006u, 0x0000000Au, 0x3D800000u, 0x0004002Bu, 0x00000006u, 0x0000000Bu, 0x3F800000u,
        0x00050036u, 0x00000004u, 0x00000001u, 0x00000000u, 0x00000005u, 0x000200F8u, 0x0000000Cu, 0x0004003Du,
        0x00000007u, 0x0000000Du, 0x00000003u, 0x00050051u, 0x00000006u, 0x0000000Eu, 0x0000000Du, 0x00000000u,
        0x00050051u, 0x00000006u, 0x0000000Fu, 0x0000000Du, 0x00000001u, 0x00050085u, 0x00000006u, 0x00000010u,
        0x0000000Eu, 0x0000000Au, 0x00050085u, 0x00000006u, 0x00000011u, 0x0000000Fu, 0x0000000Au, 0x00050083u,
        0x00000006u, 0x00000012u, 0x0000000Bu, 0x00000010u, 0x00070050u, 0x00000007u, 0x00000013u, 0x00000010u,
        0x00000011u, 0x00000012u, 0x0000000Bu, 0x0003003Eu, 0x00000002u, 0x00000013u, 0x000100FDu, 0x00010038u,
    };
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    rl_orbis_draw_programs programs = { fullscreen, position, sizeof fullscreen, sizeof position, rl_vkdev(), .abi = NULL };
    rl_orbis_pm4_callbacks cb = { .user = &programs, .draw = rl_orbis_draw_execute };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p != NULL);
    p->read = read_mem;
    p->write = write_mem;
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    uint32_t words[] = {
        hdr(0x2F, 1), 1,
        hdr(0x7A, 2), 0x10000242, 4,
        hdr(RL_PM4_SET_CONTEXT_REG, 4), 0x204, 1u << 19, 0, 0x43F,
        hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x10F, 0x41000000, 0x41000000, 0x41000000, 0x41000000, 0x3F800000, 0,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x0C, 0, 0x00100010,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x81, 0x80000000, 0x00100010,
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x90, 0x80030002, 0x000D000E,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x202, 0xCC0010,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x8E, 15,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x318, (BASE + 4096) >> 8,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x31C, 10 << 2,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B0, (15 << 14) | 15,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B8, 1 << 24,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    fprintf(stderr, "GFX10 GPU: %s\n", rl_vkdev()->name);
    g_mem[4] = RL_ORBIS_PRIM_LINES;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "unsupported primitive") != NULL);
    g_mem[4] = RL_ORBIS_PRIM_TRIANGLES;
    rlvk_dev failed = *rl_vkdev();
    failed.checked_QueueSubmit = fail_submit;
    programs.device = &failed;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(strstr(p->error, "Vulkan vkQueueSubmit failed (-2)") != NULL);
    for (unsigned y = 0; y < 16; y++) {
        fprintf(stderr, "GFX10 row:");
        for (unsigned x = 0; x < 16; x++)
            fprintf(stderr, " %08x", g_mem[1024 + y * 64 + x]);
        fprintf(stderr, "\n");
        for (unsigned x = 0; x < 64; x++) {
            bool covered = x >= 2 && x < 14 && y >= 3 && y < 13;
            unsigned red = ((2 * x + 1) * 255 + 16) / 32;
            unsigned green = ((2 * y + 1) * 255 + 16) / 32;
            uint32_t expected = 0xFF200000u | (y * 64 + x);
            if (covered)
                expected = 0xFF000000u | ((255 - red) << 16) | (green << 8) | red;
            CHECK_EQ(g_mem[1024 + y * 64 + x], expected);
        }
    }
    programs.device = rl_vkdev();
    uint32_t reference[1024];
    memcpy(reference, g_mem + 1024, sizeof reference);
    rl_orbis_pm4 *fresh = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(fresh);
    fresh->read = read_mem;
    fresh->write = write_mem;
    size_t cb_packet = 0;
    while (cb_packet + 2 < sizeof words / 4 && words[cb_packet + 1] != 0x202)
        cb_packet++;
    CHECK(cb_packet + 2 < sizeof words / 4 && words[cb_packet] == hdr(RL_PM4_SET_CONTEXT_REG, 2));
    memcpy(g_mem, words, sizeof words);
    g_mem[cb_packet] = hdr(RL_PM4_NOP, 2);
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    CHECK(!rl_orbis_pm4_run(fresh, BASE, sizeof words / 4));
    CHECK(strstr(fresh->error, "unwritten CB_COLOR_CONTROL"));
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(g_mem[1024 + i], 0xFF200000u | i);
    rl_orbis_pm4_free(fresh);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK(!memcmp(g_mem + 1024, reference, sizeof reference));
    htile_draws(cb, words, sizeof words / 4, reference);
    window_draws(cb, words, sizeof words / 4, reference);
    const char *index_env = getenv("RELIFT_ORBIS_ASSUME");
    char *index_saved = index_env ? strdup(index_env) : NULL;
    CHECK(!index_env || index_saved);
    CHECK_EQ(window_assumption("RELIFT_ORBIS_KEEP_INDEX_TYPE"), 0);
    for (unsigned wide = 0; wide < 2; wide++) {
        rl_orbis_pm4 *q = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
        CHECK(q != NULL);
        q->read = read_mem;
        q->write = write_mem;
        const uint32_t setup[] = { hdr(0x7A, 2), 0x20000243, wide ? 1 : 0x400 };
        memcpy(g_mem, setup, sizeof setup);
        memcpy(g_mem + 3, words, sizeof words);
        CHECK(rl_orbis_pm4_run(q, BASE, 3 + sizeof words / 4));
        const uint32_t indices[] = { 0, 1, 2 };
        const uint16_t small[] = { 0, 1, 2 };
        memcpy(g_mem + 2048, indices, sizeof indices);
        if (!wide)
            memcpy(g_mem + 2048, small, sizeof small);
        const uint32_t packet[] = { hdr(RL_PM4_DRAW_INDEX_2, 5), 3, BASE + 8192, 0, 3, 0 };
        memcpy(g_mem, packet, sizeof packet);
        for (unsigned i = 0; i < 1024; ++i)
            g_mem[1024 + i] = 0xFF200000u | i;
        CHECK(rl_orbis_pm4_run(q, BASE, sizeof packet / 4));
        CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
        rl_orbis_pm4_free(q);
    }
    CHECK_EQ(window_assumption(index_saved), 0);
    free(index_saved);
    fprintf(stderr, "AUTO to INDEX_2: both explicit widths matched all pixels and padding\n");
    const uint32_t fine[] = {
        hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x263, 0,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2A6, 0,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    for (unsigned written = 0; written < 2; written++) {
        unsigned start = written ? 0 : 3;
        memcpy(g_mem, fine + start, sizeof fine - start * 4);
        for (unsigned i = 0; i < 1024; i++)
            g_mem[1024 + i] = 0xFF200000u | i;
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof fine / 4 - start));
        CHECK_EQ(p->written[RL_PM4_UCONFIG][0x263], written);
        CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
    }
    uint32_t list[] = {
        hdr(0x7A, 2), 0x20000243, 0,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, 0,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 4503, BASE + 8192, 0, 4503, 0,
    };
    CHECK(!p->written[RL_PM4_UCONFIG][0x243]);
    uint16_t fill_indices[4503] = { 0, 1, 2 };
    memcpy(g_mem + 2048, fill_indices, sizeof fill_indices);
    for (unsigned state = 0; state < 8; state++) {
        uint32_t plain[1024];
        for (unsigned dual = 0; dual < 2; dual++) {
            list[5] = (dual ? 0x1000248u : 0) | state;
            memcpy(g_mem, list, sizeof list);
            for (unsigned i = 0; i < 1024; i++)
                g_mem[1024 + i] = 0xFF200000u | i;
            if (!rl_orbis_pm4_run(p, BASE, sizeof list / 4)) {
                fprintf(stderr, "indexed fill %#x: %s\n", list[5], p->error);
                CHECK(false);
            }
            if (!dual) {
                memcpy(plain, g_mem + 1024, sizeof plain);
                if (!state)
                    CHECK(!memcmp(plain, reference, sizeof plain));
            } else
                CHECK(!memcmp(plain, g_mem + 1024, sizeof plain));
        }
    }
    for (unsigned bias = 0; bias < 2; bias++) {
        uint32_t scale = bias ? 0x41800000 : 0, offset = bias ? 0xC1000000 : 0;
        const uint32_t no_depth[] = {
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, 0x1001A48,
            hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x2DE, 0x1E9, 0, scale, offset, scale, offset,
            hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        };
        memcpy(g_mem, no_depth, sizeof no_depth);
        for (unsigned i = 0; i < 1024; i++)
            g_mem[1024 + i] = 0xFF200000u | i;
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof no_depth / 4));
        CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
    }
    fprintf(stderr, "filled XY without depth: zero and nonzero offset exact including padding\n");
    const uint32_t filled[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, 0x100024A,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, filled, sizeof filled);
    const uint32_t unsupported_fill[] = {
        0x1000208, 0x1000228, 0x1000048, 0x1000148, 0x1000258, 0x248,
    };
    for (unsigned state = 0; state < 8; state++) {
        g_mem[2] = (filled[2] & ~7u) | state;
        bool culled = state & ((state & 4) ? 1 : 2);
        for (unsigned count = 3; count <= 6; count += 3) {
            g_mem[4] = count;
            for (unsigned i = 0; i < 1024; i++)
                g_mem[1024 + i] = 0xFF200000u | i;
            CHECK(rl_orbis_pm4_run(p, BASE, sizeof filled / 4));
            for (unsigned i = 0; i < 1024; i++)
                CHECK_EQ(g_mem[1024 + i], culled ? (0xFF200000u | i) : reference[i]);
        }

        for (unsigned i = 0; i < sizeof unsupported_fill / sizeof *unsupported_fill; i++) {
            list[5] = unsupported_fill[i] | state;
            memcpy(g_mem, list, sizeof list);
            CHECK(!rl_orbis_pm4_run(p, BASE, sizeof list / 4));
            CHECK(strstr(p->error, "PA_SU_SC_MODE_CNTL.POLY_MODE"));
            memcpy(g_mem, filled, sizeof filled);
            g_mem[2] = unsupported_fill[i] | state;
            CHECK(!rl_orbis_pm4_run(p, BASE, sizeof filled / 4));
            CHECK(strstr(p->error, "PA_SU_SC_MODE_CNTL.POLY_MODE"));
        }
    }
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    p->written[RL_PM4_UCONFIG][0x243] = 0;
    const uint32_t compares[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, compares, sizeof compares);
    const unsigned active[] = { 0, 1, 2, 3, 7, 11, 30, 31 };
    for (unsigned triple = 0; triple < 512; triple++) {
        uint32_t ctrl = ((triple & 7) << 4) | (((triple >> 3) & 7) << 8) | ((triple >> 6) << 20);
        g_mem[2] = ctrl;
        for (unsigned i = 0; i < 1024; i++)
            g_mem[1024 + i] = 0xFF200000u | i;
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof compares / 4));
        CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
        if (!(triple >> 3))
            continue;
        for (unsigned i = 0; i < sizeof active / sizeof *active; i++) {
            g_mem[2] = ctrl | (1u << active[i]);
            CHECK(!rl_orbis_pm4_run(p, BASE, sizeof compares / 4));
            CHECK(strstr(p->error, active[i] ? "DB_DEPTH_CONTROL" : "STENCIL_ENABLE"));
        }
    }
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    const uint32_t tiled[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x318, (BASE + 65536) >> 8,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B8, 0x4DC6C000,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x31D, 0,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    const struct {
        unsigned word;
        uint32_t toggle;
        const char *field;
    } invalid[] = {
        { 5, 1 << 19, "ATTRIB3.FMASK_SW_MODE" }, { 5, 1 << 22, "ATTRIB3.FMASK_SW_MODE" },
        { 5, 1 << 24, "ATTRIB3 resource" }, { 5, 1 << 14, "ATTRIB3.COLOR_SW_MODE" },
        { 8, 1 << 12, "ATTRIB.NUM_SAMPLES" }, { 8, 1 << 15, "ATTRIB.NUM_FRAGMENTS" },
    };
    const uint32_t alpha_tile[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x318, ((BASE + 65536) >> 8) | 0xCF,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x3B8, 0x4DC6C000,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x31C, 0x9804,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1E0, 0x65010504,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1C5, 4,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x8F, 15,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    uint8_t *alpha = (uint8_t *)(g_mem + 16384);
    memset(alpha, 0x55, 65536);
    memcpy(g_mem, alpha_tile, sizeof alpha_tile);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof alpha_tile / 4));
    for (unsigned y = 0; y < 256; ++y) {
        for (unsigned x = 0; x < 256; ++x) {
            unsigned lo = (x & 7) | ((y & 2) << 2) | ((y & 1) << 4) | ((y & 4) << 3) | ((x & 8) << 3) | ((y & 16) << 3);
            unsigned pipe = (((x ^ y) & 24) << 5) | (((y ^ (x >> 1)) & 32) << 5) | (((x ^ (y >> 1)) & 32) << 6);
            unsigned hi = ((y & 64) << 6) | ((x & 64) << 7) | ((y & 128) << 7) | ((x & 128) << 8);
            bool covered = x >= 2 && x < 14 && y >= 3 && y < 13;
            CHECK_EQ(alpha[(lo | pipe | hi) ^ 0xCF00], covered ? 255 : 0x55);
        }
    }
    fprintf(stderr, "A8 R_X 27/24: blended tile, scissor and padding matched with XOR 0xCF\n");
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4 - 3));
    const uint32_t no_blend[] = { hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1E0, 0 };
    memcpy(g_mem, no_blend, sizeof no_blend);
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    memset(g_mem + 16384, 0, 65536);
    memcpy(g_mem, tiled, sizeof tiled);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof tiled / 4));
    for (unsigned y = 0; y < 16; y++) {
        for (unsigned x = 0; x < 16; x++) {
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_R_X, 4, 128, x, y, 0, &offset));
            bool covered = x >= 2 && x < 14 && y >= 3 && y < 13;
            CHECK_EQ(g_mem[16384 + offset / 4], covered ? reference[y * 64 + x] : 0);
        }
    }
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        memcpy(g_mem, tiled, sizeof tiled);
        g_mem[invalid[i].word] ^= invalid[i].toggle;
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof tiled / 4));
        CHECK(strstr(p->error, invalid[i].field));
    }
    g_mem[8] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 9));
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4 - 3));
    for (unsigned pass = 0; pass < 4; ++pass) {
        const uint32_t shifted[] = {
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x80, pass == 3 ? 0xfffcfffdu : 0x00040003u,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x90, pass == 0 || pass == 3 ? 0x00030002u : 0x80030002u, 0x000D000E,
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, pass == 1 ? 1u << 16 : 0,
            hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        };
        memcpy(g_mem, shifted, sizeof shifted);
        for (unsigned i = 0; i < 1024; ++i)
            g_mem[1024 + i] = 0xFF200000u | i;
        bool drawn = rl_orbis_pm4_run(p, BASE, sizeof shifted / 4);
        if (!drawn)
            fprintf(stderr, "window offset: %s\n", p->error);
        CHECK(drawn);
        for (unsigned y = 0; y < 16; ++y) {
            for (unsigned x = 0; x < 64; ++x) {
                bool covered = pass == 0 ? x >= 5 && x < 16 && y >= 7 :
                               pass == 1 ? x >= 3 && x < 14 && y >= 4 && y < 13 :
                               pass == 3 ? x < 11 && y < 9 :
                                           x >= 2 && x < 14 && y >= 3 && y < 13;
                unsigned red = ((2 * x + 1) * 255 + 16) / 32;
                unsigned green = ((2 * y + 1) * 255 + 16) / 32;
                uint32_t expected = 0xFF200000u | (y * 64 + x);
                if (covered)
                    expected = 0xFF000000u | ((255 - red) << 16) | (green << 8) | red;
                CHECK_EQ(g_mem[1024 + y * 64 + x], expected);
            }
        }
    }
    const uint32_t reset_window[] = { hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x80, 0,
                                      hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x90, 0x80030002, 0x000D000E };
    memcpy(g_mem, reset_window, sizeof reset_window);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof reset_window / 4));
    uint32_t strip[] = { hdr(0x7A, 2), 0x10000242, RL_ORBIS_PRIM_TRIANGLE_STRIP,
                         hdr(0x7A, 2), 0x20000243, 0, hdr(RL_PM4_DRAW_INDEX_2, 5), 4,
                         BASE + sizeof g_mem - 8, 0, 4, 0 };
    const uint16_t strip_indices[] = { 0, 0, 1, 2 };
    memcpy(g_mem, strip, sizeof strip);
    memcpy((uint8_t *)g_mem + sizeof g_mem - 8, strip_indices, sizeof strip_indices);
    g_mem[3] = hdr(RL_PM4_SET_UCONFIG_REG, 2);
    g_mem[4] = 0x24B;
    g_mem[5] = 1;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof strip / 4));
    CHECK(strstr(p->error, "unwritten restart VGT_INDEX_TYPE"));
    g_mem[5] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    memcpy(g_mem, strip, sizeof strip);
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof strip / 4));
    CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
#include "draw_triangle.inc"
    const uint16_t corners[] = { 0, 1, 2, 3 };
    memcpy((uint8_t *)g_mem + sizeof g_mem - 8, corners, sizeof corners);
    programs.vertex = quad;
    programs.vertex_bytes = sizeof quad;
    uint32_t control[] = { hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2A5, 1 };
    memcpy(g_mem, control, sizeof control);
    memcpy(g_mem + 3, strip, sizeof strip);
    uint32_t strip_words = 3 + sizeof strip / 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words));
    CHECK(strstr(p->error, "VGT_MULTI_PRIM_IB_RESET_EN"));
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    g_mem[0] = hdr(RL_PM4_SET_UCONFIG_REG, 2);
    g_mem[1] = 0x263;
    g_mem[2] = 0x10;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words));
    CHECK(strstr(p->error, "GE_VRS_RATE"));
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    g_mem[1] = 0x260;
    g_mem[2] = 1u << 11;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words));
    CHECK(strstr(p->error, "GE_PC_ALLOC"));
    g_mem[2] = 0x7FE;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    g_mem[1] = 0x24B;
    g_mem[2] = 1;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words));
    CHECK(strstr(p->error, "unwritten VGT_MULTI_PRIM_IB_RESET_INDX"));
    CHECK(strstr(p->detail, "GE_MULTI_PRIM_IB_RESET_EN=0x00000001 written"));
    uint32_t automatic[] = { hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 4, 2 };
    memcpy(g_mem + 3, automatic, sizeof automatic);
    CHECK(!rl_orbis_pm4_run(p, BASE, 6));
    CHECK(strstr(p->error, "GE_MULTI_PRIM_IB_RESET_EN on AUTO"));
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    memcpy(g_mem + 3, strip, sizeof strip);
    g_mem[0] = hdr(RL_PM4_SET_CONTEXT_REG, 2);
    g_mem[1] = 0x2D5;
    g_mem[2] = 1u << 13;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words));
    CHECK(strstr(p->error, "unsupported NGG triangle strip"));
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    g_mem[1] = 0x205;
    g_mem[2] = 2;
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    CHECK(rl_orbis_pm4_run(p, BASE, strip_words));
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(g_mem[1024 + i], 0xFF200000u | i);
    g_mem[2] = 6;
    CHECK(rl_orbis_pm4_run(p, BASE, strip_words));
    CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
    /** @brief The quad shader maps all ones to corner 3. Without restart,
     * 1,0,marker,2 bridges the two short strips and covers the entire quad.
     * With restart the new strip starts clockwise even after one triangle. */
    const uint32_t sequences[][13] = {
        { 1, 0, UINT32_MAX, 2 },
        { 0, 1, 2, UINT32_MAX, 2, 1, 3 },
        { UINT32_MAX, 0, 1, 2, UINT32_MAX, UINT32_MAX, 0, 1, UINT32_MAX, 2, 1, 3, UINT32_MAX },
    };
    const uint32_t lengths[] = { 4, 7, 13 };
    uint32_t restart[] = { hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x24B, 1,
                           hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x103, 0xFFFF,
                           hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, 0 };
    memcpy(g_mem, restart, sizeof restart);
    memcpy(g_mem + 9, strip, sizeof strip);
    uint32_t restart_words = 9 + sizeof strip / 4;
    for (unsigned type = 0; type < 3; type++) {
        unsigned stride = type == 2 ? 1 : type == 0 ? 2 : 4;
        g_mem[5] = type == 2 ? 0xFF : type == 0 ? 0xFFFF : UINT32_MAX;
        g_mem[14] = type;
        uint8_t *stream = (uint8_t *)g_mem + sizeof g_mem - 64;
        g_mem[17] = BASE + sizeof g_mem - 64;
        for (unsigned s = 0; s < 3; s++) {
            g_mem[8] = s ? 6 : 0;
            g_mem[16] = g_mem[19] = lengths[s];
            for (unsigned i = 0; i < lengths[s]; i++)
                memcpy(stream + i * stride, &sequences[s][i], stride);
            for (unsigned i = 0; i < 1024; i++)
                g_mem[1024 + i] = 0xFF200000u | i;
            CHECK(rl_orbis_pm4_run(p, BASE, restart_words));
            if (!s) {
                for (unsigned i = 0; i < 1024; i++)
                    CHECK_EQ(g_mem[1024 + i], 0xFF200000u | i);
                g_mem[2] = 0;
                if (!rl_orbis_pm4_run(p, BASE, restart_words)) {
                    CHECK(type == 1 && strstr(p->error, "index exceeds maxDrawIndexedIndexValue"));
                    fprintf(stderr, "GFX10 uint32 restart-off bridge exceeds device limit\n");
                    g_mem[2] = 1;
                    continue;
                }
                g_mem[2] = 1;
            }
            CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
        }
    }
    g_mem[2] = 5;
    CHECK(!rl_orbis_pm4_run(p, BASE, restart_words));
    CHECK(strstr(p->error, "GE_MULTI_PRIM_IB_RESET_EN reserved bits"));
    g_mem[2] = 1;
    g_mem[5]--;
    CHECK(!rl_orbis_pm4_run(p, BASE, restart_words));
    CHECK(strstr(p->error, "custom VGT_MULTI_PRIM_IB_RESET_INDX"));
    g_mem[5]++;
    g_mem[2] = 3;
    CHECK(!rl_orbis_pm4_run(p, BASE, restart_words));
    CHECK(strstr(p->error, "MATCH_ALL_BITS"));
    g_mem[2] = 1;
    g_mem[11] = RL_ORBIS_PRIM_TRIANGLES;
    CHECK(!rl_orbis_pm4_run(p, BASE, restart_words));
    CHECK(strstr(p->error, "restart requires triangle strip"));
    g_mem[11] = RL_ORBIS_PRIM_TRIANGLE_STRIP;
    const struct { uint32_t reg, value; const char *stop; } invalid_restart[] = {
        { 0x2A5, 1, "both restart controls" }, { 0x2D5, 1u << 13, "NGG restart" },
        { 0x102, 1, "restart base vertex" }, { 0x24A, 1, "restart base vertex" },
    };
    for (unsigned i = 0; i < sizeof invalid_restart / sizeof invalid_restart[0]; i++) {
        g_mem[6] = hdr(invalid_restart[i].reg == 0x24A ? RL_PM4_SET_UCONFIG_REG : RL_PM4_SET_CONTEXT_REG, 2);
        g_mem[7] = invalid_restart[i].reg;
        g_mem[8] = invalid_restart[i].value;
        CHECK(!rl_orbis_pm4_run(p, BASE, restart_words));
        CHECK(strstr(p->error, invalid_restart[i].stop));
        g_mem[8] = 0;
        CHECK(rl_orbis_pm4_run(p, BASE, 9));
    }
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    uint32_t wire[] = { hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, 0x100012E,
                        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x282, 8,
                        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x2F7, 1u << 11 };
    memcpy(g_mem, wire, sizeof wire);
    memcpy(g_mem + 9, strip, sizeof strip);
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    bool rendered = rl_orbis_pm4_run(p, BASE, strip_words + 6);
    CHECK(rendered || strstr(p->error, "wireframe requires fillModeNonSolid and rectangularLines"));
    for (unsigned i = 0; i < 1024; i++) {
        unsigned x = i % 64, y = i / 64;
        bool diagonal = y >= 3 && y < 13 && x + y == 15;
        CHECK_EQ(g_mem[1024 + i], rendered && diagonal ? reference[i] : (0xFF200000u | i));
    }
    fprintf(stderr, "GFX10 wireframe: %s\n", rendered ? "rectangular diagonal matched" : "device refusal");
    g_mem[5] = 16;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words + 6));
    CHECK(strstr(p->error, "PA_SU_LINE_CNTL"));
    g_mem[5] = 8;
    g_mem[8] = 0;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words + 6));
    CHECK(strstr(p->error, "PA_SC_LINE_CNTL"));
    g_mem[8] = 1u << 11;
    g_mem[2] ^= 1u << 8;
    CHECK(!rl_orbis_pm4_run(p, BASE, strip_words + 6));
    CHECK(strstr(p->error, "POLY_MODE"));
    memcpy(g_mem + 3, strip, sizeof strip);
    g_mem[2] = 0;
    g_mem[5] = RL_ORBIS_PRIM_TRIANGLES;
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    programs.vertex = fullscreen;
    programs.vertex_bytes = sizeof fullscreen;
    uint32_t discard[] = { hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x204, (1u << 19) | (1u << 22),
                           hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2 };
    memcpy(g_mem, discard, sizeof discard);
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    for (unsigned i = 0; i < 1024; i++)
        CHECK_EQ(g_mem[1024 + i], 0xFF200000u | i);
    programs.device = &failed;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    CHECK(strstr(p->error, "Vulkan vkQueueSubmit failed (-2)"));
    programs.device = rl_vkdev();
    g_mem[2] ^= 1u << 22;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
    g_mem[2] |= 1u << 24;
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
    g_mem[1] = 0x292;
    g_mem[2] = 1u << 5;
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0xFF200000u | i;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
    g_mem[2] |= 1u << 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    CHECK(strstr(p->error, "PA_SC_MODE_CNTL_0[4]"));
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    g_mem[1] = 0x204;
    g_mem[2] = (1u << 19) | (1u << 24) | (1u << 23);
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    CHECK(strstr(p->error, "PA_CL_CLIP_CNTL.reserved"));
    g_mem[2] = 1u << 19;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof discard / 4));
    for (unsigned type = 0; type < 3; type++) {
        unsigned stride = type == 2 ? 1 : type == 0 ? 2 : 4;
        uint32_t indexed[] = { hdr(0x7A, 2), 0x20000243, type, hdr(RL_PM4_DRAW_INDEX_2, 5), 3,
                               BASE + sizeof g_mem - 3 * stride, 0, 3, 0 };
        memcpy(g_mem, indexed, sizeof indexed);
        uint8_t *indices = (uint8_t *)g_mem + sizeof g_mem - 3 * stride;
        memset(indices, 0, 3 * stride);
        for (unsigned i = 0; i < 1024; i++)
            g_mem[1024 + i] = 0xFF200000u | i;
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof indexed / 4));
        for (unsigned i = 0; i < 1024; i++)
            CHECK_EQ(g_mem[1024 + i], 0xFF200000u | i);
        indices[stride] = 2;
        indices[2 * stride] = 1;
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof indexed / 4));
        CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
        g_mem[5] += stride;
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof indexed / 4));
        CHECK(strstr(p->error, "index buffer read") != NULL);
        uint32_t offset[] = { hdr(0x26, 2), BASE + sizeof g_mem - 4 * stride, 0, hdr(0x13, 1), 4,
                              hdr(0x35, 4), 4, 1, 3, 0 };
        memcpy(g_mem, offset, sizeof offset);
        for (unsigned i = 0; i < 1024; i++)
            g_mem[1024 + i] = 0xFF200000u | i;
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof offset / 4));
        CHECK(!memcmp(reference, g_mem + 1024, sizeof reference));
    }
    uint32_t blend[] = { hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1E0, (3u << 29) | (1u << 24) | (1u << 8) | (4u << 5) | 1,
                         hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2 };
    memcpy(g_mem, blend, sizeof blend);
    for (unsigned i = 0; i < 1024; i++)
        g_mem[1024 + i] = 0x40FFFFFF;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof blend / 4));
    for (unsigned i = 0; i < 1024; i++) {
        unsigned x = i % 64, y = i / 64;
        bool covered = x >= 2 && x < 14 && y >= 3 && y < 13;
        CHECK_EQ(g_mem[1024 + i], covered ? 0x40FFFFFFu - (reference[i] & 0xFFFFFF) : 0x40FFFFFFu);
    }
    uint32_t constants[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x1E0, 0,
        hdr(RL_PM4_SET_CONTEXT_REG, 5), 0x105, 0, 0x3F800000, 0x3F2AAAAB, 0x3EAAAAAB,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    static const uint32_t factor[] = { 13, 14, 19, 20 };
    static const uint32_t result[] = { 0x55AAFF00, 0xAA5500FF, 0x55555555, 0xAAAAAAAA };
    for (unsigned n = 0; n < 4; n++) {
        constants[2] = (1u << 30) | (factor[n] << 8);
        memcpy(g_mem, constants, sizeof constants);
        memset(g_mem + 1024, 255, sizeof reference);
        CHECK(rl_orbis_pm4_run(p, BASE, sizeof constants / 4));
        for (unsigned i = 0; i < 1024; i++) {
            unsigned x = i % 64, y = i / 64;
            bool covered = x >= 2 && x < 14 && y >= 3 && y < 13;
            CHECK_EQ(g_mem[1024 + i], covered ? result[n] : 0xFFFFFFFFu);
        }
    }
    g_mem[8] = 0x7FC00000;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof constants / 4));
    CHECK(strstr(p->error, "CB_BLEND_ALPHA") != NULL);
    g_mem[2] = (1u << 30) | 15;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof constants / 4));
    CHECK(strstr(p->error, "COLOR_SRCBLEND") != NULL);
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    uint32_t depth[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0x16,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x10, 3,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 7, (15 << 16) | 15,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x12, (BASE + 8192) >> 8,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x14, (BASE + 8192) >> 8,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, depth, sizeof depth);
    for (unsigned i = 0; i < 1024; i++) {
        g_mem[1024 + i] = 0;
        g_mem[2048 + i] = (i & 1) ? 0x3F800000 : 0x3E800000;
    }
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof depth / 4));
    for (unsigned i = 0; i < 1024; i++) {
        unsigned x = i % 64, y = i / 64;
        bool covered = x >= 2 && x < 14 && y >= 3 && y < 13 && (x & 1);
        CHECK_EQ(g_mem[1024 + i], covered ? reference[i] : 0);
        CHECK_EQ(g_mem[2048 + i], covered ? 0x3F000000 : (i & 1) ? 0x3F800000 : 0x3E800000);
    }
    uint32_t read_only[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 2, 1u << 24,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0x16,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, read_only, sizeof read_only);
    for (unsigned i = 0; i < 1024; i++) {
        g_mem[1024 + i] = 0x44332211;
        g_mem[2048 + i] = (i & 1) ? 0x3F800000 : 0x3E800000;
    }
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof read_only / 4));
    CHECK(strstr(p->error, "DB_DEPTH_VIEW"));
    g_mem[5] = 0x12;
    g_mem[2] |= 1u << 26;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof read_only / 4));
    CHECK(strstr(p->error, "DB_DEPTH_VIEW"));
    g_mem[2] = read_only[2];
    for (unsigned i = 0; i < 1024; i++) {
        CHECK_EQ(g_mem[1024 + i], 0x44332211);
        CHECK_EQ(g_mem[2048 + i], (i & 1) ? 0x3F800000 : 0x3E800000);
    }
    bool tested = rl_orbis_pm4_run(p, BASE, sizeof read_only / 4);
    if (!tested)
        fprintf(stderr, "read-only Z: %s\n", p->error);
    CHECK(tested);
    for (unsigned i = 0; i < 1024; i++) {
        unsigned x = i % 64, y = i / 64;
        bool covered = x >= 2 && x < 14 && y >= 3 && y < 13 && (x & 1);
        CHECK_EQ(g_mem[1024 + i], covered ? reference[i] : 0x44332211);
        CHECK_EQ(g_mem[2048 + i], (i & 1) ? 0x3F800000 : 0x3E800000);
    }
    fprintf(stderr, "read-only Z: exact color and unchanged depth including padding\n");
    g_mem[2] = 0;
    g_mem[5] = 0x16;
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    /** @brief Flat D32 at 0.5, strict LESS against an equal clear value.
     * Opposite signs isolate bias before comparison and in depth copyback. */
    for (unsigned pass = 0; pass < 4; ++pass) {
        uint32_t bias_factor = pass & 1 ? 0xc1000000u : 0x41000000u;
        const uint32_t biased[] = {
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, 0x1800u | (pass & 2 ? 4u : 0),
            hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x2de, 0x1e9, 0, 0x41800000, bias_factor, 0x41800000, bias_factor,
            hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        };
        memcpy(g_mem, biased, sizeof biased);
        for (unsigned i = 0; i < 1024; ++i) {
            g_mem[1024 + i] = 0;
            g_mem[2048 + i] = 0x3f000000;
        }
        bool drawn = rl_orbis_pm4_run(p, BASE, sizeof biased / 4);
        if (!drawn)
            fprintf(stderr, "polygon offset: %s\n", p->error);
        CHECK(drawn);
        for (unsigned i = 0; i < 1024; ++i) {
            unsigned x = i % 64, y = i / 64;
            bool covered = (pass & 1) && x >= 2 && x < 14 && y >= 3 && y < 13;
            CHECK_EQ(g_mem[1024 + i], covered ? reference[i] : 0);
            if (covered)
                CHECK(g_mem[2048 + i] < 0x3f000000 && g_mem[2048 + i] > 0x3effff00);
            else
                CHECK_EQ(g_mem[2048 + i], 0x3f000000);
        }
        g_mem[10] = 0;
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof biased / 4));
        CHECK(strstr(p->error, "POLY_OFFSET"));
    }
    /** @brief Move the authored vertex shader's Z outside each clip plane.
     * Only paired disables with viewport clamping should preserve the triangle. */
    uint32_t outside[sizeof fullscreen / 4];
    memcpy(outside, fullscreen, sizeof outside);
    CHECK_EQ(outside[78], 0x3f000000);
    programs.vertex = outside;
    for (unsigned pass = 0; pass < 4; ++pass) {
        outside[78] = pass & 2 ? 0x40000000 : 0xbf800000;
        uint32_t clip_words[] = {
            hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0x76,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x204, 0x80000u | (pass & 1 ? 0xc000000u : 0), 0,
            hdr(RL_PM4_SET_CONTEXT_REG, 3), 0xb4, 0, 0x3f800000,
            hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        };
        memcpy(g_mem, clip_words, sizeof clip_words);
        for (unsigned i = 0; i < 1024; ++i) {
            g_mem[1024 + i] = 0;
            g_mem[2048 + i] = 0x3f000000;
        }
        rendered = rl_orbis_pm4_run(p, BASE, sizeof clip_words / 4);
        if (!rendered)
            fprintf(stderr, "paired clip: %s\n", p->error);
        CHECK(rendered || ((pass & 1) && strstr(p->error, "ZCLIP_DISABLE requires depthClamp")));
        for (unsigned i = 0; i < 1024; ++i) {
            unsigned x = i % 64, y = i / 64;
            bool covered = rendered && (pass & 1) && x >= 2 && x < 14 && y >= 3 && y < 13;
            CHECK_EQ(g_mem[1024 + i], covered ? reference[i] : 0);
            CHECK_EQ(g_mem[2048 + i], covered ? (pass & 2 ? 0x3f800000 : 0) : 0x3f000000);
        }
        g_mem[5] = 0x80000u | (pass & 2 ? 0x4000000u : 0x8000000u);
        CHECK(!rl_orbis_pm4_run(p, BASE, sizeof clip_words / 4));
        CHECK(strstr(p->error, "ZCLIP_DISABLE"));
    }
    programs.vertex = fullscreen;
    g_mem[5] = 0x80000;
    CHECK(rl_orbis_pm4_run(p, BASE, 7));
    /** @brief D32 and S8 in distinct Z_X tiles. Flip winding to select each face. */
    uint32_t stencil[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x205, 4,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0x00200297,
        hdr(RL_PM4_SET_CONTEXT_REG, 7), 0x10, 0x183, 0x181, 0x200, 0x3CF, 0x200, 0x3CF,
        hdr(RL_PM4_SET_CONTEXT_REG, 4), 0x10B, 0x135731, 0x01F00FA5, 0x01F00FB6,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    uint8_t *s8 = (uint8_t *)(g_mem + 32768);
    static uint8_t expected_s8[65536];
    for (unsigned trial = 0; trial < 8; trial++) {
        unsigned face = trial & 1;
        bool read_z = (trial & 2) != 0, read_s = (trial & 4) != 0;
        uint32_t flags = (trial >> 1) << 24;
        CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA002, &flags, 1));
        memcpy(g_mem, stencil, sizeof stencil);
        g_mem[2] = face ? 0 : 4;
        if (read_z)
            g_mem[5] &= ~4u;
        if (read_s)
            g_mem[16] = 0;
        memset(s8, 0xEA, sizeof expected_s8);
        memset(g_mem + 1024, 0, sizeof reference);
        for (unsigned y = 0; y < 16; y++) {
            for (unsigned x = 0; x < 16; x++) {
                uint64_t z, s;
                CHECK(rl_orbis_gfx10_offset(24, 4, 128, x, y, 0, &z));
                CHECK(rl_orbis_gfx10_offset(24, 1, 256, x, y, 0xCF, &s));
                g_mem[16384 + z / 4] = y & 1 ? 0x3F800000 : 0x3E800000;
                s8[s] = x & 1 ? 0x36 : 0x35;
            }
        }
        memcpy(expected_s8, s8, sizeof expected_s8);
        bool tiled_ok = rl_orbis_pm4_run(p, BASE, sizeof stencil / 4);
        if (!tiled_ok)
            fprintf(stderr, "tiled read-only flags=%#x: %s\n", flags, p->error);
        CHECK(tiled_ok);
        for (unsigned y = 0; y < 16; y++) {
            for (unsigned x = 0; x < 16; x++) {
                uint64_t z, s;
                CHECK(rl_orbis_gfx10_offset(24, 4, 128, x, y, 0, &z));
                CHECK(rl_orbis_gfx10_offset(24, 1, 256, x, y, 0xCF, &s));
                bool inside = x >= 2 && x < 14 && y >= 3 && y < 13;
                bool pass = inside && (x & 1) == face && (y & 1);
                if (inside && !read_s) {
                    unsigned high = (x & 1) != face ? (face ? 0x30 : 0) : pass ? (face ? 0xB0 : 0xA0) : face ? 0 : 0xC0;
                    expected_s8[s] = high | (expected_s8[s] & 15);
                }
                CHECK_EQ(s8[s], expected_s8[s]);
                CHECK_EQ(g_mem[1024 + y * 64 + x], pass ? reference[y * 64 + x] : 0);
                CHECK_EQ(g_mem[16384 + z / 4], pass && !read_z ? 0x3F000000 : y & 1 ? 0x3F800000 : 0x3E800000);
            }
        }
        CHECK(!memcmp(s8, expected_s8, sizeof expected_s8));
    }
    memcpy(g_mem, stencil, sizeof stencil);
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
    CHECK(strstr(p->error, "DB_DEPTH_VIEW.Z_READ_ONLY"));
    g_mem[5] &= ~4u;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
    CHECK(strstr(p->error, "DB_DEPTH_VIEW.STENCIL_READ_ONLY"));
    g_mem[16] = 0;
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA002, (uint32_t[]){ 0x03002001 }, 1));
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
    CHECK(strstr(p->error, "tiled or stencil DB_DEPTH_VIEW"));
    CHECK(rl_orbis_pm4_set(p, RL_PM4_CONTEXT, 0xA002, (uint32_t[]){ 0 }, 1));
    fprintf(stderr, "GFX10 stencil: both faces, independent read-only aspects, color, D32 and S8 tile matched\n");
    for (unsigned face = 0; face < 2; face++) {
        static const unsigned arithmetic[] = { 5, 6, 8, 9 };
        for (unsigned i = 0; i < 4; i++) {
            memcpy(g_mem, stencil, sizeof stencil);
            g_mem[16] = arithmetic[i] << (12 * face + 4 * (i % 3));
            g_mem[17 + face] ^= i & 1 ? 0x03000000 : 0x01000000;
            CHECK(!rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
            CHECK(strstr(p->error, face ? "STENCILOPVAL_BF" : "STENCILREFMASK.STENCILOPVAL"));
            g_mem[16] = 0x030030;
            CHECK(rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
        }
    }
    memcpy(g_mem, stencil, sizeof stencil);
    g_mem[16] = 4;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
    CHECK(strstr(p->error, "DB_STENCIL_CONTROL"));
    g_mem[16] = stencil[16];
    g_mem[9] = 1;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
    CHECK(strstr(p->error, "DB_STENCIL_INFO"));
    g_mem[9] = stencil[9];
    g_mem[13] = 0x200;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof stencil / 4));
    CHECK(strstr(p->error, "DB_STENCIL_WRITE_BASE"));
    memcpy(g_mem, depth, sizeof depth);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof depth / 4 - 3));
    /** @brief Depth bounds use the stored Z, not the incoming 0.5. Include both endpoints. */
    uint32_t bounds[] = {
        hdr(RL_PM4_SET_CONTEXT_REG, 3), 8, 0x3E800000, 0x3F400000,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0x200, 0x7E,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    static const uint32_t stored[] = { 0x3E7FFFFF, 0x3E800000, 0x3F400000, 0x3F400001 };
    memcpy(g_mem, bounds, sizeof bounds);
    const rlvk_dev *vk = rl_vkdev();
    VkPhysicalDeviceDriverProperties drv = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    PFN_vkGetPhysicalDeviceProperties2 props = (PFN_vkGetPhysicalDeviceProperties2)vk->gipa(vk->instance, "vkGetPhysicalDeviceProperties2");
    if (props) {
        props((VkPhysicalDevice)(uintptr_t)vk->phys, &info);
        if (info.properties.apiVersion >= RLVK_API_VERSION_1_2) {
            info.pNext = &drv;
            props((VkPhysicalDevice)(uintptr_t)vk->phys, &info);
        }
    }
    fprintf(stderr, "GFX10 depth bounds driver=%u version=%u %s\n", (unsigned)drv.driverID, info.properties.driverVersion, drv.driverInfo);
    for (unsigned write = 0; write < 2; write++) {
        for (unsigned i = 0; i < 1024; i++) {
            g_mem[1024 + i] = 0;
            g_mem[2048 + i] = stored[i % 4];
        }
        g_mem[6] = 0x7A | (write << 2);
        bool supported = rl_orbis_pm4_run(p, BASE, sizeof bounds / 4);
        if (drv.driverID == VK_DRIVER_ID_MESA_LLVMPIPE && write && info.properties.driverVersion <= ((26u << 22) | (2u << 12) | 4u))
            CHECK(!supported && strstr(p->error, "llvmpipe depth bounds writes"));
        else if (drv.driverID == VK_DRIVER_ID_MESA_RADV || drv.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY)
            CHECK(supported);
        else
            CHECK(supported || strstr(p->error, "DEPTH_BOUNDS_ENABLE requires depthBounds"));
        for (unsigned i = 0; i < 1024; i++) {
            unsigned x = i % 64, y = i / 64;
            bool hit = supported && x >= 2 && x < 14 && y >= 3 && y < 13 && (x % 4 == 1 || x % 4 == 2);
            CHECK_EQ(g_mem[1024 + i], hit ? reference[i] : 0);
            CHECK_EQ(g_mem[2048 + i], hit && write ? 0x3F000000 : stored[i % 4]);
        }
        fprintf(stderr, "GFX10 depth bounds write=%u: %s\n", write, supported ? "color, D32 and padding matched" : "device refusal");
    }
    /** @brief Depth bounds with stencil writes only. */
    memcpy(g_mem, stencil, sizeof stencil);
    g_mem[5] = 0x77B;
    memset(s8, 0x35, sizeof expected_s8);
    for (unsigned y = 0; y < 16; y++) {
        for (unsigned x = 0; x < 16; x++) {
            uint64_t z;
            CHECK(rl_orbis_gfx10_offset(24, 4, 128, x, y, 0, &z));
            g_mem[16384 + z / 4] = stored[x % 4];
        }
    }
    bool stencil_bounds = rl_orbis_pm4_run(p, BASE, sizeof stencil / 4);
    if (drv.driverID == VK_DRIVER_ID_MESA_LLVMPIPE && info.properties.driverVersion <= ((26u << 22) | (2u << 12) | 4u))
        CHECK(!stencil_bounds && strstr(p->error, "llvmpipe depth bounds writes"));
    else if (drv.driverID == VK_DRIVER_ID_MESA_RADV || drv.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY)
        CHECK(stencil_bounds);
    else
        CHECK(stencil_bounds || strstr(p->error, "DEPTH_BOUNDS_ENABLE requires depthBounds"));
    fprintf(stderr, "GFX10 stencil bounds: %s\n", stencil_bounds ? "draw" : "device refusal");
    for (unsigned y = 0; y < 16; y++) {
        for (unsigned x = 0; x < 16; x++) {
            uint64_t s;
            CHECK(rl_orbis_gfx10_offset(24, 1, 256, x, y, 0xCF, &s));
            bool hit = stencil_bounds && x >= 2 && x < 14 && y >= 3 && y < 13 && (x % 4 == 1 || x % 4 == 2);
            CHECK_EQ(s8[s], hit ? 0xA5 : 0x35);
        }
    }
    g_mem[17] &= ~0xFF0000u;
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof stencil / 4) || strstr(p->error, "DEPTH_BOUNDS_ENABLE requires depthBounds"));
    memcpy(g_mem, bounds, sizeof bounds);
    g_mem[3] = 0x7FC00000;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof bounds / 4));
    CHECK(strstr(p->error, "DB_DEPTH_BOUNDS_MAX") != NULL);
    g_mem[2] = 0xBF800000;
    g_mem[3] = 0x3F800000;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof bounds / 4));
    CHECK(strstr(p->error, "DB_DEPTH_BOUNDS_MIN") != NULL);
    g_mem[6] = 8;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof bounds / 4));
    CHECK(strstr(p->error, "DEPTH_BOUNDS_ENABLE without Z_ENABLE") != NULL);
    memcpy(g_mem, depth, sizeof depth);
    g_mem[11] = g_mem[14] = (BASE + 4096) >> 8;
    CHECK(!rl_orbis_pm4_run(p, BASE, sizeof depth / 4));
    CHECK(strstr(p->error, "overlapping color and depth") != NULL);
    uint32_t range[] = { hdr(RL_PM4_SET_CONTEXT_REG, 3), 0x113, 0x3F000000, 0x3F000000 };
    memcpy(g_mem, range, sizeof range);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof range / 4));
    memcpy(g_mem, depth, sizeof depth);
    g_mem[11] = g_mem[14] = 0x2CF;
    g_mem[5] = 1 | (RL_ORBIS_64KB_Z_X << 4);
    memset(g_mem + 16384, 0xFF, 65536);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof depth / 4));
    uint16_t expected_depth[32768];
    memset(expected_depth, 0xFF, sizeof expected_depth);
    for (unsigned y = 3; y < 13; y++) {
        for (unsigned x = 2; x < 14; x++) {
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(RL_ORBIS_64KB_Z_X, 2, 256, x, y, 0xCF, &offset));
            expected_depth[offset / 2] = 0xBFFF;
        }
    }
    CHECK(!memcmp(g_mem + 16384, expected_depth, sizeof expected_depth));
    g_mem[2] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 3));
    memcpy(g_mem, words, sizeof words);
    for (unsigned i = 0; i < 16384; i++)
        g_mem[16384 + i] = 0xFF200000u | i;
    for (unsigned i = 0; i + 2 < sizeof words / 4; i++) {
        if (words[i] != hdr(RL_PM4_SET_CONTEXT_REG, 2))
            continue;
        if (words[i + 1] == 0x318)
            g_mem[i + 2] = 0x2CF;
        if (words[i + 1] == 0x3B8)
            g_mem[i + 2] |= 27 << 14;
    }
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    for (unsigned y = 0; y < 128; y++) {
        for (unsigned x = 0; x < 128; x++) {
            uint64_t offset;
            CHECK(rl_orbis_gfx10_offset(27, 4, 128, x, y, 0xCF, &offset));
            unsigned red = ((2 * x + 1) * 255 + 16) / 32;
            unsigned green = ((2 * y + 1) * 255 + 16) / 32;
            uint32_t expected = 0xFF200000u | (uint32_t)(offset / 4);
            if (x >= 2 && x < 14 && y >= 3 && y < 13)
                expected = 0xFF000000u | ((255 - red) << 16) | (green << 8) | red;
            CHECK_EQ(g_mem[16384 + offset / 4], expected);
        }
    }
    rl_orbis_pm4_free(p);
}

TEST(pm4_draws_and_dispatches_reach_the_callbacks_with_the_registers)
{
    memset(g_mem, 0, sizeof g_mem);
    uint64_t args = BASE + 0x800;
    uint32_t w[] = {
        hdr(RL_PM4_SET_SH_REG, 2), 0x0C, 0x1234,
        hdr(RL_PM4_SET_CONTEXT_REG, 2), 0xA0, 0x5678,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 36, 2,
        hdr(0x7A, 2), 0x20000243, 0,
        hdr(RL_PM4_DRAW_INDEX_2, 5), 100, (uint32_t)(BASE + 0x400), 0, 30, 0,
        hdr(RL_PM4_DISPATCH_DIRECT, 4), 8, 4, 2, 1,
        hdr(RL_PM4_SET_BASE, 3), 1, (uint32_t)args, 0,
        hdr(RL_PM4_DISPATCH_INDIRECT, 2), 4, 1,
    };
    memcpy(g_mem, w, sizeof w);
    uint32_t xyz[] = { 0, 3, 5, 7 };
    memcpy(g_mem + 0x200, xyz, sizeof xyz);
    seen s = { 0 };
    rl_orbis_pm4 *p = make(&rl_orbis_pm4_gfx10, &s);
    CHECK(write_window(p));
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof w / 4));
    CHECK_EQ(s.draws, 2);
    CHECK_EQ(s.draw.opcode, RL_PM4_DRAW_INDEX_2);
    CHECK_EQ(s.draw.count, 30);
    CHECK_EQ(s.draw.index_max, 100);
    CHECK_EQ(s.draw.index_addr, BASE + 0x400);
    CHECK_EQ(s.sh_at_draw, 0x1234);
    CHECK_EQ(s.ctx_at_draw, 0x5678);
    CHECK_EQ(s.dispatches, 2);
    CHECK_EQ(s.dispatch.x, 3);
    CHECK_EQ(s.dispatch.y, 5);
    CHECK_EQ(s.dispatch.z, 7);
    CHECK_EQ(s.dispatch.opcode, RL_PM4_DISPATCH_INDIRECT);
    rl_orbis_pm4_free(p);
}

#include "pixel_discard_quadsampler_test.inc"

#include "pixel_discard_snapshot_compare_test.inc"
#include "pixel_draw_path_test.inc"
#include "draw_capture_test.inc"
