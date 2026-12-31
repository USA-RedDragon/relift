/** @file fast_relocation_test.inc
 * @brief Compare a sealed stage-2 receipt to the actual AGC builder. */
#include "fast_relocation.h"

TEST(orbis_fast_geometry_relocation)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    uint32_t pin[76], original[76], relocated[76], created[16], bound[16];
    const uint32_t program[16] = { 0xbf810000, [15] = 0x12345678 };
    agc_header(pin, 2);
    pin[6] = 152;
    pin[22] |= 6u << 24;
    pin[23] = 4;
    const uint32_t tables[] = {
        0x8a, 0x002c0007, 0x8b, 0x80012, 0x1b1, 0x80, 0x1c3, 4,
        0x207, 0, 0x1c2, 1, 0x2d3, 128, 0x2e4, 0,
    };
    memcpy(pin + 40, tables, sizeof tables);
    rl_fast_candidate candidate = {
        .version = 1, .stage = 2, .wave_size = 64, .original = { program, 16 },
        .rsrc1 = 0x002c0007, .rsrc2 = 0x80012, .out_config = 0x80, .pos_format = 4,
        .idx_format = 1, .subgroup = 128,
    };
    CHECK(rl_orbis_write(WORDS, pin, sizeof pin));
    CHECK(rl_orbis_write(SHADER, program, sizeof program));
    CHECK(rl_orbis_read(WORDS, original, sizeof original));
    CHECK(rl_orbis_read(SHADER, created, sizeof created));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
    CHECK(rl_orbis_read(WORDS, relocated, sizeof relocated));
    CHECK(rl_orbis_read(SHADER, bound, sizeof bound));
    rl_fast_creation record = {
        .owners = 1, .generation = 9, .base = WORDS, .code = SHADER,
        .writer = { { 9, WORDS + 148 }, { 9, WORDS + 156 } },
        .original = { original, 76 }, .relocated = { relocated, 76 },
        .created = { created, 16 }, .bound = { bound, 16 },
    };
    rl_fast_words header = { pin, 76 };
    rl_fast_evidence e = { .no_system_debugger = true, .waves = 2 };
    CHECK(!rl_fast_relocation(&candidate, header, &record, &e));
    CHECK(e.relocation_proved && e.stage == 2 && e.es_lo == SHADER >> 8 && !e.es_hi);
    CHECK(e.original.data == bound && e.original.count == 16 && e.no_system_debugger && e.waves == 2);
    e = (rl_fast_evidence){ .stage = 17, .waves = 2 };
    bound[15] ^= 1;
    const char *why = rl_fast_relocation(&candidate, header, &record, &e);
    bool refused_suffix = why && !strcmp(why, "FAST bound geometry bytes");
    CHECK(refused_suffix);
    bound[15] ^= 1;
    for (unsigned i = 0; i < 76; ++i) {
        original[i] ^= 1;
        CHECK(rl_fast_relocation(&candidate, header, &record, &e));
        original[i] ^= 1;
        relocated[i] ^= 1;
        CHECK(rl_fast_relocation(&candidate, header, &record, &e));
        relocated[i] ^= 1;
    }
    for (unsigned i = 0; i < 16; ++i) {
        created[i] ^= 1;
        CHECK(rl_fast_relocation(&candidate, header, &record, &e));
        created[i] ^= 1;
    }
    for (unsigned i = 0; i < 2; ++i) {
        rl_fast_creation bad = record;
        bad.writer[i].generation--;
        CHECK(rl_fast_relocation(&candidate, header, &bad, &e));
        bad = record;
        bad.writer[i].source = record.writer[1 - i].source;
        CHECK(rl_fast_relocation(&candidate, header, &bad, &e));
    }
    for (unsigned i = 0; i < 10; ++i) {
        rl_fast_creation bad = record;
        switch (i) {
        case 0: bad.owners = 2; break;
        case 1: bad.generation = 0; break;
        case 2: bad.code = WORDS; break;
        case 3: bad.code++; break;
        case 4: bad.base = UINT64_MAX - 7; break;
        case 5: bad.created.count--; break;
        case 6: bad.bound.count--; break;
        case 7: bad.original.count--; break;
        case 8: bad.relocated.count--; break;
        case 9: bad.original.data = NULL; break;
        }
        CHECK(rl_fast_relocation(&candidate, header, &bad, &e));
    }
    candidate.rsrc1++;
    CHECK(rl_fast_relocation(&candidate, header, &record, &e));
    candidate.rsrc1--;
    candidate.idx_format++;
    CHECK(rl_fast_relocation(&candidate, header, &record, &e));
    candidate.idx_format--;
    const unsigned fields[] = { 0, 1, 2, 4, 6, 8, 10, 16, 17, 22, 23, 36, 37, 38, 39, 40, 44, 56 };
    for (unsigned i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        unsigned field = fields[i];
        pin[field] ^= 1;
        original[field] ^= 1;
        CHECK(rl_fast_relocation(&candidate, header, &record, &e));
        pin[field] ^= 1;
        original[field] ^= 1;
    }
    CHECK(!e.relocation_proved && e.stage == 17 && !e.original.data && e.waves == 2);
    record.code |= UINT64_C(0x55) << 40;
    memcpy(relocated + 4, &record.code, sizeof record.code);
    relocated[39] = 0x55;
    CHECK(!rl_fast_relocation(&candidate, header, &record, &e));
    CHECK(e.es_hi == 0x55 && e.es_lo == SHADER >> 8);
}

TEST(orbis_fast_geometry_nested_tables)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint32_t code[] = { 0xbf810000 };
    uint32_t header[72] = {
        [0] = 0x34333231, [1] = 24, [2] = 88, [6] = 128, [8] = 168,
        [10] = 192, [12] = 228, [14] = 224, [16] = sizeof header, [17] = sizeof code,
        [20] = 1, [21] = 1u << 16, [22] = 44 | (2u << 16) | (6u << 24), [23] = 4,
        [38] = 0x1b1, 0, 0x1c2, 1, 0x1c3, 4, 0x207, 0, 0x2d3, 128, 0x2e4, 0,
        [50] = 0xc8, 0, 0xc9, 0, 0x8b, 0x80012, 0x8a, 0x002c0007,
        [69] = 31, [70] = 99, [71] = 37,
    };
    rl_fast_candidate candidate = {
        .version = 1, .stage = 2, .wave_size = 64, .original = { code, 1 },
        .rsrc1 = 0x002c0007, .rsrc2 = 0x80012, .pos_format = 4, .idx_format = 1, .subgroup = 128,
    };
    uint32_t relocated[72];
    CHECK(rl_orbis_write(WORDS, header, sizeof header));
    CHECK(rl_orbis_write(SHADER, code, sizeof code));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
    CHECK(rl_orbis_read(WORDS, relocated, sizeof relocated));
    rl_fast_words pin = { header, 72 };
    rl_fast_creation record = {
        .owners = 1, .generation = 1, .base = WORDS, .code = SHADER,
        .writer = { { 1, WORDS + 204 }, { 1, WORDS + 212 } },
        .original = pin, .relocated = { relocated, 72 }, .created = { code, 1 }, .bound = { code, 1 },
    };
    rl_fast_evidence e = { 0 };
    CHECK(!rl_fast_relocation(&candidate, pin, &record, &e));
    for (unsigned i = 0; i < 72; ++i) {
        relocated[i] ^= 1;
        CHECK(rl_fast_relocation(&candidate, pin, &record, &e));
        relocated[i] ^= 1;
    }
    header[24] = 56;
    header[35] = 1;
    const char *why = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(why && !strcmp(why, "FAST geometry user tables"));
    header[24] = 0;
    header[35] = 0;
    header[12] = 232;
    why = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(why && !strcmp(why, "FAST geometry tables"));
    header[12] = 228;
    header[13] = UINT32_MAX;
    why = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(why && !strcmp(why, "FAST geometry tables"));
}

TEST(orbis_fast_geometry_counted_tables)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint32_t code[] = { 0xbf810000 };
    uint32_t header[67] = {
        [0] = 0x34333231, [1] = 24, [2] = 88, [6] = 148, [8] = 196,
        [10] = 112, [16] = sizeof header, [17] = sizeof code,
        [22] = 20 | (2u << 16) | (7u << 24), [23] = 5,
        [43] = 0x1b1, 0, 0x1c2, 1, 0x1c3, 4, 0x207, 0, 0x2d3, 128, 0x2e4, 0, 0x1ff, 128,
        [57] = 0xc8, 0, 0xc9, 0, 0x8b, 0x80012, 0x8a, 0x002c0007, 0x80, 7,
    };
    rl_fast_candidate candidate = {
        .version = 1, .stage = 2, .wave_size = 64, .original = { code, 1 },
        .rsrc1 = 0x002c0007, .rsrc2 = 0x80012, .pos_format = 4, .idx_format = 1, .subgroup = 128,
    };
    uint32_t relocated[67];
    CHECK(rl_orbis_write(WORDS, header, sizeof header));
    CHECK(rl_orbis_write(SHADER, code, sizeof code));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
    CHECK(rl_orbis_read(WORDS, relocated, sizeof relocated));
    rl_fast_words pin = { header, 67 };
    rl_fast_creation record = {
        .owners = 1, .generation = 1, .base = WORDS, .code = SHADER,
        .writer = { { 1, WORDS + 232 }, { 1, WORDS + 240 } },
        .original = pin, .relocated = { relocated, 67 }, .created = { code, 1 }, .bound = { code, 1 },
    };
    rl_fast_evidence e = { 0 };
    CHECK(!rl_fast_relocation(&candidate, pin, &record, &e));
    const struct { unsigned field; uint32_t value; const char *stop; } cases[] = {
        { 22, header[22] + (1u << 24), "FAST geometry tables" },
        { 23, 6, "FAST geometry tables" }, { 23, 1, "FAST geometry header" },
        { 22, header[22] - (2u << 24), "FAST geometry missing register" },
        { 23, 3, "FAST geometry missing register" },
        { 55, 0x1b1, "FAST geometry duplicate register" }, { 65, 0x8b, "FAST geometry duplicate register" },
        { 55, 0x1fe, "FAST geometry unknown CX register" }, { 65, 0x81, "FAST geometry unknown SH register" },
        { 57, 0xc9, "FAST geometry register pin" }, { 58, 1, "FAST geometry register pin" },
        { 60, 1, "FAST geometry register pin" }, { 66, 8, "FAST geometry relocation" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        unsigned field = cases[i].field;
        uint32_t saved = header[field];
        header[field] = cases[i].value;
        const char *why = rl_fast_relocation(&candidate, pin, &record, &e);
        CHECK(why && !strcmp(why, cases[i].stop));
        header[field] = saved;
    }
}

TEST(orbis_fast_geometry_checksum_pair)
{
    g_c = boot(NULL);
    CHECK(g_c != NULL);
    const uint32_t code[] = { 0xbf810000 };
    uint32_t header[75] = {
        [0] = 0x34333231, [1] = 24, [2] = 88, [6] = 148, [8] = 220,
        [10] = 112, [16] = sizeof header, [17] = sizeof code,
        [22] = 20 | (2u << 16) | (10u << 24), [23] = 6,
        [43] = 0x1b1, 0, 0x1c2, 1, 0x1c3, 4, 0x207, 0, 0x2d3, 128, 0x2e4, 0,
        [55] = 0x291, 0x400801, 0x1ff, 128, 0x2ab, 17, 0x2ce, 128,
        [63] = 0xc8, 0, 0xc9, 0, 0x80, 17, 0x80, 23, 0x8a, 0x002c0007, 0x8b, 0x80012,
    };
    rl_fast_candidate candidate = {
        .version = 1, .stage = 2, .wave_size = 64, .original = { code, 1 },
        .rsrc1 = 0x002c0007, .rsrc2 = 0x80012, .pos_format = 4, .idx_format = 1, .subgroup = 128,
    };
    uint32_t relocated[75];
    CHECK(rl_orbis_write(WORDS, header, sizeof header));
    CHECK(rl_orbis_write(SHADER, code, sizeof code));
    CHECK_EQ(H3("sceAgcCreateShader", OUTPUT, WORDS, SHADER), 0);
    CHECK(rl_orbis_read(WORDS, relocated, sizeof relocated));
    rl_fast_words pin = { header, 75 };
    rl_fast_creation record = {
        .owners = 1, .generation = 1, .base = WORDS, .code = SHADER,
        .writer = { { 1, WORDS + 256 }, { 1, WORDS + 264 } },
        .original = pin, .relocated = { relocated, 75 }, .created = { code, 1 }, .bound = { code, 1 },
    };
    rl_fast_evidence e = { 0 };
    bool accepted_pair = !rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(accepted_pair);
    CHECK(e.has_opaque_context && e.opaque_context == 17);
    header[60] = relocated[60] = 0;
    CHECK(!rl_fast_relocation(&candidate, pin, &record, &e));
    CHECK(e.has_opaque_context && !e.opaque_context);
    for (unsigned i = 56; i <= 62; i += 2) {
        if (i == 60)
            continue;
        header[i] ^= 1;
        const char *stop = rl_fast_relocation(&candidate, pin, &record, &e);
        CHECK(stop && !strcmp(stop, "FAST geometry context launch"));
        header[i] ^= 1;
    }
    for (unsigned i = 68; i <= 70; i += 2) {
        relocated[i] ^= 1;
        const char *stop = rl_fast_relocation(&candidate, pin, &record, &e);
        CHECK(stop && !strcmp(stop, "FAST geometry relocation"));
        relocated[i] ^= 1;
    }
    const struct { unsigned field; uint32_t value; const char *reason; } cases[] = {
        { 23, 5, "FAST geometry checksum order" }, { 69, 0x81, "FAST geometry unknown SH register" },
        { 71, 0x80, "FAST geometry checksum order" }, { 61, 0x2ab, "FAST geometry duplicate register" },
        { 59, 0x2aa, "FAST geometry unknown CX register" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        unsigned field = cases[i].field;
        uint32_t saved = header[field];
        header[field] = cases[i].value;
        const char *why = rl_fast_relocation(&candidate, pin, &record, &e);
        CHECK(why && !strcmp(why, cases[i].reason));
        header[field] = saved;
    }
    uint32_t after[75];
    memcpy(after, relocated, sizeof after);
    after[68] = relocated[70];
    after[70] = relocated[68];
    record.relocated.data = after;
    const char *stop = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(stop && !strcmp(stop, "FAST geometry relocation"));
    record.relocated.data = relocated;
    uint32_t saved_header[75];
    memcpy(saved_header, header, sizeof saved_header);
    memmove(&header[69], &header[71], 4 * sizeof *header);
    --header[23];
    stop = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(stop && !strcmp(stop, "FAST geometry checksum order"));
    memcpy(header, saved_header, sizeof saved_header);
    memcpy(&header[71], &saved_header[73], 2 * sizeof *header);
    memcpy(&header[73], &saved_header[71], 2 * sizeof *header);
    stop = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(stop && !strcmp(stop, "FAST geometry checksum order"));
    memcpy(header, saved_header, sizeof saved_header);
    header[69] = 0x8a;
    header[70] = 0x002c0007;
    header[71] = 0x80;
    stop = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(stop && !strcmp(stop, "FAST geometry checksum order"));
    header[71] = 0x8a;
    stop = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(stop && !strcmp(stop, "FAST geometry duplicate register"));
    header[59] = 0xffff;
    stop = rl_fast_relocation(&candidate, pin, &record, &e);
    CHECK(stop && !strcmp(stop, "FAST geometry unknown CX register"));
}
