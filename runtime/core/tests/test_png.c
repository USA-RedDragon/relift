/**
 * @file test_png.c
 * @brief The PNG reader (png.h): the writer's stored blocks read back, and zlib's fixed and dynamic Huffman blocks with
 * every row filter, greyscale and RGBA; damaged files refused.
 */
#include "runner.h"

#include "png.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint8_t k_rgba_png[] = {
    137, 80,  78,  71, 13,  10,  26,  10,  0,   0,   0,   13,  73,  72,  68,  82,  0,   0,   0,   7,  0,
    0,   0,   5,   8,  6,   0,   0,   0,   137, 154, 246, 216, 0,   0,   0,   69,  73,  68,  65,  84, 120,
    218, 99,  96,  96, 96,  248, 175, 202, 202, 240, 218, 139, 139, 225, 122, 62,  63,  195, 225, 41, 34,
    12,  235, 119, 74, 50,  204, 190, 39,  199, 208, 206, 200, 205, 96,  3,   146, 124, 131, 13,  51, 1,
    37,  25,  112, 97, 102, 49,  134, 138, 6,   9,   102, 185, 111, 216, 48,  11,  68,  21,  3,   86, 12,
    0,   111, 219, 27, 62,  252, 33,  225, 91,  0,   0,   0,   0,   73,  69,  78,  68,  174, 66,  96, 130};
static const uint8_t k_grey_png[] = {
    137, 80,  78,  71,  13,  10,  26,  10,  0,   0,   0,   13,  73, 72,  68, 82, 0,  0,   0,   64,  0,   0,  0,
    4,   8,   0,   0,   0,   0,   27,  203, 102, 120, 0,   0,   0,  33,  73, 68, 65, 84,  120, 218, 99,  96, 128,
    2,   57,  40,  176, 129, 130, 40,  40,  168, 128, 130, 105, 80, 176, 5,  10, 46, 65,  1,   195, 208, 55, 0,
    0,   105, 212, 105, 1,   220, 247, 38,  169, 0,   0,   0,   0,  73,  69, 78, 68, 174, 66,  96,  130};
static const uint8_t k_dyn_png[] = {
    137, 80,  78,  71,  13,  10,  26,  10,  0,   0,   0,   13,  73,  72,  68,  82,  0,   0,   0,   40,  0,   0,   0,
    6,   8,   0,   0,   0,   0,   148, 51,  131, 247, 0,   0,   0,   124, 73,  68,  65,  84,  120, 218, 37,  143, 203,
    17,  0,   49,  8,   66,  65,  79,  118, 66,  255, 85,  88,  214, 62,  179, 102, 198, 95,  16,  84,  86,  173, 52,
    114, 112, 82,  21,  110, 74,  145, 118, 163, 228, 213, 114, 157, 143, 7,   108, 178, 242, 85,  188, 222, 41,  119,
    218, 6,   118, 255, 109, 53,  84,  71,  65,  86,  90,  77,  108, 7,   140, 228, 102, 220, 155, 109, 215, 50,  1,
    24,  10,  90,  167, 75,  236, 26,  214, 25,  151, 247, 100, 49,  240, 13,  219, 209, 211, 79,  208, 205, 238, 147,
    197, 136, 15,  119, 20,  121, 11,  252, 135, 144, 160, 140, 170, 143, 20,  187, 237, 76,  193, 133, 115, 171, 127,
    44,  166, 19,  152, 64,  216, 145, 3,   0,   0,   0,   0,   73,  69,  78,  68,  174, 66,  96,  130};

static const char rgb_png[] =
    "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
    "\x00\x00\x00\x02\x00\x00\x00\x02\x08\x02\x00\x00\x00\xfd\xd4\x9a"
    "\x73\x00\x00\x00\x19\x49\x44\x41\x54\x78\x01\x01\x0e\x00\xf1\xff"
    "\x00\x10\x20\x30\x90\x80\x70\x00\x01\x02\x03\xe0\xd0\xc0\x17\x2a"
    "\x04\x57\xee\x25\x9c\xa0\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42"
    "\x60\x82";
static const char rgba_png[] =
    "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
    "\x00\x00\x00\x02\x00\x00\x00\x01\x08\x06\x00\x00\x00\xf4\x22\x7f"
    "\x8a\x00\x00\x00\x14\x49\x44\x41\x54\x78\x01\x01\x09\x00\xf6\xff"
    "\x00\x20\x40\x80\x80\x00\x00\x00\x00\x08\x49\x01\x61\x2a\xf7\xd1"
    "\x22\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82";

static void check_golden_png(const uint8_t *pixels, size_t stride, int height, bool alpha,
                             const char *expected, size_t size)
{
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "png.XXXXXX");
    if (!T_CHECK_SETUP(fd >= 0))
        return;
    close(fd);
    bool wrote = alpha ? rl_png_write_rgba(path, 2, height, pixels, stride, true)
                       : rl_png_write_rgb(path, 2, height, pixels, stride, true);
    FILE *f = wrote ? fopen(path, "rb") : NULL;
    uint8_t got[128];
    size_t n = f ? fread(got, 1, sizeof got, f) : 0;
    bool read_ok = f && !ferror(f);
    if (f)
        fclose(f);
    unlink(path);
    if (!T_CHECK_SETUP(wrote && read_ok))
        return;
    CHECK_EQ(n, size);
    CHECK(!memcmp(got, expected, size));
}

TEST(png_rgb_writer_matches_golden_bytes_for_padded_bgra)
{
    const uint8_t bgra[] = { 0x30, 0x20, 0x10, 0, 0x70, 0x80, 0x90, 255, 0xff,
                             0x03, 0x02, 0x01, 99, 0xc0, 0xd0, 0xe0, 128, 0xff };
    check_golden_png(bgra, 9, 2, false, rgb_png, sizeof rgb_png - 1);
}

#if !defined(_WIN32)
TEST(png_visible_writer_replaces_the_name_not_existing_readers)
{
    char path[PATH_MAX];
    int old = t_mkstemp(path, sizeof path, "png-visible.XXXXXX");
    if (!T_CHECK_SETUP(old >= 0))
        return;
    const uint8_t bgra[] = { 0x30, 0x20, 0x10, 0, 0x70, 0x80, 0x90, 255, 0xff,
                             0x03, 0x02, 0x01, 99, 0xc0, 0xd0, 0xe0, 128, 0xff };
    const char previous[] = "old picture";
    bool seeded = write(old, previous, sizeof previous) == sizeof previous && lseek(old, 0, SEEK_SET) == 0;
    bool published = seeded && rl_png_write_rgb_visible(path, 2, 2, bgra, 9, true);
    char retained[sizeof previous];
    ssize_t kept = read(old, retained, sizeof retained);
    close(old);
    FILE *fresh = fopen(path, "rb");
    char pixels[sizeof rgb_png];
    size_t n = fresh ? fread(pixels, 1, sizeof pixels, fresh) : 0;
    if (fresh)
        fclose(fresh);
    unlink(path);
    CHECK(seeded && published);
    CHECK_EQ(kept, sizeof previous);
    CHECK(!memcmp(retained, previous, sizeof previous));
    CHECK_EQ(n, sizeof rgb_png - 1);
    CHECK(!memcmp(pixels, rgb_png, n));
}
#endif

TEST(png_rgba_writer_matches_golden_bytes_for_premultiplied_alpha)
{
    const uint8_t rgba[] = { 16, 32, 64, 128, 77, 66, 55, 0 };
    check_golden_png(rgba, 8, 1, true, rgba_png, sizeof rgba_png - 1);
}

TEST(png_writer_rejects_dimensions_and_stride_that_cannot_describe_a_picture)
{
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "png-invalid.XXXXXX");
    if (!T_CHECK_SETUP(fd >= 0))
        return;
    close(fd);
    const uint8_t pixels[8] = { 0 };
    CHECK(!rl_png_write_rgb(path, 0, 1, pixels, sizeof pixels, false));
    CHECK(!rl_png_write_rgba(path, 1, 0, pixels, sizeof pixels, false));
    CHECK(!rl_png_write_rgb(path, 1, UINT32_MAX, pixels, sizeof pixels, false));
    CHECK(!rl_png_write_rgba(path, 2, 1, pixels, 4, false));
    CHECK(!rl_png_write_rgb24(path, 1, 1, NULL, 3));
    CHECK(!rl_png_write_rgb24(path, 2, 1, pixels, 5));
    CHECK(!rl_png_write_rgb24(path, 1, 2, pixels, SIZE_MAX));
    FILE *f = fopen(path, "rb");
    if (T_CHECK_SETUP(f != NULL)) {
        CHECK_EQ(fgetc(f), EOF);
        fclose(f);
    }
    unlink(path);
}

TEST(png_read_gives_back_what_the_writer_wrote)
{
    char path[512];
    snprintf(path, sizeof path, "%s/rl_png_read_XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0)
        close(fd);
    uint8_t px[3 * 2 * 4];
    for (int i = 0; i < (int)sizeof px; i++)
        px[i] = (uint8_t)(i * 9);
    CHECK(rl_png_write_rgba(path, 3, 2, px, 12, false));
    FILE *f = fopen(path, "rb");
    uint8_t buf[4096];
    size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
    if (f)
        fclose(f);
    unlink(path);
    uint32_t w = 0, h = 0;
    uint8_t *got = rl_png_read_rgba(buf, n, &w, &h);
    CHECK(got && w == 3 && h == 2);
    if (got)
        CHECK(!memcmp(got, px, sizeof px));
    free(got);
}

TEST(png_read_inflates_huffman_blocks_and_undoes_each_row_filter)
{
    uint32_t w = 0, h = 0;
    uint8_t *a = rl_png_read_rgba(k_rgba_png, sizeof k_rgba_png, &w, &h);
    CHECK(a && w == 7 && h == 5);
    if (a) {
        for (uint32_t y = 0; y < 5; y++)
            for (uint32_t x = 0; x < 7; x++) {
                const uint8_t *p = a + (y * 7 + x) * 4;
                CHECK(p[0] == (uint8_t)(x * 37 + y * 11) && p[1] == (uint8_t)(x * 5) && p[2] == (uint8_t)(y * 60) &&
                      p[3] == (uint8_t)(255 - x * 20));
            }
    }
    free(a);
    uint8_t *g = rl_png_read_rgba(k_grey_png, sizeof k_grey_png, &w, &h);
    CHECK(g && w == 64 && h == 4);
    if (g)
        CHECK(g[(3 * 64 + 63) * 4] == 210 && g[(3 * 64 + 63) * 4 + 1] == 210 && g[(3 * 64 + 63) * 4 + 3] == 255);
    free(g);
    uint8_t *d = rl_png_read_rgba(k_dyn_png, sizeof k_dyn_png, &w, &h);
    CHECK(d && w == 40 && h == 6);
    if (d) {
        unsigned sum = 0;
        for (uint32_t i = 0; i < w * h; i++)
            sum += d[i * 4];
        CHECK(sum == 5015 && d[0] == 1 && d[3 * 4] == 200);
    }
    free(d);
}

TEST(png_read_refuses_a_damaged_file)
{
    uint8_t bad[sizeof k_dyn_png];
    memcpy(bad, k_dyn_png, sizeof bad);
    bad[60] ^= 0xFF;
    bad[61] ^= 0x5A;
    uint32_t w = 0, h = 0;
    uint8_t *d = rl_png_read_rgba(bad, sizeof bad, &w, &h);
    free(d);
    CHECK(rl_png_read_rgba(k_dyn_png, 40, &w, &h) == NULL);
    CHECK(rl_png_read_rgba((const uint8_t *)"not a png", 9, &w, &h) == NULL);
}
