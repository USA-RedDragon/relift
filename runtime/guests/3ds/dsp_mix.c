/**
 * @file dsp_mix.c
 * @brief Standard audio ABI (3dbrew DSP Memory Region, libctru ndsp-channel.c).
 * Consume the submitted bank and return status and planar PCM in the other,
 * as selected by libctru ndspSync. Only addresses, lengths and sample positions
 * have their two halfwords exchanged. No native pointers survive a frame.
 */
#include "dsp.h"
#include "gsp.h"
#include <relift/audio.h>
#include <math.h>
#include <string.h>

typedef struct wave {
    uint32_t pa, count;
    uint16_t id, header;
    int16_t y1, y2;
    bool loop, context;
} wave;

typedef struct filter {
    int16_t mono, x1, x2, y1, y2;
} filter;

typedef struct voice {
    wave current, queue[4];
    unsigned head, queued, next, mode, format, filters;
    uint16_t sync, last;
    uint32_t pos;
    bool playing, changed;
    double phase;
    float rate, gain[2];
    int16_t coef[16], pole[2], biquad[5], y1, y2, history[2][4];
    filter state[2];
} voice;

static voice voices[24];
static float master = 1;
static unsigned mode = 1;
static rl_audio_out *output;

void ctr_dsp_close(void)
{
    rl_audio_close(output);
    output = NULL;
    memset(voices, 0, sizeof voices);
    master = 1;
    mode = 1;
}

static uint16_t half(uint32_t addr) { return (uint16_t)ctr_read32(addr); }
static uint32_t swap(uint32_t n) { return n << 16 | n >> 16; }
static float real(uint32_t addr)
{
    uint32_t bits = ctr_read32(addr);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

static int16_t sat(double x) { return x > 32767 ? 32767 : x < -32768 ? -32768 : (int16_t)x; }

static wave descriptor(uint32_t addr, bool first)
{
    uint32_t ctx = addr + (first ? 10 : 8);
    uint16_t flags = half(ctx + 6);
    return (wave){ .pa = swap(ctr_read32(addr)), .count = swap(ctr_read32(addr + 4)), .id = half(ctx + 8),
                   .header = half(ctx) & 255, .y1 = (int16_t)half(ctx + 2), .y2 = (int16_t)half(ctx + 4),
                   .context = flags & 1, .loop = (flags & (first ? 2 : 256)) != 0 };
}

static void rewind_wave(voice *v)
{
    v->pos = 0;
    if (v->current.context) {
        v->y1 = v->current.y1;
        v->y2 = v->current.y2;
    }
}

static const char *configure(voice *v, uint32_t a, uint32_t coeff)
{
    uint32_t f = ctr_read32(a);
    if (!f)
        return NULL;
    if (f & ~0x7FEF0014u)
        return "dsp::DSP unknown channel dirty flag";
    if (f & 0x20000000) {
        memset(v, 0, sizeof *v);
        v->rate = 1;
    }
    if (f & 0x10000000)
        v->sync = half(a + 162);
    if (f & 0x10000)
        v->playing = (half(a + 160) & 255) != 0;
    if (f & 0x40000) {
        v->rate = real(a + 52);
        if (!(v->rate > 0 && v->rate <= 16))
            return "dsp::DSP rate outside (0,16]";
    }
    if (f & 0x20000) {
        v->mode = half(a + 56) & 255;
        if (v->mode > 2 || half(a + 56) >> 8 > 2)
            return "dsp::DSP interpolation mode";
    }
    if (f & 0xE000000) {
        for (unsigned i = 0; i < 12; i++) {
            if (!(f & (0x2000000u << (i / 4))))
                continue;
            float gain = real(a + 4 + i * 4);
            if (!isfinite(gain) || (i >= 2 && gain != 0))
                return "dsp::DSP non-finite gain, rear or auxiliary send";
            if (i < 2)
                v->gain[i] = gain;
        }
    }
    if (f & 4)
        for (unsigned i = 0; i < 16; i++)
            v->coef[i] = (int16_t)half(coeff + i * 2);
    if (f & 0x400000) {
        v->filters = half(a + 58);
        if (v->filters > 3)
            return "dsp::DSP filter flags";
    }
    if (f & 0x800000)
        for (unsigned i = 0; i < 2; i++)
            v->pole[i] = (int16_t)half(a + 60 + i * 2);
    if (f & 0x1000000)
        for (unsigned i = 0; i < 5; i++)
            v->biquad[i] = (int16_t)half(a + 64 + i * 2);
    if (f & 0x40000000) {
        v->format = half(a + 180);
        if (v->format > 11 || v->format == 10 || ctr_read32(a + 164))
            return "dsp::DSP unsupported channel format or initial position";
        v->current = descriptor(a + 172, true);
        v->head = v->queued = v->next = v->last = 0;
        v->phase = 1;
        rewind_wave(v);
    }
    if (f & 0x80000) {
        unsigned dirty = half(a + 74);
        while (dirty) {
            if (v->queued == 4 || !(dirty & (1u << v->next)))
                return "dsp::DSP queue overflow or nonsequential slot";
            v->queue[(v->head + v->queued++) & 3] = descriptor(a + 76 + 20 * v->next, false);
            dirty &= ~(1u << v->next);
            v->next = (v->next + 1) & 3;
        }
        uint16_t zero = 0;
        ctr_write(a + 74, &zero, 2);
    }
    ctr_write32(a, 0);
    return NULL;
}

static void advance(voice *v)
{
    if (++v->pos < v->current.count)
        return;
    if (!v->current.loop) {
        v->changed = true;
        v->last = v->current.id;
        if (!v->queued) {
            v->current = (wave){ 0 };
            v->playing = false;
        } else {
            v->current = v->queue[v->head];
            v->head = (v->head + 1) & 3;
            v->queued--;
        }
    }
    rewind_wave(v);
}

static const char *decode(voice *v, int16_t pair[2])
{
    if (!v->playing)
        return NULL;
    unsigned codec = v->format >> 2, channels = (v->format & 3) == 2 ? 2 : 1;
    unsigned bytes = codec == 2 ? 8 : channels * (codec + 1);
    uint64_t pa = v->current.pa + (uint64_t)(codec == 2 ? v->pos / 14 : v->pos) * bytes;
    uint32_t va = ctr_gsp_to_virt((uint32_t)pa);
    uint8_t data[8];
    if (!v->current.count || pa > UINT32_MAX || !va || !ctr_read(va, data, bytes))
        return "dsp::DSP unmapped or empty wave buffer";
    if (codec == 2) {
        unsigned n = v->pos % 14;
        unsigned header = v->current.context && v->pos < 14 ? v->current.header : data[0];
        unsigned index = (header >> 4) * 2;
        if (index >= 16)
            return "dsp::DSP ADPCM predictor index";
        int delta = (data[1 + n/2] >> (n & 1 ? 0 : 4)) & 15;
        if (delta >= 8)
            delta -= 16;
        int64_t sum = (int64_t)v->coef[index] * v->y1 + (int64_t)v->coef[index + 1] * v->y2 + 1024;
        v->y2 = v->y1;
        v->y1 = sat((sum >> 11) + delta * (1 << (header & 15)));
        pair[0] = pair[1] = v->y1;
    } else {
        for (unsigned i = 0; i < 2; i++) {
            unsigned j = i % channels;
            pair[i] = codec ? (int16_t)(data[2*j] | data[2*j + 1] << 8) : (int8_t)data[j] * 256;
        }
    }
    advance(v);
    return NULL;
}

/** @brief Assume two source samples of latency. Mode 0 uses our cubic four-tap
 * fractional-delay phases, not a dump of Nintendo's filter coefficients.
 * Mode 1 is linear, mode 2 holds. Filter truncation and saturation are assumed.
 */
static int16_t sample(voice *v, unsigned ch)
{
    const int16_t *h = v->history[ch];
    double t = v->phase;
    double x = h[1];
    if (v->mode == 1)
        x += t * (h[2] - h[1]);
    if (v->mode == 0)
        x += t * 0.5 * (h[2] - h[0] + t * (2*h[0] - 5*h[1] + 4*h[2] - h[3] +
             t * (3*(h[1] - h[2]) + h[3] - h[0])));
    filter *s = &v->state[ch];
    if (v->filters & 1)
        x = s->mono = sat((v->pole[0] * x + (double)v->pole[1] * s->mono) / 32768);
    if (v->filters & 2) {
        const int16_t *b = v->biquad;
        double sum = (double)b[0]*s->y2 + (double)b[1]*s->y1 + (double)b[2]*s->x2 + (double)b[3]*s->x1 + b[4]*x;
        s->x2 = s->x1;
        s->x1 = sat(x);
        s->y2 = s->y1;
        x = s->y1 = sat(sum / 16384);
    }
    return sat(x);
}

static const char *render(voice *v, double mix[320])
{
    if (!v->playing)
        return NULL;
    for (unsigned i = 0; i < 160; i++) {
        while (v->phase >= 1) {
            int16_t pair[2] = { 0 };
            const char *error = decode(v, pair);
            if (error)
                return error;
            for (unsigned ch = 0; ch < 2; ch++) {
                int16_t *h = v->history[ch];
                memmove(h, h + 1, 3 * sizeof *h);
                h[3] = pair[ch];
            }
            v->phase--;
        }
        for (unsigned ch = 0; ch < 2; ch++)
            mix[2*i + ch] += v->gain[ch] * (double)sample(v, ch);
        v->phase += v->rate;
    }
    return NULL;
}

/** @brief Mix a standard stereo or mono output. Hard saturation is an
 * approximation to the default limiter. Aux effects and surround stop.
 */
const char *ctr_dsp_mix(uint32_t bank, const uint16_t *layout)
{
    uint32_t next = bank ^ 0x20000;
    uint32_t cfg = bank + 2 * layout[4], flags = ctr_read32(cfg);
    if (flags & 0x10000) {
        master = real(cfg + 4);
        if (!isfinite(master))
            return "dsp::DSP invalid master gain";
    }
    if (flags & 0x4000000)
        mode = half(cfg + 22);
    if (mode > 1 || ((flags & 0x300) && ctr_read32(cfg + 40)))
        return "dsp::DSP surround or auxiliary bus";
    ctr_write32(cfg, 0);
    double mix[320] = { 0 };
    for (unsigned i = 0; i < 24; i++) {
        voice *v = &voices[i];
        v->changed = false;
        const char *error = configure(v, bank + 2 * layout[1] + i * 192, bank + 2 * layout[3] + i * 32);
        if (!error)
            error = render(v, mix);
        if (error)
            return error;
        uint32_t status = next + 2 * layout[2] + i * 12;
        ctr_write32(status, (uint32_t)v->sync << 16 | v->changed << 8 | v->playing);
        ctr_write32(status + 4, swap(v->pos));
        ctr_write32(status + 8, (uint32_t)v->last << 16 | v->current.id);
    }
    int16_t pcm[320];
    uint16_t planar[320];
    for (unsigned i = 0; i < 320; i++) {
        double value = mode ? mix[i] : 0.5 * (mix[i] + mix[i ^ 1]);
        pcm[i] = sat(value * master);
        planar[(i & 1)*160 + i/2] = rl_guest_order16((uint16_t)pcm[i]);
    }
    ctr_write(next + 2 * layout[6], planar, sizeof planar);
    return ctr_dsp_output(pcm, 160);
}

const char *ctr_dsp_output(const int16_t *pcm, uint32_t frames)
{
    if (!output) {
        output = rl_audio_open(32728, 2);
        if (!output)
            return "dsp::DSP cannot open audio output";
        rl_audio_pause(output, false);
    }
    rl_audio_write(output, pcm, frames);
    return NULL;
}
