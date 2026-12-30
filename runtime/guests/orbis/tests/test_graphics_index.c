/** @file test_graphics_index.c
 * @brief Compare indexed GFX10 selection with the catalog-order reference.
 */
#include "graphics.h"
#include "runner.h"
#include <stdlib.h>
#include <string.h>

enum { BASE = 0x10000, ROWS = 47, WORDS = 131 };
static const uint32_t module[] = { 0x07230203, 0, 0, 0, 0 };
static uint32_t live[WORDS];
static size_t available, calls, end;
static bool mutate;

static bool fetch(uint64_t address, void *dst, size_t n)
{
    calls++;
    if (address < BASE || address - BASE >= sizeof live || n > 256 || n > sizeof live - (address - BASE)) {
        end = SIZE_MAX;
        return false;
    }
    size_t offset = address - BASE;
    if (offset + n > end)
        end = offset + n;
    if (offset + n > available)
        return false;
    memcpy(dst, (const uint8_t *)live + offset, n);
    if (mutate && calls == 1) {
        live[0] = 3;
        live[1] = 4;
    }
    return true;
}

static rl_orbis_pm4 *processor(void)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (p) {
        p->read = fetch;
        rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C08, (uint32_t[]){ BASE >> 8 }, 1);
        rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C48, (uint32_t[]){ BASE >> 8 }, 1);
    }
    return p;
}

static rl_orbis_graphics pixel(const uint32_t *code, size_t n)
{
    return (rl_orbis_graphics){ .code = code, .code_bytes = n, .stage = 1, .wave_size = 64,
                                .spv = module, .spv_bytes = sizeof module };
}

TEST(graphics_index_snapshot)
{
    const uint32_t a[] = { 1, 2 }, b[] = { 3, 4 }, splice[] = { 1, 4 };
    rl_orbis_graphics rows[] = { pixel(a, 8), pixel(splice, 8), pixel(b, 8) };
    rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 3 };
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    struct rl_orbis_graphics_index *index = rl_orbis_graphics_index_new(&program);
    CHECK(index);
    p->graphics_index = index;
    available = 8;
    memcpy(live, a, 8);
    mutate = true;
    calls = end = 0;
    rl_orbis_graphics_pair pair;
    rl_orbis_graphics_select(&program, p, &pair);
    CHECK(pair.diagnostic_pixel == rows);
    CHECK_EQ(calls, 1);
    mutate = false;
    rl_orbis_graphics_select(&program, p, &pair);
    CHECK(pair.diagnostic_pixel == rows + 2);
    CHECK_EQ(calls, 2);
    CHECK_EQ(end, 8);
    free(index);
    rl_orbis_pm4_free(p);
}

static bool agrees(rl_orbis_pm4 *p, const rl_orbis_program *program, struct rl_orbis_graphics_index *index)
{
    rl_orbis_graphics_pair a, b;
    calls = end = 0;
    p->graphics_index = NULL;
    const char *old = rl_orbis_graphics_select(program, p, &a);
    size_t bound = end, reads = calls;
    calls = end = 0;
    p->graphics_index = index;
    const char *now = rl_orbis_graphics_select(program, p, &b);
    return end <= bound && end != SIZE_MAX && calls <= reads && !!old == !!now && !strcmp(a.error, b.error) &&
           a.pixel == b.pixel && a.vertex == b.vertex && a.diagnostic_pixel == b.diagnostic_pixel &&
           a.diagnostic_vertex == b.diagnostic_vertex;
}

TEST(graphics_index_lengths)
{
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    mutate = false;
    memset(live, 0, sizeof live);
    const uint32_t code[WORDS] = { 0 };
    rl_orbis_graphics rows[] = { pixel(NULL, 4), pixel(code, 3), pixel(code, 0), pixel(code, sizeof code),
                                 pixel(code, 4), pixel(code, 8), pixel(code, 8) };
    rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = sizeof rows / sizeof *rows };
    for (unsigned pass = 0; pass < 2; pass++) {
        struct rl_orbis_graphics_index *index = rl_orbis_graphics_index_new(&program);
        CHECK(index);
        for (available = 0; available <= sizeof live; available += 4)
            CHECK(agrees(p, &program, index));
        rl_orbis_graphics_pair pair;
        available = 4;
        rl_orbis_graphics_select(&program, p, &pair);
        CHECK(pair.diagnostic_pixel == rows + (pass ? 3 : 4));
        available = 8;
        CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "ambiguous AOT shader: pixel"));
        live[1] = 9;
        available = sizeof live;
        CHECK(agrees(p, &program, index));
        live[1] = 0;
        free(index);
        rl_orbis_graphics swap = rows[3];
        rows[3] = rows[4];
        rows[4] = swap;
    }
    rl_orbis_pm4_free(p);
}

TEST(graphics_index_chunk_boundary)
{
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    mutate = false;
    memset(live, 0, sizeof live);
    uint32_t code[WORDS] = { 0 };
    const uint32_t short_code[] = { 0 };
    rl_orbis_graphics rows[] = { pixel(short_code, 4), pixel(code, sizeof code) };
    rows[0].user_sgprs = 1;
    rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
    struct rl_orbis_graphics_index *index = rl_orbis_graphics_index_new(&program);
    CHECK(index);
    available = sizeof live;
    CHECK(agrees(p, &program, index));
    CHECK_EQ(end, sizeof live);
    live[64] = 1;
    CHECK(agrees(p, &program, index));
    CHECK_EQ(end, 512);
    live[1] = 1;
    CHECK(agrees(p, &program, index));
    CHECK_EQ(end, 256);
    CHECK(rl_orbis_pm4_set(p, RL_PM4_SH, 0x2C09, (uint32_t[]){ 256 }, 1));
    CHECK(agrees(p, &program, index));
    CHECK_EQ(calls, 0);
    free(index);
    rl_orbis_pm4_free(p);
}

static uint32_t sample(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

TEST(graphics_index_random_catalogs)
{
    rl_orbis_pm4 *p = processor();
    CHECK(p);
    mutate = false;
    uint32_t seed = 247, code[ROWS][WORDS];
    rl_orbis_graphics rows[ROWS];
    rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = ROWS };
    for (unsigned pass = 0; pass < 256; pass++) {
        for (unsigned j = 0; j < WORDS; j++)
            live[j] = sample(&seed);
        for (unsigned i = 0; i < ROWS; i++) {
            size_t words = 1 + sample(&seed) % WORDS;
            memcpy(code[i], live, sizeof live);
            rows[i] = pixel(code[i], 4 * words);
            rows[i].stage = sample(&seed) % 4;
            rows[i].user_sgprs = sample(&seed) % 3;
            rows[i].wave_size = sample(&seed) % 3 ? 64 : 32;
            if (sample(&seed) % 3)
                code[i][sample(&seed) % words] ^= 1;
        }
        struct rl_orbis_graphics_index *index = rl_orbis_graphics_index_new(&program);
        CHECK(index);
        available = sizeof live;
        CHECK(agrees(p, &program, index));
        available = sample(&seed) % sizeof live;
        CHECK(agrees(p, &program, index));
        live[0] ^= 1;
        CHECK(agrees(p, &program, index));
        free(index);
    }
    rl_orbis_pm4_free(p);
}
