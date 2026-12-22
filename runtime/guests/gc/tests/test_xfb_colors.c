#include "gxcopy.h"

#include <stdio.h>

#ifndef GX_XFB_COLOR_STANDALONE
#include "runner.h"
#endif

static uint8_t clamp_byte(float value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (uint8_t)value;
}

static void reference(uint8_t out[4], unsigned y, unsigned u, unsigned v)
{
    volatile float luma = 1.164f * ((int)y - 16);
    volatile float r = 1.596f * ((int)v - 128);
    volatile float g1 = 0.392f * ((int)u - 128), g2 = 0.813f * ((int)v - 128);
    volatile float b = 2.017f * ((int)u - 128);
    volatile float partial_green = luma - g1;
    volatile float red = luma + r, green = partial_green - g2, blue = luma + b;
    out[0] = clamp_byte(red);
    out[1] = clamp_byte(green);
    out[2] = clamp_byte(blue);
    out[3] = 255;
}

static bool exact_scanline(void)
{
    uint8_t yuyv[1024], rgba[2048];
    for (unsigned u = 0; u < 256; ++u) {
        for (unsigned v = 0; v < 256; ++v) {
            for (unsigned y = 0; y < 256; ++y) {
                yuyv[4 * y] = (uint8_t)y;
                yuyv[4 * y + 1] = (uint8_t)u;
                yuyv[4 * y + 2] = (uint8_t)(255 - y);
                yuyv[4 * y + 3] = (uint8_t)v;
            }
            gx_scanline(yuyv, rgba, 512);
            for (unsigned x = 0; x < 512; ++x) {
                uint8_t expected[4];
                reference(expected, yuyv[2 * x], u, v);
                if (memcmp(rgba + 4 * x, expected, 4)) {
                    fprintf(stderr, "XFB Y=%u U=%u V=%u slot=%u: got %u,%u,%u,%u; expected %u,%u,%u,%u\n",
                            yuyv[2 * x], u, v, x % 2, rgba[4 * x], rgba[4 * x + 1], rgba[4 * x + 2],
                            rgba[4 * x + 3], expected[0], expected[1], expected[2], expected[3]);
                    return false;
                }
            }
        }
    }
    return true;
}

static bool odd_scanline(void)
{
    const uint8_t yuyv[8] = {1, 139, 235, 84, 41, 127, 82, 207};
    uint8_t rgba[16] = {0};
    gx_scanline(yuyv, rgba, 3);
    for (unsigned x = 0; x < 3; ++x) {
        uint8_t expected[4];
        unsigned pair = 4 * (x / 2);
        reference(expected, yuyv[2 * x], yuyv[pair + 1], yuyv[pair + 3]);
        if (memcmp(rgba + 4 * x, expected, 4))
            return false;
    }
    return !(rgba[12] | rgba[13] | rgba[14] | rgba[15]);
}

static bool overlapping_scanline(void)
{
    for (unsigned width = 0; width <= 17; ++width) {
        for (int offset = -7; offset <= 7; ++offset) {
            uint8_t expected[112], actual[112];
            for (unsigned i = 0; i < sizeof expected; ++i)
                expected[i] = actual[i] = (uint8_t)(91 * i + width);
            uint8_t *src = expected + 16;
            uint8_t *dst = src + offset;
            for (unsigned x = 0; x < width; ++x) {
                unsigned pair = 4 * (x / 2);
                reference(dst + 4 * x, src[2 * x], src[pair + 1], src[pair + 3]);
            }
            gx_scanline(actual + 16, actual + 16 + offset, width);
            if (memcmp(actual, expected, sizeof actual)) {
                fprintf(stderr, "XFB overlapping width=%u offset=%d\n", width, offset);
                return false;
            }
        }
    }
    return true;
}

#ifdef GX_XFB_COLOR_STANDALONE
int main(void)
{
    if (!exact_scanline() || !odd_scanline() || !overlapping_scanline())
        return 1;
    puts("XFB: 33554432 pixels and odd tail match the uncontracted reference");
    return 0;
}
#else
TEST(gx_scanout_matches_uncontracted_yuyv)
{
    CHECK(exact_scanline());
}

TEST(gx_scanout_preserves_an_odd_tail)
{
    CHECK(odd_scanline());
}

TEST(gx_scanout_preserves_forward_overlapping_behavior)
{
    CHECK(overlapping_scanline());
}
#endif
