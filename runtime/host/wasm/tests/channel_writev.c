#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
ssize_t capture_writev(int fd, const struct iovec *iov, int count);
#define writev capture_writev
#include "../channel.c"
#undef writev
static unsigned calls, mode;
static size_t used;
static uint8_t captured[256];
ssize_t capture_writev(int fd, const struct iovec *iov, int count)
{
    (void)fd;
    calls++;
    if (mode == 1 && calls == 1) { errno = EINTR; return -1; }
    if (mode == 2 && calls == 2) { errno = EIO; return -1; }
    if (mode == 3 && calls == 2) return 0;
    size_t remain = mode ? 3 : sizeof captured, wrote = 0;
    for (int i = 0; i < count && remain; i++) {
        size_t n = iov[i].iov_len < remain ? iov[i].iov_len : remain;
        if (used + n > sizeof captured) return -1;
        if (n)
            memcpy(captured + used, iov[i].iov_base, n);
        used += n; wrote += n; remain -= n;
    }
    return (ssize_t)wrote;
}
static unsigned events, flushes;
static void event(const uint8_t e[16]) { if (e[0] == 99) events++; }
static void flush(void) { if (events == 1) flushes++; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void)
{
    out = fopen("/dev/null", "wb");
    CHECK(out);
    const uint8_t rgb[] = {1,2,3,4,5,6};
    const uint8_t expected[] = {'V',0,0,0,10,0,0,0,2,0,1,0,1,2,3,4,5,6};
    CHECK(rl_channel_video(2,1,rgb));
    CHECK(calls == 1 && used == sizeof expected && !memcmp(captured, expected, used));
    mode = 1; calls = 0; used = 0;
    CHECK(rl_channel_video(2,1,rgb));
    CHECK(calls == 7 && used == sizeof expected && !memcmp(captured, expected, used));
    mode = 2; calls = 0; used = 0;
    CHECK(!rl_channel_video(2,1,rgb) && calls == 2 && used == 3);
    mode = 3; calls = 0; used = 0;
    CHECK(!rl_channel_video(2,1,rgb) && calls == 2 && used == 3);
    mode = 0; calls = 0; used = 0;
    CHECK(rl_channel_overlay(NULL, 0));
    CHECK(calls == 1 && used == 8 && captured[0] == 'M' && captured[4] == 0);
    const int16_t samples[] = {-32768, -1, 0, 32767};
    const uint8_t audio[] = {'A',0,0,0,16,0,0,0,0,128,0,0,2,0,0,0,0,128,255,255,0,0,255,127};
    calls = 0; used = 0;
    CHECK(rl_channel_audio(32768, 2, samples, 2));
    CHECK(calls == 1 && used == sizeof audio && !memcmp(captured, audio, used));
    calls = 0; used = 0;
    CHECK(rl_channel_picture(1, 2, 240, 160));
    const uint8_t picture[] = {'P',0,0,0,8,0,0,0,1,0,2,0,240,0,160,0};
    CHECK(calls == 1 && used == sizeof picture && !memcmp(captured, picture, used));
    calls = 0; used = 0;
    const uint8_t timing[] = {'T',0,0,0,4,0,0,0,50,0,0,0};
    CHECK(rl_channel_timing(50));
    CHECK(calls == 1 && used == sizeof timing && !memcmp(captured, timing, used));
    uint8_t input[44] = {'E',0,0,0,16,0,0,0,99};
    input[24] = 'F';
    input[32] = 'K'; input[36] = 4; input[40] = 0x78; input[41] = 0x56; input[42] = 0x34; input[43] = 0x12;
    in = fmemopen(input, sizeof input, "rb");
    CHECK(in);
    rl_channel_on_event(event);
    rl_channel_on_flush(flush);
    uint32_t mask;
    CHECK(rl_channel_keys(&mask) && events == 1 && flushes == 1 && mask == 0x12345678);
    CHECK(!rl_channel_keys(&mask));
    CHECK(fclose(in) == 0);
    input[28] = 1;
    in = fmemopen(input + 24, sizeof input - 24, "rb");
    CHECK(in);
    CHECK(!rl_channel_keys(&mask) && flushes == 1);
    CHECK(fclose(in) == 0);
    rl_channel_flush();
    CHECK(flushes == 2);
    rl_channel_on_flush(NULL);
    rl_channel_flush();
    CHECK(flushes == 2);
    calls = 0; used = 0;
    CHECK(!rl_channel_video(UINT16_MAX, UINT16_MAX, rgb) && calls == 0);
    CHECK(!rl_channel_audio(32768, 2, samples, SIZE_MAX) && calls == 0);
    puts("channel exact video/audio/picture/event, partial/EINTR/error/zero/size guards passed");
    return fclose(out) != 0;
}
