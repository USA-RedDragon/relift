/**
 * @file sid.c
 * @brief MOS 6581 and CSG 8580 SID; see sid.h for the model and NOTICE for
 * where each fact and parameter comes from.
 */
#include "sid.h"

#include <math.h>
#include <string.h>

#define ACC_MASK 0xFFFFFFu
#define ACC_MSB 0x800000u
#define ACC_BIT19 0x080000u
#define NOISE_MASK 0x7FFFFFu
#define SID_PI 3.14159265358979323846

/** @brief Cycles per envelope rate step for the sixteen rate codes. */
static const uint16_t rate_period[16] = {
    9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251
};

/** @brief Per-bit data bus hold times in cycles, measured on a 6581 and used for both models. */
static const uint32_t bus_hold[8] = { 12, 26624, 34816, 38912, 7680, 11264, 15360, 43008 };

/** @brief Waveform selections (control bits 4 to 7) that combine two or more waveforms, in table order. */
static const uint8_t combined_selection[RL_SID_COMBINED] = { 3, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15 };

/** @brief Index into an.combined for each waveform selection, or -1 for a single waveform or none. */
static const int8_t combined_index[16] = { -1, -1, -1, 0, -1, 1, 2, 3, -1, 4, 5, 6, 7, 8, 9, 10 };

/** @brief The per-model parameters of the combined waveform line coupling network. */
typedef struct line_params {
    double coupling;
    double skew[16];
    double decay[16];
    double threshold[16];
    double loading[16];
    double tri_load;
    double saw_load;
    double pulse_load;
    double noise_load;
    double interaction;
} line_params;

/** @brief The 6581 network: structure, coupling and driver loads from Breadbin466 (MIT); skew, decay,
 * threshold and loading of the triangle, sawtooth and pulse combinations fitted to published real-chip OSC3
 * dumps (see NOTICE). */
static const line_params line_6581 = {
    0.05931141,
    { 0.09584916, 0.09584916, 0.09584916, 0.041709543, 0.09584916, -0.053657042, -0.027000573, 0.078731243,
      0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916 },
    { 0.8333164, 0.8333164, 0.8333164, 0.23395147, 0.8333164, 0.89213036, 0.92081567, 0.82263212,
      0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164 },
    { 0.23039357, 0.23039357, 0.23039357, 0.76730481, 0.23039357, 0.027070181, 0.22168281, 0.62912868,
      0.23039357, 0.29799863, 0.2778077, 0.28648792, 0.33473923, 0.3270185, 0.31776808, 0.32491357 },
    { 1, 1, 1, 0.58290871, 1, 0.89566825, 0.86052396, 0.22369768,
      1, 2.3, 2.05, 2.55, 2.2, 2.6, 2.45, 2.7 },
    0.08020278,
    0.02190812,
    0.04016286,
    0.00355965,
    1.10
};

/** @brief The 8580 network: the 6581 structure, with the coupling, the triangle, sawtooth and pulse loads, the
 * interaction and the triangle, sawtooth and pulse combinations fitted to published real-chip OSC3 dumps (see
 * NOTICE). */
static const line_params line_8580 = {
    0.026690135,
    { 0.09584916, 0.09584916, 0.09584916, -0.49933272, 0.09584916, 0.14193018, 0.14437447, 0.086294727,
      0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916, 0.09584916 },
    { 0.8333164, 0.8333164, 0.8333164, 0.38318802, 0.8333164, 0.74696318, 0.76893665, 0.74132301,
      0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164, 0.8333164 },
    { 0.23039357, 0.23039357, 0.23039357, 0.13403826, 0.23039357, 0.71375222, 0.64163028, 0.5438984,
      0.23039357, 0.29799863, 0.2778077, 0.28648792, 0.33473923, 0.3270185, 0.31776808, 0.32491357 },
    { 1, 1, 1, 3.6709521, 1, 0.81867889, 1.2957345, 0.59096726,
      1, 2.3, 2.05, 2.55, 2.2, 2.6, 2.45, 2.7 },
    0.036086327,
    0.0098582511,
    0.018073442,
    0.00355965 * 0.45,
    1.101695
};

/** @brief Fills the line-to-line coupling of one combined selection. */
static void line_coupling(const line_params *p, unsigned sel, double coupling[12][12])
{
    for (int d = 0; d < 12; d++) {
        for (int src = 0; src < 12; src++) {
            if (d == src) {
                coupling[d][src] = 0.0;
                continue;
            }
            int sd = src - d;
            int dist = sd < 0 ? -sd : sd;
            double dir = sd < 0 ? -1.0 : 1.0;
            coupling[d][src] = p->coupling * pow(p->decay[sel], (double)(dist - 1)) * (1.0 + dir * p->skew[sel]);
        }
    }
}

/** @brief Settles the twelve waveform lines of one combined selection driven with value and returns the lines left high. */
static uint16_t line_settle(const line_params *p, unsigned sel, double coupling[12][12], uint16_t value)
{
    double load = ((sel & 1) ? p->tri_load : 0.0) + ((sel & 2) ? p->saw_load : 0.0)
        + ((sel & 4) ? p->pulse_load : 0.0) + ((sel & 8) ? p->noise_load : 0.0);
    double charge[12];
    for (int b = 0; b < 12; b++) {
        charge[b] = (double)((value >> b) & 1);
    }
    unsigned sources = (sel & 1) + ((sel >> 1) & 1) + ((sel >> 2) & 1) + ((sel >> 3) & 1);
    double excess = sources > 2 ? (double)(sources - 2) : 0.0;
    double interaction = 1.0 + p->interaction * excess * excess;
    for (int it = 0; it < 3; it++) {
        double prev[12];
        memcpy(prev, charge, sizeof prev);
        for (int d = 0; d < 12; d++) {
            if (prev[d] <= 0.0) {
                continue;
            }
            double discharge = load;
            for (int src = 0; src < 12; src++) {
                discharge += (1.0 - prev[src]) * coupling[d][src];
            }
            double c = prev[d] - discharge * interaction * p->loading[sel];
            charge[d] = c < 0.0 ? 0.0 : (c > 1.0 ? 1.0 : c);
        }
    }
    uint16_t out = 0;
    for (int b = 0; b < 12; b++) {
        if (charge[b] >= p->threshold[sel]) {
            out = (uint16_t)(out | (1u << b));
        }
    }
    return out;
}

/** @brief Solves an n-bit R-2R ladder (2R/R ratio two_r, terminated or open at the LSB) into each bit's share of the output. */
static void ladder_weights(int n, double two_r, bool terminated, double *w)
{
    double lower[12], diag[12], upper[12], rhs[12], c[12], d[12], v[12];
    for (int active = 0; active < n; active++) {
        for (int i = 0; i < n; i++) {
            diag[i] = 1.0 / two_r;
            lower[i] = 0.0;
            upper[i] = 0.0;
            rhs[i] = i == active ? 1.0 / two_r : 0.0;
            if (i == 0 && terminated) {
                diag[i] += 1.0 / two_r;
            }
            if (i > 0) {
                diag[i] += 1.0;
                lower[i] = -1.0;
            }
            if (i + 1 < n) {
                diag[i] += 1.0;
                upper[i] = -1.0;
            }
        }
        c[0] = upper[0] / diag[0];
        d[0] = rhs[0] / diag[0];
        for (int i = 1; i < n; i++) {
            double den = diag[i] - lower[i] * c[i - 1];
            c[i] = i + 1 < n ? upper[i] / den : 0.0;
            d[i] = (rhs[i] - lower[i] * d[i - 1]) / den;
        }
        v[n - 1] = d[n - 1];
        for (int i = n - 2; i >= 0; i--) {
            v[i] = d[i] - c[i] * v[i + 1];
        }
        w[active] = v[n - 1];
    }
}

/** @brief The ladder output for code, with off bits leaking leak of their weight. */
static double ladder_value(unsigned code, int n, const double *w, double leak)
{
    double sum = 0.0;
    for (int b = 0; b < n; b++) {
        sum += ((code >> b) & 1) ? w[b] : leak * w[b];
    }
    return sum;
}

/** @brief The 6581 filter's logistic inverter transfer (Breadbin466 measurement). */
static double inverter_out(double vin)
{
    const double vmin = 0.8227756, vmax = 10.412254, vq = 4.4323606, steep = 2.9448798;
    double mid = vq - log((vmax - vmin) / (vq - vmin) - 1.0) / steep;
    return vmin + (vmax - vmin) / (1.0 + exp(steep * (vin - mid)));
}

/** @brief The 6581 inverter's small-signal slope at vin. */
static double inverter_slope(double vin)
{
    const double vmin = 0.8227756, vmax = 10.412254, steep = 2.9448798;
    double r = inverter_out(vin);
    return steep * (vmax - r) * (r - vmin) / (vmax - vmin);
}

/** @brief The 6581 cutoff in Hz at operating level op (0 to 1) for a cutoff DAC position (0 to 2047). */
static double cutoff_6581(double position, double op)
{
    const double floor_hz = 257.11612, sat_hz = 20199.891, centre = 908.0, width = 145.0;
    double zero = 1.0 / (1.0 + exp(centre / width));
    double cur = 1.0 / (1.0 + exp(-(position - centre) / width));
    double norm = (cur - zero) / (1.0 - zero);
    norm = norm < 0.0 ? 0.0 : (norm > 1.0 ? 1.0 : norm);
    double base = floor_hz + (sat_hz - floor_hz) * norm;
    double bias = 4.4323606 + (10.412254 - 4.4323606) * 0.246 * op;
    double slope = inverter_slope(bias);
    slope = slope < 0.08 ? 0.08 : (slope > 6.0 ? 6.0 : slope);
    double mob = 1.0 - 0.105 * op - 0.025 * op * op + 0.016 * slope;
    mob = mob < 0.76 ? 0.76 : (mob > 1.12 ? 1.12 : mob);
    double f = base * mob * 0.88;
    return f < 18.0 ? 18.0 : (f > 19800.0 ? 19800.0 : f);
}

/** @brief Builds the per-model tables. */
static void build_tables(rl_sid *s)
{
    rl_sid_analog *a = &s->an;
    bool m6581 = s->model == RL_SID_MODEL_6581;
    double clock = s->clock_hz > 0 ? (double)s->clock_hz : 985248.0;
    double ww[12], we[8];
    if (m6581) {
        static const double trim[12] = { 1, 1, 1, 1, 1, 1, 1, 1.077, 1.080, 1.05771782, 1.0471115, 1.034347076 };
        ladder_weights(12, 2.02, false, ww);
        for (int b = 0; b < 12; b++) {
            ww[b] *= trim[b];
        }
        ladder_weights(8, 2.02, false, we);
    } else {
        ladder_weights(12, 1.986, true, ww);
        ladder_weights(8, 1.979, true, we);
    }
    double leak = m6581 ? 0.007085218 : 0.0;
    double wfull = ladder_value(0xFFF, 12, ww, leak);
    double wzero = ladder_value(0, 12, ww, leak);
    for (unsigned c = 0; c < 4096; c++) {
        double x = (ladder_value(c, 12, ww, leak) - wzero) / (wfull - wzero);
        if (m6581) {
            double h = 1.0 - x;
            x = x + 0.0543 * x * h - 0.018 * x * x * h;
        }
        a->wave_dac[c] = (float)x;
    }
    double efull = ladder_value(0xFF, 8, we, leak);
    double ezero = ladder_value(0, 8, we, leak);
    for (unsigned c = 0; c < 256; c++) {
        double x = (ladder_value(c, 8, we, leak) - ezero) / (efull - ezero);
        if (m6581) {
            x -= 1.0047823 * pow(x, 4.3164767) * (1.0 - x);
            x = x < 0.0 ? 0.0 : x;
        }
        a->env_dac[c] = (float)x;
    }
    if (m6581) {
        a->wave_zero = a->wave_dac[866];
        a->voice_dc = (float)((5.146194 - 4.4323606) / 1.4398776);
    } else {
        a->wave_zero = a->wave_dac[0x800];
        a->voice_dc = 0.0f;
    }
    if (m6581) {
        static const double vw[4] = { 1.0, 2.0406976, 4.179677, 8.836269 };
        double total = vw[0] + vw[1] + vw[2] + vw[3];
        for (unsigned v = 0; v < 16; v++) {
            double g = 0.0;
            for (int b = 0; b < 4; b++) {
                g += ((v >> b) & 1) ? vw[b] : 0.0;
            }
            a->vol_gain[v] = (float)(g / total);
        }
    } else {
        for (unsigned v = 0; v < 16; v++) {
            a->vol_gain[v] = (float)v / 15.0f;
        }
    }
    if (m6581) {
        double fw[12];
        ladder_weights(12, 1.879, false, fw);
        double z = ladder_value(0x800, 12, fw, leak);
        double f = ladder_value(0xFFF, 12, fw, leak);
        for (unsigned fc = 0; fc < 2048; fc++) {
            double pos = (ladder_value(0x800 | fc, 12, fw, leak) - z) / (f - z) * 2047.0;
            a->cutoff_w[fc] = (float)(2.0 * sin(SID_PI * cutoff_6581(pos, 0.0) / clock));
        }
        for (unsigned r = 0; r < 16; r++) {
            double inv = 1.0 - (double)r / 15.0;
            a->damping[r] = (float)(0.39 + (1.84 - 0.39) * pow(inv, 1.08));
        }
        double f0 = cutoff_6581(1024.0, 0.0);
        for (unsigned l = 0; l < 16; l++) {
            a->mobility[l] = (float)(cutoff_6581(1024.0, (double)l / 15.0) / f0);
        }
        a->level_scale = 15.0f;
    } else {
        for (unsigned fc = 0; fc < 2048; fc++) {
            double hz = 30.0 + (12000.0 - 30.0) * (double)fc / 2047.0;
            a->cutoff_w[fc] = (float)(2.0 * sin(SID_PI * hz / clock));
        }
        for (unsigned r = 0; r < 16; r++) {
            a->damping[r] = (float)(sqrt(2.0) * pow(2.0, -(double)r / 8.0));
        }
        for (unsigned l = 0; l < 16; l++) {
            a->mobility[l] = 1.0f;
        }
        a->level_scale = 0.0f;
    }
    a->ext_lp_k = (float)(1.0 - exp(-2.0 * SID_PI * 16000.0 / clock));
    a->ext_hp_k = (float)(1.0 - exp(-2.0 * SID_PI * 1.6 / clock));
    a->out_scale = 1.0f / 3.0f;
    const line_params *lp = m6581 ? &line_6581 : &line_8580;
    for (int i = 0; i < RL_SID_COMBINED; i++) {
        unsigned sel = combined_selection[i];
        double coupling[12][12];
        line_coupling(lp, sel, coupling);
        for (unsigned v = 0; v < 4096; v++) {
            a->combined[i][v] = v ? line_settle(lp, sel, coupling, (uint16_t)v) : 0;
        }
    }
}

#define NEVER UINT64_MAX
#define CHARGE_MAX 65535u
#define NOISE_LOGIC 32768u
#define NOISE_LEAK_CYCLES 65536u
#define NOISE_PULSE_DIVISOR 14u
#define NOISE_PULSE_RETAINED (0x0FFFu & ~0x0070u)
#define FLOAT_LEAK_CYCLES 8192u
#define FLOAT_THRESHOLD 18000u

/** @brief Noise register stages (numbered in shift-right order) feeding waveform lines 11 down to 4. */
static const uint8_t noise_taps[8] = { 2, 4, 8, 11, 13, 17, 20, 22 };

/** @brief Cycles the waveform lines hold their level once no waveform is selected, by model. */
static const uint32_t float_hold[2] = { 1137140u, 4548560u };

/** @brief The waveform lines the noise register drives. */
static uint16_t noise_project(uint32_t n)
{
    uint16_t out = 0;
    for (int i = 0; i < 8; i++) {
        out = (uint16_t)(out | (((n >> noise_taps[i]) & 1u) << (11 - i)));
    }
    return out;
}

/** @brief Resets the noise register to its power-up state. */
static void noise_init(rl_sid_voice *v)
{
    v->noise = 0x3FFFFFu;
    for (int i = 0; i < 23; i++) {
        v->noise_charge[i] = ((v->noise >> i) & 1u) ? CHARGE_MAX : 0;
    }
    memcpy(v->noise_captured_charge, v->noise_charge, sizeof v->noise_charge);
    v->noise_visible = noise_project(v->noise);
    v->noise_captured = v->noise;
    v->noise_transfer_at = NEVER;
    v->noise_normal_transfer_at = NEVER;
    v->noise_next_leak = NEVER;
}

/** @brief TEST set: shifting stops and the stage charges start to relax. */
static void noise_enter_test(rl_sid_voice *v)
{
    v->noise_captured = v->noise;
    v->noise_transfer_at = NEVER;
    v->noise_normal_transfer_at = NEVER;
    memcpy(v->noise_captured_charge, v->noise_charge, sizeof v->noise_charge);
    v->noise_next_leak = v->cycle + NOISE_LEAK_CYCLES;
}

/** @brief TEST cleared: the surviving charges become logic levels and one shift follows with the feedback forced. */
static void noise_leave_test(rl_sid_voice *v)
{
    uint32_t sampled = 0;
    for (int i = 0; i < 23; i++) {
        if (v->noise_charge[i] >= NOISE_LOGIC) {
            sampled |= 1u << i;
        }
    }
    v->noise = sampled & NOISE_MASK;
    v->noise_visible = noise_project(v->noise);
    v->noise_captured = v->noise | 1u;
    memcpy(v->noise_captured_charge, v->noise_charge, sizeof v->noise_charge);
    v->noise_captured_charge[0] = CHARGE_MAX;
    v->noise_transfer_at = v->cycle + 1;
    v->noise_next_leak = NEVER;
}

/** @brief Captures the register when accumulator bit 19 rises; the shift lands two cycles later. */
static void noise_clock(rl_sid_voice *v, uint32_t rising)
{
    if (!(rising & ACC_BIT19) || v->noise_transfer_at != NEVER) {
        return;
    }
    v->noise_captured = v->noise;
    memcpy(v->noise_captured_charge, v->noise_charge, sizeof v->noise_charge);
    v->noise_transfer_at = v->cycle + 2;
    v->noise_normal_transfer_at = v->noise_transfer_at;
}

/** @brief Completes a pending shift. */
static void noise_transfer(rl_sid_voice *v)
{
    if (v->noise_transfer_at == NEVER || v->cycle < v->noise_transfer_at) {
        return;
    }
    uint32_t fb = (v->noise_captured ^ (v->noise_captured >> 5)) & 1u;
    for (int i = 0; i < 22; i++) {
        v->noise_charge[i] = v->noise_captured_charge[i + 1];
    }
    v->noise_charge[22] = fb ? CHARGE_MAX : 0;
    v->noise = ((v->noise_captured >> 1) | (fb << 22)) & NOISE_MASK;
    v->noise_visible = noise_project(v->noise);
    v->noise_transfer_at = NEVER;
}

/** @brief Under TEST the stage charges slowly rise until they read as ones. */
static void noise_relax(rl_sid_voice *v)
{
    if (v->noise_next_leak == NEVER || v->cycle < v->noise_next_leak) {
        return;
    }
    uint64_t steps = (v->cycle - v->noise_next_leak) / NOISE_LEAK_CYCLES + 1;
    v->noise_next_leak += steps * NOISE_LEAK_CYCLES;
    bool changed = false;
    for (uint64_t k = 0; k < steps; k++) {
        for (int i = 0; i < 23; i++) {
            uint16_t q = v->noise_charge[i];
            if (q < CHARGE_MAX) {
                unsigned inc = (CHARGE_MAX - q) / 23u;
                inc = inc ? inc : 1u;
                unsigned nq = q + inc;
                v->noise_charge[i] = (uint16_t)(nq > CHARGE_MAX ? CHARGE_MAX : nq);
            }
            if (v->noise_charge[i] >= NOISE_LOGIC && !(v->noise & (1u << i))) {
                v->noise |= 1u << i;
                changed = true;
            }
        }
    }
    if (changed) {
        v->noise_visible = noise_project(v->noise);
        if (v->noise_transfer_at == NEVER) {
            v->noise_captured = v->noise;
            memcpy(v->noise_captured_charge, v->noise_charge, sizeof v->noise_charge);
        }
    }
}

/** @brief Under TEST a grounded line coupled through the pulse node partly discharges its stage. */
static void noise_pulse_coupling(rl_sid_voice *v, uint16_t wave)
{
    for (int i = 0; i < 8; i++) {
        if (!(wave & (1u << (11 - i)))) {
            uint16_t *q = &v->noise_charge[noise_taps[i]];
            unsigned d = *q / NOISE_PULSE_DIVISOR;
            d = d ? d : 1u;
            *q = (uint16_t)(*q > d ? *q - d : 0);
        }
    }
}

/** @brief Combined waveforms pull low the noise stages whose lines read low. */
static void noise_pull_down(rl_sid_voice *v, uint16_t wave)
{
    bool capture = v->noise_transfer_at != NEVER && v->noise_transfer_at <= v->cycle + 1;
    for (int i = 0; i < 8; i++) {
        if (wave & (1u << (11 - i))) {
            continue;
        }
        unsigned st = noise_taps[i];
        v->noise_charge[st] = 0;
        v->noise &= ~(1u << st);
        if (capture) {
            v->noise_captured_charge[st] = 0;
            v->noise_captured &= ~(1u << st);
        }
    }
    v->noise &= NOISE_MASK;
    v->noise_captured &= NOISE_MASK;
    v->noise_visible = noise_project(v->noise);
}

/** @brief No waveform selected: the lines keep the last code for the hold time and then leak away. */
static void float_capture(rl_sid *s, rl_sid_voice *v)
{
    v->float_value = v->last_sample & 0xFFFu;
    for (int b = 0; b < 12; b++) {
        v->float_charge[b] = (v->float_value >> b) & 1u ? CHARGE_MAX : 0;
    }
    v->float_hold_until = v->cycle + float_hold[s->model];
    v->float_next_leak = v->float_hold_until + FLOAT_LEAK_CYCLES;
}

/** @brief A selected waveform drives the lines again. */
static void float_clear(rl_sid_voice *v)
{
    v->float_value = 0;
    memset(v->float_charge, 0, sizeof v->float_charge);
    v->float_hold_until = NEVER;
    v->float_next_leak = NEVER;
}

/** @brief The floating lines' code this cycle. */
static uint16_t float_sample(rl_sid_voice *v)
{
    if (!v->float_value || v->cycle < v->float_hold_until || v->cycle < v->float_next_leak) {
        return v->float_value;
    }
    uint64_t steps = (v->cycle - v->float_next_leak) / FLOAT_LEAK_CYCLES + 1;
    v->float_next_leak += steps * FLOAT_LEAK_CYCLES;
    for (uint64_t k = 0; k < steps; k++) {
        for (int b = 0; b < 12; b++) {
            unsigned q = v->float_charge[b];
            unsigned d = q / 12u;
            d = d ? d : 1u;
            v->float_charge[b] = (uint16_t)(q > d ? q - d : 0);
        }
    }
    uint16_t kept = 0;
    for (int b = 0; b < 12; b++) {
        if (v->float_charge[b] >= FLOAT_THRESHOLD) {
            kept = (uint16_t)(kept | (1u << b));
        }
    }
    v->float_value = kept;
    if (!kept) {
        v->float_next_leak = NEVER;
    }
    return kept;
}

/** @brief Whether R0 selects the attack rate this cycle; a rise the gate has already dropped from never reaches it. */
static bool env_rising_rate(const rl_sid_voice *v)
{
    return v->motion_delay == 1 ? v->requested == RL_SID_RISING && v->gate_a : v->motion == RL_SID_RISING;
}

/** @brief Whether an envelope step this cycle counts up. */
static bool env_attacking(const rl_sid_voice *v)
{
    return v->motion == RL_SID_RISING || (v->motion_delay == 1 && v->requested == RL_SID_RISING && v->gate_a);
}

/** @brief Selects the rate comparator from R0 and GATE. */
static void env_refresh_rate(rl_sid_voice *v)
{
    uint8_t rate = env_rising_rate(v) ? v->attack : (v->decay_sel ? v->decay : v->release);
    v->rate_target = (uint16_t)(rate_period[rate] - 1u);
}

/** @brief Queues the exponential divider change at the breakpoint codes. */
static void env_select_divider(rl_sid_voice *v)
{
    switch (v->env) {
    case 0xFF:
    case 0x00:
        v->queued_div = 1;
        break;
    case 0x5D:
        v->queued_div = 2;
        break;
    case 0x36:
        v->queued_div = 4;
        break;
    case 0x1A:
        v->queued_div = 8;
        break;
    case 0x0E:
        v->queued_div = 16;
        break;
    case 0x06:
        v->queued_div = 30;
        break;
    default:
        v->queued_div = 0;
        break;
    }
}

/** @brief Advances the 15-bit rate counter, flagging a comparator match. */
static void env_rate_step(rl_sid_voice *v)
{
    if (v->rate_phase == v->rate_target) {
        v->rate_matched = true;
    } else {
        v->rate_phase++;
        if (v->rate_phase == 32767u) {
            v->rate_phase = 0;
        }
    }
}

/** @brief One phi2 cycle of a voice's envelope generator; a pending step blocks the divider, and either blocks the rate counter reset. */
static void envelope_clock(rl_sid_voice *v)
{
    v->env_readback = v->env;
    if (!v->queued_div && !v->gate_hold && v->gate_in == v->gate_a && v->gate_a == v->gate_b && !v->motion_delay
        && !v->amp_delay && !v->curve_delay && !v->rate_matched) {
        env_rate_step(v);
        return;
    }
    if (v->queued_div) {
        v->curve_div = v->queued_div;
        v->queued_div = 0;
    }
    bool rose = !v->gate_b && v->gate_a;
    bool fell = v->gate_b && !v->gate_a;
    bool held = v->gate_hold;
    v->gate_b = v->gate_a;
    if (held) {
        v->gate_hold = false;
    } else {
        v->gate_a = v->gate_in;
    }
    if (rose) {
        v->requested = RL_SID_RISING;
        v->motion_delay = 2;
    } else if (fell) {
        v->requested = RL_SID_FALLING_TO_ZERO;
        v->motion_delay = v->motion == RL_SID_RISING ? 2 : 1;
    }
    if (v->motion_delay) {
        v->motion_delay--;
        if (!(v->requested == RL_SID_RISING && v->motion_delay == 1) && v->motion_delay == 0) {
            v->motion = v->requested;
        }
        env_refresh_rate(v);
    }
    bool busy = false;
    if (v->amp_delay) {
        v->amp_delay--;
        busy = v->amp_delay == 0;
        if (busy && !v->floor_hold) {
            if (env_attacking(v)) {
                v->env++;
                if (v->env == 0xFF) {
                    v->requested = RL_SID_FALLING_TO_SUSTAIN;
                    v->motion_delay = 3;
                }
                env_select_divider(v);
            } else if (v->motion == RL_SID_FALLING_TO_SUSTAIN && v->gate_in) {
                if (v->env != v->sustain) {
                    v->env--;
                    v->floor_hold = v->env == 0;
                    env_select_divider(v);
                }
            } else {
                v->env--;
                v->floor_hold = v->env == 0;
                env_select_divider(v);
            }
        }
    }
    if (!busy && v->curve_delay) {
        v->curve_delay--;
        if (!v->curve_delay) {
            busy = true;
            v->curve_count = 0;
            if (!env_attacking(v) && (v->motion != RL_SID_FALLING_TO_SUSTAIN || !v->gate_in || v->env != v->sustain)) {
                v->amp_delay = 1;
            }
        }
    }
    if (!busy && v->rate_matched) {
        v->rate_matched = false;
        v->rate_phase = 0;
        if (env_rising_rate(v)) {
            v->curve_count = 0;
            v->amp_delay = 2;
        } else if (!v->floor_hold) {
            v->curve_count++;
            if (v->curve_count == v->curve_div) {
                v->curve_delay = v->curve_div == 1 ? 1 : 2;
            }
        }
    }
    env_rate_step(v);
    if (held && v->gate_in) {
        v->decay_sel = true;
        env_refresh_rate(v);
    }
}

/** @brief The accumulator step of one voice. */
static void wave_clock(rl_sid_voice *v)
{
    v->cycle++;
    v->acc_prev = v->acc;
    if (v->test) {
        v->acc = 0;
        v->msb_rising = false;
        noise_relax(v);
        return;
    }
    noise_transfer(v);
    uint32_t old = v->acc;
    v->acc = (old + v->freq) & ACC_MASK;
    uint32_t rising = ~old & v->acc;
    v->msb_rising = (rising & ACC_MSB) != 0;
    noise_clock(v, rising);
}

/** @brief Evaluates, feeds back and latches the waveform lines of one voice; mod is the modulating voice's accumulator. */
static uint16_t wave_output(rl_sid *s, rl_sid_voice *v, uint32_t mod)
{
    uint16_t phase = (uint16_t)((v->acc >> 12) & 0xFFFu);
    uint16_t shown = s->model == RL_SID_MODEL_8580 ? (uint16_t)((v->acc_prev >> 12) & 0xFFFu) : phase;
    unsigned sel = v->wave & 15u;
    uint16_t out;
    if (!sel) {
        out = float_sample(v);
    } else {
        bool ring = v->ring && (sel & 1u) && !(sel & 2u);
        uint16_t tp = ring && !(mod & ACC_MSB) ? (uint16_t)(shown ^ 0x800u) : shown;
        uint16_t tri = (uint16_t)(((tp & 0x800u) ? ~tp : tp) << 1) & 0xFFFu;
        uint16_t pulse = v->test ? 0xFFFu : v->pulse_out;
        out = 0xFFF;
        if (sel & 1u) {
            out &= tri;
        }
        if (sel & 2u) {
            out &= shown;
        }
        if (sel & 4u) {
            out &= pulse;
        }
        if (sel & 8u) {
            out &= v->noise_visible;
        }
        int ci = combined_index[sel];
        if (ci >= 0 && sel != 9u) {
            out = s->an.combined[ci][out];
        }
    }
    v->pulse_out = phase >= v->pw ? 0xFFFu : 0;
    out &= 0xFFFu;
    if (s->model == RL_SID_MODEL_6581 && (sel & 2u) && combined_index[sel] >= 0 && !(out & 0x800u)) {
        v->acc &= ~ACC_MSB;
        v->msb_rising = false;
    }
    if (v->test && (sel & 0xCu) == 0xCu && (sel & 3u)) {
        noise_pulse_coupling(v, out);
    }
    bool aperture = v->noise_normal_transfer_at != NEVER && v->cycle <= v->noise_normal_transfer_at
        && v->cycle + 1 >= v->noise_normal_transfer_at;
    bool driven = (sel & 8u) && (sel & 7u) && !v->test;
    if (driven && (sel != 0xCu || aperture)) {
        noise_pull_down(v, out);
    }
    v->last_sample = out;
    v->readback = out;
    return out;
}

/** @brief One phi2 cycle of the analog side; returns the board output. */
static float analog_clock(rl_sid *s)
{
    rl_sid_analog *a = &s->an;
    float vo[3];
    for (int i = 0; i < 3; i++) {
        const rl_sid_voice *v = &s->voice[i];
        vo[i] = (a->wave_dac[s->wave_now[i]] - a->wave_zero) * a->env_dac[v->env] + a->voice_dc;
    }
    uint8_t filt = s->regs[RL_SID_RES_FILT];
    uint8_t mv = s->regs[RL_SID_MODE_VOL];
    unsigned mode = mv >> 4;
    float vi = 0.0f, vnf = 0.0f;
    for (int i = 0; i < 3; i++) {
        if (filt & (1u << i)) {
            vi += vo[i];
        } else if (i != 2 || !(mode & RL_SID_FILTER_3OFF)) {
            vnf += vo[i];
        }
    }
    unsigned fc = ((unsigned)s->regs[RL_SID_FC_HI] << 3) | (s->regs[RL_SID_FC_LO] & 7u);
    float w = a->cutoff_w[fc];
    if (a->level_scale > 0.0f) {
        float lvl = (a->vlp < 0.0f ? -a->vlp : a->vlp) * a->level_scale;
        unsigned li = lvl >= 15.0f ? 15u : (unsigned)lvl;
        w *= a->mobility[li];
    }
    float damp = a->damping[filt >> 4];
    float vhp = a->vbp * damp - a->vlp - vi;
    a->vbp -= w * vhp;
    a->vlp -= w * a->vbp;
    float vf = 0.0f;
    if (mode & RL_SID_FILTER_LP) {
        vf += a->vlp;
    }
    if (mode & RL_SID_FILTER_BP) {
        vf += a->vbp;
    }
    if (mode & RL_SID_FILTER_HP) {
        vf += vhp;
    }
    float mix = (vnf + vf) * a->vol_gain[mv & 15u] * a->out_scale;
    a->ext_lp += a->ext_lp_k * (mix - a->ext_lp);
    a->ext_hp += a->ext_hp_k * (a->ext_lp - a->ext_hp);
    return a->ext_lp - a->ext_hp;
}

/** @brief One phi2 cycle of the whole chip. */
static float chip_clock(rl_sid *s)
{
    rl_sid_voice *v = s->voice;
    for (int i = 0; i < 3; i++) {
        wave_clock(&v[i]);
    }
    for (int i = 0; i < 3; i++) {
        envelope_clock(&v[i]);
    }
    for (int i = 0; i < 3; i++) {
        const rl_sid_voice *m = &v[(i + 2) % 3];
        s->wave_now[i] = wave_output(s, &v[i], s->model == RL_SID_MODEL_8580 ? m->acc_prev : m->acc);
    }
    bool rising[3] = { v[0].msb_rising, v[1].msb_rising, v[2].msb_rising };
    for (int i = 0; i < 3; i++) {
        int src = (i + 2) % 3;
        int srcsrc = (i + 1) % 3;
        if (rising[src] && v[i].sync && !(v[src].sync && rising[srcsrc])) {
            v[i].acc = 0;
            v[i].msb_rising = false;
        }
    }
    return analog_clock(s);
}

/** @brief Appends one output sample to the ring. */
static void push_sample(rl_sid *s, float x)
{
    if (s->ring_len == RL_SID_RING) {
        s->ring_head = (s->ring_head + 1) % RL_SID_RING;
        s->ring_len--;
        s->dropped++;
    }
    s->ring[(s->ring_head + s->ring_len) % RL_SID_RING] = x;
    s->ring_len++;
}

/** @brief Puts a voice in its power-up state. */
static void voice_power_up(rl_sid_voice *v)
{
    memset(v, 0, sizeof *v);
    v->acc = 0x555555u;
    v->acc_prev = v->acc;
    v->pulse_out = 0xFFF;
    v->env = 0xAA;
    v->env_readback = 0xAA;
    v->motion = RL_SID_FALLING_TO_ZERO;
    v->requested = RL_SID_FALLING_TO_ZERO;
    v->rate_target = (uint16_t)(rate_period[0] - 1u);
    v->curve_div = 1;
    v->rate_matched = true;
    v->float_hold_until = NEVER;
    v->float_next_leak = NEVER;
    noise_init(v);
}

void rl_sid_init(rl_sid *s, int clock_hz, int rate, float magnitude)
{
    memset(s, 0, sizeof *s);
    s->clock_hz = clock_hz;
    s->sound_hz = rate;
    s->sample_mag = magnitude;
    s->model = RL_SID_MODEL_6581;
    s->pot_x = 0xFF;
    s->pot_y = 0xFF;
    build_tables(s);
    for (int i = 0; i < 3; i++) {
        voice_power_up(&s->voice[i]);
    }
    rl_sid_reset(s);
}

void rl_sid_set_model(rl_sid *s, rl_sid_model model)
{
    s->model = model == RL_SID_MODEL_8580 ? RL_SID_MODEL_8580 : RL_SID_MODEL_6581;
    build_tables(s);
}

void rl_sid_reset(rl_sid *s)
{
    memset(s->regs, 0, sizeof s->regs);
    for (int i = 0; i < 3; i++) {
        rl_sid_voice *v = &s->voice[i];
        uint32_t acc = v->acc;
        uint8_t env = v->env;
        uint16_t phase = v->rate_phase;
        bool matched = v->rate_matched;
        uint64_t cycle = v->cycle;
        voice_power_up(v);
        v->cycle = cycle;
        v->acc = acc;
        v->acc_prev = acc;
        v->env = env;
        v->env_readback = env;
        v->rate_phase = phase;
        v->rate_matched = matched;
        v->floor_hold = env == 0;
        s->wave_now[i] = 0;
    }
    s->bus_value = 0;
    s->bus_cycle = s->cycle;
    s->an.vbp = 0.0f;
    s->an.vlp = 0.0f;
    s->an.ext_lp = 0.0f;
    s->an.ext_hp = 0.0f;
    s->last_out = 0.0f;
    s->rate_phase = 0;
    s->sample_accum = 0.0;
    s->sample_accum_count = 0;
}

void rl_sid_run(rl_sid *s, uint64_t cycle)
{
    while (s->cycle < cycle) {
        float x = chip_clock(s);
        s->last_out = x;
        s->sample_accum += (double)x;
        s->sample_accum_count++;
        s->cycle++;
        if (s->sound_hz > 0 && s->clock_hz > 0) {
            s->rate_phase += (uint64_t)s->sound_hz;
            if (s->rate_phase >= (uint64_t)s->clock_hz) {
                s->rate_phase -= (uint64_t)s->clock_hz;
                push_sample(s, (float)(s->sample_accum / (double)s->sample_accum_count) * s->sample_mag);
                s->sample_accum = 0.0;
                s->sample_accum_count = 0;
            }
        }
    }
}

/** @brief Applies a control register write to voice i. */
static void write_ctrl(rl_sid_voice *v, uint8_t value)
{
    bool old_test = v->test;
    uint8_t old_wave = v->wave;
    v->sync = (value & RL_SID_CTRL_SYNC) != 0;
    v->ring = (value & RL_SID_CTRL_RINGMOD) != 0;
    v->test = (value & RL_SID_CTRL_TEST) != 0;
    v->wave = value >> 4;
    if (!old_test && v->test) {
        noise_enter_test(v);
    } else if (old_test && !v->test) {
        uint8_t cont = old_wave & v->wave;
        if (cont & 8u) {
            if (cont & 3u) {
                noise_pull_down(v, v->last_sample);
            } else if ((cont & 4u) && (old_wave & 3u)) {
                noise_pull_down(v, (uint16_t)(v->last_sample | NOISE_PULSE_RETAINED));
            }
        }
        noise_leave_test(v);
    }
    bool gate = (value & RL_SID_CTRL_GATE) != 0;
    if (gate && !v->gate_in) {
        v->floor_hold = false;
        uint8_t div = v->queued_div ? v->queued_div : v->curve_div;
        if (v->rate_matched || v->curve_delay == 2) {
            v->amp_delay = div == 1 || v->curve_delay == 2 ? 2 : 4;
        }
        v->gate_hold = v->curve_delay == 1;
        v->decay_sel = v->decay_sel || !v->gate_hold;
    } else if (!gate && v->gate_in && !(v->gate_a && !v->gate_b)) {
        v->decay_sel = false;
    }
    v->gate_in = gate;
    env_refresh_rate(v);
}

void rl_sid_write(rl_sid *s, unsigned reg, uint8_t value)
{
    reg &= 31u;
    s->bus_value = value;
    s->bus_cycle = s->cycle;
    if (reg >= RL_SID_POT_X) {
        return;
    }
    s->regs[reg] = value;
    if (reg <= RL_SID_V3_SUSREL) {
        rl_sid_voice *v = &s->voice[reg / 7u];
        switch (reg % 7u) {
        case 0:
            v->freq = (uint16_t)((v->freq & 0xFF00u) | value);
            break;
        case 1:
            v->freq = (uint16_t)((v->freq & 0x00FFu) | ((unsigned)value << 8));
            break;
        case 2:
            v->pw = (uint16_t)((v->pw & 0x0F00u) | value);
            break;
        case 3:
            v->pw = (uint16_t)((v->pw & 0x00FFu) | (((unsigned)value & 15u) << 8));
            break;
        case 4:
            if (!(value >> 4) && v->wave) {
                float_capture(s, v);
            } else if ((value >> 4) && !v->wave) {
                float_clear(v);
            }
            write_ctrl(v, value);
            break;
        case 5:
            v->attack = value >> 4;
            v->decay = value & 15u;
            if (v->gate_in || !v->decay_sel) {
                env_refresh_rate(v);
            }
            break;
        default:
            v->sustain = (uint8_t)((value & 0xF0u) | (value >> 4));
            v->release = value & 15u;
            v->decay_sel = v->gate_in;
            env_refresh_rate(v);
            break;
        }
    }
}

uint8_t rl_sid_peek(const rl_sid *s, unsigned reg)
{
    switch (reg & 31u) {
    case RL_SID_POT_X:
        return s->pot_x;
    case RL_SID_POT_Y:
        return s->pot_y;
    case RL_SID_OSC3:
        return (uint8_t)(s->voice[2].readback >> 4);
    case RL_SID_ENV3:
        return s->voice[2].env_readback;
    default:
        break;
    }
    uint64_t age = s->cycle - s->bus_cycle;
    uint8_t v = 0;
    for (int b = 0; b < 8; b++) {
        if (((s->bus_value >> b) & 1) && age < bus_hold[b]) {
            v = (uint8_t)(v | (1u << b));
        }
    }
    return v;
}

uint8_t rl_sid_read(rl_sid *s, unsigned reg)
{
    uint8_t v = rl_sid_peek(s, reg);
    unsigned r = reg & 31u;
    if (r >= RL_SID_POT_X && r <= RL_SID_ENV3) {
        s->bus_value = v;
        s->bus_cycle = s->cycle;
    }
    return v;
}

void rl_sid_set_pot(rl_sid *s, uint8_t x, uint8_t y)
{
    s->pot_x = x;
    s->pot_y = y;
}

size_t rl_sid_samples(rl_sid *s, float *out, size_t max)
{
    size_t n = s->ring_len < max ? s->ring_len : max;
    for (size_t i = 0; i < n; i++) {
        out[i] = s->ring[(s->ring_head + i) % RL_SID_RING];
    }
    s->ring_head = (s->ring_head + n) % RL_SID_RING;
    s->ring_len -= n;
    return n;
}
