/**
 * @file apu.c
 * @brief The sound unit: the four tone channels, the two Direct Sound
 * latches, the mixer and the bias, caught up to the tick of each access.
 *
 * The behavior follows the register layouts of GBATEK "GBA Sound Controller"
 * and the timing of the NanoBoyAdvance oracle, which the tests compare
 * sample for sample (no code is shared with it). Time is the system clock
 * (16.777216 MHz): the mixer makes a sample every 512 >> resolution ticks, the
 * frame sequencer steps every 32768 ticks, and each tone channel changes its
 * output at the tick its own period ends. Events at one tick run in the order
 * mixer, sequencer, channel 1 to 4.
 *
 * The mixer's samples are signed values in -512 to 511 (the 10-bit output
 * around the bias level). A ring of them at 32768 Hz (the means of the
 * samples of a higher resolution) is what rl_gba_audio_take gives the host.
 */
#include "gba_int.h"

#include <string.h>

enum { CH_SQ1, CH_SQ2, CH_WAVE, CH_NOISE };
enum { MIX_EV = 0, SEQ_EV = 1, GEN_EV = 2 };

static const int8_t duty_hi[4][8] = {
    {1, 0, 0, 0, 0, 0, 0, 0}, {1, 1, 0, 0, 0, 0, 0, 0}, {1, 1, 1, 1, 0, 0, 0, 0}, {1, 1, 1, 1, 1, 1, 0, 0},
};

static unsigned mix_interval(const gba_apu *a) { return 512u >> a->bias_res; }

static void ch_reset(gba_apu_ch *c, int default_length, bool has_env, bool has_sweep)
{
    memset(c, 0, sizeof *c);
    c->length_default = default_length;
    c->env_enabled = has_env;
    c->sweep_enabled = has_sweep;
    c->ev = GBA_NONE;
}

static void ch_restart(gba_apu_ch *c)
{
    if (c->length == 0)
        c->length = c->length_default;
    if (c->sweep_enabled) {
        c->shadow_freq = c->freq;
        c->sweep_step = c->sweep_div;
        c->sweep_active = c->sweep_shift != 0 || c->sweep_div != 0;
    }
    c->env_step = c->env_div;
    c->env_vol = c->env_init;
    c->env_active = c->env_enabled;
    c->on = true;
    c->step = 0;
}

static bool ch_on(const gba_apu_ch *c, unsigned n) { return n == CH_WAVE ? c->playing && c->on : c->on; }

static void ch_tick(gba_apu_ch *c)
{
    if ((c->step & 1) == 0 && c->length_en) {
        if (--c->length <= 0)
            c->on = false;
    }
    if ((c->step & 3) == 2 && c->sweep_active && --c->sweep_step == 0) {
        int offset = c->shadow_freq >> c->sweep_shift;
        c->sweep_step = c->sweep_div;
        int nf = c->shadow_freq + (c->sweep_dec ? -offset : offset);
        if (nf >= 2048) {
            c->on = false;
        } else if (c->sweep_shift != 0) {
            c->shadow_freq = nf;
            c->freq = nf;
        }
    }
    if (c->step == 7) {
        if (c->env_step == 1) {
            c->env_step = c->env_div;
            if (c->env_active && c->env_div != 0) {
                if (c->env_inc) {
                    if (c->env_vol != 15)
                        c->env_vol++;
                    else
                        c->env_active = false;
                } else {
                    if (c->env_vol != 0)
                        c->env_vol--;
                    else
                        c->env_active = false;
                }
            }
        } else {
            c->env_step = (c->env_step - 1) & 7;
        }
    }
    c->step = (c->step + 1) & 7;
}

static uint64_t sq_interval(int freq) { return (uint64_t)(128 * (2048 - freq) / 8); }
static uint64_t wave_interval(int freq) { return (uint64_t)(8 * (2048 - freq)); }

static uint64_t noise_interval(const gba_apu_ch *c)
{
    int iv = 64 << c->noise_shift;
    return (uint64_t)(c->noise_ratio == 0 ? iv / 2 : iv * c->noise_ratio);
}

static void noise_clock(gba_apu_ch *c)
{
    static const uint16_t tap[2] = {0x6000, 0x60};
    int carry = c->lfsr & 1;
    c->lfsr >>= 1;
    if (carry)
        c->lfsr ^= tap[c->noise_narrow];
}

static void generate(gba_apu *a, unsigned n, uint64_t t)
{
    gba_apu_ch *c = &a->ch[n];
    if (n == CH_SQ1 || n == CH_SQ2) {
        if (!ch_on(c, n)) {
            c->sample = 0;
            c->ev = GBA_NONE;
            return;
        }
        c->sample = c->dac ? (int8_t)((duty_hi[c->duty][c->phase] ? 8 : -8) * c->env_vol) : 0;
        c->phase = (c->phase + 1) & 7;
        c->ev = t + sq_interval(c->freq);
    } else if (n == CH_WAVE) {
        if (!ch_on(c, n)) {
            c->sample = 0;
            c->ev = c->on ? t + wave_interval(c->freq) : GBA_NONE;
            return;
        }
        uint8_t byte = a->wave_ram[c->wave_bank][c->phase / 2];
        int s = (c->phase % 2) == 0 ? byte >> 4 : byte & 15;
        static const int vol[4] = {0, 4, 2, 1};
        c->sample = (int8_t)((s - 8) * 4 * (c->force_vol ? 3 : vol[c->volume]));
        if (++c->phase == 32) {
            c->phase = 0;
            if (c->wave_dim)
                c->wave_bank ^= 1;
        }
        c->ev = t + wave_interval(c->freq);
    } else {
        if (!ch_on(c, n)) {
            c->sample = 0;
            c->ev = GBA_NONE;
            return;
        }
        int carry = c->lfsr & 1;
        static const uint16_t tap[2] = {0x6000, 0x60};
        c->lfsr >>= 1;
        int s;
        if (carry) {
            c->lfsr ^= tap[c->noise_narrow];
            s = 8;
        } else {
            s = -8;
        }
        s *= c->env_vol;
        c->sample = c->dac ? (int8_t)s : 0;
        for (int i = 0; i < c->skip; i++)
            noise_clock(c);
        uint64_t iv = noise_interval(c), mi = mix_interval(a);
        if (iv < mi) {
            c->skip = (int)(mi / iv - 1);
            iv = mi;
        } else {
            c->skip = 0;
        }
        c->ev = t + iv;
    }
}

static int psg_sum(const gba_apu *a, unsigned side)
{
    int s = 0;
    for (unsigned n = 0; n < 4; n++)
        if (a->psg_en[side][n])
            s += a->ch[n].sample;
    return s;
}

static void ring_put(gba_apu *a, int l, int r, unsigned res)
{
    a->acc[0] += l;
    a->acc[1] += r;
    if (++a->acc_n < (1u << res))
        return;
    uint32_t n = a->acc_n;
    int16_t out[2] = {(int16_t)((a->acc[0] * 64) / (int)n), (int16_t)((a->acc[1] * 64) / (int)n)};
    a->acc[0] = a->acc[1] = 0;
    a->acc_n = 0;
    uint32_t next = (a->wr + 1) % GBA_AUDIO_RING;
    if (next == a->rd) {
        a->dropped++;
        return;
    }
    a->ring[a->wr * 2] = out[0];
    a->ring[a->wr * 2 + 1] = out[1];
    a->wr = next;
}

static void fnv(uint64_t *h, uint8_t b)
{
    *h ^= b;
    *h *= 0x100000001B3ull;
}

static void mix(gba_apu *a)
{
    static const int psg_vol[4] = {1, 2, 4, 0};
    static const int dma_vol[2] = {2, 4};
    int out[2];
    for (unsigned side = 0; side < 2; side++) {
        int s = psg_sum(a, side) * psg_vol[a->psg_volume] * (a->master[side] + 1) >> 5;
        for (unsigned f = 0; f < 2; f++)
            if (a->dma_en[f][side])
                s += a->latch[f] * dma_vol[a->dma_volume[f]];
        s += a->bias_level;
        s = s < 0 ? 0 : s > 0x3FF ? 0x3FF : s;
        out[side] = s - 0x200;
    }
    if (!a->master_en)
        out[0] = out[1] = 0;
    for (unsigned side = 0; side < 2; side++) {
        uint16_t v = (uint16_t)(int16_t)out[side];
        fnv(&a->hash, (uint8_t)v);
        fnv(&a->hash, (uint8_t)(v >> 8));
    }
    a->count++;
    ring_put(a, out[0], out[1], a->bias_res);
}

void gba_apu_reset(rl_gba *g)
{
    gba_apu *a = &g->apu;
    memset(a, 0, sizeof *a);
    ch_reset(&a->ch[CH_SQ1], 64, true, true);
    ch_reset(&a->ch[CH_SQ2], 64, true, false);
    ch_reset(&a->ch[CH_WAVE], 256, false, false);
    ch_reset(&a->ch[CH_NOISE], 64, true, false);
    a->bias_level = 0x200;
    a->t_mix = 512;
    a->t_seq = 32768;
    a->hash = 0xCBF29CE484222325ull;
}

static void reset_channels(gba_apu *a, bool keep_wave)
{
    uint8_t wave[2][16];
    memcpy(wave, a->wave_ram, sizeof wave);
    ch_reset(&a->ch[CH_SQ1], 64, true, true);
    ch_reset(&a->ch[CH_SQ2], 64, true, false);
    ch_reset(&a->ch[CH_WAVE], 256, false, false);
    ch_reset(&a->ch[CH_NOISE], 64, true, false);
    if (keep_wave)
        memcpy(a->wave_ram, wave, sizeof wave);
}

void gba_apu_catch_up(rl_gba *g, uint64_t to)
{
    gba_apu *a = &g->apu;
    for (;;) {
        uint64_t t = a->t_mix;
        int which = MIX_EV, ch = 0;
        if (a->t_seq < t) {
            t = a->t_seq;
            which = SEQ_EV;
        }
        for (int n = 0; n < 4; n++)
            if (a->ch[n].ev < t) {
                t = a->ch[n].ev;
                which = GEN_EV;
                ch = n;
            }
        if (t > to)
            break;
        if (which == MIX_EV) {
            mix(a);
            unsigned iv = mix_interval(a);
            a->t_mix = t + iv - (t & (iv - 1));
        } else if (which == SEQ_EV) {
            for (int n = 0; n < 4; n++)
                ch_tick(&a->ch[n]);
            a->t_seq = t + 32768;
        } else {
            generate(a, (unsigned)ch, t);
        }
    }
}

static void start_gen(gba_apu *a, unsigned n, uint64_t now, uint64_t iv, bool was_on)
{
    gba_apu_ch *c = &a->ch[n];
    if (!was_on) {
        if (n == CH_NOISE)
            c->skip = 0;
        c->ev = now + iv;
    }
}

static void ch_write(gba_apu *a, unsigned n, unsigned off, uint8_t v, uint64_t now)
{
    gba_apu_ch *c = &a->ch[n];
    bool quad = n == CH_SQ1 || n == CH_SQ2;
    switch (n) {
    case CH_SQ1:
    case CH_SQ2:
        switch (off) {
        case 0:
            c->sweep_shift = v & 7;
            c->sweep_dec = (v >> 3) & 1;
            c->sweep_div = (v >> 4) & 7;
            break;
        case 2:
            c->length = 64 - (v & 63);
            c->duty = (v >> 6) & 3;
            break;
        case 3:
            c->env_div = v & 7;
            c->env_inc = (v >> 3) & 1;
            c->env_init = v >> 4;
            c->dac = (v >> 3) != 0;
            if (!c->dac)
                c->on = false;
            break;
        case 4:
            c->freq = (c->freq & ~0xFF) | v;
            break;
        case 5:
            c->freq = (c->freq & 0xFF) | ((v & 7) << 8);
            c->length_en = (v & 0x40) != 0;
            if (c->dac && (v & 0x80)) {
                bool was = ch_on(c, n);
                start_gen(a, n, now, sq_interval(c->freq), was);
                c->phase = 0;
                ch_restart(c);
            }
            break;
        default:
            break;
        }
        break;
    case CH_WAVE:
        switch (off) {
        case 0:
            c->wave_dim = (v >> 5) & 1;
            c->wave_bank = (v >> 6) & 1;
            c->playing = (v & 0x80) != 0;
            break;
        case 2:
            c->length = 256 - v;
            break;
        case 3:
            c->volume = (v >> 5) & 3;
            c->force_vol = (v & 0x80) != 0;
            break;
        case 4:
            c->freq = (c->freq & ~0xFF) | v;
            break;
        case 5:
            c->freq = (c->freq & 0xFF) | ((v & 7) << 8);
            c->length_en = (v & 0x40) != 0;
            if (c->playing && (v & 0x80)) {
                start_gen(a, n, now, wave_interval(c->freq), c->on);
                c->phase = 0;
                if (c->wave_dim)
                    c->wave_bank = 0;
                ch_restart(c);
            }
            break;
        default:
            break;
        }
        break;
    default:
        switch (off) {
        case 0:
            c->length = 64 - (v & 63);
            break;
        case 1:
            c->env_div = v & 7;
            c->env_inc = (v >> 3) & 1;
            c->env_init = v >> 4;
            c->dac = (v >> 3) != 0;
            if (!c->dac)
                c->on = false;
            break;
        case 4:
            c->noise_ratio = v & 7;
            c->noise_narrow = (v >> 3) & 1;
            c->noise_shift = v >> 4;
            break;
        case 5:
            c->length_en = (v & 0x40) != 0;
            if (c->dac && (v & 0x80)) {
                start_gen(a, n, now, noise_interval(c), c->on);
                c->lfsr = c->noise_narrow ? 0x40 : 0x4000;
                ch_restart(c);
            }
            break;
        default:
            break;
        }
        break;
    }
    (void)quad;
}

static void ctl_write(gba_apu *a, unsigned off, uint8_t v)
{
    switch (off) {
    case 0:
        a->master[1] = v & 7;
        a->master[0] = (v >> 4) & 7;
        break;
    case 1:
        for (unsigned n = 0; n < 4; n++) {
            a->psg_en[1][n] = (v >> n) & 1;
            a->psg_en[0][n] = (v >> (4 + n)) & 1;
        }
        break;
    case 2:
        a->psg_volume = v & 3;
        a->dma_volume[0] = (v >> 2) & 1;
        a->dma_volume[1] = (v >> 3) & 1;
        break;
    case 3:
        a->dma_en[0][1] = v & 1;
        a->dma_en[0][0] = (v >> 1) & 1;
        a->dma_timer[0] = (v >> 2) & 1;
        a->dma_en[1][1] = (v >> 4) & 1;
        a->dma_en[1][0] = (v >> 5) & 1;
        a->dma_timer[1] = (v >> 6) & 1;
        break;
    default:
        break;
    }
}

void gba_apu_write(rl_gba *g, uint32_t off, uint8_t v, uint64_t now)
{
    gba_apu *a = &g->apu;
    gba_apu_catch_up(g, now);
    bool on = a->master_en;
    if (off >= 0x90 && off <= 0x9F) {
        a->wave_ram[a->ch[CH_WAVE].wave_bank ^ 1][off & 0xF] = v;
        return;
    }
    if (off == 0x82 || off == 0x83) {
        ctl_write(a, off - 0x80, v);
        return;
    }
    if (off == 0x84) {
        bool was = a->master_en;
        a->master_en = (v & 0x80) != 0;
        if (was && !a->master_en) {
            ctl_write(a, 0, 0);
            ctl_write(a, 1, 0);
            reset_channels(a, true);
        }
        return;
    }
    if (off == 0x88 || off == 0x89) {
        if (off == 0x88) {
            a->bias_level = (a->bias_level & ~0xFF) | (v & ~1);
        } else {
            a->bias_level = (a->bias_level & 0xFF) | ((v & 3) << 8);
            a->bias_res = v >> 6;
        }
        return;
    }
    if (!on)
        return;
    if (off == 0x80 || off == 0x81) {
        ctl_write(a, off - 0x80, v);
    } else if (off >= 0x60 && off <= 0x65) {
        ch_write(a, CH_SQ1, off - 0x60, v, now);
    } else if (off >= 0x68 && off <= 0x6D) {
        ch_write(a, CH_SQ2, off < 0x6A ? off - 0x66 : off - 0x68, v, now);
    } else if (off >= 0x70 && off <= 0x75) {
        ch_write(a, CH_WAVE, off - 0x70, v, now);
    } else if (off >= 0x78 && off <= 0x7D) {
        ch_write(a, CH_NOISE, off - 0x78, v, now);
    }
}

uint8_t gba_apu_read(rl_gba *g, uint32_t off, uint64_t now)
{
    gba_apu *a = &g->apu;
    gba_apu_catch_up(g, now);
    const gba_apu_ch *s1 = &a->ch[CH_SQ1], *s2 = &a->ch[CH_SQ2], *w = &a->ch[CH_WAVE], *nz = &a->ch[CH_NOISE];
    switch (off) {
    case 0x60: return (uint8_t)(s1->sweep_shift | (s1->sweep_dec << 3) | (s1->sweep_div << 4));
    case 0x62: return (uint8_t)(s1->duty << 6);
    case 0x63: return (uint8_t)(s1->env_div | (s1->env_inc << 3) | (s1->env_init << 4));
    case 0x65: return s1->length_en ? 0x40 : 0;
    case 0x68: return (uint8_t)(s2->duty << 6);
    case 0x69: return (uint8_t)(s2->env_div | (s2->env_inc << 3) | (s2->env_init << 4));
    case 0x6D: return s2->length_en ? 0x40 : 0;
    case 0x70: return (uint8_t)((w->wave_dim << 5) | (w->wave_bank << 6) | (w->playing ? 0x80 : 0));
    case 0x73: return (uint8_t)((w->volume << 5) | (w->force_vol ? 0x80 : 0));
    case 0x75: return w->length_en ? 0x40 : 0;
    case 0x79: return (uint8_t)(nz->env_div | (nz->env_inc << 3) | (nz->env_init << 4));
    case 0x7C: return (uint8_t)(nz->noise_ratio | (nz->noise_narrow << 3) | (nz->noise_shift << 4));
    case 0x7D: return nz->length_en ? 0x40 : 0;
    case 0x80: return (uint8_t)(a->master[1] | (a->master[0] << 4));
    case 0x81: {
        uint8_t v = 0;
        for (unsigned n = 0; n < 4; n++)
            v |= (uint8_t)((a->psg_en[1][n] << n) | (a->psg_en[0][n] << (4 + n)));
        return v;
    }
    case 0x82: return (uint8_t)(a->psg_volume | (a->dma_volume[0] << 2) | (a->dma_volume[1] << 3));
    case 0x83:
        return (uint8_t)(a->dma_en[0][1] | (a->dma_en[0][0] << 1) | (a->dma_timer[0] << 2) | (a->dma_en[1][1] << 4) |
                         (a->dma_en[1][0] << 5) | (a->dma_timer[1] << 6));
    case 0x84: return (uint8_t)(gba_apu_status(g, now) | (a->master_en ? 0x80 : 0));
    case 0x88: return (uint8_t)(a->bias_level & 0xFF);
    case 0x89: return (uint8_t)(((a->bias_level >> 8) & 3) | (a->bias_res << 6));
    default:
        if (off >= 0x90 && off <= 0x9F)
            return gba_apu_wave_read(g, off);
        return 0;
    }
}

uint8_t gba_apu_status(rl_gba *g, uint64_t now)
{
    gba_apu *a = &g->apu;
    gba_apu_catch_up(g, now);
    uint8_t s = 0;
    for (unsigned n = 0; n < 4; n++)
        if (ch_on(&a->ch[n], n))
            s |= (uint8_t)(1u << n);
    return s;
}

uint8_t gba_apu_wave_read(rl_gba *g, uint32_t off)
{
    return g->apu.wave_ram[g->apu.ch[CH_WAVE].wave_bank ^ 1][off & 0xF];
}

void gba_apu_latch(rl_gba *g, unsigned fifo, int8_t sample, uint64_t when)
{
    gba_apu_catch_up(g, when);
    g->apu.latch[fifo] = sample;
}

bool gba_apu_fifo_timer(const rl_gba *g, unsigned fifo, unsigned timer) { return (unsigned)g->apu.dma_timer[fifo] == timer; }

bool gba_apu_master(const rl_gba *g) { return g->apu.master_en; }

void rl_gba_audio_sync(rl_gba *g, uint64_t until) { gba_apu_catch_up(g, until); }

uint32_t rl_gba_audio_take(rl_gba *g, int16_t *pcm, uint32_t max)
{
    gba_apu *a = &g->apu;
    uint32_t n = 0;
    while (n < max && a->rd != a->wr) {
        pcm[n * 2] = a->ring[a->rd * 2];
        pcm[n * 2 + 1] = a->ring[a->rd * 2 + 1];
        a->rd = (a->rd + 1) % GBA_AUDIO_RING;
        n++;
    }
    return n;
}

uint64_t rl_gba_audio_dropped(const rl_gba *g) { return g->apu.dropped; }

uint64_t rl_gba_audio_hash(const rl_gba *g, uint64_t *count)
{
    if (count)
        *count = g->apu.count;
    return g->apu.hash;
}
