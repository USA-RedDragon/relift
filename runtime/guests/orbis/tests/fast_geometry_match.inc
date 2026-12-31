/** @file fast_geometry_match.inc
 * @brief Included after test_orbis.c in the authored adapter gate only. */
#include "fast_geometry_match.h"
#include "fast_geometry_fixture.h"

static const uint32_t gm_code[] = {
    0xbefe0481, 0xbf850003, 0xd8340000, 0x00000500, 0xbf8cc07f, 0xbf8a0000, 0xbefe0400,
    0xd8d80000, 0x06000000, 0xbf8cc07f, 0xbf85001d, 0xbf860010, 0xbe8c0304, 0xbe8d0305,
    0xbe8e0306, 0xbe8f0307, 0xe8001000 | (22 << 19), 0x80030e01, 0xe0301004, 0x80030f01,
    0xbf8c3f71, 0x7e14030e, 0xbf8c3f70, 0x7e16030f, 0xf4000502, 0xfa000014, 0xbf8cc07f,
    0x7e180214, 0x887c0802, 0xbe820380, 0xbf900009, 0xbefe0309, 0xf8000941, 7, 0xbf8cff0f,
    0xbefe0400, 0xf80008cf, 0x0c060b0a, 0xf800020f, 0x0c060b0a, 0xbf810000, 0x12345678,
};

static const uint32_t gm_header[68] = {
    [0] = 0x34333231, 24, 184, [6] = 72, [8] = 120, [10] = 208, [16] = 272, sizeof gm_code,
    [22] = 0x07020014, 5, 0x1b1, 0, 0x1c3, 4, 0x207, 0, 0x1c2, 1, 0x2d3, 128, 0x2e4, 0,
    0x1ff, 128, 0xc8, 0, 0xc9, 0, 0x8a, 0x002c0007, 0x8b, 0x80018, 0x80, 7, [48] = 76, [59] = 1,
};

static bool gm_set(rl_orbis_pm4 *p, uint32_t reg, uint32_t value)
{
    rl_orbis_pm4_space space = reg >= 0xc000 ? RL_PM4_UCONFIG : reg >= 0xa000 ? RL_PM4_CONTEXT : RL_PM4_SH;
    return rl_orbis_pm4_set(p, space, reg, &value, 1);
}

static void gm_correspondence(bool invalidate)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p && rl_fast_writer_begin() && rl_fast_writer_attach(p));
    const uint32_t commands[] = { 0xc0036300, WORDS + 152, 0, 0x80000000, 2, 0xc0017600, 0xc9, 0 };
    CHECK(rl_orbis_write(DCB, commands, sizeof commands));
    const uint32_t fields[][2] = {
        { 0xc242, RL_ORBIS_PRIM_POINTS }, { 0xc24d, 1 }, { 0xa2d5, 0x82030 }, { 0xc25b, 0x201 },
        { 0xa291, 0x400801 }, { 0xa2d3, 128 }, { 0xa1ff, 128 }, { 0xa2ce, 128 }, { 0xa2e4, 0 },
        { 0xa29b, 2 }, { 0xa1c2, 1 }, { 0xa1c3, 4 }, { 0xa1b1, 0 }, { 0xa207, 0 },
        { 0x2c80, 7 }, { 0x2c8a, 0x002c0007 }, { 0x2c8b, 0x80018 }, { 0xc24a, 0 }, { 0xa102, 0 }, { 0xc25a, 0 },
        { 0xc24b, 0 }, { 0xa2a5, 0 }, { 0xa210, 0 }, { 0xc25f, 0 }, { 0xc262, 0 }, { 0xa2e5, 0 },
    };
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i)
        CHECK(gm_set(p, fields[i][0], fields[i][1]));
    for (uint32_t i = 0; i < 12; ++i)
        CHECK(gm_set(p, 0x2c8c + i, i + 20));
    CHECK(rl_orbis_write(WORDS, gm_header, sizeof gm_header));
    CHECK(rl_orbis_write(SHADER, gm_code, sizeof gm_code));
    uint32_t before[68], after[68], created[sizeof gm_code / 4], bound[sizeof gm_code / 4];
    CHECK(rl_orbis_read(WORDS, before, sizeof before));
    CHECK(rl_orbis_read(SHADER, created, sizeof created));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    rl_fast_creation receipt;
    CHECK(!rl_fast_writer_snapshot(p, &receipt));
    CHECK(rl_orbis_read(WORDS, after, sizeof after));
    CHECK(rl_orbis_read(SHADER, bound, sizeof bound));
    receipt.original = (rl_fast_words){ before, sizeof before / 4 };
    receipt.relocated = (rl_fast_words){ after, sizeof after / 4 };
    receipt.created = (rl_fast_words){ created, sizeof created / 4 };
    receipt.bound = (rl_fast_words){ bound, sizeof bound / 4 };
    uint32_t body[] = { 1, 2 };
    rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .header = 0xc0012d00,
                              .addr = DCB + 32, .count = 2, .body = body };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .addr = DCB + 32, .count = 1,
                            .initiator = 2, .instances = 1, .primitive = RL_ORBIS_PRIM_POINTS };
    rl_fast_vector vectors[2][256] = { 0 };
    rl_fast_wave waves[2] = { 0 };
    for (unsigned i = 0; i < 2; ++i) {
        waves[i] = (rl_fast_wave){ .valid = 127, .index = i, .s3 = i << 24, .scc = 1, .exec_lo = 1,
                                  .exec_hi = 2, .vcc_lo = 3, .vcc_hi = 4, .vectors = vectors[i],
                                  .row_count = gm_offer.candidate.row_count };
        for (unsigned j = 0; j < waves[i].row_count; ++j) {
            vectors[i][j].row = gm_offer.candidate.rows[j];
            for (unsigned lane = 0; lane < 64; ++lane)
                vectors[i][j].value[lane] = 100 * i + lane;
        }
    }
    rl_fast_geometry_input input = {
        .pin = &gm_build, .pins = 1, .offer = &gm_offer, .offers = 1, .creation = &receipt,
        .no_system_debugger = true, .exports_enabled = true, .groups = 1, .waves = 1, .wave = { waves },
        .user_count = 12, .users = { 10, 0, 1, 2, 4, 5, 6, 7, 11, 8, 12, 9 },
        .values = { 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31 },
    };
    rl_fast_match out;
    CHECK(!rl_fast_geometry_match(p, &k, &d, &input, &out));
    CHECK(out.candidate == &gm_build.candidate && out.variant == &gm_build.candidate.variants[0]);
    input.waves = 2;
    input.wave[1] = &waves[1];
    CHECK(!rl_fast_geometry_match(p, &k, &d, &input, &out));
    CHECK(out.variant == &gm_build.candidate.variants[1] && out.wave[1] == &waves[1]);
    if (invalidate) {
        unsigned char accepted[sizeof out];
        memcpy(accepted, &out, sizeof out);
        CHECK(rl_orbis_queue_label(SHADER, NULL, bound, sizeof bound[0]));
        uint32_t observed = 0;
        CHECK(rl_orbis_read(SHADER, &observed, sizeof observed));
        CHECK_EQ(observed, bound[0]);
        const char *stop = rl_fast_geometry_match(p, &k, &d, &input, &out);
        bool invalidation_refused = stop && !strcmp(stop, "FAST overwritten creation");
        CHECK(invalidation_refused);
        CHECK(!memcmp(accepted, &out, sizeof out));
        rl_fast_writer_reset();
        rl_orbis_pm4_free(p);
        return;
    }
    receipt.generation++;
    const char *why = rl_fast_geometry_match(p, &k, &d, &input, &out);
    bool stale_refused = why && !strcmp(why, "FAST stale geometry generation");
    CHECK(stale_refused);
    receipt.generation--;
    unsigned char saved[sizeof out];
    memcpy(saved, &out, sizeof out);
#define GM_REFUSE(reason) do { \
        why = rl_fast_geometry_match(p, &k, &d, &input, &out); \
        CHECK(why && !strcmp(why, reason)); \
        CHECK(!memcmp(saved, &out, sizeof out)); \
    } while (0)
#define GM_FLIP(field, reason) do { \
        (field) ^= 1u; \
        GM_REFUSE(reason); \
        (field) ^= 1u; \
    } while (0)
    p->profile = NULL;
    GM_REFUSE("FAST geometry register storage");
    rl_orbis_pm4_profile alternate = rl_orbis_pm4_gfx10;
    p->profile = &alternate;
    for (unsigned i = RL_PM4_SH; i <= RL_PM4_CONTEXT; ++i) {
        alternate.ranges[i].count = 1;
        GM_REFUSE("FAST geometry register storage");
        alternate.ranges[i] = rl_orbis_pm4_gfx10.ranges[i];
    }
    p->profile = &rl_orbis_pm4_gfx10;
    for (unsigned i = RL_PM4_SH; i <= RL_PM4_UCONFIG; ++i) {
        uint32_t *regs = p->regs[i];
        p->regs[i] = NULL;
        GM_REFUSE("FAST geometry register storage");
        p->regs[i] = regs;
        uint8_t *written = p->written[i];
        p->written[i] = NULL;
        GM_REFUSE("FAST geometry register storage");
        p->written[i] = written;
    }
    const uint32_t short_header[] = { 0x34333231 };
    receipt.relocated = (rl_fast_words){ short_header, 1 };
    GM_REFUSE("FAST short relocated geometry");
    receipt.relocated = (rl_fast_words){ after, sizeof after / 4 };
    uint32_t shared[2 * (sizeof gm_code / 4) - 1] = { 0 };
    receipt.created.data = shared;
    receipt.bound.data = shared + receipt.created.count - 1;
    GM_REFUSE("FAST geometry snapshot alias");
    receipt.created.data = created;
    receipt.bound.data = bound;
#define GM_SHORT(field, reason) do { \
        --(field); \
        GM_REFUSE(reason); \
        ++(field); \
    } while (0)
    GM_FLIP(receipt.owners, "FAST geometry owner mismatch");
    GM_FLIP(receipt.base, "FAST geometry owner mismatch");
    GM_FLIP(receipt.code, "FAST geometry owner mismatch");
    for (unsigned i = 0; i < 2; ++i) {
        GM_FLIP(receipt.writer[i].generation, "FAST geometry writer mismatch");
        GM_FLIP(receipt.writer[i].source, "FAST geometry writer mismatch");
    }
    GM_SHORT(receipt.original.count, "FAST geometry creation");
    GM_SHORT(receipt.relocated.count, "FAST geometry creation");
    GM_SHORT(receipt.created.count, "FAST created geometry bytes");
    GM_SHORT(receipt.bound.count, "FAST bound geometry bytes");
    for (size_t i = 0; i < receipt.original.count; ++i) {
        GM_FLIP(before[i], "FAST geometry creation");
        GM_FLIP(after[i], "FAST geometry relocation");
    }
    for (size_t i = 0; i < receipt.created.count; ++i) {
        GM_FLIP(created[i], "FAST created geometry bytes");
        GM_FLIP(bound[i], "FAST bound geometry bytes");
    }
    receipt.bound.data = receipt.created.data;
    GM_REFUSE("FAST geometry snapshot alias");
    receipt.bound.data = bound;
    input.pin = NULL;
    GM_REFUSE("FAST missing geometry evidence");
    rl_fast_geometry_pin duplicates[] = { gm_build, gm_build };
    input.pin = duplicates;
    input.pins = 2;
    GM_REFUSE("FAST ambiguous geometry evidence");
    input.ordinary_hit = true;
    GM_REFUSE("FAST ordinary row wins");
    input.ordinary_hit = false;
    input.pin = &gm_build;
    input.pins = 1;
    input.offer = duplicates;
    input.offers = 2;
    GM_REFUSE("FAST ambiguous geometry evidence");
    input.offers = 1;
    GM_REFUSE("FAST geometry self comparison");
    input.offer = &gm_second_offer;
    CHECK(gm_build.reachable.count == gm_second.reachable.count);
    CHECK(!memcmp(gm_build.reachable.data, gm_second.reachable.data, gm_build.reachable.count * 4));
    CHECK(gm_build.reachable.count + 1 == receipt.created.count);
    GM_REFUSE("FAST catalog program");
    input.pin = &gm_second;
    GM_REFUSE("FAST created geometry bytes");
    input.pin = &gm_build;
    rl_fast_geometry_pin offer = gm_offer;
    input.offer = &offer;
    rl_fast_geometry_pin overlapping = gm_build;
    overlapping.candidate.original.data = shared;
    offer.candidate.original.data = shared + receipt.created.count - 1;
    input.pin = &overlapping;
    GM_REFUSE("FAST geometry self comparison");
    input.pin = &gm_build;
    offer = gm_offer;
    GM_FLIP(offer.adapter, "FAST geometry adapter");
    GM_FLIP(offer.contract, "FAST geometry obligations");
    GM_FLIP(offer.groups, "FAST geometry start contract");
    GM_FLIP(offer.start_valid, "FAST geometry start contract");
    GM_SHORT(offer.header.count, "FAST geometry header identity");
    GM_SHORT(offer.reachable.count, "FAST geometry reachable identity");
    rl_fast_candidate *row = &offer.candidate;
    GM_FLIP(row->version, "FAST catalog domain");
    GM_FLIP(row->stage, "FAST catalog domain");
    GM_FLIP(row->wave_size, "FAST catalog domain");
    GM_SHORT(row->original.count, "FAST catalog program");
#define GM_CONTROL(field) GM_FLIP(row->field, "FAST catalog controls")
    GM_CONTROL(es_lo);
    GM_CONTROL(es_hi);
    GM_CONTROL(rsrc1);
    GM_CONTROL(rsrc2);
    GM_CONTROL(out_config);
    GM_CONTROL(idx_format);
    GM_CONTROL(pos_format);
    GM_CONTROL(vs_out_cntl);
    GM_CONTROL(subgroup);
    GM_CONTROL(gs_instance);
#undef GM_CONTROL
    GM_FLIP(row->user_count, "FAST catalog placement");
    GM_FLIP(row->entry_count, "FAST geometry inactive fields");
    GM_FLIP(row->omitted_count, "FAST geometry inactive fields");
    GM_FLIP(row->users[0], "FAST catalog placement");
    GM_FLIP(row->entry_users[0], "FAST catalog placement");
    GM_FLIP(row->omitted_users[0], "FAST catalog placement");
    GM_FLIP(row->users[31], "FAST geometry inactive fields");
    GM_SHORT(row->row_count, "FAST catalog rows");
    rl_fast_row lanes[256];
    memcpy(lanes, row->rows, row->row_count * sizeof *lanes);
    row->rows = lanes;
    GM_FLIP(lanes[0].reg, "FAST catalog lanes");
    GM_FLIP(lanes[0].mask, "FAST catalog lanes");
    GM_FLIP(row->ranges, "FAST catalog tables");
    GM_FLIP(row->images, "FAST catalog tables");
    GM_FLIP(row->image_capacity, "FAST catalog tables");
    GM_FLIP(row->publication_abi, "FAST geometry inactive fields");
    GM_FLIP(row->link_key[0], "FAST geometry inactive fields");
    for (unsigned i = 1; i < 9; ++i)
        GM_FLIP(row->link_key[i], "FAST catalog links");
    for (unsigned i = 0; i < 4; ++i)
        GM_FLIP(row->link_extension[i], "FAST geometry inactive fields");
    GM_FLIP(row->scratch_words, "FAST catalog links");
    GM_FLIP(row->publication_words, "FAST catalog links");
    GM_FLIP(row->math_abi, "FAST catalog arithmetic");
    GM_FLIP(row->math_set, "FAST catalog arithmetic");
    GM_FLIP(row->math_binding, "FAST catalog arithmetic");
    row->math_required = !row->math_required;
    GM_REFUSE("FAST catalog arithmetic");
    row->math_required = !row->math_required;
    row->nan_stop = !row->nan_stop;
    GM_REFUSE("FAST catalog arithmetic");
    row->nan_stop = !row->nan_stop;
    GM_SHORT(row->reader.count, "FAST catalog reader");
    for (unsigned i = 0; i < 2; ++i) {
#define GM_VARIANT(field) GM_FLIP(row->variants[i].field, "FAST catalog variant")
        GM_SHORT(row->variants[i].compute.count, "FAST catalog variant");
        GM_VARIANT(waves);
        GM_VARIANT(entry.version);
        GM_VARIANT(entry.indices);
        GM_VARIANT(entry.values);
        GM_VARIANT(entry.vectors);
        GM_VARIANT(entry.stride);
        GM_VARIANT(entry.images);
        GM_VARIANT(entry.ranges);
        GM_VARIANT(entry.words);
#undef GM_VARIANT
    }
    const struct { rl_fast_words *span; const char *reason; } spans[] = {
        { &offer.header, "FAST geometry header identity" }, { &offer.reachable, "FAST geometry reachable identity" },
        { &row->original, "FAST catalog program" }, { &row->reader, "FAST catalog reader" },
        { &row->variants[0].compute, "FAST catalog variant" }, { &row->variants[1].compute, "FAST catalog variant" },
    };
    for (size_t i = 0; i < sizeof spans / sizeof spans[0]; ++i) {
        rl_fast_words *span = spans[i].span;
        const uint32_t *old = span->data;
        uint32_t *copy = malloc(span->count * sizeof *copy);
        CHECK(copy);
        memcpy(copy, old, span->count * sizeof *copy);
        span->data = copy;
        GM_FLIP(copy[span->count - 1], spans[i].reason);
        span->data = old;
        free(copy);
    }
    row->reader = gm_build.candidate.reader;
    GM_REFUSE("FAST geometry self comparison");
    input.offer = &gm_offer;
    input.no_system_debugger = false;
    GM_REFUSE("FAST debug environment");
    input.no_system_debugger = true;
    input.exports_enabled = false;
    GM_REFUSE("FAST debug environment");
    input.exports_enabled = true;
    GM_FLIP(input.user_count, "FAST user count");
    GM_FLIP(input.users[0], "FAST user placement or value");
    GM_FLIP(input.values[0], "FAST user placement or value");
    GM_FLIP(input.groups, "FAST wave membership");
    GM_FLIP(input.waves, "FAST wave membership");
    GM_FLIP(waves[1].index, "FAST wave membership");
    waves[1].s3 = 0;
    GM_REFUSE("FAST wave membership");
    waves[1].s3 = 1u << 24;
    GM_FLIP(waves[1].valid, "FAST start scalars");
    waves[1].scc = 2;
    GM_REFUSE("FAST start scalars");
    waves[1].scc = 1;
    GM_FLIP(waves[1].row_count, "FAST start vectors");
    GM_FLIP(vectors[1][0].row.mask, "FAST start vectors");
    GM_FLIP(vectors[1][0].row.reg, "FAST start vectors");
    GM_FLIP(k.header, "direct DRAW_INDEX_AUTO required");
    GM_FLIP(d.addr, "direct DRAW_INDEX_AUTO required");
    GM_FLIP(body[0], "DRAW_INDEX_AUTO count mismatch");
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        CHECK(gm_set(p, fields[i][0], fields[i][1] ^ 1u));
        CHECK(rl_fast_geometry_match(p, &k, &d, &input, &out));
        CHECK(gm_set(p, fields[i][0], fields[i][1]));
    }
    GM_FLIP(p->written[RL_PM4_CONTEXT][0x1ff], "FAST geometry effective context");
    GM_FLIP(p->written[RL_PM4_SH][0x80], "FAST geometry effective SH");
    GM_FLIP(p->written[RL_PM4_CONTEXT][0x207], "FAST geometry effective context");
    GM_FLIP(p->written[RL_PM4_SH][0xc8], "FAST geometry effective SH");
    GM_FLIP(p->written[RL_PM4_SH][0xc9], "FAST geometry effective SH");
    CHECK(rl_orbis_pm4_run(p, DCB + 20, 3));
    GM_REFUSE("FAST inline program writer");
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    CHECK(!rl_fast_geometry_match(p, &k, &d, &input, &out));
    memcpy(saved, &out, sizeof out);
    uint8_t tail = ((uint8_t *)bound)[sizeof bound - 1] ^ 1;
    CHECK(rl_orbis_write(SHADER + sizeof bound - 1, &tail, 1));
    CHECK(rl_orbis_read(SHADER, bound, sizeof bound));
    GM_REFUSE("FAST overwritten creation");
    rl_fast_writer_reset();
    CHECK(rl_fast_writer_begin() && rl_fast_writer_attach(p));
    CHECK(rl_orbis_write(WORDS, gm_header, sizeof gm_header));
    CHECK(rl_orbis_read(WORDS, before, sizeof before));
    CHECK(rl_orbis_read(SHADER, created, sizeof created));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
    CHECK(rl_orbis_pm4_run(p, DCB, 5));
    GM_REFUSE("FAST stale geometry generation");
    CHECK(!rl_fast_writer_snapshot(p, &receipt));
    CHECK(rl_orbis_read(WORDS, after, sizeof after));
    CHECK(rl_orbis_read(SHADER, bound, sizeof bound));
    receipt.original = (rl_fast_words){ before, sizeof before / 4 };
    receipt.relocated = (rl_fast_words){ after, sizeof after / 4 };
    receipt.created = (rl_fast_words){ created, sizeof created / 4 };
    receipt.bound = (rl_fast_words){ bound, sizeof bound / 4 };
    GM_REFUSE("FAST created geometry bytes");
    input.pin = &gm_second;
    input.offer = &gm_second_offer;
    CHECK(!rl_fast_geometry_match(p, &k, &d, &input, &out));
    CHECK(out.candidate == &gm_second.candidate);
#undef GM_SHORT
#undef GM_FLIP
#undef GM_REFUSE
    rl_fast_writer_reset();
    rl_orbis_pm4_free(p);
}

TEST(orbis_fast_geometry_correspondence)
{
    gm_correspondence(false);
}

TEST(orbis_fast_geometry_notice)
{
    gm_correspondence(true);
}
