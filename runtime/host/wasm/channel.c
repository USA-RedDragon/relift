/** @file channel.c
 * @brief The host channel (channel.h) over two blocking files.
 */
#include "channel.h"
#include <stdio.h>
#include <string.h>

static FILE *out;
static FILE *in;

bool rl_channel_open(void)
{
    out = fopen("/relift/out", "wb");
    in = fopen("/relift/in", "rb");
    if (out)
        setvbuf(out, NULL, _IOFBF, 1u << 16);
    return out && in;
}

static bool send(char kind, const uint8_t *head, size_t head_len, const void *body, size_t body_len)
{
    uint32_t n = (uint32_t)(head_len + body_len);
    uint8_t h[8] = {(uint8_t)kind, 0, 0, 0, (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16), (uint8_t)(n >> 24)};
    return out && fwrite(h, 8, 1, out) == 1 && (!head_len || fwrite(head, head_len, 1, out) == 1) &&
           (!body_len || fwrite(body, body_len, 1, out) == 1) && fflush(out) == 0;
}

bool rl_channel_video(uint16_t width, uint16_t height, const uint8_t *rgb)
{
    uint8_t head[4] = {(uint8_t)width, (uint8_t)(width >> 8), (uint8_t)height, (uint8_t)(height >> 8)};
    return send('V', head, sizeof head, rgb, (size_t)width * height * 3u);
}

bool rl_channel_audio(uint32_t rate, uint16_t channels, const int16_t *samples, size_t frames)
{
    uint8_t head[8] = {(uint8_t)rate, (uint8_t)(rate >> 8), (uint8_t)(rate >> 16), (uint8_t)(rate >> 24),
                       (uint8_t)channels, (uint8_t)(channels >> 8), 0, 0};
    return send('A', head, sizeof head, samples, frames * channels * sizeof(int16_t));
}

bool rl_channel_keys(uint32_t *mask)
{
    uint8_t h[8], b[4];
    if (!in || fread(h, 8, 1, in) != 1 || h[0] != 'K' || h[4] != 4 || h[5] || h[6] || h[7] || fread(b, 4, 1, in) != 1)
        return false;
    *mask = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    return true;
}
