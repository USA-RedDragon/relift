/**
 * @file test_spu_reverb.c
 * @brief SPU reverb against psx-spx's formula worked by hand: the same-side
 * reflection's write, the reverb master enable stopping writes, the
 * vIIR = -8000h negation, the read-only path when vAPF1 and vAPF2 are zero,
 * and the buffer address wrapping to ESA.
 */
#include "runner.h"

#include "ps1_int.h"

#include <string.h>

static void reg(rl_ps1 *m, uint32_t off, uint32_t v) { rl_ps1_write(m, 0x1F801C00u + off, 2, v); }

static int16_t ram16(rl_ps1 *m, uint32_t a) { return (int16_t)(uint16_t)(m->spu.ram[a] | m->spu.ram[a + 1] << 8); }

static void ram_put16(rl_ps1 *m, uint32_t a, int16_t v)
{
    m->spu.ram[a] = (uint8_t)v;
    m->spu.ram[a + 1] = (uint8_t)((uint16_t)v >> 8);
}

/** A work area at 70000h; every address register points 1 unit (8 bytes) in, so nothing aliases. */
static rl_ps1 *setup(uint32_t attr)
{
    rl_ps1 *m = rl_ps1_create();
    if (!m)
        return NULL;
    rl_ps1_set_now(m, 0);
    reg(m, 0x1A2, 0x70000 / 8);
    for (uint32_t off = 0x1D4; off < 0x1FC; off += 2)
        reg(m, off, 0x10);
    reg(m, 0x1D4, 0x20);
    reg(m, 0x1AA, attr);
    return m;
}

/** vLIN 7FFFh, vIIR 4000h, vWALL 0, an empty buffer: [mLSAME] = (1000h * 7FFFh >> 15) * 4000h >> 15 = 7FFh. */
TEST(spu_reverb_same_side_reflection_writes)
{
    rl_ps1 *m = setup(0xC080);
    CHECK(m);
    reg(m, 0x1FC, 0x7FFF);
    reg(m, 0x1C4, 0x4000);
    ps1_spu_reverb_side(m, 0, 0x1000);
    CHECK_EQ((uint16_t)ram16(m, 0x70000 + 0x20 * 8), 0x7FFu);
    rl_ps1_destroy(m);
}

/** With ATTR bit 7 clear the reverb reads but does not write the buffer. */
TEST(spu_reverb_master_enable_stops_writes)
{
    rl_ps1 *m = setup(0xC000);
    CHECK(m);
    reg(m, 0x1FC, 0x7FFF);
    reg(m, 0x1C4, 0x4000);
    ps1_spu_reverb_side(m, 0, 0x1000);
    CHECK_EQ((uint16_t)ram16(m, 0x70000 + 0x20 * 8), 0u);
    rl_ps1_destroy(m);
}

/** psx-spx "Bug": vIIR = -8000h negates the value written: (FFFh * -8000h >> 15) = -FFFh, negated to FFFh. */
TEST(spu_reverb_viir_minus_8000_negates)
{
    rl_ps1 *m = setup(0xC080);
    CHECK(m);
    reg(m, 0x1FC, 0x7FFF);
    reg(m, 0x1C4, 0x8000);
    ps1_spu_reverb_side(m, 0, 0x1000);
    CHECK_EQ((uint16_t)ram16(m, 0x70000 + 0x20 * 8), 0xFFFu);
    rl_ps1_destroy(m);
}

/** psx-spx "Reverb Disable": with vAPF1 and vAPF2 zero the output is [mLAPF2 - dAPF2] times EVOLL: 2000h * 7FFFh >> 15 = 1FFFh. */
TEST(spu_reverb_output_reads_apf2_when_the_filters_are_zero)
{
    rl_ps1 *m = setup(0xC000);
    CHECK(m);
    reg(m, 0x184, 0x7FFF);
    reg(m, 0x1C2, 0x08);
    ram_put16(m, 0x70000 + 0x10 * 8 - 0x08 * 8, 0x2000);
    CHECK_EQ((uint32_t)ps1_spu_reverb_side(m, 0, 0), 0x1FFFu);
    rl_ps1_destroy(m);
}

/** The buffer address moves 2 bytes per left-right pair and wraps from 7FFFEh to ESA. */
TEST(spu_reverb_buffer_address_wraps_to_esa)
{
    rl_ps1 *m = rl_ps1_create();
    CHECK(m);
    rl_ps1_set_now(m, 0);
    reg(m, 0x1A2, 0x7FFF0 / 8);
    CHECK_EQ(m->spu.rev_addr, 0x7FFF0u);
    int32_t l, r;
    for (uint32_t i = 0; i < 16; i++) {
        m->spu.steps = i;
        ps1_spu_reverb_step(m, 0, 0, &l, &r);
    }
    CHECK_EQ(m->spu.rev_addr, 0x7FFF0u);
    m->spu.steps = 0;
    ps1_spu_reverb_step(m, 0, 0, &l, &r);
    m->spu.steps = 1;
    ps1_spu_reverb_step(m, 0, 0, &l, &r);
    CHECK_EQ(m->spu.rev_addr, 0x7FFF2u);
    rl_ps1_destroy(m);
}
