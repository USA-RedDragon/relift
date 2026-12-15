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
        table(m, cmd[2], z->taps, 256);
        table(m, cmd[3], z->afc, 32);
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

static void samples(rl_gc *m, uint16_t *p, int16_t *pcm)
{
    if (p[HOLD]) {
        for (unsigned i = 0; i < SAMPLES; i++)
            pcm[i] = (int16_t)p[LAST];
        return;
    }
    /* Maximum input at 15.ffff plus an unnormalised initial phase. */
    int16_t raw[4 + 16 * (SAMPLES + 1)] = {0};
    memcpy(raw, p + HISTORY, 8);
    unsigned pos = p[PHASE], step = p[RATIO], n = (pos + SAMPLES * step) >> 12;
    if (p[CODEC] == 9 || p[CODEC] == 5)
        afc(m, p, raw + 4, n);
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

static void voice(rl_gc *m, unsigned id)
{
    rl_gc_zelda *z = &m->zelda;
    uint8_t *ptr = memory(m, z->pb + id * (2 * VPB_WORDS), 2 * VPB_WORDS);
    if (!ptr || !read16(ptr) || read16(ptr + 2))
        return;
    uint16_t p[VPB_WORDS];
    for (unsigned i = 0; i < VPB_WORDS; i++)
        p[i] = read16(ptr + i * 2);
    int16_t pcm[SAMPLES];
    samples(m, p, pcm);
    if (!p[HOLD])
        p[RESET] = 0;
    for (unsigned i = 8; i < 32; i += 4) {
        int16_t *dst = bus(z, p[i]);
        if (dst)
            p[i + 2] = (uint16_t)ramp(dst, pcm, (int16_t)p[i + 2],
                                     (int16_t)(p[i + 1] - p[i + 2]));
    }
    /* The last 64 words belong to the CPU. */
    for (unsigned i = 0; i < VPB_WORDS - 64; i++)
        write16(ptr + i * 2, p[i]);
}

void rl_gc_zelda_frame(rl_gc *m)
{
    rl_gc_zelda *z = &m->zelda;
    memset(z->bus, 0, 2 * sizeof z->bus[0]);
    for (unsigned i = 0; i < z->voices && i < 256; i++)
        voice(m, i);
    /* The guest interleaves these two planes for AID; never submit twice. */
    for (unsigned ch = 0; ch < 2; ch++) {
        uint8_t *out = memory(m, z->output[ch], 2 * SAMPLES);
        if (out)
            for (unsigned i = 0; i < SAMPLES; i++)
                write16(out + i * 2, (uint16_t)sat((z->bus[ch][i] * z->gain) >> 12));
        z->output[ch] += 2 * SAMPLES;
    }
}
