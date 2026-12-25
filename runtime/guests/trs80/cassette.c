/**
 * @file cassette.c
 * @brief CAS tape images as cycles of samples, walked with a forward cursor.
 */
#include "cassette.h"

enum { K_M1_ONE, K_M1_ZERO, K_M3_ONE, K_M3_ZERO };

typedef struct {
    uint32_t start, len;
    int level;
} segment;

static uint32_t cycle_len(int kind)
{
    switch (kind) {
    case K_M3_ONE:
        return 16;
    case K_M3_ZERO:
        return 32;
    default:
        return 44;
    }
}

static unsigned segments(int kind, segment *out)
{
    switch (kind) {
    case K_M1_ONE:
        out[0] = (segment){0, 32, 0};
        out[1] = (segment){32, 6, 1};
        out[2] = (segment){38, 6, -1};
        return 3;
    case K_M3_ONE:
        out[0] = (segment){0, 8, 1};
        out[1] = (segment){8, 8, -1};
        return 2;
    case K_M3_ZERO:
        out[0] = (segment){0, 16, 1};
        out[1] = (segment){16, 16, -1};
        return 2;
    default:
        out[0] = (segment){0, 44, 0};
        return 1;
    }
}

static unsigned per_byte(const rl_trs80_tape *t) { return t->speed == RL_TRS80_CAS_1500 ? 8u : 16u; }

void rl_trs80_tape_init(rl_trs80_tape *t, const uint8_t *bytes, size_t len, bool level1)
{
    t->bytes = bytes;
    t->len = len;
    t->speed = len && bytes[0] == 0x55 ? RL_TRS80_CAS_1500 : level1 ? RL_TRS80_CAS_250 : RL_TRS80_CAS_500;
    t->rate = t->speed == RL_TRS80_CAS_250 ? 22050u : 44100u;
    t->cycle_index = 0;
    t->cycle_start = 0;
    t->sync_seen = false;
    t->sync_at = 0;
    for (size_t i = 0; i < len; i++) {
        bool sync = t->speed == RL_TRS80_CAS_1500 ? bytes[i] != 0x55 : bytes[i] == 0xA5;
        if (sync) {
            t->sync_seen = true;
            t->sync_at = i;
            break;
        }
    }
    t->cycles = (uint64_t)len * per_byte(t) + (t->sync_seen ? 1u : 0u) + 2u;
}

static int kind_of(const rl_trs80_tape *t, uint64_t i)
{
    uint64_t per = per_byte(t);
    uint64_t pre = t->sync_seen ? per * (t->sync_at + 1) : (uint64_t)t->len * per;
    uint64_t byte, sub;
    if (i < pre) {
        byte = i / per;
        sub = i % per;
    } else if (t->sync_seen && i == pre) {
        return K_M1_ZERO;
    } else {
        uint64_t j = i - pre - (t->sync_seen ? 1u : 0u);
        byte = (t->sync_seen ? t->sync_at + 1 : t->len) + j / per;
        sub = j % per;
        if (byte >= t->len)
            return K_M1_ZERO;
    }
    uint8_t b = t->bytes[byte];
    if (t->speed == RL_TRS80_CAS_1500)
        return (b >> (7 - sub)) & 1u ? K_M3_ONE : K_M3_ZERO;
    if (!(sub & 1u))
        return K_M1_ONE;
    return (b >> (7 - sub / 2)) & 1u ? K_M1_ONE : K_M1_ZERO;
}

static bool seek(rl_trs80_tape *t, uint64_t s)
{
    if (s < t->cycle_start) {
        t->cycle_index = 0;
        t->cycle_start = 0;
    }
    while (t->cycle_index < t->cycles) {
        uint32_t len = cycle_len(kind_of(t, t->cycle_index));
        if (s < t->cycle_start + len)
            return true;
        t->cycle_start += len;
        t->cycle_index++;
    }
    return false;
}

uint64_t rl_trs80_tape_samples(rl_trs80_tape *t)
{
    uint64_t n = 0;
    for (uint64_t i = 0; i < t->cycles; i++)
        n += cycle_len(kind_of(t, i));
    return n;
}

static int level_in(int kind, uint32_t off)
{
    segment seg[3];
    unsigned n = segments(kind, seg);
    for (unsigned i = 0; i < n; i++)
        if (off >= seg[i].start && off < seg[i].start + seg[i].len)
            return seg[i].level;
    return 0;
}

int rl_trs80_tape_level(rl_trs80_tape *t, uint64_t s)
{
    if (!seek(t, s))
        return 0;
    return level_in(kind_of(t, t->cycle_index), (uint32_t)(s - t->cycle_start));
}

uint64_t rl_trs80_tape_next_change(rl_trs80_tape *t, uint64_t s)
{
    if (!seek(t, s))
        return UINT64_MAX;
    uint64_t idx = t->cycle_index, start = t->cycle_start;
    int now = level_in(kind_of(t, idx), (uint32_t)(s - start));
    while (idx < t->cycles) {
        segment seg[3];
        unsigned n = segments(kind_of(t, idx), seg);
        for (unsigned i = 0; i < n; i++) {
            uint64_t at = start + seg[i].start;
            if (at > s && seg[i].level != now)
                return at;
        }
        start += cycle_len(kind_of(t, idx));
        idx++;
    }
    return now != 0 ? start : UINT64_MAX;
}

uint64_t rl_trs80_tape_ns(const rl_trs80_tape *t, uint64_t samples)
{
    return samples / t->rate * 1000000000ull + (samples % t->rate * 1000000000ull + t->rate - 1) / t->rate;
}

uint64_t rl_trs80_tape_sample_at(const rl_trs80_tape *t, uint64_t ns)
{
    return ns / 1000000000ull * t->rate + ns % 1000000000ull * t->rate / 1000000000ull;
}
