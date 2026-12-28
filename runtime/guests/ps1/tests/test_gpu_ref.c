/**
 * @file test_gpu_ref.c
 * @brief The renderer against the reference VRAM images of ps1-tests
 * (gpu/triangle, gpu/quad, gpu/transparency), when RELIFT_PS1_TESTS names a
 * checkout (pinned f727802f): each test sends the GP0 words its program
 * sends (as PSn00bSDK builds them: the drawing area 0,0 to 1023,511, offset
 * 0,0, then the program's primitives) and compares all 1024x512 pixels,
 * 15-bit color times 8 against the image's 8-bit channels (gpu/transparency
 * only over its 320x240 display: outside it the image holds VRAM contents
 * its program never drew). ps1-tests does
 * not say how the images were made; they stand as the project's reference
 * output. Without the checkout CI fails and local runs report the missing reference.
 */
#include "runner.h"

#include "ps1.h"
#include "png.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void gp0(rl_ps1 *m, uint32_t w) { rl_ps1_gp0(m, w); }

static uint32_t xy(int32_t x, int32_t y) { return ((uint32_t)y & 0xFFFFu) << 16 | ((uint32_t)x & 0xFFFFu); }

static uint32_t rgb(uint32_t r, uint32_t g, uint32_t b) { return r | g << 8 | b << 16; }

/** @brief initVideo: the drawing environment PSn00bSDK's PutDrawEnv sends for 0,0,1024,512. */
static rl_ps1 *machine(void)
{
    rl_ps1 *m = rl_ps1_create();
    if (!m)
        return NULL;
    gp0(m, 0xE1000400u);
    gp0(m, 0xE2000000u);
    gp0(m, 0xE3000000u);
    gp0(m, 0xE4000000u | 511u << 10 | 1023u);
    gp0(m, 0xE5000000u);
    gp0(m, 0xE6000000u);
    return m;
}

/** @brief fillRect (GP0 02h). */
static void fill(rl_ps1 *m, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t c)
{
    gp0(m, 0x02000000u | c);
    gp0(m, xy(x, y));
    gp0(m, xy(w, h));
}

static void clear_color(rl_ps1 *m, uint32_t c)
{
    fill(m, 0, 0, 512, 256, c);
    fill(m, 512, 0, 512, 256, c);
    fill(m, 0, 256, 512, 256, c);
    fill(m, 512, 256, 0x3F1, 256, c);
}

/**
 * @brief Compares VRAM with the image; returns the number of differing
 * pixels (printing the first few). Reports absent references to the runner.
 */
static long compare_in(rl_ps1 *m, const char *name, uint32_t rw, uint32_t rh);

static long compare(rl_ps1 *m, const char *name) { return compare_in(m, name, 1024, 512); }

/** @brief compare over the top-left rw x rh pixels only. */
static long compare_in(rl_ps1 *m, const char *name, uint32_t rw, uint32_t rh)
{
    const char *root = getenv("RELIFT_PS1_TESTS");
    char path[1024];
    bool configured = root && *root;
    int size = snprintf(path, sizeof path, "%s/gpu/%s/vram.png", configured ? root : "$RELIFT_PS1_TESTS", name);
    if (!T_CHECK_SETUP(size > 0 && (size_t)size < sizeof path))
        return 0;
    FILE *f = configured ? fopen(path, "rb") : NULL;
    if (!f) {
        bool absent = !configured || errno == ENOENT || errno == ENOTDIR;
        const char *required = getenv("RELIFT_PS1_REQUIRE");
        if (absent && !(required && strcmp(required, "1") == 0))
            (void)T_CI_PREREQUISITE(path, false);
        else
            t_fail(__FILE__, __LINE__, path, 0, 0, 0);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(data);
        return 1 << 30;
    }
    fclose(f);
    uint32_t w = 0, h = 0;
    uint8_t *px = rl_png_read_rgba(data, (size_t)n, &w, &h);
    free(data);
    if (!px || w != 1024 || h != 512) {
        free(px);
        return 1 << 30;
    }
    const uint16_t *v = rl_ps1_vram(m);
    long bad = 0;
    for (uint32_t i = 0; i < 1024u * 512u; i++) {
        if (i % 1024u >= rw || i / 1024u >= rh)
            continue;
        uint32_t c = v[i];
        uint8_t r = (uint8_t)((c & 31u) << 3), g = (uint8_t)(((c >> 5) & 31u) << 3), b = (uint8_t)(((c >> 10) & 31u) << 3);
        if (r != px[i * 4] || g != px[i * 4 + 1] || b != px[i * 4 + 2]) {
            if (bad < 8)
                printf("  %s: (%u,%u) got %02x%02x%02x want %02x%02x%02x\n", name, i % 1024u, i / 1024u, r, g, b, px[i * 4], px[i * 4 + 1], px[i * 4 + 2]);
            bad++;
        }
    }
    free(px);
    if (bad)
        printf("  %s: %ld pixels differ\n", name, bad);
    return bad;
}

/** @brief gpu/triangle drawTriangle: a Gouraud triangle red, green, blue, as the program computes its corners in float. */
static void triangle(rl_ps1 *m, int cx, int cy, int a)
{
    float h = (float)a * 0.866025f;
    int x0 = cx - a / 2, y0 = (int)((float)cy + h / 2);
    int x1 = cx + a / 2, y1 = (int)((float)cy + h / 2);
    int x2 = cx, y2 = (int)((float)cy - h / 2);
    gp0(m, 0x30000000u | rgb(255, 0, 0));
    gp0(m, xy(x0, y0));
    gp0(m, rgb(0, 255, 0));
    gp0(m, xy(x1, y1));
    gp0(m, rgb(0, 0, 255));
    gp0(m, xy(x2, y2));
}

TEST(gpu_reference_triangle)
{
    rl_ps1 *m = machine();
    CHECK(m);
    clear_color(m, rgb(255, 255, 255));
    gp0(m, 0xE1000400u);
    triangle(m, 160, 120, 240);
    triangle(m, 768, 256, 500);
    gp0(m, 0xE1000600u);
    triangle(m, 160, 360, 240);
    long bad = compare(m, "triangle");
    if (!t_stopped())
        CHECK_EQ(bad, 0);
    rl_ps1_destroy(m);
}

static void quad(rl_ps1 *m, uint32_t c, const int *p)
{
    gp0(m, 0x2A000000u | c);
    for (int i = 0; i < 4; i++)
        gp0(m, xy(p[2 * i], p[2 * i + 1]));
}

TEST(gpu_reference_quad)
{
    rl_ps1 *m = machine();
    CHECK(m);
    clear_color(m, rgb(255, 255, 255));
    const int c[8] = {48, 48, 176, 32, 64, 144, 208, 160};
    quad(m, rgb(0, 0, 0), c);
    const int l[8] = {0, 0, 48, 48, 0, 240, 64, 144};
    quad(m, rgb(255, 0, 0), l);
    const int t[8] = {0, 0, 320, 0, 48, 48, 176, 32};
    quad(m, rgb(0, 255, 0), t);
    const int r[8] = {176, 32, 320, 0, 208, 160, 320, 240};
    quad(m, rgb(0, 0, 255), r);
    const int b[8] = {64, 144, 208, 160, 0, 240, 320, 240};
    quad(m, rgb(255, 0, 255), b);
    for (int y = 0; y < 2; y++)
        for (int x = 0; x < 8; x++) {
            uint32_t k = y == 0 ? 0xA0 : 0xFF;
            const int s[8] = {64 + 16 * x, 192 + 16 * y, 80 + 16 * x, 192 + 16 * y, 64 + 16 * x, 208 + 16 * y, 80 + 16 * x, 208 + 16 * y};
            quad(m, rgb(k * (x & 1), k * ((x >> 1) & 1), k * ((x >> 2) & 1)), s);
        }
    long bad = compare(m, "quad");
    if (!t_stopped())
        CHECK_EQ(bad, 0);
    rl_ps1_destroy(m);
}

TEST(gpu_reference_transparency)
{
    rl_ps1 *m = machine();
    CHECK(m);
    clear_color(m, 0);
    static const uint32_t bg[4] = {0, 64, 128, 255};
    for (int i = 0; i < 4; i++)
        fill(m, 80 * i, 0, 80, 240, rgb(bg[i], bg[i], bg[i]));
    for (uint32_t mode = 0; mode < 4; mode++) {
        gp0(m, 0xE1000400u | mode << 5);
        for (int x = 0; x < 32; x++) {
            gp0(m, 0x62000000u | rgb(128u * (x & 1), 128u * ((x >> 1) & 1), 128u * ((x >> 2) & 1)));
            gp0(m, xy(1 + 10 * x, 64 + 24 * (int)mode));
            gp0(m, xy(8, 8));
        }
    }
    long bad = compare_in(m, "transparency", 320, 240);
    if (!t_stopped())
        CHECK_EQ(bad, 0);
    rl_ps1_destroy(m);
}
