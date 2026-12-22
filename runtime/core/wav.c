/** @file wav.c
 * @brief Shared PCM16 WAV writer for both live audio taps and complete captures.
 */
#include "wav.h"

#include <stdlib.h>
#include <string.h>

static void le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void le32(uint8_t *p, uint32_t v)
{
    le16(p, (uint16_t)v);
    le16(p + 2, (uint16_t)(v >> 16));
}

uint32_t rl_wav_max_frames(uint32_t channels)
{
    return channels && channels <= UINT16_MAX / 2u ? (UINT32_MAX - 36u) / (channels * 2u) : 0;
}

static bool fits_riff(uint32_t rate, uint32_t channels, uint64_t frames)
{
    uint32_t max_frames = rl_wav_max_frames(channels);
    return max_frames && rate && rate <= UINT32_MAX / (channels * 2u) && frames <= max_frames;
}

bool rl_wav_write_header_with_tail(FILE *file, uint32_t rate, uint32_t channels,
                                   uint64_t frames, uint32_t tail_bytes)
{
    if (!fits_riff(rate, channels, frames))
        return false;
    uint32_t align = channels * 2u, bytes = (uint32_t)(frames * align);
    if (tail_bytes > UINT32_MAX - 36u - bytes)
        return false;
    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    le32(h + 4, 36u + bytes + tail_bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    le32(h + 16, 16);
    le16(h + 20, 1);
    le16(h + 22, (uint16_t)channels);
    le32(h + 24, rate);
    le32(h + 28, rate * align);
    le16(h + 32, (uint16_t)align);
    le16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    le32(h + 40, bytes);
    return fwrite(h, 1, sizeof h, file) == sizeof h;
}

bool rl_wav_write_header(FILE *file, uint32_t rate, uint32_t channels, uint64_t frames)
{
    return rl_wav_write_header_with_tail(file, rate, channels, frames, 0);
}

bool rl_wav_write_pcm(FILE *file, uint32_t channels, const int16_t *pcm, size_t frames)
{
    if (!frames)
        return true;
    if (!pcm || !channels || channels > UINT16_MAX / 2u || frames > SIZE_MAX / 2 / channels)
        return false;
    size_t align = channels * 2u;
    const uint16_t one = 1;
    if (*(const unsigned char *)&one)
        return fwrite(pcm, align, frames, file) == frames;
    uint8_t small[2048];
    uint8_t *packed = align > sizeof small ? malloc(align) : small;
    if (!packed)
        return false;
    size_t batch = align > sizeof small ? 1 : sizeof small / align;
    bool ok = true;
    while (frames) {
        size_t n = frames < batch ? frames : batch;
        for (size_t i = 0; i < n * channels; i++)
            le16(packed + 2 * i, (uint16_t)pcm[i]);
        if (fwrite(packed, align, n, file) != n) {
            ok = false;
            break;
        }
        pcm += n * channels;
        frames -= n;
    }
    if (packed != small)
        free(packed);
    return ok;
}
