/**
 * @file test_spu_voice.c
 * @brief The SPU's voices against values worked from psx-spx's formulas and
 * tables by hand (no ps1-tests SPU program records console audio): ADPCM
 * decoding with filters and shifts, the Gaussian interpolation of a
 * constant through the mixer, the ADSR attack, decay and release steps,
 * loop flags and ENDX, the noise generator's first levels, pitch, key on
 * clearing ENDX, and voice IRQ9.
 */
#include "runner.h"

#include "ps1_int.h"

#include <string.h>

enum { ATTR = 0x1F801DAAu, TSA = 0x1F801DA6u, FIFO = 0x1F801DA8u, IRQA = 0x1F801DA4u };

static uint64_t g_t;

static void wr16(rl_ps1 *m, uint32_t a, uint32_t v) { rl_ps1_write(m, a, 2, v); }

static uint32_t rd16(rl_ps1 *m, uint32_t a)
{
    uint32_t v = 0;
    rl_ps1_read(m, a, 2, &v);
    return v;
}

/** @brief Moves the clock on by n SPU steps and brings the SPU up to it. */
static void steps(rl_ps1 *m, uint32_t n)
{
    g_t += 768u * n;
    rl_ps1_set_now(m, g_t);
    rd16(m, 0x1F801DAEu);
}

/** @brief Writes bytes into sound RAM at a through the FIFO in manual-write mode, then leaves the transfer mode at stop. */
static void spu_ram(rl_ps1 *m, uint32_t a, const uint8_t *b, uint32_t n)
{
    for (uint32_t off = 0; off < n; off += 64) {
        wr16(m, ATTR, 0xC000);
        steps(m, 1);
        wr16(m, TSA, (a + off) / 8);
        for (uint32_t i = off; i < off + 64 && i < n; i += 2)
            wr16(m, FIFO, (uint32_t)b[i] | (uint32_t)b[i + 1] << 8);
        wr16(m, ATTR, 0xC010);
        steps(m, 2);
    }
    wr16(m, ATTR, 0xC000);
    steps(m, 1);
}

/** @brief A 16-byte ADPCM block: header, flags and 28 nibbles. */
static void block(uint8_t *b, uint8_t hdr, uint8_t flags, const uint8_t *nib, uint32_t n)
{
    memset(b, 0, 16);
    b[0] = hdr;
    b[1] = flags;
    for (uint32_t j = 0; j < n; j++)
        b[2 + j / 2] |= (uint8_t)((nib[j] & 0xFu) << (4 * (j & 1)));
}

static uint32_t voice_reg(uint32_t v, uint32_t r) { return 0x1F801C00u + v * 0x10u + r; }

static rl_ps1 *fresh(void)
{
    g_t = 0;
    rl_ps1 *m = rl_ps1_create();
    if (m) {
        rl_ps1_set_now(m, 0);
        wr16(m, ATTR, 0xC000);
    }
    return m;
}

static void key_on(rl_ps1 *m, uint32_t v) { wr16(m, 0x1F801D88u, 1u << v); }

/** ADPCM decoding: filter 0 at shift 0, then filter 1 at shift 8 carrying the history, each product shifted right by 6 (as the check/ SPU oracle). */
TEST(spu_adpcm_decodes_filters_and_shifts)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    uint8_t b[32];
    static const uint8_t n1[4] = {1, 7, 8, 15};
    static const uint8_t n2[4] = {3, 0xD, 2, 0};
    block(b, 0x00, 0, n1, 4);
    block(b + 16, 0x14, 0, n2, 4);
    spu_ram(m, 0x1000, b, 32);
    wr16(m, voice_reg(0, 0x6), 0x1000 / 8);
    wr16(m, voice_reg(0, 0x4), 0x1000);
    key_on(m, 0);
    steps(m, 2);
    const ps1_voice *x = &m->spu.voice[0];
    CHECK_EQ((uint16_t)x->ring[0], 4096u);
    CHECK_EQ((uint16_t)x->ring[1], 28672u);
    CHECK_EQ((uint16_t)x->ring[2], (uint16_t)-32768);
    CHECK_EQ((uint16_t)x->ring[3], (uint16_t)-4096);
    steps(m, 38);
    CHECK_EQ((uint16_t)x->ring[28], 768u);
    CHECK_EQ((uint16_t)x->ring[29], (uint16_t)-48);
    CHECK_EQ((uint16_t)x->ring[30], 467u);
    CHECK_EQ((uint16_t)x->ring[31], 437u);
    rl_ps1_destroy(m);
}

/** A constant 1000h through the Gaussian table at index 0: (4807 + 22963 + 4871 - 1) * 1000h >> 15 = 4080; then envelope 7FFFh, voice volume 7FFEh and main volume 7FFEh give 4079, 4078 and 4077. */
TEST(spu_gaussian_of_a_constant_through_the_mixer)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    uint8_t b[16];
    uint8_t ones[28];
    memset(ones, 1, sizeof ones);
    block(b, 0x00, 0x07, ones, 28);
    spu_ram(m, 0x1000, b, 16);
    wr16(m, voice_reg(0, 0x6), 0x1000 / 8);
    wr16(m, voice_reg(0, 0x4), 0x1000);
    wr16(m, voice_reg(0, 0x8), 0x7FFF);
    wr16(m, voice_reg(0, 0x0), 0x3FFF);
    wr16(m, voice_reg(0, 0x2), 0x3FFF);
    wr16(m, 0x1F801D80u, 0x3FFF);
    wr16(m, 0x1F801D82u, 0x3FFF);
    key_on(m, 0);
    steps(m, 1);
    wr16(m, voice_reg(0, 0xC), 0x7FFF);
    steps(m, 10);
    int16_t out[64];
    uint32_t n = rl_ps1_spu_samples(m, out, 32);
    CHECK(n >= 2);
    CHECK_EQ((uint16_t)out[2 * (n - 1)], 4077u);
    CHECK_EQ((uint16_t)out[2 * (n - 1) + 1], 4077u);
    rl_ps1_destroy(m);
}

/** Envelope steps: linear attack shift 0 step +7 adds 3800h; decay starts the step after 7FFFh, exponential at shift 0: -4000h * level >> 15, until the level is below the sustain level 800h. */
TEST(spu_adsr_linear_attack_then_exponential_decay)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    wr16(m, voice_reg(0, 0x8), 0x0000);
    wr16(m, voice_reg(0, 0xA), 0x1FC0 | 0x1F);
    key_on(m, 0);
    steps(m, 5);
    static const uint32_t want[8] = {0x3800, 0x7000, 0x7FFF, 0x3FFF, 0x1FFF, 0x0FFF, 0x07FF, 0x07FF};
    for (int i = 0; i < 8; i++) {
        steps(m, 1);
        CHECK_EQ(rd16(m, voice_reg(0, 0xC)), want[i]);
    }
    rl_ps1_destroy(m);
}

/** Exponential attack above 6000h at shift 0 steps a quarter as far: 3800h, 7000h, 7E00h, 7FFFh. */
TEST(spu_adsr_exponential_attack_slows_above_6000h)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    wr16(m, voice_reg(0, 0x8), 0x80FF);
    key_on(m, 0);
    steps(m, 5);
    static const uint32_t want[4] = {0x3800, 0x7000, 0x7E00, 0x7FFF};
    for (int i = 0; i < 4; i++) {
        steps(m, 1);
        CHECK_EQ(rd16(m, voice_reg(0, 0xC)), want[i]);
    }
    rl_ps1_destroy(m);
}

/** Key off starts the release at the end of the step it is seen in: linear at shift 0 steps -4000h, from 7FFFh to 3FFFh and then 0. */
TEST(spu_key_off_releases)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    wr16(m, voice_reg(0, 0x8), 0x00FF);
    wr16(m, voice_reg(0, 0xA), 0x1FC0 | 0x1F);
    key_on(m, 0);
    steps(m, 5);
    steps(m, 3);
    CHECK_EQ(rd16(m, voice_reg(0, 0xC)), 0x7FFFu);
    wr16(m, voice_reg(0, 0xA), 0x0000);
    wr16(m, 0x1F801D8Cu, 1);
    steps(m, 1);
    CHECK_EQ(rd16(m, voice_reg(0, 0xC)), 0x7FFFu);
    steps(m, 1);
    CHECK_EQ(rd16(m, voice_reg(0, 0xC)), 0x3FFFu);
    steps(m, 1);
    CHECK_EQ(rd16(m, voice_reg(0, 0xC)), 0u);
    rl_ps1_destroy(m);
}

/** Loop end without repeat (flags 1): ENDX is set, the envelope drops to 0 and the voice jumps to the repeat address; key on clears ENDX. */
TEST(spu_loop_end_sets_endx_and_mutes)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    uint8_t b[32];
    uint8_t ones[28];
    memset(ones, 1, sizeof ones);
    block(b, 0x00, 0x00, ones, 28);
    block(b + 16, 0x00, 0x01, ones, 28);
    spu_ram(m, 0x1000, b, 32);
    wr16(m, voice_reg(0, 0x6), 0x1000 / 8);
    wr16(m, voice_reg(0, 0xE), 0x2000 / 8);
    wr16(m, voice_reg(0, 0x4), 0x4000);
    wr16(m, voice_reg(0, 0x8), 0x00FF);
    wr16(m, voice_reg(0, 0xA), 0x1FC0 | 0x1F);
    key_on(m, 0);
    steps(m, 5);
    steps(m, 3);
    CHECK_EQ(rd16(m, 0x1F801D9Cu) & 1u, 0u);
    CHECK_EQ(rd16(m, voice_reg(0, 0xC)), 0x7FFFu);
    steps(m, 12);
    CHECK_EQ(rd16(m, 0x1F801D9Cu) & 1u, 1u);
    CHECK_EQ(rd16(m, voice_reg(0, 0xC)), 0u);
    CHECK_EQ(m->spu.voice[0].addr & ~15u, 0x2000u);
    key_on(m, 0);
    steps(m, 1);
    CHECK_EQ(rd16(m, 0x1F801D9Cu) & 1u, 0u);
    rl_ps1_destroy(m);
}

/** Noise at shift 15, step 4: the timer runs out every step, so the level shifts in a parity bit of 1 each time: 1, 3, 7, 15. */
TEST(spu_noise_generator_first_levels)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    wr16(m, ATTR, 0xC000 | (0xFu << 10));
    static const uint16_t want[4] = {1, 3, 7, 15};
    steps(m, 1);
    uint16_t base = m->spu.noise_level;
    CHECK(base == 0 || base == 1);
    for (int i = 0; i < 4; i++) {
        steps(m, 1);
        CHECK_EQ(m->spu.noise_level, (uint16_t)((base << (i + 1)) | want[i]));
    }
    rl_ps1_destroy(m);
}

/** Pitch 2000h moves two samples a step; 4000h and above count as 3FFFh (inferred, from the check/ SPU oracle). Key on holds the voice for the key on step and four more. */
TEST(spu_pitch_moves_the_sample_counter)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    wr16(m, voice_reg(0, 0x4), 0x2000);
    key_on(m, 0);
    steps(m, 5);
    steps(m, 1);
    CHECK_EQ(m->spu.voice[0].counter, 0u);
    CHECK_EQ(m->spu.voice[0].rpos, 2u);
    wr16(m, voice_reg(0, 0x4), 0xFFFF);
    steps(m, 1);
    CHECK_EQ(m->spu.voice[0].counter, 0xFFFu);
    CHECK_EQ(m->spu.voice[0].rpos, 5u);
    rl_ps1_destroy(m);
}

/** A voice reading the block at the IRQ address raises IRQ9. */
TEST(spu_voice_read_at_the_irq_address_raises_irq9)
{
    rl_ps1 *m = fresh();
    CHECK(m);
    wr16(m, voice_reg(0, 0x6), 0x3000 / 8);
    wr16(m, voice_reg(0, 0x4), 0x1000);
    wr16(m, IRQA, 0x3010 / 8);
    wr16(m, ATTR, 0xC040);
    key_on(m, 0);
    steps(m, 2);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_SPU, 0u);
    steps(m, 28);
    CHECK_EQ(rl_ps1_irq_stat(m) & RL_PS1_IRQ_SPU, RL_PS1_IRQ_SPU);
    rl_ps1_destroy(m);
}
