/** @file fast_launch_test.inc
 * @brief Freeze an authored FAST input at the PM4 callback, without a GPU. */
#include "fast_launch.h"
#include "fast_match.h"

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

/** @brief Opaque identities for comparison only; no module is executed. */
static const uint32_t fast_original[] = { 0xBF800001, 0xBF810000, 7 };
static const uint32_t fast_ids[] = { 1, 2, 3, 4 };
static const rl_fast_row fast_rows[] = { { 2, UINT64_MAX }, { 5, 1 } };
static const rl_fast_candidate fast_pin = {
    .version = 1, .stage = 2, .wave_size = 64, .original = { fast_original, 3 },
    .rsrc1 = 0x002C0007, .rsrc2 = 0x80004, .out_config = 128, .idx_format = 1,
    .pos_format = 4, .subgroup = 128, .user_count = 2, .users = { 8, 9 },
    .entry_count = 2, .entry_users = { 8, 9 }, .row_count = 2, .rows = fast_rows,
    .publication_abi = 1, .scratch_words = 7696, .publication_words = 901,
    .reader = { fast_ids, 2 }, .variants = {
        { 1, { 1, 10, 21, 32, 164, 212, 212, 212 }, { fast_ids + 1, 2 } },
        { 2, { 1, 10, 21, 32, 164, 376, 376, 376 }, { fast_ids + 2, 2 } },
    },
};

typedef struct {
    rl_orbis_pm4 *p;
    rl_fast_evidence e;
    rl_fast_vector vectors[2][256];
    rl_fast_wave wave[2];
    rl_fast_candidate offered;
    const rl_fast_candidate *pin;
    rl_fast_match out;
} fast_case;

static bool fast_start(fast_case *f, const rl_fast_candidate *pin)
{
    f->p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!f->p)
        return false;
    f->pin = pin;
    f->offered = *pin;
    f->e = (rl_fast_evidence){
        .no_system_debugger = true, .exports_enabled = true, .relocation_proved = true,
        .stage = 2, .es_lo = 19, .es_hi = 1, .original = pin->original, .user_count = pin->user_count,
        .groups = 1, .waves = 2, .wave = { &f->wave[0], &f->wave[1] },
    };
    const uint32_t fields[][2] = {
        { 0xC242, 1 }, { 0xC24D, 1 }, { 0xA2D5, 0x82030 }, { 0xC25B, 0x201 }, { 0xA291, 0x400801 },
        { 0xA2D3, 128 }, { 0xA1FF, 128 }, { 0xA2CE, 128 }, { 0xA2E4, 0 }, { 0xA29B, 2 }, { 0xA1C2, 1 },
        { 0xA1C3, 4 }, { 0xA1B1, 0x80 }, { 0xA207, 0 }, { 0x2C8A, pin->rsrc1 }, { 0x2C8B, pin->rsrc2 },
        { 0x2CC8, f->e.es_lo }, { 0x2CC9, f->e.es_hi }, { 0xC24A, 0 }, { 0xA102, 0 }, { 0xC25A, 0 },
        { 0xC24B, 0 }, { 0xA2A5, 0 }, { 0xA210, 0 }, { 0xC25F, 0 }, { 0xC262, 0 }, { 0xA2E5, 0 },
    };
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++)
        if (!fast_fixture_reg(f->p, fields[i][0], fields[i][1]))
            return false;
    for (uint32_t i = 0; i < pin->user_count; i++) {
        f->e.users[i] = pin->users[i];
        f->e.values[i] = i * 37;
        if (!fast_fixture_reg(f->p, 0x2C8C + i, f->e.values[i]))
            return false;
    }
    for (uint32_t i = 0; i < 2; i++) {
        f->wave[i] = (rl_fast_wave){ .valid = 127, .index = i, .s3 = i << 24, .exec_lo = 1,
                                     .vectors = f->vectors[i], .row_count = pin->row_count };
        for (uint32_t j = 0; j < pin->row_count; j++) {
            f->vectors[i][j].row = pin->rows[j];
            for (uint32_t lane = 0; lane < 64; lane++)
                f->vectors[i][j].value[lane] = 100 * j + 64 * i + lane;
        }
    }
    return true;
}

static const char *fast_try(fast_case *f, size_t count)
{
    const uint32_t body[] = { 1, 2 };
    rl_orbis_pm4_packet k = { .header = hdr(RL_PM4_DRAW_INDEX_AUTO, 2), .opcode = RL_PM4_DRAW_INDEX_AUTO,
                              .count = 2, .body = body };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 1, .initiator = 2,
                            .primitive = RL_ORBIS_PRIM_POINTS, .instances = 1 };
    return rl_orbis_fast_match(f->p, &k, &d, &f->e, f->pin, &f->offered, count, &f->out);
}

TEST(pm4_fast_point_identity)
{
    fast_case f = { 0 };
    CHECK(fast_start(&f, &fast_pin));
    CHECK(!fast_try(&f, 1));
    CHECK(f.out.candidate == &fast_pin && f.out.variant == &fast_pin.variants[1]);
    CHECK(f.out.wave[1] == &f.wave[1]);
    CHECK_EQ(f.out.launch.user[1], 37);
    unsigned char saved[sizeof f.out];
    memcpy(saved, &f.out, sizeof saved);
    CHECK(fast_try(&f, 0));
    CHECK(fast_try(&f, 2));
#define RL_FAST_CHANGE(field) do { \
        f.offered.field ^= 1; \
        CHECK(fast_try(&f, 1)); \
        f.offered = fast_pin; \
    } while (0)
    RL_FAST_CHANGE(version);
    RL_FAST_CHANGE(stage);
    RL_FAST_CHANGE(wave_size);
    RL_FAST_CHANGE(original.count);
    RL_FAST_CHANGE(es_lo);
    RL_FAST_CHANGE(es_hi);
    RL_FAST_CHANGE(rsrc1);
    RL_FAST_CHANGE(rsrc2);
    RL_FAST_CHANGE(out_config);
    RL_FAST_CHANGE(idx_format);
    RL_FAST_CHANGE(pos_format);
    RL_FAST_CHANGE(vs_out_cntl);
    RL_FAST_CHANGE(subgroup);
    RL_FAST_CHANGE(gs_instance);
    RL_FAST_CHANGE(user_count);
    RL_FAST_CHANGE(users[0]);
    RL_FAST_CHANGE(entry_count);
    RL_FAST_CHANGE(entry_users[0]);
    RL_FAST_CHANGE(omitted_count);
    RL_FAST_CHANGE(omitted_users[0]);
    RL_FAST_CHANGE(row_count);
    RL_FAST_CHANGE(ranges);
    RL_FAST_CHANGE(images);
    RL_FAST_CHANGE(image_capacity);
    RL_FAST_CHANGE(publication_abi);
    RL_FAST_CHANGE(link_key[8]);
    RL_FAST_CHANGE(link_extension[3]);
    RL_FAST_CHANGE(scratch_words);
    RL_FAST_CHANGE(publication_words);
    RL_FAST_CHANGE(math_abi);
    RL_FAST_CHANGE(math_set);
    RL_FAST_CHANGE(math_binding);
    RL_FAST_CHANGE(math_required);
    RL_FAST_CHANGE(nan_stop);
    RL_FAST_CHANGE(reader.count);
    for (uint32_t i = 0; i < 2; i++) {
        RL_FAST_CHANGE(variants[i].waves);
        RL_FAST_CHANGE(variants[i].compute.count);
        RL_FAST_CHANGE(variants[i].entry.version);
        RL_FAST_CHANGE(variants[i].entry.indices);
        RL_FAST_CHANGE(variants[i].entry.values);
        RL_FAST_CHANGE(variants[i].entry.vectors);
        RL_FAST_CHANGE(variants[i].entry.stride);
        RL_FAST_CHANGE(variants[i].entry.images);
        RL_FAST_CHANGE(variants[i].entry.ranges);
        RL_FAST_CHANGE(variants[i].entry.words);
        f.offered.variants[i].compute.data = NULL;
        CHECK(fast_try(&f, 1));
        f.offered.variants[i].compute = fast_pin.variants[1 - i].compute;
        CHECK(fast_try(&f, 1));
        f.offered = fast_pin;
    }
#undef RL_FAST_CHANGE
    f.offered.reader = fast_pin.variants[0].compute;
    CHECK(fast_try(&f, 1));
    f.offered = fast_pin;
    rl_fast_row rows[] = { fast_rows[0], fast_rows[1] };
    f.offered.rows = rows;
    rows[1].mask = 3;
    CHECK(fast_try(&f, 1));
    rows[1] = fast_rows[1];
    rows[1].reg++;
    CHECK(fast_try(&f, 1));
    f.offered = fast_pin;
    uint32_t changed[] = { fast_original[0], fast_original[1], fast_original[2] + 1 };
    f.offered.original.data = changed;
    CHECK(fast_try(&f, 1));
    f.offered = fast_pin;
    f.e.original.data = changed;
    const char *stop = fast_try(&f, 1);
    bool refused_suffix = stop && !strcmp(stop, "FAST program identity");
    CHECK(refused_suffix);
    changed[2]--;
    changed[0] = 0xBF800000;
    CHECK(fast_try(&f, 1));
    f.e.original = fast_pin.original;
    CHECK(!memcmp(saved, &f.out, sizeof saved));
    rl_orbis_pm4_free(f.p);
}

TEST(pm4_fast_point_evidence)
{
    fast_case f = { 0 };
    CHECK(fast_start(&f, &fast_pin));
    CHECK(!fast_try(&f, 1));
    unsigned char saved[sizeof f.out];
    memcpy(saved, &f.out, sizeof saved);
    rl_fast_evidence evidence = f.e;
    f.e.ordinary_hit = true;
    CHECK(!strcmp(fast_try(&f, 0), "FAST ordinary row wins"));
    f.e = evidence;
#define RL_FAST_MISS(field, value) do { \
        f.e.field = (value); \
        CHECK(fast_try(&f, 1)); \
        f.e = evidence; \
    } while (0)
    RL_FAST_MISS(no_system_debugger, false);
    RL_FAST_MISS(exports_enabled, false);
    RL_FAST_MISS(relocation_proved, false);
    RL_FAST_MISS(stage, 1);
    RL_FAST_MISS(es_lo, 20);
    RL_FAST_MISS(es_hi, 2);
    RL_FAST_MISS(original.count, 2);
    RL_FAST_MISS(user_count, 1);
    RL_FAST_MISS(users[0], 9);
    RL_FAST_MISS(values[1], 0);
    RL_FAST_MISS(groups, 0);
    RL_FAST_MISS(groups, 2);
    RL_FAST_MISS(waves, 0);
    RL_FAST_MISS(waves, 3);
    RL_FAST_MISS(waves, 1);
    RL_FAST_MISS(wave[0], NULL);
    RL_FAST_MISS(wave[1], NULL);
    RL_FAST_MISS(wave[1], &f.wave[0]);
#undef RL_FAST_MISS
    rl_fast_wave peer = f.wave[1];
    for (uint32_t i = 0; i < 7; i++) {
        f.wave[1].valid = 127 ^ (1u << i);
        CHECK(fast_try(&f, 1));
    }
    f.wave[1] = peer;
    f.wave[1].index = 0;
    CHECK(fast_try(&f, 1));
    f.wave[1] = peer;
    f.wave[1].s3 = 0;
    CHECK(fast_try(&f, 1));
    f.wave[1] = peer;
    f.wave[1].scc = 2;
    CHECK(fast_try(&f, 1));
    f.wave[1] = peer;
    f.wave[1].row_count--;
    CHECK(fast_try(&f, 1));
    f.wave[1] = peer;
    f.wave[1].vectors = NULL;
    const char *stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "FAST start vectors"));
    f.wave[1] = peer;
    f.vectors[1][0].row.mask >>= 1;
    CHECK(fast_try(&f, 1));
    f.vectors[1][0].row = fast_rows[0];
    f.vectors[0][1].row.reg++;
    CHECK(fast_try(&f, 1));
    f.vectors[0][1].row = fast_rows[1];
    const uint32_t controls[][2] = {
        { 0xA207, 1 }, { 0x2CC8, 20 }, { 0x2CC9, 2 }, { 0x2C8A, 1 }, { 0x2C8A, 1u << 22 },
        { 0x2C8A, 1u << 20 }, { 0x2C8A, 1u << 23 }, { 0x2C8B, 64 }, { 0x2C8B, 128 },
        { 0x2C8B, 1u << 16 }, { 0x2C8D, 1 }, { 0xA1B1, 1 }, { 0xA1C3, 1 },
    };
    for (size_t i = 0; i < sizeof controls / sizeof controls[0]; i++) {
        uint32_t reg = controls[i][0], old = rl_orbis_pm4_reg(f.p, reg);
        CHECK(fast_fixture_reg(f.p, reg, old ^ controls[i][1]));
        CHECK(fast_try(&f, 1));
        CHECK(fast_fixture_reg(f.p, reg, old));
    }
    f.p->written[RL_PM4_CONTEXT][0x207] = 0;
    CHECK(fast_try(&f, 1));
    CHECK(fast_fixture_reg(f.p, 0xA207, 0));
    f.p->written[RL_PM4_SH][0xC8] = 0;
    CHECK(fast_try(&f, 1));
    CHECK(fast_fixture_reg(f.p, 0x2CC8, f.e.es_lo));
    f.p->written[RL_PM4_SH][0xC9] = 0;
    CHECK(fast_try(&f, 1));
    CHECK(fast_fixture_reg(f.p, 0x2CC9, f.e.es_hi));
    CHECK(!memcmp(saved, &f.out, sizeof saved));
    f.e.waves = 1;
    f.e.wave[1] = NULL;
    CHECK(!fast_try(&f, 1));
    CHECK(f.out.variant == &fast_pin.variants[0] && !f.out.wave[1]);
    rl_orbis_pm4_free(f.p);
}

TEST(pm4_fast_geometry_itemsize)
{
    fast_case f = { 0 };
    CHECK(fast_start(&f, &fast_pin));
    CHECK(!fast_try(&f, 1));
    f.e.has_opaque_context = true;
    const char *stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "FAST opaque context unwritten"));
    CHECK(fast_fixture_reg(f.p, 0xA2AB, 0));
    stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "FAST unknown context effect"));
    f.e.opaque_context = 17;
    stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "FAST opaque context"));
    CHECK(fast_fixture_reg(f.p, 0xA2AB, 17));
    stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "FAST unknown context effect"));
    CHECK(fast_fixture_reg(f.p, 0xA2AB, 17 | (1u << 31)));
    stop = fast_try(&f, 1);
    CHECK(stop && !strcmp(stop, "FAST opaque context"));
    rl_orbis_pm4_free(f.p);
}
