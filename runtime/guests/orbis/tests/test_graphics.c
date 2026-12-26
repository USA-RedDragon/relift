/** @file test_graphics.c
 * @brief Exact shader selection from command state and guest memory.
 */
#include "graphics.h"
#include "runner.h"
#include <string.h>

static uint32_t image[130];

static bool read_code(uint64_t addr, void *dst, size_t bytes)
{
    if (addr < 0x10000 || addr - 0x10000 >= sizeof image || bytes > sizeof image - (addr - 0x10000))
        return false;
    memcpy(dst, (uint8_t *)image + (addr - 0x10000), bytes);
    return true;
}

static void set(rl_orbis_pm4 *p, unsigned reg, uint32_t value)
{
    CHECK(rl_orbis_pm4_set(p, reg >= 0xA000 ? RL_PM4_CONTEXT : RL_PM4_SH, reg, &value, 1));
}

TEST(orbis_graphics_exact_variants)
{
    const uint32_t code[] = { 1, 2 }, vs[] = { 3, 4 }, module[] = { 0x07230203, 0x10000, 0, 1, 0 };
    rl_orbis_graphics catalog[] = {
        { code, module, sizeof code, sizeof module, 1, 4, 0x8F0000, 17, 9, 64, 0 },
        { vs, module, sizeof vs, sizeof module, 3, 0, 0, 0, 0, 32, 0 },
        { 0 },
    };
    rl_orbis_program program = { .gfx10 = true, .graphics = catalog, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_code;
    memcpy(image, code, sizeof code);
    memcpy(image + 64, vs, sizeof vs);
    set(p, 0x2C08, 0x100);
    set(p, 0x2C0A, 0x8F0001);
    set(p, 0x2C0B, 8);
    set(p, 0x2C48, 0x101);
    set(p, 0xA1B3, 17);
    set(p, 0xA1B4, 17);
    set(p, 0xA1C5, 9);
    set(p, 0xA2D5, 1u << 23);
    rl_orbis_graphics_pair pair;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    CHECK(pair.pixel == catalog && pair.vertex == catalog + 1);
    set(p, 0x2C0B, 6);
    const char *reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "fnv1a64=c9c28939c99668c6") && strstr(reason, "pixel") && strstr(reason, "USER_SGPR"));
    set(p, 0x2C0B, 8);
    image[1]++;
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "pixel") != NULL);
    image[1]--;
    catalog[2] = catalog[0];
    program.graphics_count++;
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "ambiguous") != NULL);
    program.graphics_count--;
    const unsigned regs[] = { 0x2C09, 0x2C0A, 0x2C0B, 0xA1B3, 0xA1B4, 0xA1B6, 0xA1C4, 0xA1C5, 0xA2D5, 0xA2E5, 0x2C48 };
    const unsigned bits[] = { 8, 12, 27, 1, 1, 15, 0, 1, 23, 0, 1 };
    for (size_t i = 0; i < sizeof regs / sizeof *regs; i++) {
        uint32_t value = rl_orbis_pm4_reg(p, regs[i]);
        set(p, regs[i], value ^ (1u << bits[i]));
        CHECK(rl_orbis_graphics_select(&program, p, &pair) != NULL);
        set(p, regs[i], value);
    }
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    catalog[1].stage = 2;
    set(p, 0x2CC8, 0x101);
    uint32_t passthrough = (1u << 25) | (1u << 22) | (1u << 13) | (2u << 3);
    set(p, 0xA2D5, passthrough);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    CHECK(pair.vertex == catalog + 1);
    const unsigned forbidden[] = { 0, 2, 3, 4, 5, 13, 19, 20, 25, 26 };
    for (size_t i = 0; i < sizeof forbidden / sizeof *forbidden; i++) {
        set(p, 0xA2D5, passthrough ^ (1u << forbidden[i]));
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "VGT_SHADER_STAGES_EN") && !pair.vertex && !pair.pixel);
    }
    rl_orbis_pm4_free(p);
}
