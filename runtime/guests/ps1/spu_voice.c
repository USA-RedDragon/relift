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
    /* coverage: ps1/modes spu.adsr.attack_exp */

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

/** @brief A volume register's step: direct mode sets the level to twice the 15-bit value, sweep mode moves it (psx-spx "Sweep Volume Mode"). */
/* coverage: ps1/modes spu.vol.fixed */

/** @brief IRQ9 when the IRQ address names the halfword at byte address a or the 16-byte block that starts there. */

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
        /* coverage: ps1/modes spu.adpcm */
        /* coverage: ps1/modes spu.endx */
        /* coverage: ps1/registers 0x1F801D94 0x1F801D96 */
            /* coverage: ps1/registers 0x1F801C0E 0x1F801C1E 0x1F801C2E 0x1F801C3E 0x1F801C4E 0x1F801C5E */
            /* coverage: ps1/registers 0x1F801C6E 0x1F801C7E 0x1F801C8E 0x1F801C9E 0x1F801CAE 0x1F801CBE */
            /* coverage: ps1/registers 0x1F801CCE 0x1F801CDE 0x1F801CEE 0x1F801CFE 0x1F801D0E 0x1F801D1E */
            /* coverage: ps1/registers 0x1F801D2E 0x1F801D3E 0x1F801D4E 0x1F801D5E 0x1F801D6E 0x1F801D7E */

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

    /* coverage: ps1/registers 0x1F801C06 0x1F801C16 0x1F801C26 0x1F801C36 0x1F801C46 0x1F801C56 */
    /* coverage: ps1/registers 0x1F801C66 0x1F801C76 0x1F801C86 0x1F801C96 0x1F801CA6 0x1F801CB6 */
    /* coverage: ps1/registers 0x1F801CC6 0x1F801CD6 0x1F801CE6 0x1F801CF6 0x1F801D06 0x1F801D16 */
    /* coverage: ps1/registers 0x1F801D26 0x1F801D36 0x1F801D46 0x1F801D56 0x1F801D66 0x1F801D76 */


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
    /* coverage: ps1/registers 0x1F801D90 0x1F801D92 */
    /* coverage: ps1/modes spu.pmon */
    /* coverage: ps1/registers 0x1F801C04 0x1F801C14 0x1F801C24 0x1F801C34 0x1F801C44 0x1F801C54 */
    /* coverage: ps1/registers 0x1F801C64 0x1F801C74 0x1F801C84 0x1F801C94 0x1F801CA4 0x1F801CB4 */
    /* coverage: ps1/registers 0x1F801CC4 0x1F801CD4 0x1F801CE4 0x1F801CF4 0x1F801D04 0x1F801D14 */
    /* coverage: ps1/registers 0x1F801D24 0x1F801D34 0x1F801D44 0x1F801D54 0x1F801D64 0x1F801D74 */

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
    uint16_t attr0 = s->regs[0x1AA >> 1];
    int32_t left = 0, right = 0, prev = 0, rl = 0, rr = 0, cap1 = 0, cap3 = 0;
    /* coverage: ps1/registers 0x1F801D98 0x1F801D9A */
    uint32_t eon = (uint32_t)s->regs[0x198 >> 1] | (uint32_t)s->regs[0x19A >> 1] << 16;
        if (v == 1)
            cap1 = out;
        if (v == 3)
            cap3 = out;
        /* coverage: ps1/registers 0x1F801C00 0x1F801C10 0x1F801C20 0x1F801C30 0x1F801C40 0x1F801C50 */
        /* coverage: ps1/registers 0x1F801C60 0x1F801C70 0x1F801C80 0x1F801C90 0x1F801CA0 0x1F801CB0 */
        /* coverage: ps1/registers 0x1F801CC0 0x1F801CD0 0x1F801CE0 0x1F801CF0 0x1F801D00 0x1F801D10 */
        /* coverage: ps1/registers 0x1F801D20 0x1F801D30 0x1F801D40 0x1F801D50 0x1F801D60 0x1F801D70 */
        /* coverage: ps1/registers 0x1F801C02 0x1F801C12 0x1F801C22 0x1F801C32 0x1F801C42 0x1F801C52 */
        /* coverage: ps1/registers 0x1F801C62 0x1F801C72 0x1F801C82 0x1F801C92 0x1F801CA2 0x1F801CB2 */
        /* coverage: ps1/registers 0x1F801CC2 0x1F801CD2 0x1F801CE2 0x1F801CF2 0x1F801D02 0x1F801D12 */
        /* coverage: ps1/registers 0x1F801D22 0x1F801D32 0x1F801D42 0x1F801D52 0x1F801D62 0x1F801D72 */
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
    /* coverage: ps1/registers 0x1F801D82 */
    /* coverage: ps1/registers 0x1F801DB8 */
    s->regs[0x1B8 >> 1] = (uint16_t)s->main_vol[0];
    /* coverage: ps1/registers 0x1F801DBA */
    s->regs[0x1BA >> 1] = (uint16_t)s->main_vol[1];
    /* coverage: ps1/registers 0x1F801D9C */
    s->regs[0x19C >> 1] = (uint16_t)s->endx;
    /* coverage: ps1/registers 0x1F801D9E */
    s->regs[0x19E >> 1] = (uint16_t)(s->endx >> 16);
    uint16_t attr = attr0;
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