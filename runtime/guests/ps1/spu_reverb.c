/* coverage: ps1/modes spu.reverb */
/**
 * @file spu_reverb.c
 * @brief The SPU's reverb (ps1.h): psx-spx's reverb formula over the work
 * area in sound RAM, one side per 44100 Hz step (left, then right), each
 * side so at 22050 Hz, with the input and the output resampled by the
 * 39-tap FIR filter psx-spx gives.
 *
 * Facts: psx-spx "SPU Reverb Registers", "SPU Reverb Formula" (with its
 * notes, the reverb disable behavior and the vIIR = -8000h bug), "Reverb
 * Buffer Resampling" and the reverb computation order of "SPU Internal
 * State Machine from SPU RAM Timing".
 *
 * inferred: psx-spx leaves these open, and they are chosen as follows.
 * The left side runs on even steps and the right on odd ones, and the
 * buffer address moves on after the right side. Products are taken >> 15
 * ("divided by +8000h") one by one, and the sums between them are not
 * clamped; values written to the buffer and the side's output are clamped
 * to 16 bits. The input FIR runs over the last 39 steps of the side's
 * input at the side's step; the output FIR runs over the side's outputs
 * placed at the steps they were made with zeros between, doubled (its taps
 * sum to 7FFEh, half of them on the zeros). The reverb's output joins the
 * voices' sum before the main volume. A reverb read or write at the IRQ
 * address raises IRQ9 when it falls in the 8 bytes the address names.
 */
#include "ps1_int.h"

#include <string.h>

/** @brief psx-spx "Reverb Buffer Resampling". */
static const int32_t FIR[39] = {
    -0x0001, 0, 0x0002, 0, -0x000A, 0, 0x0023, 0, -0x0067, 0, 0x010A, 0, -0x0268, 0, 0x0534, 0, -0x0B90, 0, 0x2806, 0x4000,
    0x2806, 0, -0x0B90, 0, 0x0534, 0, -0x0268, 0, 0x010A, 0, -0x0067, 0, 0x0023, 0, -0x000A, 0, 0x0002, 0, -0x0001,
};

enum {
    /* coverage: ps1/registers 0x1F801DC0 0x1F801DC2 0x1F801DC4 0x1F801DC6 0x1F801DC8 0x1F801DCA */
    /* coverage: ps1/registers 0x1F801DCC 0x1F801DCE 0x1F801DD0 0x1F801DD2 */
    D_APF1 = 0x1C0, D_APF2 = 0x1C2, V_IIR = 0x1C4, V_COMB1 = 0x1C6, V_WALL = 0x1CE, V_APF1 = 0x1D0, V_APF2 = 0x1D2,
    /* coverage: ps1/registers 0x1F801DD4 0x1F801DD6 0x1F801DD8 0x1F801DDA 0x1F801DDC 0x1F801DDE */
    /* coverage: ps1/registers 0x1F801DE0 0x1F801DE2 0x1F801DE4 0x1F801DE6 0x1F801DE8 0x1F801DEA */
    /* coverage: ps1/registers 0x1F801DEC 0x1F801DEE */
    M_SAME = 0x1D4, M_COMB1 = 0x1D8, M_COMB2 = 0x1DC, D_SAME = 0x1E0, M_DIFF = 0x1E4, M_COMB3 = 0x1E8, M_COMB4 = 0x1EC,
    /* coverage: ps1/registers 0x1F801D84 0x1F801D86 0x1F801DF0 0x1F801DF2 0x1F801DF4 0x1F801DF6 */
    /* coverage: ps1/registers 0x1F801DF8 0x1F801DFA 0x1F801DFC 0x1F801DFE */
    D_DIFF = 0x1F0, M_APF1 = 0x1F4, M_APF2 = 0x1F8, V_IN = 0x1FC, ESA = 0x1A2, EVOL = 0x184,
};

static int32_t clamp16(int32_t v) { return v < -0x8000 ? -0x8000 : v > 0x7FFF ? 0x7FFF : v; }

static int32_t r16(const ps1_spu *s, uint32_t off) { return (int16_t)s->regs[off >> 1]; }

static uint32_t ru(const ps1_spu *s, uint32_t off) { return s->regs[off >> 1]; }

static int32_t mul(int32_t a, int32_t b) { return (a * b) >> 15; }

/** @brief The byte address of a work-area offset (in bytes, from the buffer address), wrapped into ESA..7FFFEh. */
static uint32_t at(const ps1_spu *s, int32_t off)
{
    uint32_t esa = ru(s, ESA) * 8u;
    uint32_t size = RL_PS1_SPU_RAM - esa;
    if (!size)
        size = 2;
    int64_t a = (int64_t)s->rev_addr + off - esa;
    a %= size;
    if (a < 0)
        a += size;
    return (esa + (uint32_t)a) & (RL_PS1_SPU_RAM - 2u);
}

static int32_t get(rl_ps1 *m, int32_t off)
{
    ps1_spu *s = &m->spu;
    uint32_t a = at(s, off);
    ps1_spu_touch(m, a);
    return (int16_t)(uint16_t)(s->ram[a] | s->ram[a + 1] << 8);
}

static void put(rl_ps1 *m, int32_t off, int32_t v, bool enabled)
{
    ps1_spu *s = &m->spu;
    uint32_t a = at(s, off);
    ps1_spu_touch(m, a);
    if (!enabled)
        return;
    v = clamp16(v);
    s->ram[a] = (uint8_t)v;
    s->ram[a + 1] = (uint8_t)((uint32_t)v >> 8);
}

/** @brief A register of the side's pair (left at off, right at off + 2), as a byte offset (the register times 8). */
static int32_t mo(const ps1_spu *s, uint32_t off, uint32_t side) { return (int32_t)(ru(s, off + 2u * side) * 8u); }

int32_t ps1_spu_reverb_side(rl_ps1 *m, uint32_t side, int32_t input)
{
    ps1_spu *s = &m->spu;
    bool on = (s->regs[0x1AA >> 1] & 0x80u) != 0;
    int32_t in = mul(input, r16(s, V_IN + 2u * side));
    int32_t iir = r16(s, V_IIR), wall = r16(s, V_WALL);
    int32_t m_same = mo(s, M_SAME, side), m_diff = mo(s, M_DIFF, side);
    int32_t d_same = get(m, mo(s, D_SAME, side));
    int32_t same_prev = get(m, m_same - 2);
    int32_t d_diff = get(m, mo(s, D_DIFF, side ^ 1u));
    int32_t v = mul(in + mul(d_same, wall) - same_prev, iir) + same_prev;
    if (iir == -0x8000)
        v = -v;
    put(m, m_same, v, on);
    int32_t diff_prev = get(m, m_diff - 2);
    int32_t comb1 = get(m, mo(s, M_COMB1, side));
    v = mul(in + mul(d_diff, wall) - diff_prev, iir) + diff_prev;
    if (iir == -0x8000)
        v = -v;
    put(m, m_diff, v, on);
    int32_t comb2 = get(m, mo(s, M_COMB2, side));
    int32_t comb3 = get(m, mo(s, M_COMB3, side));
    int32_t comb4 = get(m, mo(s, M_COMB4, side));
    int32_t apf1_at = mo(s, M_APF1, side) - (int32_t)(ru(s, D_APF1) * 8u);
    int32_t apf2_at = mo(s, M_APF2, side) - (int32_t)(ru(s, D_APF2) * 8u);
    int32_t apf1_old = get(m, apf1_at);
    int32_t apf2_old = get(m, apf2_at);
    int32_t out = mul(r16(s, V_COMB1), comb1) + mul(r16(s, V_COMB1 + 2), comb2) + mul(r16(s, V_COMB1 + 4), comb3) + mul(r16(s, V_COMB1 + 6), comb4);
    int32_t vapf1 = r16(s, V_APF1), vapf2 = r16(s, V_APF2);
    out = out - mul(vapf1, apf1_old);
    put(m, mo(s, M_APF1, side), out, on);
    out = mul(clamp16(out), vapf1) + apf1_old;
    out = out - mul(vapf2, apf2_old);
    put(m, mo(s, M_APF2, side), out, on);
    out = mul(clamp16(out), vapf2) + apf2_old;
    return mul(clamp16(out), r16(s, EVOL + 2u * side));
}

/* coverage: ps1/modes spu.reverb.buf */
void ps1_spu_reverb_esa(ps1_spu *s)
{
    s->rev_addr = (ru(s, ESA) * 8u) & (RL_PS1_SPU_RAM - 2u);
}

void ps1_spu_reverb_step(rl_ps1 *m, int32_t in_l, int32_t in_r, int32_t *out_l, int32_t *out_r)
{
    ps1_spu *s = &m->spu;
    uint32_t side = (uint32_t)(s->steps & 1u);
    memmove(&s->rev_in[0][1], &s->rev_in[0][0], 38 * sizeof s->rev_in[0][0]);
    memmove(&s->rev_in[1][1], &s->rev_in[1][0], 38 * sizeof s->rev_in[1][0]);
    s->rev_in[0][0] = clamp16(in_l);
    s->rev_in[1][0] = clamp16(in_r);
    memmove(&s->rev_out[0][1], &s->rev_out[0][0], 38 * sizeof s->rev_out[0][0]);
    memmove(&s->rev_out[1][1], &s->rev_out[1][0], 38 * sizeof s->rev_out[1][0]);
    s->rev_out[0][0] = 0;
    s->rev_out[1][0] = 0;
    int64_t acc = 0;
    for (uint32_t i = 0; i < 39; i++)
        acc += (int64_t)FIR[i] * s->rev_in[side][i];
    int32_t in = clamp16((int32_t)(acc >> 15));
    s->rev_out[side][0] = clamp16(ps1_spu_reverb_side(m, side, in));
    if (side == 1)
        s->rev_addr = ((s->rev_addr + 2u) & (RL_PS1_SPU_RAM - 2u)) < ru(s, ESA) * 8u ? ru(s, ESA) * 8u : (s->rev_addr + 2u) & (RL_PS1_SPU_RAM - 2u);
    for (uint32_t k = 0; k < 2; k++) {
        int64_t o = 0;
        for (uint32_t i = 0; i < 39; i++)
            o += (int64_t)FIR[i] * s->rev_out[k][i];
        int32_t v = clamp16((int32_t)((o * 2) >> 15));
        if (k == 0)
            *out_l = v;
        else
            *out_r = v;
    }
}
