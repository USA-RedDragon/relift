/**
 * @file ax.c
 * @brief AX task HLE. One list mixes five milliseconds in 32-sample steps.
 */
#include "gc_int.h"
#include "core.h"

#include <string.h>

/* AX parameter blocks and lists consist of big-endian 16-bit words. */
typedef struct ax_pb {
    uint16_t w[122];
} ax_pb;

enum {
    NEXT = 0, SRC = 4, MIX = 6, RUN = 7, STREAM = 8, VOL = 9, DPOP = 41, ENV = 50,
    LOOP = 55, FORMAT = 56, START = 57, END = 59, POS = 61, COEF = 63, GAIN = 79,
    PRED = 80, Y1 = 81, Y2 = 82, RATIO = 83, PHASE = 85, HISTORY = 86, RESTART = 90
};

static uint8_t *mem(rl_gc *m, uint32_t addr, unsigned size)
{
    int64_t offset = rl_gc_mem1_offset(addr, size);
    return offset < 0 ? NULL : m->mem1 + offset;
}

static uint16_t half(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t pair(const uint16_t *p) { return (uint32_t)p[0] << 16 | p[1]; }
static void store(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static int16_t clamp(int64_t v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (int16_t)v; }

/* ARAM cursor units are nibbles for ADPCM, bytes for PCM8 and halfwords
 * for PCM16. Each ADPCM group starts with a byte of predictor and scale. */
static int16_t sample(const rl_gc *m, uint16_t *p)
{
    if (!p[RUN])
        return 0;
    uint32_t pos = pair(p + POS), end = pair(p + END);
    unsigned index = COEF + ((p[PRED] >> 3) & 14);
    int64_t a = (int16_t)p[index] * (int16_t)p[Y1];
    int64_t b = (int16_t)p[index + 1] * (int16_t)p[Y2];
    int16_t v;
    if (!p[FORMAT]) {
        unsigned byte = m->aram[(pos >> 1) & 0xffffff];
        int nibble = (int)((pos & 1) ? byte & 15 : byte >> 4);
        if (nibble >= 8)
            nibble -= 16;
        v = clamp(nibble * (1 << (p[PRED] & 15)) + ((a + b + 1024) >> 11));
    } else {
        bool wide = p[FORMAT] == 0x0a;
        int raw = wide ? (int16_t)half(m->aram + ((pos * 2) & 0xfffffe)) : m->aram[pos & 0xffffff];
        unsigned shift = wide ? 11 : 0;
        v = (int16_t)((((int64_t)raw * p[GAIN]) >> shift) + (a >> shift) + (b >> shift));
    }
    p[Y2] = p[Y1];
    p[Y1] = (uint16_t)v;
    if (pos == end) {
        pos = pair(p + START);
        if (!p[LOOP])
            p[RUN] = 0;
        else {
            p[PRED] = p[RESTART];
            if (p[STREAM] == 1)
                p[m->dsp_hash == 0x4e8a8b21 ? 93 : 97]++;
            else {
                p[Y1] = p[RESTART + 1];
                p[Y2] = p[RESTART + 2];
            }
        }
    } else if (!(++pos & 15) && !p[FORMAT]) {
        p[PRED] = m->aram[(pos >> 1) & 0xffffff];
        pos += 2;
    }
    p[POS] = (uint16_t)(pos >> 16);
    p[POS + 1] = (uint16_t)pos;
    return v;
}

static int16_t resample(const rl_gc *m, uint16_t *p)
{
    bool direct = p[SRC] == 2;
    uint32_t phase = direct ? 65536 : p[PHASE] + pair(p + RATIO);
    uint16_t *hist = p + HISTORY;
    while (phase >= 65536) {
        phase -= 65536;
        memmove(hist, hist + 1, 3 * sizeof *hist);
        hist[3] = (uint16_t)sample(m, p);
    }
    if (direct)
        return (int16_t)hist[3];
    p[PHASE] = (uint16_t)phase;
    return (int16_t)(((int16_t)hist[0] * (65536 - (int)phase) + (int16_t)hist[1] * (int)phase) >> 16);
}

/* Early AX enables Main implicitly and selects sends in groups. Translate
 * to the later per-channel mask so the sample path has only one layout. */
static uint16_t legacy_mix(unsigned bits)
{
    uint16_t mask = (bits & 8) ? 0x294b : 3;
    if (bits & 16) {
        if (!(bits & 6)) mask |= 0x600;
        if ((bits & 7) == 1) mask |= 0xb0;
    } else {
        if (bits & 4) mask |= 4;
        if (bits & 1) mask |= (bits & 4) ? 0xb0 : 0x30;
        if (bits & 2) mask |= (bits & 4) ? 0x1600 : 0x600;
    }
    return mask;
}

static void mix(rl_gc *m, uint16_t *p, uint16_t control, unsigned i, int16_t x)
{
    /* Main, AUX A, AUX B; the PB stores volumes and depop values in
     * different orders. Main surround is between B and A surround. */
    static const uint16_t enable[] = {1, 2, 4, 16, 32, 128, 512, 1024, 4096};
    static const uint16_t ramp[] = {8, 8, 8, 64, 64, 256, 2048, 2048, 8192};
    static const uint8_t volume[] = {0, 1, 7, 2, 3, 8, 4, 5, 6};
    for (unsigned bus = 0; bus < 9; bus++) {
        if (!(control & enable[bus]))
            continue;
        uint16_t *vol = p + VOL + 2 * volume[bus];
        int16_t y = clamp((x * *vol) >> 15);
        m->ax_bus[bus][i] = (int32_t)((uint32_t)m->ax_bus[bus][i] + (uint32_t)y);
        p[DPOP + 3 * (bus % 3) + bus / 3] = (uint16_t)y;
        if (control & ramp[bus])
            *vol += vol[1];
    }
}

static bool voices(rl_gc *m, uint32_t addr)
{
    bool early = m->dsp_hash == 0x4e8a8b21;
    unsigned words = early ? 118 : 122;
    /* Bound even a circular list; do not trust guest offsets or SRC ratios. */
    for (unsigned voice = 0; addr && voice < 256; voice++) {
        uint8_t *image = mem(m, addr, words * 2);
        if (!image)
            return false;
        ax_pb pb = {0};
        uint16_t *p = pb.w;
        for (unsigned j = 0; j < words; j++)
            p[j] = half(image + 2 * j);
        uint32_t changes = pair(p + 39);
        unsigned update = 0;
        for (unsigned ms = 0; ms < 5; ms++) {
            unsigned count = p[34 + ms];
            if (count > 32 - update)
                return false;
            for (unsigned k = 0; k < count; k++, update++) {
                const uint8_t *change = mem(m, changes + 4 * update, 4);
                if (!change || half(change) >= words)
                    return false;
                p[half(change)] = half(change + 2);
            }
            if (p[RUN] != 1)
                continue;
            if ((p[FORMAT] && p[FORMAT] != 0xa && p[FORMAT] != 0x19) || p[SRC] > 2 || p[RATIO] > 16)
                return false;
            uint16_t control = early ? legacy_mix(p[MIX]) : p[MIX];
            for (unsigned i = ms * 32; i < ms * 32 + 32; i++) {
                int16_t x = resample(m, p);
                x = clamp((x * (int16_t)p[ENV]) >> 15);
                p[ENV] += p[ENV + 1];
                if (!early && p[93]) {
                    x = clamp(((int64_t)x * p[95] + (int64_t)(int16_t)p[94] * p[96]) >> 15);
                    p[94] = (uint16_t)x;
                }
                mix(m, p, control, i, x);
            }
        }
        for (unsigned j = 0; j < words; j++)
            store(image + 2 * j, p[j]);
        addr = pair(p + NEXT);
    }
    return !addr;
}

static bool setup(rl_gc *m, uint32_t addr)
{
    const uint8_t *in = mem(m, addr, 9 * 6);
    if (!in)
        return false;
    for (unsigned b = 0; b < 9; b++, in += 6) {
        uint32_t base = (uint32_t)half(in) << 16 | half(in + 2);
        int delta = base ? (int16_t)half(in + 4) : 0;
        for (unsigned i = 0; i < 160; i++)
            m->ax_bus[b][i] = (int32_t)(base + i * (uint32_t)delta);
    }
    return true;
}

static bool output(rl_gc *m, uint32_t surround, uint32_t stereo)
{
    uint8_t *s = mem(m, surround, 640), *lr = mem(m, stereo, 640);
    if (!s || !lr)
        return false;
    for (unsigned i = 0; i < 160; i++) {
        uint32_t v = (uint32_t)m->ax_bus[2][i];
        store(s + 4 * i, (uint16_t)(v >> 16));
        store(s + 4 * i + 2, (uint16_t)v);
        store(lr + 4 * i, (uint16_t)clamp(m->ax_bus[1][i]));
        store(lr + 4 * i + 2, (uint16_t)clamp(m->ax_bus[0][i]));
    }
    return true;
}

/* AX exchanges planar 32-bit accumulators with the CPU for effects.
 * Send before reading the return: in-place round trips are legal. */
static bool upload(rl_gc *m, uint32_t addr, unsigned bus, unsigned channels)
{
    uint8_t *dst = mem(m, addr, channels * 640);
    if (!dst)
        return false;
    for (unsigned ch = 0; ch < channels; ch++) {
        for (unsigned i = 0; i < 160; i++, dst += 4) {
            uint32_t v = (uint32_t)m->ax_bus[bus + ch][i];
            store(dst, (uint16_t)(v >> 16));
            store(dst + 2, (uint16_t)v);
        }
    }
    return true;
}

static bool route(rl_gc *m, unsigned op, const uint16_t *args)
{
    uint32_t addr = pair(args);
    if (op == 6)
        return upload(m, addr, 0, 3);
    if (op == 19) {
        if (!upload(m, addr, 3, 3) || !upload(m, pair(args + 2), 8, 1))
            return false;
        static const unsigned buses[] = {0, 1, 6, 7};
        for (unsigned b = 0; b < 4; b++) {
            const uint8_t *plane = mem(m, pair(args + 4 + 2 * b), 640);
            if (!plane)
                return false;
            for (unsigned i = 0; i < 160; i++, plane += 4) {
                uint32_t v = (uint32_t)half(plane) << 16 | half(plane + 2);
                int32_t *dst = &m->ax_bus[buses[b]][i];
                *dst = (int32_t)((uint32_t)*dst + v);
            }
        }
        return true;
    }
    unsigned channels = (op == 7 || op == 17) ? 1 : op == 16 ? 2 : 3;
    if (op == 4 || op == 5 || op == 16) {
        if ((addr || op == 16) && !upload(m, addr, op == 4 ? 3 : 6, channels))
            return false;
        addr = pair(args + 2);
    }
    const uint8_t *src = mem(m, addr, channels * 640);
    if (!src)
        return false;
    for (unsigned ch = 0; ch < channels; ch++) {
        for (unsigned i = 0; i < 160; i++, src += 4) {
            uint32_t v = (uint32_t)half(src) << 16 | half(src + 2);
            if (op == 7 || op == 17) {
                m->ax_bus[0][i] = (int32_t)(op == 7 ? v : 0u - v);
                m->ax_bus[1][i] = (int32_t)v;
                m->ax_bus[2][i] = 0;
            } else if (op == 1) {
                for (unsigned b = 0; b < 3; b++) {
                    int32_t *dst = &m->ax_bus[b * 3 + ch][i];
                    int64_t scaled = (int64_t)(int32_t)v * args[b + 2];
                    *dst = (int32_t)((uint32_t)*dst + (uint32_t)(scaled >> 15));
                }
            } else {
                if (op == 16)
                    m->ax_bus[6 + ch][i] = (int32_t)v;
                m->ax_bus[ch][i] = (int32_t)((uint32_t)m->ax_bus[ch][i] + v);
            }
        }
    }
    return true;
}

static bool compressor(rl_gc *m, const uint16_t *args)
{
    int threshold = args[0];
    bool attack = false;
    for (unsigned ch = 0; ch < 2; ch++) {
        for (unsigned i = 0; i < 160; i++) {
            int32_t v = m->ax_bus[ch][i];
            attack |= v < -threshold || v > threshold;
        }
    }
    if (!attack && !m->ax_release)
        return true;
    /* Eleven attack ramps precede the release table. */
    unsigned row = attack ? m->ax_release : 10 + m->ax_release;
    const uint8_t *ramp = mem(m, pair(args + 2) + row * 320, 320);
    if (!ramp)
        return false;
    m->ax_release = attack ? args[1] : (uint16_t)(m->ax_release - 1);
    for (unsigned i = 0; i < 160; i++) {
        for (unsigned ch = 0; ch < 2; ch++) {
            int32_t *v = &m->ax_bus[ch][i];
            *v = (int32_t)(((int64_t)*v * half(ramp + 2 * i)) >> 15);
        }
    }
    return true;
}

bool rl_gc_ax_list(rl_gc *m, uint32_t address, unsigned words)
{
    uint16_t list[512];
    uint32_t pb = 0;
    unsigned chains = 0;
next_list:
    if (!words || words > 512 || ++chains > 64)
        return false;
    const uint8_t *src = mem(m, address, words * 2);
    if (!src)
        return false;
    for (unsigned i = 0; i < words; i++)
        list[i] = half(src + 2 * i);
    for (unsigned i = 0; i < words;) {
        unsigned op = list[i++];
        static const uint8_t sizes[] = {2, 5, 2, 0, 4, 4, 2, 2, 0, 2, 0, 0, 0, 3, 4, 0, 4, 2, 4, 12};
        unsigned n = op < sizeof sizes ? sizes[op] : 0;
        if (n > words - i)
            return false;
        const uint16_t *args = list + i;
        switch (op) {
        case 0: if (!setup(m, pair(args))) return false; break;
        case 13:
            address = pair(args);
            words = args[2];
            goto next_list;
        case 1: case 4: case 5: case 6: case 7: case 9: case 16: case 17: case 19:
            if (!route(m, op, args))
                return false;
            break;
        case 18: if (!compressor(m, args)) return false; break;
        case 2: pb = pair(args); break;
        case 3: if (!voices(m, pb)) return false; break;
        case 14: if (!output(m, pair(args), pair(args + 2))) return false; break;
        case 15: return true;
        default:
            rl_log(RL_LOG_ERROR, "gc-dsp", "unsupported AX command %04x at word %u", op, i - 1);
            return false;
        }
        i += n;
    }
    return false;
}
