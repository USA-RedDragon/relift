#include "orbis_int.h"
#include "ps_inputs.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

static bool stopped(const char *reason, const char *expected)
{
    return reason && !strcmp(reason, expected);
}

TEST(orbis_ps_inputs_cpu)
{
    rl_orbis_set_bits(34);
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    int flags = RL_ORBIS_MAP_PRIVATE | RL_ORBIS_MAP_ANON;
    int prot = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ;
    uint64_t addr, next;
    CHECK_EQ(rl_orbis_mmap(0, RL_ORBIS_PAGE, prot, flags, -1, 0, &addr), 0);
    uint8_t *mem = rl_orbis_mem();
    const uint8_t original[] = { 3, 7, 11, 13 };
    uint8_t scratch[sizeof original];
    memcpy(mem + addr, original, sizeof original);
    CHECK(rl_orbis_agc_read(addr, scratch, sizeof scratch));
    rl_ps_input key = { RL_PS_CONSTANT, addr, sizeof scratch };
    rl_ps_inputs *set = rl_ps_inputs_new();
    CHECK(set);
    CHECK(!rl_ps_inputs_add(set, key, scratch));
    memset(scratch, 0, sizeof scratch);
    CHECK(!rl_ps_inputs_seal(set));
    const uint8_t *copy;
    CHECK(!rl_ps_inputs_get(set, key, &copy));
    CHECK(copy && !memcmp(copy, original, sizeof original));
    mem[addr] = 29;
    CHECK(rl_orbis_read(addr, scratch, sizeof scratch) && scratch[0] == 29);
    CHECK(!rl_ps_inputs_get(set, key, &copy));
    CHECK(copy && copy[0] == 3);
    CHECK_EQ(rl_orbis_munmap(addr, RL_ORBIS_PAGE), 0);
    CHECK(!rl_orbis_read(addr, scratch, sizeof scratch));
    CHECK(!rl_ps_inputs_get(set, key, &copy));
    CHECK(!memcmp(copy, original, sizeof original));
    CHECK_EQ(rl_orbis_mmap(addr, RL_ORBIS_PAGE, prot, flags | RL_ORBIS_MAP_FIXED, -1, 0, &next), 0);
    CHECK_EQ(next, addr);
    CHECK_EQ(mem[next], 0);
    mem[next] = 41;
    CHECK(!rl_ps_inputs_get(set, key, &copy));
    CHECK(!memcmp(copy, original, sizeof original));
    CHECK_EQ(mem[next], 41);
    CHECK_EQ(rl_orbis_munmap(next, RL_ORBIS_PAGE), 0);
    rl_ps_inputs_free(set);
}

TEST(orbis_ps_inputs_exact)
{
    const uint8_t a[] = { 1, 2, 3, 4 }, b[] = { 9, 8, 7, 6 };
    rl_ps_input first = { RL_PS_DESCRIPTOR, 128, 4 }, second = { RL_PS_DESCRIPTOR, 132, 4 };
    rl_ps_input other = { RL_PS_CONSTANT, 128, 4 };
    rl_ps_inputs *set = rl_ps_inputs_new();
    CHECK(set);
    CHECK(!rl_ps_inputs_add(set, first, a));
    CHECK(!rl_ps_inputs_add(set, second, b));
    CHECK(!rl_ps_inputs_add(set, other, b));
    rl_ps_input launch = { RL_PS_LAUNCH, 4 * 0x2C0C, 4 };
    rl_ps_input last = { RL_PS_TEXTURE, (UINT64_C(1) << 48) - 1, 1 };
    CHECK(!rl_ps_inputs_add(set, launch, a));
    CHECK(!rl_ps_inputs_add(set, last, b));
    const uint8_t *copy = a;
    CHECK(stopped(rl_ps_inputs_get(set, first, &copy), "PS inputs unsealed") && !copy);
    CHECK(!rl_ps_inputs_seal(set));
    CHECK(stopped(rl_ps_inputs_add(set, first, b), "PS inputs sealed"));
    CHECK(!rl_ps_inputs_get(set, first, &copy) && !memcmp(copy, a, sizeof a));
    CHECK(!rl_ps_inputs_get(set, second, &copy) && !memcmp(copy, b, sizeof b));
    CHECK(!rl_ps_inputs_get(set, other, &copy) && !memcmp(copy, b, sizeof b));
    CHECK(!rl_ps_inputs_get(set, launch, &copy) && !memcmp(copy, a, sizeof a));
    CHECK(!rl_ps_inputs_get(set, last, &copy) && *copy == b[0]);
    const rl_ps_input misses[] = {
        { RL_PS_DESCRIPTOR, 128, 2 }, { RL_PS_DESCRIPTOR, 129, 2 }, { RL_PS_DESCRIPTOR, 126, 4 },
        { RL_PS_DESCRIPTOR, 130, 4 }, { RL_PS_DESCRIPTOR, 128, 8 }, { RL_PS_DESCRIPTOR, 136, 4 },
        { RL_PS_VERTEX, 128, 4 }, { RL_PS_CONSTANT, 132, 4 },
    };
    for (size_t i = 0; i < sizeof misses / sizeof *misses; ++i) {
        copy = a;
        CHECK(stopped(rl_ps_inputs_get(set, misses[i], &copy), "PS inputs missing") && !copy);
    }
    rl_ps_input bad = { RL_PS_INDEX, UINT64_MAX, 2 };
    CHECK(stopped(rl_ps_inputs_get(set, bad, &copy), "PS inputs range") && !copy);
    CHECK(!rl_ps_inputs_get(set, first, &copy) && !memcmp(copy, a, sizeof a));
    rl_ps_inputs_free(set);
}

TEST(orbis_ps_inputs_refuse)
{
    const uint8_t data[8] = { 1 };
    rl_ps_input first = { RL_PS_VERTEX, 64, 4 };
    const rl_ps_input attempts[] = {
        { RL_PS_VERTEX, 63, 2 }, { RL_PS_VERTEX, 67, 2 }, { RL_PS_VERTEX, 64, 4 },
        { RL_PS_VERTEX, 65, 1 }, { RL_PS_VERTEX, 62, 8 },
    };
    for (size_t i = 0; i < sizeof attempts / sizeof *attempts; ++i) {
        rl_ps_inputs *set = rl_ps_inputs_new();
        CHECK(set && !rl_ps_inputs_add(set, first, data));
        CHECK(stopped(rl_ps_inputs_add(set, attempts[i], data), "PS inputs overlap"));
        CHECK(stopped(rl_ps_inputs_seal(set), "PS inputs overlap"));
        const uint8_t *copy = data;
        CHECK(stopped(rl_ps_inputs_get(set, first, &copy), "PS inputs overlap") && !copy);
        rl_ps_inputs_free(set);
    }
    const rl_ps_input invalid[] = {
        { RL_PS_INDEX, 64, 0 }, { RL_PS_CONSTANT, (UINT64_C(1) << 48) - 1, 2 },
        { RL_PS_TEXTURE, 64, SIZE_MAX }, { 0, 64, 4 },
    };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        rl_ps_inputs *set = rl_ps_inputs_new();
        CHECK(set && stopped(rl_ps_inputs_add(set, invalid[i], data), "PS inputs range"));
        CHECK(stopped(rl_ps_inputs_seal(set), "PS inputs range"));
        rl_ps_inputs_free(set);
    }
    rl_ps_inputs *set = rl_ps_inputs_new();
    CHECK(set && stopped(rl_ps_inputs_add(set, first, NULL), "PS inputs source"));
    CHECK(stopped(rl_ps_inputs_seal(set), "PS inputs source"));
    rl_ps_inputs_free(set);
}

TEST(orbis_ps_inputs_limit)
{
    uint8_t *data = malloc(RL_PS_INPUT_BYTES);
    CHECK(data);
    memset(data, 23, RL_PS_INPUT_BYTES);
    rl_ps_input full = { RL_PS_VERTEX, 0x10000, RL_PS_INPUT_BYTES };
    rl_ps_input one = { RL_PS_INDEX, 8, 1 };
    rl_ps_inputs *set = rl_ps_inputs_new();
    CHECK(set && !rl_ps_inputs_add(set, full, data));
    CHECK(!rl_ps_inputs_seal(set));
    const uint8_t *copy;
    CHECK(!rl_ps_inputs_get(set, full, &copy) && !memcmp(copy, data, full.bytes));
    rl_ps_inputs_free(set);
    set = rl_ps_inputs_new();
    CHECK(set && !rl_ps_inputs_add(set, full, data));
    CHECK(stopped(rl_ps_inputs_add(set, one, data), "PS inputs byte limit"));
    CHECK(stopped(rl_ps_inputs_seal(set), "PS inputs byte limit"));
    rl_ps_inputs_free(set);
    set = rl_ps_inputs_new();
    CHECK(set);
    for (unsigned i = 0; i < RL_PS_INPUT_RANGES; ++i) {
        CHECK(!rl_ps_inputs_add(set, one, data));
        ++one.address;
    }
    CHECK(stopped(rl_ps_inputs_add(set, one, data), "PS inputs range limit"));
    CHECK(stopped(rl_ps_inputs_seal(set), "PS inputs range limit"));
    rl_ps_inputs_free(set);
    free(data);
}
