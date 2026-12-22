/** @file audio.c
 * @brief Signed stereo at the Wii DSP's native 48 kHz. One writer and one
 * DMA interrupt consumer; neither can reuse a block still on the wire. */
#include "core.h"
#include <relift/audio.h>
#include <gccore.h>
#include <string.h>

enum { RATE = 48000, FRAMES = 256, BLOCKS = 16, PRIME = 8 };
static int16_t samples[BLOCKS][2 * FRAMES] __attribute__((aligned(32)));
static int16_t silence[2 * FRAMES] __attribute__((aligned(32)));
static struct {
    rl_audio_out out;
    unsigned rate, phase, used;
    unsigned write, read;
    unsigned gaps, missing, dropped;
    bool paused, started, playing, draining;
} stream;

static unsigned depth(void)
{
    return stream.write - __atomic_load_n(&stream.read, __ATOMIC_ACQUIRE);
}

static void transfer(void)
{
    unsigned r = stream.read;
    if (stream.playing) {
        ++r;
        __atomic_store_n(&stream.read, r, __ATOMIC_RELEASE);
    }
    bool data = r != __atomic_load_n(&stream.write, __ATOMIC_ACQUIRE);
    if (!data && !__atomic_load_n(&stream.draining, __ATOMIC_ACQUIRE)) {
        stream.gaps += stream.playing;
        stream.missing += FRAMES;
    }
    stream.playing = data;
    AUDIO_InitDMA((uintptr_t)(data ? samples[r % BLOCKS] : silence), sizeof silence);
}

static void start(unsigned threshold)
{
    if (!stream.started && !stream.paused && depth() >= threshold) {
        stream.started = true;
        transfer();
        AUDIO_StartDMA();
    }
}

rl_audio_out *rl_audio_open(uint32_t rate, uint32_t channels)
{
    if (!rate || rate > 192000 || channels != 2 || stream.rate)
        return NULL;
    memset(&stream, 0, sizeof stream);
    stream.rate = rate;
    stream.paused = true;
    AUDIO_Init(NULL);
    AUDIO_SetDSPSampleRate(AI_SAMPLERATE_48KHZ);
    DCFlushRange(silence, sizeof silence);
    AUDIO_RegisterDMACallback(transfer);
    return &stream.out;
}

void rl_audio_pause(rl_audio_out *out, bool paused)
{
    if (!out || stream.paused == paused)
        return;
    stream.paused = paused;
    if (paused) {
        AUDIO_StopDMA();
        stream.started = stream.playing = false;
    } else {
        start(PRIME);
    }
}

uint32_t rl_audio_queued(rl_audio_out *out)
{
    return out ? ((depth() * FRAMES + stream.used) * stream.rate) / RATE : 0;
}

static void publish(void)
{
    DCFlushRange(samples[stream.write % BLOCKS], sizeof silence);
    stream.used = 0;
    __atomic_store_n(&stream.write, stream.write + 1, __ATOMIC_RELEASE);
    start(PRIME);
}

void rl_audio_write(rl_audio_out *out, const int16_t *pcm, uint32_t frames)
{
    if (!out)
        return;
    for (unsigned i = 0; i < frames; i++, pcm += 2) {
        stream.phase += RATE;
        while (stream.phase >= stream.rate) {
            stream.phase -= stream.rate;
            if (depth() == BLOCKS) {
                stream.dropped++;
                continue;
            }
            /* AI wants native big-endian right, left, not WAV byte order. */
            int16_t *dest = samples[stream.write % BLOCKS] + 2 * stream.used;
            dest[0] = pcm[1];
            dest[1] = pcm[0];
            if (++stream.used == FRAMES)
                publish();
        }
    }
}

void rl_audio_close(rl_audio_out *out)
{
    if (!out)
        return;
    __atomic_store_n(&stream.draining, true, __ATOMIC_RELEASE);
    if (!stream.paused) {
        if (stream.used) {
            memset(samples[stream.write % BLOCKS] + 2 * stream.used, 0, (FRAMES - stream.used) * 4);
            publish();
        }
        start(1);
        uint64_t deadline = rl_clock_ns() + 250000000;
        while (depth() && rl_clock_ns() < deadline)
            rl_sleep_ns(1000000);
        /* AI latches a buffer before the last samples reach the DAC. */
        if (stream.started)
            rl_sleep_ns(2ull * FRAMES * 1000000000ull / RATE);
    }
    AUDIO_StopDMA();
    AUDIO_RegisterDMACallback(NULL);
    printf("DMA queued=%u gaps=%u missing_frames=%u dropped_frames=%u\n",
           depth(), stream.gaps, stream.missing, stream.dropped);
    stream.rate = 0;
}
