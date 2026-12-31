/** @file channel.c
 * @brief The host channel (channel.h) over two blocking files.
 */
#include "channel.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>

static FILE *out;
static FILE *in;

#ifdef __wasm__
#include "core.h"
#include <relift/ports.h>

__attribute__((export_name("relift_key_legend"))) const char *relift_key_legend(void)
{
    static char text[16384];
    static uint32_t serial;
    static bool sent;
    uint32_t next = rl_ports_binding_serial();
    if (sent && next == serial)
        return NULL;
    rl_ports_key_legend(text, sizeof text);
    serial = next;
    sent = true;
    return text;
}

__attribute__((export_name("relift_save_flush"))) void relift_save_flush(void) {}
#endif

bool rl_channel_open(void)
{
    out = fopen("/relift/out", "wb");
    in = fopen("/relift/in", "rb");
    return out && in;
}

static bool send(char kind, const uint8_t *head, size_t head_len, const void *body, size_t body_len)
{
    if (!out || head_len > 8 || body_len > UINT32_MAX - head_len)
        return false;
    uint32_t n = (uint32_t)(head_len + body_len);
    uint8_t h[16] = {(uint8_t)kind, 0, 0, 0, (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16), (uint8_t)(n >> 24)};
    if (head_len)
        memcpy(h + 8, head, head_len);
    struct iovec parts[2] = {{h, 8 + head_len}, {(void *)body, body_len}};
    int first = 0;
    while (first < 2) {
        while (first < 2 && !parts[first].iov_len)
            first++;
        if (first == 2)
            break;
        ssize_t wrote = writev(fileno(out), parts + first, 2 - first);
        if (wrote < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (!wrote)
            return false;
        size_t done = (size_t)wrote;
        while (first < 2 && done >= parts[first].iov_len) {
            done -= parts[first].iov_len;
            first++;
        }
        if (first < 2 && done) {
            parts[first].iov_base = (uint8_t *)parts[first].iov_base + done;
            parts[first].iov_len -= done;
        }
    }
    return true;
}

bool rl_channel_video(uint16_t width, uint16_t height, const uint8_t *rgb)
{
    size_t pixels = (size_t)width * height;
    if (pixels > (UINT32_MAX - 4u) / 3u)
        return false;
    uint8_t head[4] = {(uint8_t)width, (uint8_t)(width >> 8), (uint8_t)height, (uint8_t)(height >> 8)};
    return send('V', head, sizeof head, rgb, pixels * 3u);
}

bool rl_channel_audio(uint32_t rate, uint16_t channels, const int16_t *samples, size_t frames)
{
    if (channels && frames > (UINT32_MAX - 8u) / ((size_t)channels * sizeof(int16_t)))
        return false;
    uint8_t head[8] = {(uint8_t)rate, (uint8_t)(rate >> 8), (uint8_t)(rate >> 16), (uint8_t)(rate >> 24),
                       (uint8_t)channels, (uint8_t)(channels >> 8), 0, 0};
    return send('A', head, sizeof head, samples, frames * channels * sizeof(int16_t));
}

static void (*on_event)(const uint8_t[16]);

static void (*on_flush)(void);

void rl_channel_on_event(void (*fn)(const uint8_t event[16])) { on_event = fn; }
void rl_channel_on_flush(void (*fn)(void)) { on_flush = fn; }
void rl_channel_flush(void) { if (on_flush) on_flush(); }

bool rl_channel_overlay(const uint8_t *payload, size_t size) { return send('M', NULL, 0, payload, size); }

bool rl_channel_transfer_picker(uint8_t port)
{
    return port < 4 && send('C', &port, 1, NULL, 0);
}

bool rl_channel_open_url(const char *url)
{
    size_t len = strlen(url);
    return len <= 4096 && strncmp(url, "https://", 8) == 0 && send('U', NULL, 0, url, len);
}

bool rl_channel_picture(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    uint8_t b[8] = {(uint8_t)x, (uint8_t)(x >> 8), (uint8_t)y, (uint8_t)(y >> 8), (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)h, (uint8_t)(h >> 8)};
    return send('P', NULL, 0, b, sizeof b);
}

bool rl_channel_timing(uint32_t hz)
{
    uint8_t rate[4] = {(uint8_t)hz, (uint8_t)(hz >> 8), (uint8_t)(hz >> 16), (uint8_t)(hz >> 24)};
    return send('T', rate, sizeof rate, NULL, 0);
}

bool rl_channel_timing_ratio(uint32_t clock_hz, uint32_t clocks)
{
    uint8_t rate[8];
    for (unsigned i = 0; i < 4; ++i) {
        rate[i] = (uint8_t)(clock_hz >> (8 * i));
        rate[4 + i] = (uint8_t)(clocks >> (8 * i));
    }
    return clock_hz && clocks && send('T', rate, sizeof rate, NULL, 0);
}

bool rl_channel_rumble(uint8_t player, uint8_t low, uint8_t high)
{
    const uint8_t duty[3] = {player, low, high};
    return in && send('H', duty, sizeof duty, NULL, 0);
}

bool rl_channel_relative_mouse(bool enabled)
{
    uint8_t mode = enabled;
    return send('R', &mode, 1, NULL, 0);
}

bool rl_channel_keys(uint32_t *pen)
{
    uint8_t h[8], b[4];
    for (;;) {
        if (!in || fread(h, 8, 1, in) != 1)
            return false;
        if (h[0] == 'F') {
            if (h[1] || h[2] || h[3] || h[4] || h[5] || h[6] || h[7])
                return false;
            rl_channel_flush();
            continue;
        }
        if (h[0] != 'E')
            break;
        uint8_t e[16];
        if (h[4] != 16 || h[5] || h[6] || h[7] || fread(e, 16, 1, in) != 1)
            return false;
        if (on_event)
            on_event(e);
    }
    if (h[0] != 'K' || h[4] != 4 || h[5] || h[6] || h[7] || fread(b, 4, 1, in) != 1)
        return false;
    *pen = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    return true;
}
