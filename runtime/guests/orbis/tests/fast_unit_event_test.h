/** @file fast_unit_event_test.h
 * @brief Prepared AUTO state without any launch assignment. */
#include "fast_unit_event.h"

typedef struct {
    rl_fast_unit_event event;
    rl_orbis_pm4_draw draw;
    rl_orbis_pm4_packet packet;
    uint32_t body[2];
    const char *stop;
    unsigned calls;
} event_fixture;

static bool event_callback(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    event_fixture *f = user;
    ++f->calls;
    f->stop = rl_orbis_fast_unit_event(p, k, d, &f->event);
    f->draw = *d;
    f->packet = *k;
    if (k->count != 2) {
        f->packet.body = NULL;
        return f->stop != NULL;
    }
    memcpy(f->body, k->body, sizeof f->body);
    f->packet.body = f->body;
    return true;
}

static bool event_accept(rl_orbis_pm4 *p, event_fixture *f, uint64_t addr, uint32_t words)
{
    unsigned before = f->calls;
    f->stop = NULL;
    if (rl_orbis_pm4_run(p, addr, words) && f->calls == before + 1 && !f->stop)
        return true;
    fprintf(stderr, "unit event: stop=%s PM4=%s callbacks=%u\n", f->stop ? f->stop : "none",
            p->error[0] ? p->error : "none", f->calls - before);
    return false;
}

static rl_orbis_pm4 *event_prepare(event_fixture *f)
{
    rl_orbis_pm4_callbacks cb = { .user = f, .draw = event_callback };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    if (!p)
        return NULL;
    p->read = read_mem;
    const uint32_t controls[][2] = {
        { 0xA2D5, 0x82030 }, { 0xC25B, 0x601 }, { 0xA291, 0x400803 }, { 0xA2D3, 1 },
        { 0xA1FF, 3 }, { 0xA2CE, 3 }, { 0xA2E4, 0 }, { 0x2CC8, 19 }, { 0x2CC9, 0 },
        { 0x2C8A, 0x002C0007 }, { 0x2C8B, 4 }, { 0x2C8C, 0 }, { 0x2C8D, 73 },
        { 0xA1C2, 1 }, { 0xA1C3, 4 }, { 0xA1B1, 128 }, { 0xA207, 0 }, { 0xA29B, 2 },
        { 0xC24A, 0 }, { 0xA102, 0 }, { 0xC25A, 0 }, { 0xC24B, 0 }, { 0xA2A5, 0 },
        { 0xA210, 0 }, { 0xC25F, 0 }, { 0xC262, 0 }, { 0xA2E5, 0 }, { 0xA205, 0 },
    };
    for (unsigned i = 0; i < sizeof controls / sizeof *controls; ++i)
        if (!fast_fixture_reg(p, controls[i][0], controls[i][1]))
            goto fail;
    const uint32_t words[] = {
        hdr(0x2F, 1), 1, hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x242, 4, hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
    };
    memcpy(g_mem, words, sizeof words);
    if (write_window(p) && event_accept(p, f, BASE, sizeof words / 4))
        return p;
fail:
    rl_orbis_pm4_free(p);
    return NULL;
}

TEST(pm4_fast_unit_event_users)
{
    event_fixture f = { 0 };
    rl_orbis_pm4 *p = event_prepare(&f);
    CHECK(p && f.calls == 1 && !f.stop);
    CHECK(!p->profile->ranges[RL_PM4_CONFIG].count && !p->regs[RL_PM4_CONFIG] && !p->written[RL_PM4_CONFIG]);
    const rl_fast_unit_event first = f.event;
    CHECK(first.opcode == RL_PM4_DRAW_INDEX_AUTO && first.count == 3 && first.instances == 1);
    CHECK(first.primitive == RL_ORBIS_PRIM_TRIANGLES && first.initiator == 2 && first.index_stride == 0);
    CHECK(!first.predicate && !first.restart && !first.index_type.written && !first.reset_index.written);
    CHECK(first.ge_cntl.written && first.ge_cntl.value == 0x601 && first.onchip.value == 0x400803);
    CHECK(first.gs_instance.written && !first.gs_instance.value && first.subgroup.value == 1);
    CHECK(first.vertex_limit == 3 && first.primitive_limit == 1 && first.user_count == 2);
    CHECK(first.user[0].written && !first.user[0].value && !first.user[2].written);
    CHECK(fast_fixture_reg(p, 0x2C8B, 1u << 27));
    for (unsigned i = 1; i < 32; ++i)
        CHECK(fast_fixture_reg(p, 0x2C8C + i, 100 + i));
    CHECK(fast_fixture_reg(p, 0xC243, 1));
    CHECK(fast_fixture_reg(p, 0xA103, 0));
    CHECK(fast_fixture_reg(p, 0xA1B1, 0));
    CHECK(event_accept(p, &f, BASE + 20, 3));
    bool high_count_preserved = f.event.user_count == 32;
    CHECK(high_count_preserved);
    CHECK(f.event.index_type.written && f.event.index_type.value == 1 && f.event.index_stride == 0);
    CHECK(f.event.reset_index.written && !f.event.reset_index.value && !f.event.out_config.value);
    for (unsigned i = 1; i < 32; ++i)
        CHECK(f.event.user[i].written && f.event.user[i].value == 100 + i);
    p->written[RL_PM4_SH][0x8C + 31] = 0;
    CHECK(rl_orbis_pm4_run(p, BASE + 20, 3));
    CHECK(f.stop && !strcmp(f.stop, "SPI_SHADER_USER_DATA_GS unwritten"));
    CHECK(fast_fixture_reg(p, 0x2C8B, (1u << 27) | 2));
    CHECK(rl_orbis_pm4_run(p, BASE + 20, 3));
    CHECK(f.stop && !strcmp(f.stop, "unit user count"));
    CHECK(fast_fixture_reg(p, 0x2C8B, 0));
    CHECK(event_accept(p, &f, BASE + 20, 3));
    CHECK(!f.event.user_count);
    rl_orbis_pm4_free(p);
    CHECK(first.out_config.value == 128 && first.user[1].value == 73 && first.rsrc2.value == 4);
}

TEST(pm4_fast_unit_event_transitions)
{
    event_fixture f = { 0 };
    rl_orbis_pm4 *p = event_prepare(&f);
    CHECK(p && f.calls == 1 && !f.stop);
    unsigned char saved[sizeof f.event];
    memcpy(saved, &f.event, sizeof saved);
    const uint32_t words[] = {
        hdr(RL_PM4_SET_SH_REG, 2), 0x8A, 0x006C0007, hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        hdr(RL_PM4_SET_SH_REG, 2), 0x8A, 0x002C0007, hdr(RL_PM4_DRAW_INDEX_AUTO, 2), 3, 2,
        hdr(RL_PM4_SET_UCONFIG_REG, 2), 0x243, 0, hdr(RL_PM4_DRAW_INDEX_2, 5), 3, BASE + 0x400, 0, 3, 0,
    };
    memcpy(g_mem, words, sizeof words);
    CHECK(rl_orbis_pm4_run(p, BASE, 6));
    CHECK(f.calls == 2 && f.stop && !strcmp(f.stop, "unit debug"));
    CHECK(!memcmp(saved, &f.event, sizeof saved));
    CHECK(event_accept(p, &f, BASE + 24, 6));
    CHECK(f.calls == 3 && !f.stop && f.event.rsrc1.value == 0x002C0007);
    CHECK(rl_orbis_pm4_run(p, BASE + 48, 9));
    CHECK(f.calls == 4 && f.stop && !strcmp(f.stop, "unit indexed draw"));
    CHECK(f.draw.index_stride == 2 && f.draw.count == 3);
    rl_orbis_pm4_free(p);
}

TEST(pm4_fast_unit_event_refusals)
{
    event_fixture f = { 0 };
    rl_orbis_pm4 *p = event_prepare(&f);
    CHECK(p && f.calls == 1 && !f.stop);
    unsigned char saved[sizeof f.event];
    memcpy(saved, &f.event, sizeof saved);
#define EVENT_STOP(reason) do { \
        const char *why = rl_orbis_fast_unit_event(p, &f.packet, &f.draw, &f.event); \
        CHECK(why && !strcmp(why, reason)); \
        CHECK(!memcmp(saved, &f.event, sizeof saved)); \
    } while (0)
    const rl_orbis_pm4_space spaces[] = { RL_PM4_SH, RL_PM4_CONTEXT, RL_PM4_UCONFIG };
    for (unsigned i = 0; i < sizeof spaces / sizeof *spaces; ++i) {
        rl_orbis_pm4_space s = spaces[i];
        uint32_t *regs = p->regs[s];
        uint8_t *written = p->written[s];
        p->regs[s] = NULL;
        const char *why = rl_orbis_fast_unit_event(p, &f.packet, &f.draw, &f.event);
        p->regs[s] = regs;
        CHECK(why && !strcmp(why, "unit register storage"));
        CHECK(!memcmp(saved, &f.event, sizeof saved));
        p->written[s] = NULL;
        why = rl_orbis_fast_unit_event(p, &f.packet, &f.draw, &f.event);
        p->written[s] = written;
        CHECK(why && !strcmp(why, "unit register storage"));
        CHECK(!memcmp(saved, &f.event, sizeof saved));
    }
    f.packet.opcode = RL_PM4_DRAW_INDEX_2;
    EVENT_STOP("unit indexed draw");
    f.packet.opcode = RL_PM4_DRAW_INDEX_AUTO;
    f.draw.index_stride = 4;
    EVENT_STOP("unit indexed draw");
    f.draw.index_stride = 0;
    f.draw.count = f.body[0] = 6;
    EVENT_STOP("unit count");
    f.draw.count = 3;
    EVENT_STOP("unit count");
    f.body[0] = 3;
    f.packet.header |= 1;
    EVENT_STOP("unit predicated draw");
    f.packet.header &= ~1u;
    p->predicate_set = true;
    EVENT_STOP("unit predicated draw");
    p->predicate_set = false;
    f.packet.body = NULL;
    EVENT_STOP("unit AUTO packet");
    f.packet.body = f.body;
    f.draw.restart = true;
    EVENT_STOP("unit restart");
    f.draw.restart = false;
    f.draw.instances = 2;
    EVENT_STOP("unit instanced draw");
    f.draw.instances = 1;
    f.draw.primitive = RL_ORBIS_PRIM_POINTS;
    EVENT_STOP("unit triangle list");
    f.draw.primitive = RL_ORBIS_PRIM_TRIANGLES;
    f.draw.raster.provoking_last = true;
    EVENT_STOP("unit provoking last");
    f.draw.raster.provoking_last = false;
    const struct { uint32_t reg, bad; const char *reason; } changes[] = {
        { 0xC25B, 0x40601, "GE_CNTL" }, { 0xA291, 0x401003, "VGT_GS_ONCHIP_CNTL" },
        { 0xA2D3, 513, "GE_NGG_SUBGRP_CNTL" }, { 0xA1FF, 4, "GE_MAX_OUTPUT_PER_SUBGROUP" },
        { 0xA2CE, 4, "VGT_GS_MAX_VERT_OUT" }, { 0xA2E4, 1, "VGT_GS_INSTANCE_CNT" },
        { 0xA2D5, 0x482030, "VGT_SHADER_STAGES_EN" }, { 0xA205, 1u << 19, "PA_SU_SC_MODE_CNTL" },
        { 0xC24B, 1, "GE_MULTI_PRIM_IB_RESET_EN" }, { 0xA2A5, 1, "VGT_MULTI_PRIM_IB_RESET_EN" },
        { 0xC262, 1, "GE_USER_VGPR_EN" }, { 0xA207, 1, "PA_CL_VS_OUT_CNTL" },
        { 0x2C8A, 0x003C0007, "unit privilege" }, { 0x2C8A, 0x006C0007, "unit debug" },
        { 0x2C8B, 68, "unit trap" }, { 0x2C8B, 132, "unit exception" },
        { 0x2C8B, 0x80004, "SPI_SHADER_PGM_RSRC2_GS" },
    };
    for (unsigned i = 0; i < sizeof changes / sizeof *changes; ++i) {
        uint32_t reg = changes[i].reg, old = rl_orbis_pm4_reg(p, reg);
        CHECK(fast_fixture_reg(p, reg, changes[i].bad));
        EVENT_STOP(changes[i].reason);
        CHECK(fast_fixture_reg(p, reg, old));
    }
    p->written[RL_PM4_CONTEXT][0x2E4] = 0;
    EVENT_STOP("VGT_GS_INSTANCE_CNT unwritten");
    CHECK(fast_fixture_reg(p, 0xA2E4, 0));
    p->written[RL_PM4_SH][0x8C] = 0;
    EVENT_STOP("SPI_SHADER_USER_DATA_GS unwritten");
    CHECK(fast_fixture_reg(p, 0x2C8C, 0));
    CHECK(fast_fixture_reg(p, 0x2C48, 0));
    EVENT_STOP("unit vertex program");
    p->written[RL_PM4_SH][0x48] = 0;
    CHECK(fast_fixture_reg(p, 0xA2AB, 0));
    EVENT_STOP("unit opaque context");
#undef EVENT_STOP
    rl_orbis_pm4_free(p);
}
