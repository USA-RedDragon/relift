/**
 * @file spu_voice.c
 * @brief The SPU's 24 voices and its mixer (ps1.h), one 44100 Hz step at a
 * time: SPU-ADPCM block decoding with the loop flags and ENDX, the pitch
 * counter with pitch modulation, 4-point Gaussian interpolation, the ADSR
 * envelope, volume sweeps, the noise generator, key on and key off, voice
 * IRQ9, and the stereo mix into the output stream.
 *
 * Facts: psx-spx "SPU ADPCM Samples", "SPU ADPCM Pitch", "SPU Volume and
 * ADSR Generator", "SPU Voice Flags", "SPU Noise Generator" and "SPU
 * Interrupt"; the ADPCM filter table is psx-spx "CDROM Format" (XA-ADPCM),
 * which the SPU chapter refers to with filter 4 added.
 */
#include "ps1_int.h"

#include <string.h>

/** @brief psx-spx "4-Point Gaussian Interpolation", entries 000h to 1FFh. */
/* coverage: ps1/modes spu.gauss */
static const int16_t GAUSS[512] = {
    -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1,
    0, 0, 0, 0, 0, 0, 0, 1,
    1, 1, 1, 2, 2, 2, 3, 3,
    3, 4, 4, 5, 5, 6, 7, 7,
    8, 9, 9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 21, 22, 24,
    25, 27, 28, 30, 32, 33, 35, 37,
    39, 41, 44, 46, 48, 51, 53, 56,
    58, 61, 64, 67, 70, 73, 77, 80,
    84, 87, 91, 95, 99, 103, 107, 111,
    116, 120, 125, 130, 135, 140, 145, 150,
    156, 161, 167, 173, 179, 186, 192, 199,
    205, 212, 219, 227, 234, 242, 250, 257,
    266, 274, 283, 291, 300, 309, 319, 328,
    338, 348, 358, 369, 379, 390, 401, 412,
    424, 436, 448, 460, 473, 485, 498, 512,
    525, 539, 553, 567, 582, 597, 612, 627,
    643, 659, 675, 692, 708, 726, 743, 761,
    779, 797, 816, 835, 854, 874, 894, 914,
    935, 956, 977, 999, 1020, 1043, 1066, 1089,
    1112, 1136, 1160, 1184, 1209, 1234, 1260, 1286,
    1312, 1339, 1366, 1394, 1422, 1450, 1479, 1508,
    1537, 1567, 1598, 1628, 1660, 1691, 1723, 1756,
    1789, 1822, 1856, 1890, 1924, 1959, 1995, 2031,
    2067, 2104, 2141, 2179, 2217, 2256, 2295, 2334,
    2374, 2415, 2456, 2497, 2539, 2582, 2624, 2668,
    2712, 2756, 2801, 2846, 2892, 2938, 2985, 3032,
    3079, 3128, 3176, 3225, 3275, 3325, 3376, 3427,
    3479, 3531, 3584, 3637, 3691, 3745, 3799, 3855,
    3910, 3967, 4023, 4081, 4138, 4197, 4255, 4315,
    4374, 4435, 4495, 4557, 4619, 4681, 4744, 4807,
    4871, 4935, 5000, 5065, 5131, 5197, 5264, 5332,
    5399, 5468, 5536, 5606, 5676, 5746, 5817, 5888,
    5959, 6032, 6104, 6177, 6251, 6325, 6400, 6475,
    6550, 6626, 6702, 6779, 6856, 6934, 7012, 7091,
    7170, 7249, 7329, 7409, 7490, 7571, 7653, 7735,
    7817, 7900, 7983, 8066, 8150, 8234, 8319, 8404,
    8489, 8575, 8661, 8748, 8834, 8922, 9009, 9097,
    9185, 9273, 9362, 9451, 9541, 9630, 9720, 9811,
    9901, 9992, 10083, 10174, 10266, 10358, 10450, 10542,
    10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045,
    12140, 12236, 12331, 12427, 12522, 12618, 12714, 12809,
    12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577,
    13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343,
    14439, 14534, 14630, 14725, 14820, 14915, 15010, 15104,
    15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592,
    16682, 16773, 16863, 16953, 17042, 17131, 17220, 17308,
    17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001,
    18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665,
    18746, 18826, 18905, 18985, 19063, 19141, 19219, 19295,
    19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439,
    20505, 20570, 20634, 20698, 20760, 20822, 20884, 20944,
    21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399,
    21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801,
    21848, 21893, 21938, 21982, 22025, 22066, 22107, 22148,
    22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662,
    22686, 22709, 22731, 22752, 22772, 22791, 22809, 22826,
    22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927,
    22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
};

/** @brief psx-spx pos_xa_adpcm_table and neg_xa_adpcm_table, filters 0 to 4. */
static const int32_t POS[5] = {0, 60, 115, 98, 122};
static const int32_t NEG[5] = {0, 0, -52, -55, -60};

/* coverage: ps1/modes spu.adsr.attack_lin spu.adsr.decay spu.adsr.sustain spu.adsr.release */
enum { ADSR_ATTACK, ADSR_DECAY, ADSR_SUSTAIN, ADSR_RELEASE, ADSR_OFF };

static int32_t clamp16(int32_t v) { return v < -0x8000 ? -0x8000 : v > 0x7FFF ? 0x7FFF : v; }

static uint16_t vreg(const ps1_spu *s, uint32_t v, uint32_t r) { return s->regs[(v * 0x10u + r) >> 1]; }

/**
 * @brief One envelope step for the given rate settings (psx-spx "Envelope
 * Operation depending on Shift/Step/Mode/Direction"), shared by ADSR and
 * the volume sweeps. step is the 2-bit step field (0 for the fixed "-8"
 * steps), shift the 5-bit shift field.
 *
 * inferred: psx-spx's pseudocode adds to the counter and steps when bit 15
 * is set, without saying what happens to the counter then; it is cleared
 * here (otherwise bit 15 would stay set and every later cycle would step).
 * Every increment divides 8000h, so clearing and keeping the remainder
 * agree. From comparing with the check/ SPU oracle, with no hardware log:
 * the exponential decrease's step is (step * level) shifted right by 15
 * (rounding toward minus infinity, where psx-spx writes "/8000h"), and the
 * exponential increase slows from a level of 6000h on (psx-spx writes
 * "AdsrLevel>6000h").
 */
/* coverage: ps1/registers 0x1F801C08 0x1F801C0A 0x1F801C18 0x1F801C1A 0x1F801C28 0x1F801C2A 0x1F801C38 */
/* coverage: ps1/registers 0x1F801C3A 0x1F801C48 0x1F801C4A 0x1F801C58 0x1F801C5A 0x1F801C68 0x1F801C6A */
/* coverage: ps1/registers 0x1F801C78 0x1F801C7A 0x1F801C88 0x1F801C8A 0x1F801C98 0x1F801C9A 0x1F801CA8 */
/* coverage: ps1/registers 0x1F801CAA 0x1F801CB8 0x1F801CBA 0x1F801CC8 0x1F801CCA 0x1F801CD8 0x1F801CDA */
/* coverage: ps1/registers 0x1F801CE8 0x1F801CEA 0x1F801CF8 0x1F801CFA 0x1F801D08 0x1F801D0A 0x1F801D18 */
/* coverage: ps1/registers 0x1F801D1A 0x1F801D28 0x1F801D2A 0x1F801D38 0x1F801D3A 0x1F801D48 0x1F801D4A */
/* coverage: ps1/registers 0x1F801D58 0x1F801D5A 0x1F801D68 0x1F801D6A 0x1F801D78 0x1F801D7A */
/* coverage: ps1/modes spu.sweep */
static void envelope(ps1_env *e, int32_t *level, bool exponential, bool decrease, bool negative, uint32_t shift, uint32_t step, uint32_t all_bits)
{
    int32_t st = 7 - (int32_t)step;
    if (decrease != negative)
        st = ~st;
    int32_t sh = 11 - (int32_t)shift;
    st = sh > 0 ? st * (1 << sh) : st;
    int32_t inc = shift > 11 ? 0x8000 >> (shift - 11) : 0x8000;
    /* coverage: ps1/modes spu.adsr.attack_exp */
    if (exponential && !decrease && (*level & 0x7FFF) >= 0x6000) {
        if (shift < 10)
            st /= 4;
        else if (shift >= 11)
            inc /= 4;
        else {
            st /= 2;
            inc /= 2;
        }
    } else if (exponential && decrease) {
        st = (int32_t)(((int64_t)st * *level) >> 15);
    }
    if ((step | shift << 2) == all_bits)
        return;
    if (inc < 1)
        inc = 1;
    e->counter += (uint32_t)inc;
    if (!(e->counter & 0x8000u))
        return;
    e->counter = 0;
    int32_t l = *level + st;
    if (!decrease)
        l = clamp16(l);
    else if (negative)
        l = l < -0x8000 ? -0x8000 : l > 0 ? 0 : l;
    else
        l = l < 0 ? 0 : l;
    *level = l;
}

/**
 * @brief The ADSR step for voice v (psx-spx ADSR1 and ADSR2 fields).
 *
 * inferred: from comparing with the check/ SPU oracle, with no hardware
 * log: attack ends at the start of the step after the level reaches 7FFFh,
 * not in the step that reaches it; decay ends once the level falls below
 * the sustain level, not at it; neither change resets the step counter.
 * Decay at its slowest setting (shift 15) still steps: only the 5-bit
 * release (and the 7-bit rates) at all ones never step, where psx-spx
 * names 1Fh for decay too.
 */
static void adsr(ps1_spu *s, uint32_t v)
{
    ps1_voice *x = &s->voice[v];
    uint32_t a = vreg(s, v, 0x8) | (uint32_t)vreg(s, v, 0xA) << 16;
    int32_t level = x->env;
    if (x->phase == ADSR_ATTACK && level == 0x7FFF)
        x->phase = ADSR_DECAY;
    switch (x->phase) {
    case ADSR_ATTACK:
        envelope(&x->adsr, &level, a >> 15 & 1u, false, false, a >> 10 & 0x1Fu, a >> 8 & 3u, 0x7F);
        x->env = (int16_t)level;
        break;
    case ADSR_DECAY:
        envelope(&x->adsr, &level, true, true, false, a >> 4 & 0xFu, 0, 0x7C);
        x->env = (int16_t)level;
        if (level < (int32_t)(((a & 0xFu) + 1u) * 0x800u))
            x->phase = ADSR_SUSTAIN;
        break;
    case ADSR_SUSTAIN:
        envelope(&x->adsr, &level, a >> 31 & 1u, a >> 30 & 1u, false, a >> 24 & 0x1Fu, a >> 22 & 3u, 0x7F);
        x->env = (int16_t)level;
        break;
    case ADSR_RELEASE:
        envelope(&x->adsr, &level, a >> 21 & 1u, true, false, a >> 16 & 0x1Fu, 0, 0x7C);
        x->env = (int16_t)level;
        if (level == 0)
            x->phase = ADSR_OFF;
        break;
    default:
        break;
    }
}

/** @brief A volume register's step: direct mode sets the level to twice the 15-bit value, sweep mode moves it (psx-spx "Sweep Volume Mode"). */
/* coverage: ps1/modes spu.vol.fixed */
static void volume(ps1_env *e, int32_t *level, uint16_t r)
{
    if (!(r & 0x8000u)) {
        *level = (int32_t)(int16_t)(uint16_t)(r << 1);
        return;
    }
    envelope(e, level, r >> 14 & 1u, r >> 13 & 1u, r >> 12 & 1u, r >> 2 & 0x1Fu, r & 3u, 0x7F);
}

/** @brief IRQ9 when the IRQ address names the halfword at byte address a or the 16-byte block that starts there. */
static void voice_touch(rl_ps1 *m, uint32_t a)
{
    uint32_t q = (uint32_t)m->spu.regs[0x1A4 >> 1] * 8u;
    if (q == a || q == (a & ~15u))
        ps1_spu_irq(m);
}

/**
 * @brief The voice's decoder for one step: while fewer than 11 decoded
 * samples wait in its 32-sample ring, it reads one halfword of the block at
 * its address (the header first, when the address is at a block's start)
 * and decodes its four nibbles into the ring (psx-spx decode_28_nibbles,
 * the SPU's 4-bit filter field). The previous block's flags take effect
 * when the next header is due: loop end sets ENDX and jumps to the repeat
 * address, and without loop repeat the envelope drops to 0 in release
 * (not for a noise voice). A loop start flag stores the block's address as
 * the repeat address unless software wrote that register since key on.
 *
 * inferred: from comparing with the check/ SPU oracle, with no hardware
 * log: the decode-ahead ring, its 11-sample threshold, the delayed flags,
 * the IRQ address matching the halfword read (or, with the ring full, the
 * one before it), filters 5 to 15 weighing 0, and a shift over 12 acting
 * as 8 with only each nibble's sign bit kept. psx-spx gives shifts 13 to
 * 15 acting as 9 for XA-ADPCM. The filter shifts each product right by 6
 * with no rounding term, as the oracle (and every other emulator checked)
 * does; psx-spx gives (old*f0 + older*f1 + 32) / 64, stated for XA-ADPCM
 * and "reportedly same" for the SPU. No hardware capture decides it; CD
 * XA-ADPCM (cdaudio.c) keeps psx-spx's formula.
 */
static void decode(rl_ps1 *m, uint32_t v)
{
    ps1_spu *s = &m->spu;
    ps1_voice *x = &s->voice[v];
    uint32_t mask = RL_PS1_SPU_RAM - 2u;
    if (x->avail >= 11) {
        voice_touch(m, (x->addr - 2u) & mask);
        return;
    }
    if ((x->addr & 15u) == 0 && (x->flags & 1u)) {
        /* coverage: ps1/modes spu.adpcm */
        x->addr = x->loop & ~15u;
        /* coverage: ps1/modes spu.endx */
        s->endx |= 1u << v;
        /* coverage: ps1/registers 0x1F801D94 0x1F801D96 */
        uint32_t non = (uint32_t)s->regs[0x194 >> 1] | (uint32_t)s->regs[0x196 >> 1] << 16;
        if (!(x->flags & 2u) && !(non & (1u << v))) {
            x->phase = ADSR_RELEASE;
            x->env = 0;
        }
    }
    voice_touch(m, x->addr & mask);
    if ((x->addr & 15u) == 0) {
        const uint8_t *h = s->ram + (x->addr & mask);
        x->shift = h[0] & 0xFu;
        x->weight = (h[0] >> 4) & 0xFu;
        x->flags = h[1];
        if ((x->flags & 4u) && !x->loop_written) {
            x->loop = x->addr & mask;
            /* coverage: ps1/registers 0x1F801C0E 0x1F801C1E 0x1F801C2E 0x1F801C3E 0x1F801C4E 0x1F801C5E */
            /* coverage: ps1/registers 0x1F801C6E 0x1F801C7E 0x1F801C8E 0x1F801C9E 0x1F801CAE 0x1F801CBE */
            /* coverage: ps1/registers 0x1F801CCE 0x1F801CDE 0x1F801CEE 0x1F801CFE 0x1F801D0E 0x1F801D1E */
            /* coverage: ps1/registers 0x1F801D2E 0x1F801D3E 0x1F801D4E 0x1F801D5E 0x1F801D6E 0x1F801D7E */
            s->regs[(v * 0x10u + 0xE) >> 1] = (uint16_t)(x->loop / 8u);
        }
        x->addr = (x->addr + 2u) & mask;
    }
    const uint8_t *d = s->ram + (x->addr & mask);
    uint32_t cv = (uint32_t)d[0] | (uint32_t)d[1] << 8;
    uint32_t sh = x->shift;
    if (sh > 12) {
        sh = 8;
        cv &= 0x8888u;
    }
    uint32_t f = x->weight < 5 ? x->weight : 0;
    for (uint32_t j = 0; j < 4; j++) {
        int32_t t = (int32_t)(int16_t)(uint16_t)(((cv >> (4 * j)) & 0xFu) << 12) >> sh;
        int32_t val = clamp16(t + ((x->old * POS[f]) >> 6) + ((x->older * NEG[f]) >> 6));
        x->older = x->old;
        x->old = val;
        x->ring[(x->wpos + j) & 31u] = (int16_t)val;
    }
    x->wpos = (x->wpos + 4u) & 31u;
    x->avail += 4;
    x->addr = (x->addr + 2u) & mask;
}

/**
 * @brief The capture buffers (psx-spx "SPU Memory layout"): CD left and
 * right at 000h and 400h, voices 1 and 3 after their envelope at 800h and
 * C00h, 200h samples each, written every step. A write at the IRQ address
 * raises IRQ9 only while RAM_CTRL bit 2 or 3 is set ("Capture IRQs do NOT
 * occur if 1F801DACh.bit3-2 are both zero").
 *
 * inferred: psx-spx says the CD capture holds samples "before Volume
 * processing"; here that is after the CD controller's ATV mix and before
 * the SPU's CD volume (AVOL). "Voice 1 and 3" are taken as voices 1 and 3
 * of the 0 to 23 numbering the voice registers use.
 */
static void capture(rl_ps1 *m, int32_t cdl, int32_t cdr, int32_t v1, int32_t v3)
{
    ps1_spu *s = &m->spu;
    uint32_t off = (s->capture_pos & 0x1FFu) * 2u;
    const int32_t val[4] = {cdl, cdr, v1, v3};
    for (uint32_t k = 0; k < 4; k++) {
        uint32_t a = k * 0x400u + off;
        s->ram[a] = (uint8_t)val[k];
        s->ram[a + 1] = (uint8_t)((uint32_t)val[k] >> 8);
        if (s->regs[0x1AC >> 1] & 0xCu)
            ps1_spu_touch(m, a);
    }
    s->capture_pos = (s->capture_pos + 1u) & 0x1FFu;
}

static void key_on(rl_ps1 *m, uint32_t v)
{
    ps1_spu *s = &m->spu;
    ps1_voice *x = &s->voice[v];
    x->env = 0;
    x->adsr.counter = 0;
    x->phase = ADSR_ATTACK;
    x->flags = 0;
    x->wpos = x->rpos = 0;
    x->avail = 0;
    x->hold = 4;
    x->old = x->older = 0;
    x->counter = 0;
    /* coverage: ps1/registers 0x1F801C06 0x1F801C16 0x1F801C26 0x1F801C36 0x1F801C46 0x1F801C56 */
    /* coverage: ps1/registers 0x1F801C66 0x1F801C76 0x1F801C86 0x1F801C96 0x1F801CA6 0x1F801CB6 */
    /* coverage: ps1/registers 0x1F801CC6 0x1F801CD6 0x1F801CE6 0x1F801CF6 0x1F801D06 0x1F801D16 */
    /* coverage: ps1/registers 0x1F801D26 0x1F801D36 0x1F801D46 0x1F801D56 0x1F801D66 0x1F801D76 */
    x->addr = ((uint32_t)vreg(s, v, 0x6) * 8u) & (RL_PS1_SPU_RAM - 16u);
    x->loop_written = false;
    s->endx &= ~(1u << v);
}

static void key_off(ps1_spu *s, uint32_t v)
{
    ps1_voice *x = &s->voice[v];
    if (x->phase != ADSR_OFF) {
        x->phase = ADSR_RELEASE;
        x->adsr.counter = 0;
    }
}

/**
 * @brief The noise generator's step: the level shifts in psx-spx's parity
 * bit ("SPU Noise Generator") at the rate its shift and step fields give.
 *
 * inferred: from comparing with the check/ SPU oracle, with no hardware
 * log: the rate is two counters, a 15-bit divider adding 2 << shift each
 * step and, each time it reaches 8000h (then restarting at 0), a 3-bit
 * counter adding 4 + step, whose carry shifts the level; with shift 15 the
 * divider fills every step and the counter carries every step. This has
 * psx-spx's average rate (20000h >> shift steps per 4 + step shifts) with
 * a different spacing between shifts.
 */
/* coverage: ps1/modes spu.noise */
static void noise(ps1_spu *s)
{
    uint16_t attr = s->regs[0x1AA >> 1];
    uint32_t shift = (attr >> 10) & 0xFu;
    uint32_t step = (attr >> 8) & 3u;
    uint32_t div_inc = 2u << shift, cnt_inc = 4u + step;
    if (shift == 15) {
        div_inc = 0x8000u;
        cnt_inc = 8u;
    }
    s->noise_div += div_inc;
    if (!(s->noise_div & 0x8000u))
        return;
    s->noise_div = 0;
    s->noise_cnt += cnt_inc;
    if (!(s->noise_cnt & 8u))
        return;
    s->noise_cnt &= 7u;
    uint32_t l = s->noise_level;
    uint32_t parity = ((l >> 15) ^ (l >> 12) ^ (l >> 11) ^ (l >> 10) ^ 1u) & 1u;
    s->noise_level = (uint16_t)(l * 2u + parity);
}

/**
 * @brief Voice v's output for this step, before volume: the four ring
 * samples from the read position through the Gaussian table (psx-spx
 * "4-Point Gaussian Interpolation"), the four products summed and then
 * shifted by 15 (psx-spx shifts each product; the oracle sums first, and no
 * hardware capture decides it), or the noise level, times its envelope. Unless the voice holds after a key on,
 * moves the pitch counter on and drops the samples it passed.
 *
 * inferred: from comparing with the check/ SPU oracle, with no hardware
 * log: the interpolation reads the next four decoded samples, not the last
 * four (no zero history at key on), and the step is clamped to 3FFFh.
 */
static int32_t voice_step(rl_ps1 *m, uint32_t v, int32_t prev_out)
{
    ps1_spu *s = &m->spu;
    ps1_voice *x = &s->voice[v];
    decode(m, v);
    uint32_t i = (x->counter >> 4) & 0xFFu;
    uint32_t r = x->rpos;
    int32_t sample = (GAUSS[0xFF - i] * x->ring[r & 31u] + GAUSS[0x1FF - i] * x->ring[(r + 1) & 31u] + GAUSS[0x100 + i] * x->ring[(r + 2) & 31u] + GAUSS[i] * x->ring[(r + 3) & 31u]) >> 15;
    /* coverage: ps1/registers 0x1F801D90 0x1F801D92 */
    /* coverage: ps1/modes spu.pmon */
    uint32_t pmon = (uint32_t)s->regs[0x190 >> 1] | (uint32_t)s->regs[0x192 >> 1] << 16;
    uint32_t non = (uint32_t)s->regs[0x194 >> 1] | (uint32_t)s->regs[0x196 >> 1] << 16;
    if (non & (1u << v))
        sample = (int16_t)s->noise_level;
    int32_t out = (sample * x->env) >> 15;
    if (x->hold)
        return out;
    /* coverage: ps1/registers 0x1F801C04 0x1F801C14 0x1F801C24 0x1F801C34 0x1F801C44 0x1F801C54 */
    /* coverage: ps1/registers 0x1F801C64 0x1F801C74 0x1F801C84 0x1F801C94 0x1F801CA4 0x1F801CB4 */
    /* coverage: ps1/registers 0x1F801CC4 0x1F801CD4 0x1F801CE4 0x1F801CF4 0x1F801D04 0x1F801D14 */
    /* coverage: ps1/registers 0x1F801D24 0x1F801D34 0x1F801D44 0x1F801D54 0x1F801D64 0x1F801D74 */
    int32_t step = (int32_t)vreg(s, v, 0x4);
    if (v > 0 && (pmon & (1u << v))) {
        int32_t factor = prev_out + 0x8000;
        step = (int32_t)(int16_t)(uint16_t)step;
        step = (int32_t)(((int64_t)step * factor) >> 15);
        step &= 0xFFFF;
    }
    if (step > 0x3FFF)
        step = 0x3FFF;
    uint32_t t = x->counter + (uint32_t)step;
    uint32_t used = t >> 12;
    x->counter = t & 0xFFFu;
    x->avail -= (int32_t)used;
    x->rpos = (x->rpos + used) & 31u;
    return out;
}

/**
 * @brief One 44100 Hz step: the noise step, then each voice in order (pitch
 * modulation reads the voice before): its output from its current state,
 * its volumes, its envelope, then a key off and a key on written since the
 * last step; then the mix.
 *
 * inferred: psx-spx gives none of this ordering. A key on takes effect
 * after the voice's output for the step, and the voice then holds four
 * steps (its envelope and pitch counter do not move; its decoder and
 * output do), as the check/ SPU oracle does; with these the oracle's
 * stream and this one agree from the first sample of a key on. The voice
 * sum is clamped to 16 bits before the main volume and again after; a
 * voice's output is (sample * ENVX) >> 15, then times each volume >> 15.
 * Pitch modulation's "VxOUTX(x-1)" is the previous voice's output after its
 * envelope and before its volume. With ATTR bit 15 clear every voice is
 * released at level 0; with bit 14 clear the voices (and their reverb
 * input) are silent but CD audio is not (psx-spx: both bits "Don't care for
 * CD Audio").
 */
void ps1_spu_voices_step(rl_ps1 *m)
{
    ps1_spu *s = &m->spu;
    uint32_t kon = s->kon_pending;
    uint32_t koff = s->koff_pending;
    s->kon_pending = s->koff_pending = 0;
    noise(s);
    uint16_t attr0 = s->regs[0x1AA >> 1];
    int32_t left = 0, right = 0, prev = 0, rl = 0, rr = 0, cap1 = 0, cap3 = 0;
    /* coverage: ps1/registers 0x1F801D98 0x1F801D9A */
    uint32_t eon = (uint32_t)s->regs[0x198 >> 1] | (uint32_t)s->regs[0x19A >> 1] << 16;
    for (uint32_t v = 0; v < 24; v++) {
        ps1_voice *x = &s->voice[v];
        int32_t out = voice_step(m, v, prev);
        prev = out;
        if (v == 1)
            cap1 = out;
        if (v == 3)
            cap3 = out;
        int32_t vl = (out * x->vol[0]) >> 15, vr = (out * x->vol[1]) >> 15;
        /* coverage: ps1/registers 0x1F801C00 0x1F801C10 0x1F801C20 0x1F801C30 0x1F801C40 0x1F801C50 */
        /* coverage: ps1/registers 0x1F801C60 0x1F801C70 0x1F801C80 0x1F801C90 0x1F801CA0 0x1F801CB0 */
        /* coverage: ps1/registers 0x1F801CC0 0x1F801CD0 0x1F801CE0 0x1F801CF0 0x1F801D00 0x1F801D10 */
        /* coverage: ps1/registers 0x1F801D20 0x1F801D30 0x1F801D40 0x1F801D50 0x1F801D60 0x1F801D70 */
        volume(&x->vol_env[0], &x->vol[0], vreg(s, v, 0x0));
        /* coverage: ps1/registers 0x1F801C02 0x1F801C12 0x1F801C22 0x1F801C32 0x1F801C42 0x1F801C52 */
        /* coverage: ps1/registers 0x1F801C62 0x1F801C72 0x1F801C82 0x1F801C92 0x1F801CA2 0x1F801CB2 */
        /* coverage: ps1/registers 0x1F801CC2 0x1F801CD2 0x1F801CE2 0x1F801CF2 0x1F801D02 0x1F801D12 */
        /* coverage: ps1/registers 0x1F801D22 0x1F801D32 0x1F801D42 0x1F801D52 0x1F801D62 0x1F801D72 */
        volume(&x->vol_env[1], &x->vol[1], vreg(s, v, 0x2));
        if (x->hold)
            x->hold--;
        else
            adsr(s, v);
        if (koff & (1u << v))
            key_off(s, v);
        if (kon & (1u << v))
            key_on(m, v);
        if (!(attr0 & 0x8000u)) {
            x->phase = ADSR_RELEASE;
            x->env = 0;
        }
        left += vl;
        right += vr;
        if (eon & (1u << v)) {
            rl += vl;
            rr += vr;
        }
        /* coverage: ps1/registers 0x1F801C0C 0x1F801C1C 0x1F801C2C 0x1F801C3C 0x1F801C4C 0x1F801C5C */
        /* coverage: ps1/registers 0x1F801C6C 0x1F801C7C 0x1F801C8C 0x1F801C9C 0x1F801CAC 0x1F801CBC */
        /* coverage: ps1/registers 0x1F801CCC 0x1F801CDC 0x1F801CEC 0x1F801CFC 0x1F801D0C 0x1F801D1C */
        /* coverage: ps1/registers 0x1F801D2C 0x1F801D3C 0x1F801D4C 0x1F801D5C 0x1F801D6C 0x1F801D7C */
        s->regs[(v * 0x10u + 0xC) >> 1] = (uint16_t)x->env;
        /* coverage: ps1/registers 0x1F801E00 0x1F801E04 0x1F801E08 0x1F801E0C 0x1F801E10 0x1F801E14 */
        /* coverage: ps1/registers 0x1F801E18 0x1F801E1C 0x1F801E20 0x1F801E24 0x1F801E28 0x1F801E2C */
        /* coverage: ps1/registers 0x1F801E30 0x1F801E34 0x1F801E38 0x1F801E3C 0x1F801E40 0x1F801E44 */
        /* coverage: ps1/registers 0x1F801E48 0x1F801E4C 0x1F801E50 0x1F801E54 0x1F801E58 0x1F801E5C */
        s->regs[(0x200u + v * 4u) >> 1] = (uint16_t)x->vol[0];
        /* coverage: ps1/registers 0x1F801E02 0x1F801E06 0x1F801E0A 0x1F801E0E 0x1F801E12 0x1F801E16 */
        /* coverage: ps1/registers 0x1F801E1A 0x1F801E1E 0x1F801E22 0x1F801E26 0x1F801E2A 0x1F801E2E */
        /* coverage: ps1/registers 0x1F801E32 0x1F801E36 0x1F801E3A 0x1F801E3E 0x1F801E42 0x1F801E46 */
        /* coverage: ps1/registers 0x1F801E4A 0x1F801E4E 0x1F801E52 0x1F801E56 0x1F801E5A 0x1F801E5E */
        s->regs[(0x202u + v * 4u) >> 1] = (uint16_t)x->vol[1];
    }
    /* coverage: ps1/registers 0x1F801D80 */
    volume(&s->main_env[0], &s->main_vol[0], s->regs[0x180 >> 1]);
    /* coverage: ps1/registers 0x1F801D82 */
    volume(&s->main_env[1], &s->main_vol[1], s->regs[0x182 >> 1]);
    /* coverage: ps1/registers 0x1F801DB8 */
    s->regs[0x1B8 >> 1] = (uint16_t)s->main_vol[0];
    /* coverage: ps1/registers 0x1F801DBA */
    s->regs[0x1BA >> 1] = (uint16_t)s->main_vol[1];
    /* coverage: ps1/registers 0x1F801D9C */
    s->regs[0x19C >> 1] = (uint16_t)s->endx;
    /* coverage: ps1/registers 0x1F801D9E */
    s->regs[0x19E >> 1] = (uint16_t)(s->endx >> 16);
    uint16_t attr = attr0;
    if (!(attr & 0x4000u))
        left = right = rl = rr = 0;
    int32_t cdl, cdr;
    ps1_cdaudio_pop(m, &cdl, &cdr);
    capture(m, cdl, cdr, cap1, cap3);
    if (attr & 1u) {
        /* coverage: ps1/registers 0x1F801DB0 */
        /* coverage: ps1/modes spu.cd */
        int32_t al = ((int16_t)s->regs[0x1B0 >> 1] * cdl) >> 15;
        /* coverage: ps1/registers 0x1F801DB2 */
        int32_t ar = ((int16_t)s->regs[0x1B2 >> 1] * cdr) >> 15;
        left += al;
        right += ar;
        if (attr & 4u) {
            rl += al;
            rr += ar;
        }
    }
    int32_t el = 0, er = 0;
    ps1_spu_reverb_step(m, rl, rr, &el, &er);
    left = clamp16(left) + el;
    right = clamp16(right) + er;
    int32_t l = (clamp16(left) * s->main_vol[0]) >> 15;
    int32_t r = (clamp16(right) * s->main_vol[1]) >> 15;
    ps1_spu_output(s, (int16_t)clamp16(l), (int16_t)clamp16(r));
}

/* coverage: ps1/modes spu.keyon */
void ps1_spu_key(ps1_spu *s, uint32_t off, uint16_t v)
{
    if (off == 0x188)
        s->kon_pending |= v;
    else if (off == 0x18A)
        s->kon_pending |= (uint32_t)(v & 0xFFu) << 16;
    else if (off == 0x18C)
        s->koff_pending |= v;
    else if (off == 0x18E)
        s->koff_pending |= (uint32_t)(v & 0xFFu) << 16;
}