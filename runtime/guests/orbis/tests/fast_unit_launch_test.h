/** @file fast_unit_launch_test.h
 * @brief Authored group and prepared PM4 inputs, without a match or dispatch. */
#include "fast_unit_launch.h"

static const rl_fast_unit_group unit_triangle = {
    .contract = RL_FAST_UNIT_GROUP_DRAW, .groups = 1, .waves = 1, .wave_size = 64,
    .primitives = 1, .reuse = 0, .vertex_lane = { 0, 1, 2 }, .primitive_lane = 0,
    .indices = { 0, 1, 2 }, .declared = { 3, 1 }, .reserved = { 3, 1 },
};

typedef struct {
    uint32_t body[2];
    rl_orbis_pm4_packet packet;
    rl_orbis_pm4_draw draw;
    rl_fast_unit_launch snapshot;
    const char *stop;
    unsigned calls;
} unit_capture;

static bool capture_unit(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    unit_capture *c = user;
    c->calls++;
    c->stop = rl_orbis_fast_unit_snapshot(p, k, d, &unit_triangle, &c->snapshot);
    c->packet = *k;
    c->draw = *d;
    if (k->count != 2 || !k->body)
        return false;
    memcpy(c->body, k->body, sizeof c->body);
    c->packet.body = c->body;
    return true;
}

TEST(pm4_fast_unit_launch)
{
    unit_capture c = { 0 };
    rl_orbis_pm4_callbacks cb = { .user = &c, .draw = capture_unit };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    CHECK(p);
    p->read = read_mem;
    CHECK(write_window(p));
    const struct {
        uint32_t reg, value, bad;
        const char *reason, *missing;
    } fields[] = {
#define UNIT_REG(reg, value, bad, name) { reg, value, bad, #name, #name " unwritten" }
        UNIT_REG(0xC242, 4, 1, VGT_PRIMITIVE_TYPE),
        UNIT_REG(0xC24D, 1, 2, VGT_NUM_INSTANCES),
        UNIT_REG(0xA2D5, 0x82030, 0x482030, VGT_SHADER_STAGES_EN),
        UNIT_REG(0xC25B, 0x601, 0x201, GE_CNTL),
        UNIT_REG(0xA291, 0x400803, 0x400801, VGT_GS_ONCHIP_CNTL),
        UNIT_REG(0xA2D3, 1, 128, GE_NGG_SUBGRP_CNTL),
        UNIT_REG(0xA1FF, 3, 0, GE_MAX_OUTPUT_PER_SUBGROUP),
        UNIT_REG(0xA2CE, 3, 4, VGT_GS_MAX_VERT_OUT),
        UNIT_REG(0xA2E4, 0, 1, VGT_GS_INSTANCE_CNT),
        UNIT_REG(0x2CC8, 19, 0, SPI_SHADER_PGM_LO_ES),
        UNIT_REG(0x2CC9, 0, 256, SPI_SHADER_PGM_HI_ES),
        UNIT_REG(0x2C8A, 0x002C0007, 0x003C0007, SPI_SHADER_PGM_RSRC1_GS),
        UNIT_REG(0x2C8B, 18, 0x80012, SPI_SHADER_PGM_RSRC2_GS),
        UNIT_REG(0xA1C2, 1, 0, SPI_SHADER_IDX_FORMAT),
        UNIT_REG(0xA1C3, 4, 0, SPI_SHADER_POS_FORMAT),
        UNIT_REG(0xA1B1, 128, 0, SPI_VS_OUT_CONFIG),
        UNIT_REG(0xA207, 0, 1, PA_CL_VS_OUT_CNTL),
        UNIT_REG(0xA29B, 2, 1, VGT_GS_OUT_PRIM_TYPE),
        UNIT_REG(0xC24A, 0, 1, GE_INDX_OFFSET),
        UNIT_REG(0xA102, 0, 1, VGT_INDX_OFFSET),
        UNIT_REG(0xC25A, 0, 1, VGT_INSTANCE_BASE_ID),
        UNIT_REG(0xC24B, 0, 1, GE_MULTI_PRIM_IB_RESET_EN),
        UNIT_REG(0xA2A5, 0, 1, VGT_MULTI_PRIM_IB_RESET_EN),
        UNIT_REG(0xA210, 0, 1, PA_STEREO_CNTL),
        UNIT_REG(0xC25F, 0, 1, GE_STEREO_CNTL),
        UNIT_REG(0xC262, 0, 1, GE_USER_VGPR_EN),
        UNIT_REG(0xA2E5, 0, 1, VGT_STRMOUT_CONFIG),
#undef UNIT_REG
    };
    for (size_t i = 2; i < sizeof fields / sizeof fields[0]; ++i)
        CHECK(fast_fixture_reg(p, fields[i].reg, fields[i].value));
    for (unsigned i = 0; i < 9; ++i)
        CHECK(fast_fixture_reg(p, 0x2C8C + i, 7 * i));
    const uint32_t stream[] = {
        hdr(0x2F, 1), 1, hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x242, 4, hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, stream, sizeof stream);
    CHECK(rl_orbis_pm4_run(p, BASE, sizeof stream / 4));
    CHECK_EQ(c.calls, 1);
    CHECK(!c.stop);
    const rl_orbis_fast_launch *f = &c.snapshot.launch;
    CHECK(f->count == 3 && f->instances == 1 && f->primitive == RL_ORBIS_PRIM_TRIANGLES && f->initiator == 2);
    CHECK(f->stages == 0x82030 && f->ge_cntl == 0x601 && f->onchip == 0x400803 && f->subgroup == 1);
    CHECK(f->max_output == 3 && f->max_vert_out == 3 && !f->gs_instance && f->out_primitive == 2);
    CHECK(f->wave_size == 64 && !f->threads_field && f->vertex_limit == 3 && f->primitive_limit == 1);
    CHECK(f->rsrc1 == 0x002C0007 && f->rsrc2 == 18 && f->user_count == 9);
    CHECK(f->idx_format == 1 && f->pos_format == 4 && f->out_config == 128);
    CHECK(c.snapshot.es_lo == 19 && !c.snapshot.es_hi && !c.snapshot.vs_out_cntl);
    CHECK(c.snapshot.group.contract == 2 && !rl_fast_unit_shape(&c.snapshot.group));
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(f->user[i], i < 9 ? 7 * i : 0);

    rl_fast_unit_launch mismatch = c.snapshot;
    CHECK(!rl_fast_unit_bounds(&mismatch));
    mismatch.group.declared[0] = 4;
    const char *limit = rl_fast_unit_bounds(&mismatch);
    CHECK(limit && !strcmp(limit, "unit vertex limit"));
    mismatch = c.snapshot;
    mismatch.group.reserved[0] = 4;
    limit = rl_fast_unit_bounds(&mismatch);
    CHECK(limit && !strcmp(limit, "unit vertex limit"));
    mismatch = c.snapshot;
    mismatch.group.declared[1] = 2;
    limit = rl_fast_unit_bounds(&mismatch);
    CHECK(limit && !strcmp(limit, "unit primitive limit"));
    mismatch = c.snapshot;
    mismatch.group.reserved[1] = 2;
    limit = rl_fast_unit_bounds(&mismatch);
    bool checked_primitive_reservation = limit && !strcmp(limit, "unit primitive limit");
    CHECK(checked_primitive_reservation);

    rl_orbis_fast_launch point;
    const char *stop = rl_orbis_fast_singleton(p, &c.packet, &c.draw, &point);
    CHECK(stop && !strcmp(stop, "VGT_PRIMITIVE_TYPE"));
    unsigned char saved[sizeof c.snapshot];
    memcpy(saved, &c.snapshot, sizeof saved);
    rl_fast_unit_group g = unit_triangle;
#define UNIT_REFUSE(reason) do { \
        stop = rl_orbis_fast_unit_snapshot(p, &c.packet, &c.draw, &g, &c.snapshot); \
        CHECK(stop && !strcmp(stop, reason)); \
        CHECK(!memcmp(saved, &c.snapshot, sizeof saved)); \
    } while (0)
    stop = rl_orbis_fast_unit_snapshot(p, &c.packet, &c.draw, NULL, &c.snapshot);
    CHECK(stop && !strcmp(stop, "unit contract"));
    stop = rl_orbis_fast_unit_snapshot(p, &c.packet, &c.draw, &g, NULL);
    CHECK(stop && !strcmp(stop, "unit draw context"));
    p->profile = NULL;
    UNIT_REFUSE("unit draw context");
    p->profile = &rl_orbis_pm4_gfx10;
    for (unsigned s = RL_PM4_SH; s <= RL_PM4_UCONFIG; ++s) {
        uint32_t *regs = p->regs[s];
        uint8_t *written = p->written[s];
        p->regs[s] = NULL;
        UNIT_REFUSE("unit register storage");
        p->regs[s] = regs;
        p->written[s] = NULL;
        UNIT_REFUSE("unit register storage");
        p->written[s] = written;
    }
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        uint32_t reg = fields[i].reg;
        rl_orbis_pm4_space s = reg >= 0xC000 ? RL_PM4_UCONFIG : reg >= 0xA000 ? RL_PM4_CONTEXT : RL_PM4_SH;
        p->written[s][reg - p->profile->ranges[s].first] = 0;
        UNIT_REFUSE(fields[i].missing);
        CHECK(fast_fixture_reg(p, reg, fields[i].bad));
        UNIT_REFUSE(fields[i].reason);
        CHECK(fast_fixture_reg(p, reg, fields[i].value));
    }
    for (unsigned i = 0; i < 9; ++i) {
        p->written[RL_PM4_SH][0x8C + i] = 0;
        UNIT_REFUSE("SPI_SHADER_USER_DATA_GS unwritten");
        CHECK(fast_fixture_reg(p, 0x2C8C + i, 7 * i));
    }
#define UNIT_CHANGE(field, value, reason) do { \
        field = value; \
        UNIT_REFUSE(reason); \
        g = unit_triangle; \
        c.packet = packet; \
        c.draw = draw; \
        memcpy(c.body, body, sizeof body); \
    } while (0)
    const rl_orbis_pm4_packet packet = c.packet;
    const rl_orbis_pm4_draw draw = c.draw;
    const uint32_t body[] = { 3, 2 };
    UNIT_CHANGE(c.packet.opcode, RL_PM4_DRAW_INDEX_2, "unit indexed draw");
    UNIT_CHANGE(c.draw.opcode, RL_PM4_DRAW_INDEX_OFFSET_2, "unit indexed draw");
    UNIT_CHANGE(c.draw.index_stride, 2, "unit indexed draw");
    UNIT_CHANGE(c.draw.index_max, 3, "unit indexed draw");
    UNIT_CHANGE(c.draw.index_addr, 4, "unit indexed draw");
    UNIT_CHANGE(c.draw.restart, true, "unit restart");
    UNIT_CHANGE(c.packet.predicate, true, "unit predicated draw");
    UNIT_CHANGE(c.packet.header, packet.header | 1, "unit predicated draw");
    p->predicate_set = true;
    UNIT_REFUSE("unit predicated draw");
    p->predicate_set = false;
    UNIT_CHANGE(c.packet.header, 0, "unit AUTO packet");
    UNIT_CHANGE(c.packet.compute, true, "unit AUTO packet");
    UNIT_CHANGE(c.packet.count, 1, "unit AUTO packet");
    UNIT_CHANGE(c.packet.body, NULL, "unit AUTO packet");
    UNIT_CHANGE(c.draw.addr, 0, "unit AUTO packet");
    UNIT_CHANGE(c.draw.initiator, 0, "unit initiator");
    UNIT_CHANGE(c.body[1], 0, "unit initiator");
    UNIT_CHANGE(c.body[0], 1, "unit count");
    UNIT_CHANGE(c.draw.count, 4, "unit count");
    c.body[0] = c.draw.count = 6;
    UNIT_REFUSE("unit count");
    c.body[0] = c.draw.count = 3;
    UNIT_CHANGE(c.draw.instances, 2, "unit instanced draw");
    UNIT_CHANGE(c.draw.primitive, RL_ORBIS_PRIM_POINTS, "unit triangle list");
    UNIT_CHANGE(g.contract, 1, "unit contract");
    UNIT_CHANGE(g.groups, 2, "unit group count");
    UNIT_CHANGE(g.waves, 2, "unit wave count");
    UNIT_CHANGE(g.wave_size, 32, "unit Wave64");
    UNIT_CHANGE(g.primitives, 2, "unit primitive count");
    UNIT_CHANGE(g.reuse, 1, "unit reuse");
    UNIT_CHANGE(g.primitive_lane, 1, "unit primitive lane");
    for (unsigned i = 0; i < 3; ++i) {
        UNIT_CHANGE(g.vertex_lane[i], (i + 1) % 3, "unit vertex lane");
        UNIT_CHANGE(g.indices[i], (i + 1) % 3, "unit index order");
    }
    UNIT_CHANGE(g.declared[0], 4, "unit declared vertices");
    UNIT_CHANGE(g.declared[1], 0, "unit declared primitives");
    UNIT_CHANGE(g.reserved[0], 2, "unit reserved vertices");
    g.reserved[1] = 2;
    stop = rl_orbis_fast_unit_snapshot(p, &c.packet, &c.draw, &g, &c.snapshot);
    bool refused_extra_primitive = stop && !strcmp(stop, "unit reserved primitives");
    CHECK(refused_extra_primitive);
    CHECK(!memcmp(saved, &c.snapshot, sizeof saved));
#undef UNIT_CHANGE
#undef UNIT_REFUSE
    rl_orbis_pm4_free(p);
}

TEST(pm4_fast_unit_point_boundary)
{
    fast_case f = { 0 };
    CHECK(fast_start(&f, &fast_pin));
    CHECK(!fast_try(&f, 1));
    uint32_t body[] = { 1, 2 };
    rl_orbis_pm4_packet k = { .header = hdr(RL_PM4_DRAW_INDEX_AUTO, 2), .opcode = RL_PM4_DRAW_INDEX_AUTO,
                              .count = 2, .body = body };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 1, .initiator = 2,
                            .primitive = RL_ORBIS_PRIM_POINTS, .instances = 1 };
    rl_fast_unit_launch out;
    const char *stop = rl_orbis_fast_unit_snapshot(f.p, &k, &d, &unit_triangle, &out);
    CHECK(stop && !strcmp(stop, "unit count"));
    body[0] = d.count = 3;
    d.primitive = RL_ORBIS_PRIM_TRIANGLES;
    CHECK(fast_fixture_reg(f.p, 0xC242, d.primitive));
    stop = rl_orbis_fast_unit_snapshot(f.p, &k, &d, &unit_triangle, &out);
    CHECK(stop && !strcmp(stop, "GE_CNTL"));
    CHECK(fast_fixture_reg(f.p, 0xC242, RL_ORBIS_PRIM_POINTS));
    CHECK(fast_fixture_reg(f.p, 0xA2D3, 1));
    stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "GE_NGG_SUBGRP_CNTL"));
    CHECK(fast_fixture_reg(f.p, 0xA2D3, 128));
    CHECK(fast_fixture_reg(f.p, 0x2C8B, 18));
    stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "SPI_SHADER_PGM_RSRC2_GS"));
    rl_orbis_pm4_free(f.p);
}
