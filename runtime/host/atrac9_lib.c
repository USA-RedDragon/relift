/** @file atrac9_lib.c
 * @brief Optional LibAtrac9 host decoder with atomic superframe output.
 */
#include "../core/atrac9_backend.h"
#include "../third_party/libatrac9/src/decoder.h"
#include "../third_party/libatrac9/src/libatrac9.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    rl_atrac9 stream;
    uint8_t config[4];
    Atrac9Handle handle;
    int16_t samples[8 * 4 * 256];
} decoder;

static bool reset_stream(rl_atrac9 *stream)
{
    decoder *d = (decoder *)stream;
    memset(&d->handle, 0, sizeof d->handle);
    return Atrac9InitDecoder(&d->handle, d->config) == 0;
}

static rl_atrac9 *open_stream(const uint8_t *config)
{
    decoder *d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    memcpy(d->config, config, sizeof d->config);
    if (!reset_stream(&d->stream)) {
        free(d);
        return NULL;
    }
    const ConfigData *c = &d->handle.Config;
    d->stream.info = (rl_atrac9_info){ c->SampleRate, c->ChannelCount, c->SuperframeBytes, c->SuperframeSamples };
    return &d->stream;
}

static int32_t decode_stream(rl_atrac9 *stream, const uint8_t *data, int16_t *pcm)
{
    decoder *d = (decoder *)stream;
    const ConfigData *c = &d->handle.Config;
    int left = c->SuperframeBytes;
    int16_t *out = d->samples;
    for (int i = 0; i < c->FramesPerSuperframe; ++i) {
        int used = 0;
        if (Decode(&d->handle, data, left, (unsigned char *)out, &used) || used <= 0 || used > left) {
            reset_stream(stream);
            return -1;
        }
        data += used;
        left -= used;
        out += c->FrameSamples * c->ChannelCount;
    }
    memcpy(pcm, d->samples, (size_t)(out - d->samples) * sizeof *pcm);
    return c->SuperframeSamples;
}

static void close_stream(rl_atrac9 *stream) { free(stream); }

const rl_atrac9_backend *rl_host_atrac9_backend(void)
{
    static const rl_atrac9_backend backend = { open_stream, decode_stream, reset_stream, close_stream };
    return &backend;
}
