/**
 * @file mic.c
 * @brief The DSi's microphone interface and SNDEXCNT on the ARM7: MIC_CNT (data format, sampling rate divider, the
 * FIFO flags and their interrupt, clear, enable), MIC_DATA (two 16-bit samples per word out of a 16-word FIFO that
 * stops on overrun), the NDMA start mode 0Ch while the FIFO holds a block of 8 words, and SNDEXCNT (the NITRO and DSP
 * mix ratio, the I2S frequency of 32.73 or 47.61 kHz that times the samples, mute, enable). The microphone source defaults to silence.
 *
 * Fresh C from GBATEK ("DSi Microphone and SoundExt").
 */
#include "nds_int.h"

#include <string.h>

enum {
    CNT_BITS = 0xE00F,
    SNDEX_BITS = 0xE00F,
    FIFO_WORDS = 16,
    HALF_WORDS = 8,
    SAMPLE_32K = 2048,
    SAMPLE_47K = 1408,
};

void nds_mic_reset(rl_nds *m)
{
    rl_event ev = m->dd.mic.ev;
    memset(&m->dd.mic, 0, sizeof m->dd.mic);
    m->dd.mic.ev = ev;
}

static bool running(const nds_mic *c)
{
    return (c->sndex & 0x8000) && (c->cnt & 0x8000) && (c->cnt & 3) != 3 && !c->overrun;
}

/** @brief Ticks between samples: the I2S frequency (the bus clock over 2048 or 1408) divided by the rate field plus one. */
static uint64_t period(const nds_mic *c)
{
    return (uint64_t)((c->sndex & 0x2000) ? SAMPLE_47K : SAMPLE_32K) * (((c->cnt >> 2) & 3u) + 1u);
}

static void arm(rl_nds *m, uint64_t from)
{
    nds_mic *c = &m->dd.mic;
    if (!m->sched)
        return;
    if (running(c))
        rl_sched_post(m->sched, &c->ev, from + period(c));
    else
        rl_sched_cancel(m->sched, &c->ev);
}

static void push_word(rl_nds *m, uint32_t w, uint64_t t)
{
    nds_mic *c = &m->dd.mic;
    if (c->count == FIFO_WORDS) {
        c->overrun = true;
        return;
    }
    c->fifo[(c->head + c->count) % FIFO_WORDS] = w;
    c->count++;
    unsigned irq = (c->cnt >> 13) & 3u;
    if ((irq == 2 && c->count == FIFO_WORDS) || ((irq == 1 || irq == 3) && c->count == HALF_WORDS))
        nds_irq2_set(m, NDS_IE2_MIC, t);
    if (c->count >= HALF_WORDS)
        nds_ndma_start(m, RL_NDS_ARM7, NDS_NDMA_MIC, t);
}

static void push_sample(rl_nds *m, uint16_t s, uint64_t t)
{
    nds_mic *c = &m->dd.mic;
    if (c->overrun)
        return;
    if (c->half_full) {
        c->half_full = false;
        push_word(m, (uint32_t)c->half | (uint32_t)s << 16, t);
    } else {
        c->half = s;
        c->half_full = true;
    }
}

static void sample_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_nds *m = e->opaque;
    nds_mic *c = &m->dd.mic;
    if (!running(c))
        return;
    uint16_t sample = 0;
    if (m->dd.mic_sample && nds_tsc_mic_enabled(m)) {
        uint64_t ticks = period(c);
        const uint32_t rate = (uint32_t)((RL_NDS_TICK_HZ + ticks / 2) / ticks);
        const int16_t input = m->dd.mic_sample(m->dd.mic_user, rate);
        sample = (uint16_t)nds_tsc_adc_gain(m, input);
    }
    push_sample(m, sample, when);
    if ((c->cnt & 3) == 0)
        push_sample(m, sample, when);
    arm(m, when);
}

void nds_mic_attach(rl_nds *m) { m->dd.mic.ev = (rl_event){.fire = sample_fire, .opaque = m}; }

void rl_nds_dsi_set_mic_source(rl_nds *m, int16_t (*sample)(void *user, uint32_t rate), void *user)
{
    m->dd.mic_sample = sample;
    m->dd.mic_user = user;
}

/**
 * coverage: nds/dsi sound.mic.format sound.mic.rate sound.mic.fifo sound.mic.clear sound.mic.irq sound.mic.enable
 * coverage: nds/dsi sound.mic.data sound.mic.ndma sound.mic.source sound.sndex.ratio sound.sndex.i2s sound.sndex.mute
 * coverage: nds/dsi sound.sndex.enable
 * coverage: nds/registers arm7:0x04004600 arm7:0x04004604 arm7:0x04004700
 */
uint32_t nds_mic_read(rl_nds *m, uint32_t off, bool peek)
{
    nds_mic *c = &m->dd.mic;
    if (off == 0x4700u)
        return c->sndex & SNDEX_BITS;
    if (off == 0x4600u) {
        uint32_t v = c->cnt & CNT_BITS;
        v |= (c->count == 0 ? 1u << 8 : 0) | (c->count >= HALF_WORDS ? 1u << 9 : 0) | (c->count == FIFO_WORDS ? 1u << 10 : 0) |
             (c->overrun ? 1u << 11 : 0);
        return v;
    }
    if (c->count && !peek) {
        c->last = c->fifo[c->head];
        c->head = (uint8_t)((c->head + 1) % FIFO_WORDS);
        c->count--;
        return c->last;
    }
    return c->count ? c->fifo[c->head] : c->last;
}

void nds_mic_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_mic *c = &m->dd.mic;
    if (off == 0x4700u) {
        nds_snd_run(m, now);
        uint16_t was = c->sndex, bits = (uint16_t)(mask & SNDEX_BITS);
        if (was & 0x8000)
            bits &= (uint16_t)~0x2000u;
        c->sndex = (uint16_t)((was & ~bits) | ((uint16_t)v & bits));
        if ((c->sndex ^ was) & 0x8000) {
            m->snd.dsp_period = (c->sndex & 0x2000) ? SAMPLE_47K : SAMPLE_32K;
            m->snd.dsp_next = (c->sndex & 0x8000) ? now + m->snd.dsp_period : NDS_NEVER;
            m->snd.dsp_pair[0] = m->snd.dsp_pair[1] = 0;
        }
        if ((c->sndex ^ was) & 0xA000)
            arm(m, now);
        return;
    }
    if (off != 0x4600u || !(mask & 0xFFFF))
        return;
    uint16_t was = c->cnt, bits = (uint16_t)(mask & CNT_BITS);
    if ((v & mask & 0x1000u) && !(was & 0x8000)) {
        c->head = c->count = 0;
        c->half_full = false;
        c->overrun = false;
    }
    c->cnt = (uint16_t)((was & ~bits) | ((uint16_t)v & bits));
    if (c->cnt != was)
        arm(m, now);
}
