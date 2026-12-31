/** @file fast_launch_test.inc
 * @brief Freeze an authored FAST input at the PM4 callback, without a GPU. */
#include "fast_launch.h"

typedef struct {
    rl_orbis_fast_launch launch;
    const char *stop;
    unsigned calls;
} fast_capture;

static bool capture_fast(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    fast_capture *capture = user;
    capture->calls++;
    capture->stop = rl_orbis_fast_snapshot(p, k, d, &capture->launch);
    return true;
}

static bool fast_fixture_reg(rl_orbis_pm4 *p, uint32_t reg, uint32_t value)
{
    rl_orbis_pm4_space space = reg >= 0xC000 ? RL_PM4_UCONFIG : reg >= 0xA000 ? RL_PM4_CONTEXT : RL_PM4_SH;
    return rl_orbis_pm4_set(p, space, reg, &value, 1);
}

TEST(pm4_fast_launch_frozen_input)
{
    fast_capture capture = { 0 };
    rl_orbis_pm4_callbacks callbacks = { .user = &capture, .draw = capture_fast };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, callbacks);
    CHECK(p);
    p->read = read_mem;
    CHECK(write_window(p));
    const uint32_t fields[][2] = {
        { 0xA2D5, 0x82030 }, { 0xC25B, 0x201 }, { 0xA291, 0x400801 }, { 0xA2D3, 128 },
        { 0xA1FF, 128 }, { 0xA2CE, 128 }, { 0xA2E4, 0 }, { 0xA29B, 2 }, { 0xA1C2, 1 },
        { 0xA1C3, 4 }, { 0xA1B1, 0x80 }, { 0x2C8A, 0x6000000F }, { 0x2C8B, 0x90004 },
        { 0x2C8C, 37 }, { 0x2C8D, 0 }, { 0xC24A, 0 }, { 0xA102, 0 }, { 0xC25A, 0 },
        { 0xC24B, 0 }, { 0xA2A5, 0 }, { 0xA210, 0 }, { 0xC25F, 0 }, { 0xC262, 0 }, { 0xA2E5, 0 },
    };
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++)
        CHECK(fast_fixture_reg(p, fields[i][0], fields[i][1]));
    uint32_t words[] = {
        hdr(0x2F, 1), 1, hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x242, 1,
        hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 7, 2,
        hdr(RL_PM4_SET_SH_REG, 2), 0x8C, 99,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof words / 4));
    CHECK_EQ(capture.calls, 1);
    CHECK(!capture.stop);
    const rl_orbis_fast_launch *f = &capture.launch;
    CHECK_EQ(f->count, 7);
    CHECK_EQ(f->instances, 1);
    CHECK_EQ(f->primitive, RL_ORBIS_PRIM_POINTS);
    CHECK_EQ(f->initiator, 2);
    CHECK_EQ(f->stages, 0x82030);
    CHECK_EQ(f->ge_cntl, 0x201);
    CHECK_EQ(f->onchip, 0x400801);
    CHECK_EQ(f->subgroup, 128);
    CHECK_EQ(f->max_output, 128);
    CHECK_EQ(f->max_vert_out, 128);
    CHECK_EQ(f->gs_instance, 0);
    CHECK_EQ(f->rsrc1, 0x6000000F);
    CHECK_EQ(f->rsrc2, 0x90004);
    CHECK_EQ(f->idx_format, 1);
    CHECK_EQ(f->pos_format, 4);
    CHECK_EQ(f->out_config, 0x80);
    CHECK_EQ(f->out_primitive, 2);
    CHECK_EQ(f->wave_size, 64);
    CHECK_EQ(f->threads_field, 0);
    CHECK_EQ(f->vertex_limit, 128);
    CHECK_EQ(f->primitive_limit, 128);
    CHECK_EQ(f->user_count, 2);
    CHECK_EQ(rl_orbis_pm4_reg(p, 0x2C8C), 99);
    CHECK_EQ(f->user[0], 37);
    for (unsigned i = 1; i < 32; i++)
        CHECK_EQ(f->user[i], 0);

    unsigned char saved[sizeof *f];
    memcpy(saved, f, sizeof saved);
    const struct {
        uint32_t reg, value;
        const char *stop;
    } misses[] = {
        { 0xA2D5, 0x482030, "VGT_SHADER_STAGES_EN" }, { 0xA2D5, 0x2030, "VGT_SHADER_STAGES_EN" },
        { 0xC25B, 0x202, "GE_CNTL" }, { 0xA291, 0x800801, "VGT_GS_ONCHIP_CNTL" },
        { 0xA2D3, 127, "GE_NGG_SUBGRP_CNTL" }, { 0xA2D3, 640, "GE_NGG_SUBGRP_CNTL" },
        { 0xA2D3, 0x40080, "GE_NGG_SUBGRP_CNTL" }, { 0xA1FF, 129, "GE_MAX_OUTPUT_PER_SUBGROUP" },
        { 0xA2CE, 127, "VGT_GS_MAX_VERT_OUT" }, { 0xA2E4, 4, "VGT_GS_INSTANCE_CNT" },
        { 0x2C8B, 0x8090002, "USER_SGPR overflow" }, { 0x2C8B, 0x90044, "SPI_SHADER_PGM_RSRC2_GS" },
        { 0x2C8B, 0x10004, "SPI_SHADER_PGM_RSRC2_GS" }, { 0x2C8A, 0x6010000F, "SPI_SHADER_PGM_RSRC1_GS" },
        { 0xA1C2, 0, "SPI_SHADER_IDX_FORMAT" }, { 0xA29B, 1, "VGT_GS_OUT_PRIM_TYPE" },
        { 0xC24A, 1, "GE_INDX_OFFSET" }, { 0xC262, 1, "GE_USER_VGPR_EN" }, { 0xA2E5, 1, "VGT_STRMOUT_CONFIG" },
    };
    for (size_t i = 0; i < sizeof misses / sizeof misses[0]; i++) {
        uint32_t reg = misses[i].reg, old = rl_orbis_pm4_reg(p, reg);
        CHECK(fast_fixture_reg(p, reg, misses[i].value));
        capture.stop = NULL;
        CHECK(rl_orbis_pm4_run(p, BASE, 8));
        CHECK(capture.stop && !strcmp(capture.stop, misses[i].stop));
        CHECK(!memcmp(saved, f, sizeof saved));
        CHECK(fast_fixture_reg(p, reg, old));
    }
    g_mem[4] = 4;
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK(capture.stop && !strcmp(capture.stop, "VGT_PRIMITIVE_TYPE"));
    g_mem[4] = 1;
    g_mem[1] = 2;
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK(capture.stop && !strcmp(capture.stop, "VGT_NUM_INSTANCES"));
    g_mem[1] = 1;
    g_mem[6] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK(capture.stop && !strcmp(capture.stop, "empty FAST draw"));
    g_mem[6] = 11;
    p->written[RL_PM4_CONTEXT][0x2E4] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK(capture.stop && !strcmp(capture.stop, "VGT_GS_INSTANCE_CNT unwritten"));
    CHECK(fast_fixture_reg(p, 0xA2E4, 0));
    p->written[RL_PM4_SH][0x8D] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK(capture.stop && !strcmp(capture.stop, "SPI_SHADER_USER_DATA_GS unwritten"));
    CHECK(!memcmp(saved, f, sizeof saved));
    CHECK(fast_fixture_reg(p, 0x2C8B, 0x8090000));
    for (unsigned i = 1; i < 32; i++)
        CHECK(fast_fixture_reg(p, 0x2C8C + i, 100 + i));
    CHECK(rl_orbis_pm4_run(p, BASE, 8));
    CHECK(!capture.stop);
    CHECK_EQ(f->count, 11);
    CHECK_EQ(f->user_count, 32);
    CHECK_EQ(f->user[0], 99);
    CHECK_EQ(f->user[31], 131);
    rl_orbis_pm4_packet k = { .header = hdr(RL_PM4_DRAW_INDEX_AUTO, 2), .opcode = RL_PM4_DRAW_INDEX_AUTO,
                              .count = 2, .body = g_mem + 6 };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 11, .initiator = 2,
                            .primitive = RL_ORBIS_PRIM_POINTS, .instances = 1 };
    CHECK(!rl_orbis_fast_snapshot(p, &k, &d, &capture.launch));
    memcpy(saved, f, sizeof saved);
    k.opcode = 0x24;
    const char *stop = rl_orbis_fast_snapshot(p, &k, &d, &capture.launch);
    CHECK(stop && !strcmp(stop, "direct DRAW_INDEX_AUTO required"));
    k.opcode = RL_PM4_DRAW_INDEX_AUTO;
    d.count = 12;
    stop = rl_orbis_fast_snapshot(p, &k, &d, &capture.launch);
    CHECK(stop && !strcmp(stop, "DRAW_INDEX_AUTO count mismatch"));
    d.count = 11;
    d.initiator = 66;
    stop = rl_orbis_fast_snapshot(p, &k, &d, &capture.launch);
    CHECK(stop && !strcmp(stop, "VGT_DRAW_INITIATOR"));
    CHECK(!memcmp(saved, f, sizeof saved));
    d.initiator = 2;
    const uint32_t counts[] = { 0, 2, 7 };
    for (size_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        d.count = g_mem[6] = counts[i];
        stop = rl_orbis_fast_singleton(p, &k, &d, &capture.launch);
        CHECK(stop && !strcmp(stop, counts[i] ? "FAST direct singleton" : "empty FAST draw"));
        CHECK(!memcmp(saved, f, sizeof saved));
    }
    d.count = 1;
    stop = rl_orbis_fast_singleton(p, &k, &d, &capture.launch);
    CHECK(stop && !strcmp(stop, "DRAW_INDEX_AUTO count mismatch"));
    g_mem[6] = 1;
    p->written[RL_PM4_CONTEXT][0x2E4] = 0;
    stop = rl_orbis_fast_singleton(p, &k, &d, &capture.launch);
    CHECK(stop && !strcmp(stop, "VGT_GS_INSTANCE_CNT unwritten"));
    CHECK(fast_fixture_reg(p, 0xA2E4, 1));
    stop = rl_orbis_fast_singleton(p, &k, &d, &capture.launch);
    CHECK(stop && !strcmp(stop, "VGT_GS_INSTANCE_CNT"));
    CHECK(!memcmp(saved, f, sizeof saved));
    CHECK(fast_fixture_reg(p, 0xA2E4, 0));
    CHECK(!rl_orbis_fast_singleton(p, &k, &d, &capture.launch));
    CHECK_EQ(f->count, 1);
    rl_orbis_pm4_free(p);
}
