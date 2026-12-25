/**
 * @file tone.c
 * @brief The Channel F tone generator and its resampling to the host rate.
 * Relift's own code from the public hardware notes.
 */
#include "tone.h"

#include <relift/abi_core.h>

#include <string.h>

static const uint32_t g_hz[4] = {0, 1000, 500, 120};

uint32_t channelf_tone_hz(uint8_t tone) { return g_hz[tone & 3u]; }

void channelf_tone_init(channelf_tone *t, uint64_t hz_num, uint64_t hz_den, uint32_t rate)
{
    memset(t, 0, sizeof *t);
    t->hz_num = hz_num;
    t->hz_den = hz_den;
    t->rate = rate ? rate : CHANNELF_AUDIO_RATE;
    t->next_decay = CHANNELF_TONE_DECAY_CLOCKS;
}

static uint64_t frame_clock(const channelf_tone *t, uint64_t k)
{
    return rl_muldiv64(k, t->hz_num, t->hz_den * t->rate);
}

static int16_t sample_at(channelf_tone *t, uint64_t clock)
{
    while (t->next_decay <= clock) {
        t->level -= t->level >> 7;
        t->next_decay += CHANNELF_TONE_DECAY_CLOCKS;
    }
    uint32_t hz = g_hz[t->tone];
    if (!hz)
        return 0;
    uint64_t halves = rl_muldiv64(clock, 2u * hz * t->hz_den, t->hz_num);
    return (int16_t)(halves & 1u ? -t->level : t->level);
}

static void push(channelf_tone *t, int16_t s)
{
    if (t->len == CHANNELF_TONE_HELD) {
        t->at = (t->at + 1u) % CHANNELF_TONE_HELD;
        t->len--;
        t->dropped++;
    }
    t->held[(t->at + t->len) % CHANNELF_TONE_HELD] = s;
    t->len++;
}

void channelf_tone_catch_up(channelf_tone *t, uint64_t now)
{
    for (;;) {
        uint64_t c = frame_clock(t, t->frames);
        if (c >= now)
            break;
        push(t, sample_at(t, c));
        t->frames++;
    }
}

void channelf_tone_write(channelf_tone *t, uint64_t now, uint8_t port5)
{
    channelf_tone_catch_up(t, now);
    uint8_t tone = (uint8_t)(port5 >> 6 & 3u);
    if (tone != t->tone && tone) {
        t->level = CHANNELF_TONE_LEVEL;
        t->next_decay = now + CHANNELF_TONE_DECAY_CLOCKS;
    }
    t->tone = tone;
}

size_t channelf_tone_take(channelf_tone *t, uint64_t now, int16_t *out, size_t max)
{
    channelf_tone_catch_up(t, now);
    size_t n = 0;
    while (n < max && t->len) {
        int16_t s = t->held[t->at];
        t->at = (t->at + 1u) % CHANNELF_TONE_HELD;
        t->len--;
        out[2 * n] = s;
        out[2 * n + 1] = s;
        n++;
    }
    return n;
}
