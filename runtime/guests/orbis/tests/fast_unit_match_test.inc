/** @file fast_unit_match_test.inc
 * @brief Include after test_orbis.c with the two generated unit records. */
#include "fast_unit_match.h"
#include "unit.inc"

static const uint32_t um_commands[] = {
    0xc0036300, WORDS + 220, 0, 0x80000000, 4,
    0xc0039f00, WORDS + 96, 0, 0x80000000, 6,
    0xc0097600, 0x8c, 7, 0, 3, 0, 0, 0, 0, 4096, 1,
    0xc0026900, 0x81, 0x80000000, 0x40004000,
    0xc0016900, 0x2d5, 0x82030, 0xc0016900, 0x291, 0x400803,
    0xc0016900, 0x1ff, 3, 0xc0016900, 0x2ce, 3, 0xc0016900, 0x29b, 2,
    0xc0016900, 0x102, 0, 0xc0016900, 0x2a5, 0, 0xc0016900, 0x210, 0, 0xc0016900, 0x2e5, 0,
    0xc0017900, 0x242, 4, 0xc0017900, 0x24d, 1, 0xc0027900, 0x25a, 0, 0x601,
    0xc0027900, 0x24a, 0, 0, 0xc0017900, 0x25f, 0, 0xc0017900, 0x262, 0,
    0xc0012d00, 3, 2,
};

enum { UM_DCB = DATA + RL_ORBIS_PAGE, UM_WORDS = sizeof um_commands / sizeof *um_commands };

typedef struct {
    rl_fast_unit_input input;
    rl_fast_unit_match out;
    rl_fast_creation creation;
    rl_fast_unit_pin offer;
    rl_fast_unit_start sealed, start;
    uint32_t before[63], created[24], after[2][63], code[2][24], stream[2][UM_WORDS];
    rl_orbis_pm4 *prefix, *draw;
    rl_orbis_pm4_packet packet;
    rl_orbis_pm4_draw prepared;
    uint32_t body[2];
    unsigned calls;
    const char *stop;
} um_case;

/** @brief Exact, one worker, from fast_aot_body/budgets.rs. */
static void um_entry(rl_fast_unit_start *s, const rl_fast_candidate *c)
{
    *s = (rl_fast_unit_start){ .user_count = 9, .users = { 0, 1, 2, 4, 5, 6, 7, 8, 9 },
        .values = { 7, 0, 3, 0, 0, 0, 0, 4096, 1 }, .valid = 127, .index = 0, .s3 = 0,
        .exec_lo = 0, .exec_hi = 0, .scc = 0, .vcc_lo = 0, .vcc_hi = 0, .row_count = 5 };
    const uint32_t pos[4][4] = {
        { 0xbf800000, 0, 0xbf800000, 0 }, { 0xbf800000, 0xbf800000, 0x3f800000, 0x3f800000 },
        { 0x3e800000, 0x3e800000, 0x3e800000, 0x3e800000 }, { 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000 },
    };
    for (unsigned i = 0; i < 5; ++i) {
        s->vectors[i].row = (rl_fast_row){ i == 4 ? 7 : i, c->rows[i].mask };
        for (unsigned j = 0; j < 64; ++j)
            s->vectors[i].value[j] = i == 4 ? (1u << 10 | 2u << 20) : j < 4 ? pos[i][j] : 0xdec0adde;
    }
}

static bool um_capture(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    um_case *f = user;
    if (k->count != 2 || !k->body || ++f->calls != 1 ||
        !rl_orbis_read(WORDS, f->after[1], sizeof f->after[1]) ||
        !rl_orbis_read(SHADER, f->code[1], f->creation.bound.count * 4) ||
        !rl_orbis_read(UM_DCB, f->stream[1], sizeof f->stream[1]))
        return false;
    f->input.prepared.mapping = __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE);
    f->stop = rl_orbis_fast_unit_match(p, k, d, &f->input, &f->out);
    f->packet = *k;
    f->prepared = *d;
    memcpy(f->body, k->body, sizeof f->body);
    f->packet.body = f->body;
    return true;
}

static bool um_prepare(um_case *f, const rl_fast_unit_pin *build, const rl_fast_unit_pin *offer,
                       const uint32_t commands[UM_WORDS], size_t words, unsigned rows, bool split)
{
    if (split) {
        f->prefix = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
        f->draw = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ .user = f, .draw = um_capture });
    }
    if (!g_c || (split && (!f->prefix || !f->draw)) || build->header.count != 63 || build->candidate.original.count != words ||
        words > 24 || build->candidate.row_count != rows || offer->candidate.row_count != rows ||
        rl_orbis_map_fixed(UM_DCB, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) ||
        !rl_fast_writer_begin() || (split && !rl_fast_writer_attach(f->prefix)) ||
        !rl_orbis_write(UM_DCB, commands, sizeof um_commands) ||
        !rl_orbis_write(WORDS, build->header.data, sizeof f->before) ||
        !rl_orbis_write(SHADER, build->candidate.original.data, words * 4) ||
        !rl_orbis_read(WORDS, f->before, sizeof f->before) || !rl_orbis_read(SHADER, f->created, words * 4) ||
        H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER))
        return false;
    uint64_t map = __atomic_load_n(&rl_orbis_vm()->map_gen, __ATOMIC_ACQUIRE);
    if (!rl_orbis_read(UM_DCB, f->stream[0], sizeof f->stream[0]) ||
        (split && (!rl_orbis_pm4_run(f->prefix, UM_DCB, UM_WORDS - 3) || rl_fast_writer_snapshot(f->prefix, &f->creation))) ||
        !rl_orbis_read(WORDS, f->after[0], sizeof f->after[0]) ||
        !rl_orbis_read(SHADER, f->code[0], words * 4))
        return false;
    f->creation.original = (rl_fast_words){ f->before, 63 };
    f->creation.created = (rl_fast_words){ f->created, words };
    f->creation.relocated = (rl_fast_words){ f->after[0], 63 };
    f->creation.bound = (rl_fast_words){ f->code[0], words };
    f->offer = *offer;
    um_entry(&f->sealed, &build->candidate);
    um_entry(&f->start, &offer->candidate);
    f->input = (rl_fast_unit_input){
        .no_system_debugger = true, .exports_enabled = true, .pin = build, .pins = 1,
        .offer = &f->offer, .offers = 1, .history = f->prefix, .creation = &f->creation,
        .prefix = { map, UM_DCB, { f->stream[0], UM_WORDS } }, .prepared = { 0, UM_DCB, { f->stream[1], UM_WORDS } },
        .relocated = { f->after[1], 63 }, .bound = { f->code[1], words }, .sealed = &f->sealed, .start = &f->start,
        .group = { .contract = 2, .groups = 1, .waves = 1, .wave_size = 64, .primitives = 1,
                   .vertex_lane = { 0, 1, 2 }, .indices = { 0, 1, 2 }, .declared = { 3, 1 }, .reserved = { 3, 1 } },
    };
    return true;
}

static bool um_setup(um_case *f, bool split)
{
    return um_prepare(f, &unit_build, &unit_offer, um_commands, 12, 5, split);
}

static bool um_prefix_booted(um_case *f)
{
    return um_setup(f, true);
}

static bool um_prefix(um_case *f)
{
    g_c = boot_profile(NULL, true);
    return um_prefix_booted(f);
}

static bool um_replay(um_case *f)
{
    return rl_orbis_pm4_run(f->draw, UM_DCB, UM_WORDS) && f->calls == 1;
}

static bool um_begin(um_case *f)
{
    return um_prefix(f) && um_replay(f);
}

static const char *um_retry(um_case *f)
{
    return rl_orbis_fast_unit_match(f->draw, &f->packet, &f->prepared, &f->input, &f->out);
}

static void um_end(um_case *f)
{
    rl_fast_writer_reset();
    rl_orbis_pm4_free(f->draw);
    rl_orbis_pm4_free(f->prefix);
}

#define UM_BEGIN() \
    um_case f = { 0 }; \
    CHECK(um_begin(&f)); \
    if (f.stop) fprintf(stderr, "unit fixture: %s\n", f.stop); \
    CHECK(!f.stop); \
    unsigned char saved[sizeof f.out]; \
    memcpy(saved, &f.out, sizeof saved)
#define UM_REFUSE(reason) do { \
        const char *why = um_retry(&f); \
        if (!why || strcmp(why, reason)) fprintf(stderr, "expected %s, got %s\n", reason, why ? why : "success"); \
        CHECK(why && !strcmp(why, reason)); \
        CHECK(!memcmp(saved, &f.out, sizeof saved)); \
    } while (0)
#define UM_FLIP(field, reason) do { \
        (field) ^= 1u; \
        UM_REFUSE(reason); \
        (field) ^= 1u; \
    } while (0)
#define UM_SHORT(field, reason) do { \
        --(field); \
        UM_REFUSE(reason); \
        ++(field); \
    } while (0)

TEST(orbis_fast_unit_entry)
{
    UM_BEGIN();
    CHECK(f.out.open == RL_FAST_UNIT_SEPARATE_OBSERVATIONS && f.out.pin == &unit_build);
    CHECK(f.out.variant == &unit_build.candidate.variants[0] && f.out.snapshot.launch.count == 3);
    CHECK(!rl_fast_unit_shape(&f.out.snapshot.group) && !rl_fast_unit_bounds(&f.out.snapshot));
    CHECK(f.out.start.valid == 127 && f.out.start.row_count == 5 && f.out.start.user_count == 9);
    f.start.vectors[4].value[63] ^= 1u;
    const char *failure = um_retry(&f);
    bool checked_last_lane = failure && !strcmp(failure, "unit start lane value");
    CHECK(checked_last_lane);
    f.start.vectors[4].value[63] ^= 1u;
    UM_FLIP(f.input.group.contract, "unit contract");
    UM_FLIP(f.input.group.groups, "unit group count");
    UM_FLIP(f.input.group.waves, "unit wave count");
    UM_FLIP(f.input.group.wave_size, "unit Wave64");
    UM_FLIP(f.input.group.primitives, "unit primitive count");
    UM_FLIP(f.input.group.reuse, "unit reuse");
    UM_FLIP(f.input.group.primitive_lane, "unit primitive lane");
    for (unsigned i = 0; i < 3; ++i) {
        UM_FLIP(f.input.group.vertex_lane[i], "unit vertex lane");
        UM_FLIP(f.input.group.indices[i], "unit index order");
    }
    UM_FLIP(f.input.group.declared[0], "unit declared vertices");
    UM_FLIP(f.input.group.declared[1], "unit declared primitives");
    UM_FLIP(f.input.group.reserved[0], "unit reserved vertices");
    UM_FLIP(f.input.group.reserved[1], "unit reserved primitives");
    f.input.no_system_debugger = false;
    UM_REFUSE("unit debugger");
    f.input.no_system_debugger = true;
    f.input.exports_enabled = false;
    UM_REFUSE("unit exports");
    f.input.exports_enabled = true;
    f.input.start = &f.sealed;
    UM_REFUSE("unit storage alias");
    f.input.start = &f.start;
    for (unsigned pass = 0; pass < 2; ++pass) {
        rl_fast_unit_start *s = pass ? &f.start : &f.sealed;
#define UM_SCALAR(field) UM_FLIP(s->field, "unit start " #field)
        UM_SCALAR(user_count);
        UM_SCALAR(valid);
        UM_SCALAR(index);
        UM_SCALAR(s3);
        UM_SCALAR(exec_lo);
        UM_SCALAR(exec_hi);
        UM_SCALAR(scc);
        UM_SCALAR(vcc_lo);
        UM_SCALAR(vcc_hi);
        UM_SCALAR(row_count);
#undef UM_SCALAR
        for (unsigned i = 0; i < 9; ++i) {
            UM_FLIP(s->users[i], "unit start user register");
            UM_FLIP(s->values[i], "unit start user value");
            CHECK(f.out.start.users[i] == s->users[i] && f.out.start.values[i] == s->values[i]);
        }
        for (unsigned i = 0; i < 5; ++i) {
            UM_FLIP(s->vectors[i].row.reg, "unit start vector register");
            UM_FLIP(s->vectors[i].row.mask, "unit start vector mask");
            for (unsigned j = 0; j < 64; ++j) {
                UM_FLIP(s->vectors[i].value[j], "unit start lane value");
                CHECK(f.out.start.vectors[i].value[j] == s->vectors[i].value[j]);
            }
        }
    }
    f.start.vectors[4].value[0] = f.sealed.vectors[4].value[0] = 1;
    UM_REFUSE("unit start index order");
    um_end(&f);
}
TEST(orbis_fast_unit_remap)
{
    um_case f = { 0 };
    CHECK(um_prefix(&f));
    rl_orbis_release(UM_DCB, RL_ORBIS_PAGE);
    CHECK_EQ(rl_orbis_map_fixed(UM_DCB, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK(rl_orbis_write(UM_DCB, um_commands, sizeof um_commands));
    CHECK(um_replay(&f));
    CHECK(f.input.prefix.mapping != f.input.prepared.mapping);
    CHECK(f.stop && !strcmp(f.stop, "FAST overwritten command"));
    CHECK(!memcmp(f.stream[0], f.stream[1], sizeof um_commands));
    um_end(&f);
}

TEST(orbis_fast_unit_reordered)
{
    um_case f = { 0 };
    CHECK(um_prefix(&f));
    const uint32_t swapped[] = { 0xc0017900, 0x262, 0, 0xc0017900, 0x25f, 0 };
    CHECK(rl_orbis_write(UM_DCB + (UM_WORDS - 9) * 4, swapped, sizeof swapped));
    CHECK(um_replay(&f));
    CHECK(!memcmp(f.stream[1] + UM_WORDS - 9, swapped, sizeof swapped));
    CHECK(memcmp(f.stream[0], f.stream[1], sizeof um_commands));
    CHECK(f.stop && !strcmp(f.stop, "FAST overwritten command"));
    um_end(&f);
}

TEST(orbis_fast_unit_observations)
{
    UM_BEGIN();
    rl_fast_creation *c = &f.creation;
    f.input.ordinary_hit = true;
    UM_REFUSE("FAST ordinary row wins");
    f.input.ordinary_hit = false;
    f.input.pins = 2;
    UM_REFUSE("unit pin count");
    f.input.pins = 1;
    f.input.offers = 2;
    UM_REFUSE("unit offer count");
    f.input.offers = 1;
    f.input.history = f.draw;
    UM_REFUSE("unit separate observations");
    f.input.history = f.prefix;
    UM_FLIP(f.input.prepared.mapping, "unit mapping generation");
    UM_FLIP(f.input.prepared.address, "unit command address");
    UM_SHORT(f.input.prepared.commands.count, "unit command bytes");
    UM_SHORT(f.input.relocated.count, "unit relocated bytes");
    UM_SHORT(f.input.bound.count, "unit bound bytes");
    for (unsigned i = 0; i < UM_WORDS; ++i)
        UM_FLIP(f.stream[1][i], "unit command bytes");
    for (unsigned i = 0; i < 63; ++i) {
        UM_FLIP(f.after[1][i], "unit relocated bytes");
        UM_FLIP(f.before[i], "FAST geometry creation");
    }
    for (unsigned i = 0; i < 12; ++i) {
        UM_FLIP(f.code[1][i], "unit bound bytes");
        UM_FLIP(f.created[i], "FAST created geometry bytes");
    }
    UM_FLIP(c->generation, "unit creation generation");
    UM_FLIP(c->owners, "unit creation owners");
    UM_FLIP(c->base, "unit header address");
    UM_FLIP(c->code, "unit program address");
    for (unsigned i = 0; i < 2; ++i) {
        UM_FLIP(c->writer[i].generation, "unit writer generation");
        UM_FLIP(c->writer[i].source, "unit writer source");
        UM_FLIP(f.prefix->fast_writer.word[i].command, "unit writer command");
    }
    UM_FLIP(f.prefix->packets, "unit prefix packets");
    UM_FLIP(f.draw->packets, "unit prepared packets");
    UM_FLIP(f.body[0], "unit count");
    UM_FLIP(f.body[1], "unit initiator");
    UM_FLIP(f.prepared.count, "unit count");
    UM_FLIP(f.packet.addr, "unit AUTO packet");
    for (unsigned s = RL_PM4_SH; s <= RL_PM4_UCONFIG; ++s) {
        for (unsigned i = 0; i < f.prefix->profile->ranges[s].count; ++i) {
            if (f.prefix->written[s][i]) {
                UM_FLIP(f.prefix->written[s][i], "unit written masks");
                UM_FLIP(f.prefix->regs[s][i], "unit register values");
            }
        }
    }
    f.input.prepared.commands = f.input.prefix.commands;
    UM_REFUSE("unit storage alias");
    f.input.prepared.commands.data = f.stream[1];
    f.input.bound.data = c->bound.data;
    UM_REFUSE("unit storage alias");
    f.input.bound.data = f.code[1];
    f.after[0][62] ^= 1u;
    f.after[1][62] ^= 1u;
    UM_REFUSE("FAST geometry relocation");
    f.after[0][62] ^= 1u;
    f.after[1][62] ^= 1u;
    f.code[0][11] ^= 1u;
    f.code[1][11] ^= 1u;
    UM_REFUSE("FAST bound geometry bytes");
    f.code[0][11] ^= 1u;
    f.code[1][11] ^= 1u;
    CHECK(!um_retry(&f));
    memcpy(saved, &f.out, sizeof saved);
    CHECK(rl_orbis_write(SHADER, f.created, f.creation.created.count * 4));
    UM_REFUSE("FAST overwritten creation");
    rl_fast_writer_reset();
    CHECK(rl_fast_writer_begin() && rl_fast_writer_attach(f.prefix));
    CHECK(rl_orbis_write(WORDS, f.before, sizeof f.before));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
    CHECK(rl_orbis_pm4_run(f.prefix, UM_DCB, UM_WORDS - 3));
    UM_REFUSE("unit creation generation");
    um_end(&f);
}

TEST(orbis_fast_unit_pin)
{
    UM_BEGIN();
    rl_fast_unit_pin *b = &f.offer;
    rl_fast_candidate *a = &b->candidate;
    f.input.offer = &unit_build;
    UM_REFUSE("unit storage alias");
    f.input.offer = b;
    UM_FLIP(b->adapter, "unit pin adapter");
    b->contract = 1;
    UM_REFUSE("unit pin contract");
    b->contract = 2;
    UM_FLIP(b->groups, "unit pin groups");
    UM_FLIP(b->start_valid, "unit pin start_valid");
#define UM_PIN(field) UM_FLIP(a->field, "unit pin " #field)
    UM_PIN(version);
    UM_PIN(stage);
    UM_PIN(wave_size);
    UM_PIN(es_lo);
    UM_PIN(es_hi);
    UM_PIN(rsrc1);
    UM_PIN(rsrc2);
    UM_PIN(out_config);
    UM_PIN(idx_format);
    UM_PIN(pos_format);
    UM_PIN(vs_out_cntl);
    UM_PIN(subgroup);
    UM_PIN(gs_instance);
    UM_PIN(user_count);
    UM_PIN(entry_count);
    UM_PIN(omitted_count);
    UM_PIN(row_count);
    UM_PIN(ranges);
    UM_PIN(images);
    UM_PIN(image_capacity);
    UM_PIN(publication_abi);
    UM_PIN(scratch_words);
    UM_PIN(publication_words);
    UM_PIN(math_abi);
    UM_PIN(math_set);
    UM_PIN(math_binding);
#undef UM_PIN
    a->math_required = true;
    UM_REFUSE("unit pin math_required");
    a->math_required = false;
    a->nan_stop = !a->nan_stop;
    UM_REFUSE("unit pin nan_stop");
    a->nan_stop = !a->nan_stop;
    for (unsigned i = 0; i < 32; ++i) {
        UM_FLIP(a->users[i], "unit pin users");
        UM_FLIP(a->entry_users[i], "unit pin entry_users");
        UM_FLIP(a->omitted_users[i], "unit pin omitted_users");
    }
    for (unsigned i = 0; i < 9; ++i)
        UM_FLIP(a->link_key[i], "unit pin link_key");
    for (unsigned i = 0; i < 4; ++i)
        UM_FLIP(a->link_extension[i], "unit pin link_extension");
    rl_fast_row rows[5];
    memcpy(rows, a->rows, sizeof rows);
    a->rows = rows;
    for (unsigned i = 0; i < 5; ++i) {
        UM_FLIP(rows[i].reg, "unit pin row register");
        UM_FLIP(rows[i].mask, "unit pin row mask");
    }
    for (unsigned i = 0; i < 2; ++i) {
        UM_FLIP(b->slots[i].declared[0], "unit pin declared vertices");
        UM_FLIP(b->slots[i].declared[1], "unit pin declared primitives");
        UM_FLIP(b->slots[i].reserved[0], "unit pin reserved vertices");
        UM_FLIP(b->slots[i].reserved[1], "unit pin reserved primitives");
        UM_FLIP(a->variants[i].waves, "unit variant waves");
#define UM_LAYOUT(field) UM_FLIP(a->variants[i].entry.field, "unit layout " #field)
        UM_LAYOUT(version);
        UM_LAYOUT(indices);
        UM_LAYOUT(values);
        UM_LAYOUT(vectors);
        UM_LAYOUT(stride);
        UM_LAYOUT(images);
        UM_LAYOUT(ranges);
        UM_LAYOUT(words);
#undef UM_LAYOUT
    }
    const struct { rl_fast_words *words; const char *reason; } spans[] = {
        { &b->header, "unit pin header" }, { &b->reachable, "unit pin reachable" },
        { &a->original, "unit pin original" }, { &a->reader, "unit pin reader" },
        { &a->variants[0].compute, "unit one-wave module" }, { &a->variants[1].compute, "unit two-wave module" },
    };
    for (unsigned i = 0; i < sizeof spans / sizeof *spans; ++i) {
        rl_fast_words *span = spans[i].words;
        const uint32_t *original = span->data;
        UM_SHORT(span->count, spans[i].reason);
        uint32_t *copy = malloc(span->count * sizeof *copy);
        CHECK(copy);
        memcpy(copy, original, span->count * sizeof *copy);
        span->data = copy;
        UM_FLIP(copy[0], spans[i].reason);
        UM_FLIP(copy[span->count - 1], spans[i].reason);
        span->data = original;
        free(copy);
    }
    CHECK(!um_retry(&f));
    um_end(&f);
}
#undef UM_SHORT
#undef UM_FLIP
#undef UM_REFUSE
#undef UM_BEGIN
