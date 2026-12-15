/**
 * @file zelda.c
 * @brief GameCube Zelda DSP task: parameter blocks, mixer and frame output.
 */
#include "gc_int.h"

#include <string.h>

enum { SAMPLES = 80, VPB_WORDS = 192 };

static uint8_t *memory(rl_gc *m, uint32_t addr, unsigned bytes)
{
    int64_t offset = rl_gc_mem1_offset(addr, bytes);
    return offset < 0 ? NULL : m->mem1 + offset;
}

static uint16_t read16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static void write16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static int16_t sat(int64_t n)
{
    return n < -32768 ? -32768 : n > 32767 ? 32767 : (int16_t)n;
}

static void table(rl_gc *m, uint32_t addr, int16_t *dst, unsigned words)
{
    const uint8_t *src = memory(m, addr, 2 * words);
    for (unsigned i = 0; i < words; i++)
        dst[i] = src ? (int16_t)read16(src + 2 * i) : 0;
}

void rl_gc_zelda_command(rl_gc *m, const uint32_t *cmd)
{
    rl_gc_zelda *z = &m->zelda;
    switch (cmd[0] >> 24) {
    case 0x81:
        z->voices = (uint16_t)cmd[0];
        z->pb = cmd[1];
        z->reverb = cmd[4];
        table(m, cmd[2], z->taps, 256);
        table(m, cmd[3], z->afc, 32);
        if (m->dsp_hash == 0x267fd05a || m->dsp_hash == 0x56d36052 ||
            m->dsp_hash == 0x86840740 || m->dsp_hash == 0x2fcdf1ec || m->dsp_hash == 0x6ca33a6d)
            table(m, cmd[2] + 1024, z->sine, 128);
        for (unsigned i = 0; i < 4; i++)
            table(m, cmd[2] + 512 + 128 * i, z->wave[i], 64);
        break;
    case 0x82:
        z->gain = (uint16_t)cmd[0];
        z->output[0] = cmd[1];
        z->output[1] = cmd[2];
        break;
    }
}

/* Mixer IDs are word addresses in the DSP's data RAM. */
static int16_t *bus(rl_gc_zelda *z, uint16_t id)
{
    static const uint16_t ids[] = {0xd00, 0xd60, 0xf40, 0xca0, 0xe80, 0xee0, 0xc00,
                                   0xc50, 0xdc0, 0xe20, 0x9a0, 0xfa0, 0xb00};
    for (unsigned i = 0; i < sizeof ids / sizeof *ids; i++)
        if (ids[i] == id)
            return z->bus[i];
    return NULL;
}

/* Gains have a fractional accumulator; both the bus and gain wrap. */
static int16_t ramp(int16_t *dst, const int16_t *src, int16_t gain, int16_t delta)
{
    uint32_t g = (uint32_t)gain << 16;
    int32_t step = delta * 65536 / SAMPLES;
    for (unsigned i = 0; i < SAMPLES; i++, g += (uint32_t)step)
        dst[i] = (int16_t)(dst[i] + ((int16_t)(g >> 16) * src[i] >> 16));
    return (int16_t)(g >> 16);
}

/* Voice block offsets are DSP words. Positions and ARAM addresses occupy
 * pairs of words. The AFC predictor lives in the last two cache entries. */
enum {
    DONE = 1, RATIO = 2, RESET = 4, END = 5, HOLD = 6,
    PHASE = 0x30, CACHED = 0x32, LAST = 0x33, POS = 0x34, ADDR = 0x38,
    LEFT = 0x3a, HISTORY = 0x3c, CACHE = 0x58, CODEC = 0x80,
    LOOP = 0x81, RELEASE = 0x85, RESTART = 0x88, LENGTH = 0x8a, BASE = 0x8c
};

static uint32_t pair(const uint16_t *p, unsigned at)
{
    return (uint32_t)p[at] << 16 | p[at + 1];
}

static void put_pair(uint16_t *p, unsigned at, uint32_t v)
{
    p[at] = (uint16_t)(v >> 16);
    p[at + 1] = (uint16_t)v;
}

/* AFC encodes sixteen samples after one scale/predictor byte. The block
 * size doubles as a format ID: 5 bytes for 2-bit, 9 bytes for 4-bit. */
static void block(rl_gc *m, uint16_t *p, int16_t *dst)
{
    unsigned addr = pair(p, ADDR), bits = (p[CODEC] - 1) / 2;
    uint8_t header = m->aram[addr & 0xffffff];
    const int16_t *coef = m->zelda.afc + 2 * (header & 15);
    int scale = (int16_t)(1u << (header >> 4));
    int a = (int16_t)p[CACHE + 15], b = (int16_t)p[CACHE + 14];
    for (unsigned i = 0; i < 16; i++) {
        unsigned raw = m->aram[(addr + 1 + i * bits / 8) & 0xffffff];
        unsigned shift = 8 - bits - (i * bits % 8);
        int d = (int16_t)((raw >> shift) << (16 - bits)) >> 1;
        uint32_t sum = (uint32_t)(scale * d) + (uint32_t)(a * coef[0]) + (uint32_t)(b * coef[1]);
        b = a;
        a = sat((int32_t)sum >> 11);
        dst[i] = (int16_t)a;
    }
    p[CACHE + 15] = (uint16_t)a;
    p[CACHE + 14] = (uint16_t)b;
    put_pair(p, ADDR, addr + p[CODEC]);
}

static void afc(rl_gc *m, uint16_t *p, int16_t *dst, unsigned count)
{
    uint32_t length = pair(p, LENGTH), loop = pair(p, RESTART);
    if (p[RESET]) {
        p[CACHED] = p[CACHE + 14] = p[CACHE + 15] = 0;
        put_pair(p, LEFT, length);
        put_pair(p, ADDR, pair(p, BASE));
    }
    if (p[CACHED] > 16)
        p[CACHED] = 16;
    while (count) {
        if (p[CACHED]) {
            *dst++ = (int16_t)p[CACHE + 16 - p[CACHED]--];
            count--;
            continue;
        }
        uint32_t left = pair(p, LEFT);
        int16_t buf[16];
        if (!left) {
            if (!p[LOOP] || loop >= length) {
                p[DONE] = 1;
                break;
            }
            put_pair(p, ADDR, pair(p, BASE) + (loop / 16) * p[CODEC]);
            p[CACHE + 15] = p[0x82];
            p[CACHE + 14] = p[0x83];
            block(m, p, buf);
            memcpy(p + CACHE, buf, sizeof buf);
            p[CACHED] = (uint16_t)(16 - loop % 16);
            put_pair(p, LEFT, length - loop - p[CACHED]);
            continue;
        }
        /* The DSP fetches whole blocks even for the last partial request.
         * Right-align any unconsumed samples in the VPB. */
        unsigned n = left < count ? left : count;
        unsigned consumed = 0;
        while (consumed < n) {
            block(m, p, buf);
            unsigned take = n - consumed < 16 ? n - consumed : 16;
            memcpy(dst, buf, 2 * take);
            dst += take;
            consumed += take;
        }
        count -= n;
        if (count) {
            if (!p[LOOP]) {
                p[DONE] = 1;
                break;
            }
            put_pair(p, LEFT, 0);
        } else {
            unsigned fetched = (n + 15) & ~15u;
            if (fetched > left)
                fetched = left;
            put_pair(p, LEFT, left - fetched);
            p[CACHED] = (uint16_t)(fetched - n);
            if (p[CACHED]) {
                memcpy(p + CACHE, buf, sizeof buf);
                memcpy(p + CACHE + 16 - p[CACHED], buf + n % 16, 2 * p[CACHED]);
            }
        }
    }
}

static void pcm_aram(rl_gc *m, uint16_t *p, int16_t *dst, unsigned count)
{
    unsigned stride = p[CODEC] / 8;
    uint32_t addr = pair(p, ADDR), left = pair(p, LEFT), length = pair(p, LENGTH);
    if (p[RESET]) {
        uint32_t pos = pair(p, POS);
        addr = pair(p, BASE) + pos * stride;
        left = pos < length ? length - pos : 0;
    }
    p[END] = 0;
    for (unsigned i = 0; i < count; i++) {
        if (!left) {
            uint32_t loop = pair(p, RESTART);
            if (!p[LOOP] || loop >= length) {
                p[DONE] = 1;
                break;
            }
            put_pair(p, POS, loop);
            addr = pair(p, BASE) + loop * stride;
            left = length - loop;
        }
        unsigned value = m->aram[addr & 0xffffff] << 8;
        if (stride == 2)
            value |= m->aram[(addr + 1) & 0xffffff];
        dst[i] = (int16_t)value;
        addr += stride;
        left--;
    }
    p[END] = count && !left && !p[DONE];
    put_pair(p, ADDR, addr);
    put_pair(p, LEFT, left);
}

/* MEM1 streams use the high half of the position as a sample index. The
 * CPU supplies the next buffer address independently of the total length. */
static void pcm_main(rl_gc *m, uint16_t *p, int16_t *dst, unsigned count)
{
    uint32_t left = pair(p, LEFT), addr = pair(p, BASE) + 2u * p[POS];
    if (left < count) {
        table(m, addr, dst, left);
        int16_t last = left ? dst[left - 1] : 0;
        /* Dolphin's short-read fill starts at the beginning of the window. */
        for (unsigned i = 0; i < count - left; i++)
            dst[i] = last;
        p[POS] += (uint16_t)left;
        p[DONE] = 1;
        put_pair(p, LEFT, 0);
        return;
    }
    put_pair(p, LEFT, left - count);
    p[0x36] = (uint16_t)(p[LENGTH] - p[POS]);
    unsigned first = count < p[0x36] ? count : p[0x36];
    table(m, addr, dst, first);
    p[POS] += (uint16_t)first;
    if (first < count) {
        put_pair(p, BASE, pair(p, RESTART));
        p[POS] = (uint16_t)(count - first);
        table(m, pair(p, BASE), dst + first, p[POS]);
    }
}

/* The last two wave tables evolve once per frame, including silent frames.
 * Retain the high word of the fixed-point recurrence, with wrapping. */
static void advance_waves(rl_gc_zelda *z)
{
    int16_t *w = z->wave[2];
    int a = w[62], b = w[63];
    for (unsigned i = 0; i < 64; i++) {
        int v = w[i];
        uint32_t prod = (uint32_t)(a * b), x = (uint32_t)v << 16;
        w[i] = (int16_t)(((i & 1) ? 2 * (prod + x) : prod - x) >> 16);
        a = b;
        b = v;
    }
    w = z->wave[3];
    a = w[62];
    b = w[63];
    unsigned step = 0x2000 | ((w[0] + a + ((a * b + b) >> 16)) & 511);
    for (unsigned i = 0; i < 64; i++)
        w[i] = (int16_t)(b + (int)((i + 1) * step));
}

static bool oscillator(rl_gc_zelda *z, uint16_t *p, int16_t *dst)
{
    unsigned src = p[CODEC], pos = p[PHASE], rate = p[RATIO];
    if (src == 1) {
        for (unsigned i = 0; i < SAMPLES; i++, pos += rate / 2)
            dst[i] = (int16_t)pos;
    } else if (src == 0 || src == 3) {
        unsigned scale = src == 0 ? 2 : 4;
        pos *= scale;
        for (unsigned i = 0; i < SAMPLES; i++, pos += rate * scale / 2)
            dst[i] = ((pos >> 16) % scale) ? -16384 : 16384;
        pos /= scale;
    } else if (src == 4 || src == 7 || (src >= 10 && src <= 12)) {
        unsigned index = src == 4 ? 1 : src >= 11 ? src - 9 : 0;
        pos *= 64;
        for (unsigned i = 0; i < SAMPLES; i++) {
            dst[i] = z->wave[index][pos >> 16];
            pos = (pos + rate * 32) & 0x3fffff;
            if (src == 10)
                pos = ((pos << 10) + (uint32_t)z->bus[3][i] * rate) >> 10;
        }
        pos >>= 6;
    } else {
        return false;
    }
    p[PHASE] = (uint16_t)pos;
    return true;
}

static void samples(rl_gc *m, uint16_t *p, int16_t *pcm)
{
    if (p[HOLD]) {
        for (unsigned i = 0; i < SAMPLES; i++)
            pcm[i] = (int16_t)p[LAST];
        return;
    }
    if (oscillator(&m->zelda, p, pcm))
        return;
    /* Maximum input at 15.ffff plus an unnormalised initial phase. */
    int16_t raw[4 + 16 * (SAMPLES + 1)] = {0};
    memcpy(raw, p + HISTORY, 8);
    unsigned pos = p[PHASE], step = p[RATIO], n = (pos + SAMPLES * step) >> 12;
    if (p[CODEC] == 9 || p[CODEC] == 5)
        afc(m, p, raw + 4, n);
    else if (p[CODEC] == 8 || p[CODEC] == 16)
        pcm_aram(m, p, raw + 4, n);
    else if (p[CODEC] == 33)
        pcm_main(m, p, raw + 4, n);
    for (unsigned i = 0; i < SAMPLES; i++) {
        if (step >= 0x4000) {
            pos += step;
            pcm[i] = raw[pos >> 12];
        } else {
            const int16_t *t = m->zelda.taps + ((pos >> 6) & 63) * 4;
            int64_t acc = 0;
            for (unsigned k = 0; k < 4; k++)
                acc += raw[(pos >> 12) + k] * t[k];
            pcm[i] = sat(acc >> 15);
            pos += step;
        }
    }
    p[PHASE] = (uint16_t)(pos & 4095);
    p[LAST] = (uint16_t)pcm[SAMPLES - 1];
    memcpy(p + HISTORY, raw + n, 8);
}

static void filter(uint16_t *p, int16_t *pcm)
{
    if (p[0xa8]) {
        int y = p[RESET] ? 0 : (int16_t)p[0x68];
        int x = p[RESET] ? 0 : (int16_t)p[0x69];
        for (unsigned i = 0; i < SAMPLES; i++) {
            int64_t diff = pcm[i] - x;
            x = pcm[i];
            y = sat(y + ((diff * p[0xa8]) >> 7));
            pcm[i] = (int16_t)y;
        }
        p[0x68] = (uint16_t)y;
        p[0x69] = (uint16_t)x;
    }
    if ((p[0x84] & 32) && (p[0xa4] != 32767 || p[0xa5] || p[0xa6] || p[0xa7])) {
        for (unsigned i = 0; i < SAMPLES; i++) {
            int64_t sum = 0;
            for (unsigned k = 0; k < 4; k++)
                sum += (int16_t)p[0xa4 + k] * (int16_t)p[0x54 + k];
            p[0x55] = p[0x54];
            p[0x54] = (uint16_t)pcm[i];
            p[0x57] = p[0x56];
            pcm[i] = sat(sum >> 15);
            p[0x56] = (uint16_t)pcm[i];
        }
    }
}

/* Spatial voices use complementary entries of the guest's sine table
 * for the horizontal and front/rear gains, then a separate wet send. */
static void spatial(rl_gc *m, uint16_t *p, const int16_t *pcm)
{
    rl_gc_zelda *z = &m->zelda;
    unsigned shift = (m->dsp_hash == 0x2fcdf1ec || m->dsp_hash == 0x6ca33a6d) ? 15 : 16;
    unsigned x = (p[0x28] >> 8) & 127, y = p[0x28] & 127;
    int16_t gain = (int16_t)p[0x2a], wet = (int16_t)p[0x29];
    if (p[RELEASE]) {
        p[0x2b] = (uint16_t)(gain / 2);
        if (!p[0x2b])
            p[DONE] = 1;
    }
    int16_t delta = (int16_t)(p[0x2b] - gain);
    for (unsigned c = 0; c < 4; c++) {
        int h = z->sine[(c & 1) ? x : 127 - x];
        int v = z->sine[(c & 2) ? y : 127 - y];
        int16_t pan = (int16_t)((h * v) >> shift);
        int16_t level = (int16_t)((pan * gain) >> shift);
        int16_t change = (int16_t)(((uint16_t)pan * delta) >> shift);
        ramp(z->bus[c], pcm, level, change);
        ramp(z->bus[c + 4], pcm, (int16_t)((level * wet) >> shift),
             (int16_t)((change * wet) >> shift));
    }
    p[0x2a] = p[0x2b];
}

static void channels(rl_gc *m, uint16_t *p, const int16_t *pcm)
{
    rl_gc_zelda *z = &m->zelda;
    bool explicit_step = m->dsp_hash == 0x24b22038;
    unsigned end = (explicit_step || m->dsp_hash == 0x6ba3b3ea) ? 24 : 32;
    if (p[RELEASE]) {
        bool silent = true;
        for (unsigned i = 8; i < end; i += 4) {
            p[i + 1] = (uint16_t)((int16_t)p[i + 2] / 2);
            silent &= p[i + 1] == 0;
        }
        if (silent)
            p[DONE] = 1;
    }
    for (unsigned i = 8; i < end; i += 4) {
        int16_t *dst = bus(z, p[i]);
        if (dst) {
            int16_t gain = (int16_t)p[i + 2];
            int16_t delta = (int16_t)(p[i + 1] - (explicit_step ? 0 : gain));
            p[i + 2] = (uint16_t)ramp(dst, pcm, gain, delta);
        }
    }
}

/* The compact IPL layout omits unused channels, filters and padding. */
static unsigned index_of(unsigned i, bool compact)
{
    if (!compact || i < 0x18)
        return i;
    if (i < 0x30)
        return i + 0x18;
    if (i < 0x40)
        return i + 0x28;
    return i + 0x40;
}

static void voice(rl_gc *m, unsigned id)
{
    rl_gc_zelda *z = &m->zelda;
    bool compact = m->dsp_hash == 0x24b22038;
    unsigned words = compact ? 128 : VPB_WORDS;
    uint8_t *ptr = memory(m, z->pb + id * (2 * words), 2 * words);
    if (!ptr || !read16(ptr) || read16(ptr + 2))
        return;
    uint16_t p[VPB_WORDS] = {0};
    for (unsigned i = 0; i < words; i++)
        p[index_of(i, compact)] = read16(ptr + i * 2);
    int16_t pcm[SAMPLES];
    samples(m, p, pcm);
    filter(p, pcm);
    if (!p[HOLD])
        p[RESET] = 0;
    if (p[0x2c])
        spatial(m, p, pcm);
    else
        channels(m, p, pcm);
    /* The last 64 words belong to the CPU. */
    for (unsigned i = 0; i < words - 64; i++)
        write16(ptr + i * 2, p[index_of(i, compact)]);
}

static void mix(int16_t *out, const int16_t *in, unsigned count, unsigned gain)
{
    for (unsigned i = 0; i < count; i++)
        out[i] = (int16_t)(out[i] + sat((in[i] * (int)gain) >> 15));
}

static void fir(int16_t *delay, const uint8_t *coeff)
{
    for (unsigned i = 0; i < SAMPLES; i++) {
        uint32_t acc = 0;
        for (unsigned j = 0; j < 8; j++)
            acc += (uint32_t)(delay[i + j] * (int16_t)read16(coeff + 2 * j));
        delay[i] = sat((int32_t)acc >> 15);
    }
}

/* Read the head of each delay line before mixing voices. The returns use
 * the first eight samples from the previous block, not the new block's tail.
 * The two filter bits select independent pre-send and feedback filters. */
static void effects(rl_gc *m, bool store)
{
    rl_gc_zelda *z = &m->zelda;
    static const unsigned channel[] = {8, 9, 4, 5};
    if (!z->reverb)
        return;
    for (unsigned k = 0; k < 4; k++) {
        const uint8_t *r = memory(m, z->reverb + 32 * k, 32);
        if (!r || !read16(r) || !read16(r + 2))
            continue;
        unsigned size = read16(r + 2);
        uint32_t base = (uint32_t)read16(r + 4) << 16 | read16(r + 6);
        uint8_t *head = memory(m, base + z->cursor[k] * 2 * SAMPLES, 2 * SAMPLES);
        if (!head)
            continue;
        int16_t *send = z->bus[channel[k]];
        if (store) {
            for (unsigned i = 0; i < SAMPLES; i++)
                write16(head + i * 2, (uint16_t)send[i]);
            z->cursor[k] = (uint16_t)((z->cursor[k] + 1u) % size);
            continue;
        }
        int16_t delay[SAMPLES + 8];
        memcpy(delay, z->history[k], 16);
        for (unsigned i = 0; i < SAMPLES; i++)
            delay[i + 8] = (int16_t)read16(head + i * 2);
        memcpy(z->history[k], delay + SAMPLES, 16);
        if (read16(r) & 1)
            fir(delay, r + 16);
        for (unsigned d = 8; d < 16; d += 4) {
            int16_t *dst = bus(z, read16(r + d));
            if (dst)
                mix(dst, delay, SAMPLES, read16(r + d + 2));
        }
        if (read16(r) & 2)
            fir(delay, r + 16);
        memcpy(send, delay, sizeof z->bus[0]);
    }
}

static void begin_frame(rl_gc *m)
{
    rl_gc_zelda *z = &m->zelda;
    memset(z->bus, 0, 2 * sizeof z->bus[0]);
    for (unsigned c = 2; c < 4; c++)
        for (unsigned i = 0; i < SAMPLES; i++)
            z->bus[c][i] = (int16_t)((z->bus[c][i] * 0x6784) >> 15);
    effects(m, false);
    for (unsigned ch = 0; ch < 2; ch++) {
        mix(z->bus[4 + ch], z->bus[6], SAMPLES, ch ? 0xb820 : 0x7fff);
        mix(z->bus[4 + ch], z->bus[7] + 40, 40, ch ? 0x7fff : 0xb820);
    }
    memset(z->bus + 6, 0, 2 * sizeof z->bus[0]);
    advance_waves(z);
}

bool rl_gc_zelda_render(rl_gc *m, unsigned limit)
{
    rl_gc_zelda *z = &m->zelda;
    if (!z->prepared) {
        begin_frame(m);
        z->prepared = true;
    }
    while (z->current < z->voices && z->current < 256) {
        if (z->current >= limit)
            return false;
        unsigned i = z->current++;
        if (z->masks[i / 16] & (0x8000u >> (i % 16)))
            voice(m, i);
    }
    z->current = 0;
    /* The guest interleaves these two planes for AID; never submit twice. */
    for (unsigned ch = 0; ch < 2; ch++) {
        uint8_t *out = memory(m, z->output[ch], 2 * SAMPLES);
        if (out)
            for (unsigned i = 0; i < SAMPLES; i++)
                write16(out + i * 2, (uint16_t)sat((z->bus[ch][i] * z->gain) >> 12));
        z->output[ch] += 2 * SAMPLES;
    }
    effects(m, true);
    /* A sync gates voice fetch, not the next delay-line read. */
    z->prepared = z->frames > 1;
    if (z->prepared)
        begin_frame(m);
    return true;
}