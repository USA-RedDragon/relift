/** @file test_media.c
 * @brief Golden bytes for the core PNG writer and the streaming PCM WAV tap.
 */
#include "runner.h"
#include "crc32.h"
#include "png.h"
#include "wav.h"
#include "zip.h"

#include <relift/audio.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char rgb_png[] =
    "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
    "\x00\x00\x00\x02\x00\x00\x00\x02\x08\x02\x00\x00\x00\xfd\xd4\x9a"
    "\x73\x00\x00\x00\x19\x49\x44\x41\x54\x78\x01\x01\x0e\x00\xf1\xff"
    "\x00\x10\x20\060\x90\x80\x70\x00\x01\x02\x03\xe0\xd0\xc0\x17\x2a"
    "\x04\x57\xee\x25\x9c\xa0\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42"
    "\x60\x82";
static const char rgba_png[] =
    "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
    "\x00\x00\x00\x02\x00\x00\x00\x01\x08\x06\x00\x00\x00\xf4\x22\x7f"
    "\x8a\x00\x00\x00\x14\x49\x44\x41\x54\x78\x01\x01\x09\x00\xf6\xff"
    "\x00\x20\x40\x80\x80\x00\x00\x00\x00\x08\x49\x01\x61\x2a\xf7\xd1"
    "\x22\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82";
static const char mono_wav[] =
    "\x52\x49\x46\x46\x2c\x00\x00\x00\x57\x41\x56\x45\x66\x6d\x74\x20"
    "\x10\x00\x00\x00\x01\x00\x01\x00\x22\x56\x00\x00\x44\xac\x00\x00"
    "\x02\x00\x10\x00\x64\x61\x74\x61\x08\x00\x00\x00\x34\x12\xfe\xff"
    "\x00\x80\xff\x7f";

static bool media_path(char path[512])
{
    const char *tmp = getenv("TMPDIR");
    snprintf(path, 512, "%s/rl_media_XXXXXX", tmp && *tmp ? tmp : ".");
    int fd = mkstemp(path);
    if (fd < 0)
        return false;
    close(fd);
    return true;
}

static void check_file(const char *path, const char *gold, size_t len)
{
    FILE *f = fopen(path, "rb");
    uint8_t actual[128];
    size_t n = f ? fread(actual, 1, sizeof actual, f) : 0;
    if (f)
        fclose(f);
    CHECK_EQ(n, len);
    CHECK(n == len && memcmp(actual, gold, len) == 0);
}

TEST(media_golden_rgb_png)
{
    char path[512];
    if (!media_path(path)) {
        CHECK(false);
        return;
    }
    const uint8_t bgra[] = { 0x30, 0x20, 0x10, 0, 0x70, 0x80, 0x90, 255, 0xff,
                             0x03, 0x02, 0x01, 99, 0xc0, 0xd0, 0xe0, 128, 0xff };
    CHECK(rl_png_write_rgb(path, 2, 2, bgra, 9, true));
    check_file(path, rgb_png, sizeof rgb_png - 1);
    unlink(path);
}

TEST(media_golden_rgba_png)
{
    char path[512];
    if (!media_path(path)) {
        CHECK(false);
        return;
    }
    const uint8_t rgba[] = {16, 32, 64, 128, 77, 66, 55, 0};
    CHECK(rl_png_write_rgba(path, 2, 1, rgba, 8, true));
    check_file(path, rgba_png, sizeof rgba_png - 1);
    unlink(path);
}

TEST(media_golden_streaming_wav)
{
    char path[512];
    if (!media_path(path)) {
        CHECK(false);
        return;
    }
    setenv("RELIFT_AUDIO_WAV", path, 1);
    rl_audio_set_backend(rl_audio_null_backend());
    rl_audio_out *out = rl_audio_open(22050, 1);
    CHECK(out != NULL);
    if (out) {
        const int16_t pcm[] = {0x1234, -2, -32768, 32767};
        rl_audio_write(out, pcm, 2);
        rl_audio_write(out, pcm + 2, 2);
        rl_audio_close(out);
        check_file(path, mono_wav, sizeof mono_wav - 1);
    }
    rl_audio_set_backend(NULL);
    unsetenv("RELIFT_AUDIO_WAV");
    unlink(path);
}

TEST(media_golden_packed_rgb_png)
{
    char path[512];
    if (!media_path(path)) {
        CHECK(false);
        return;
    }
    const uint8_t rgb[] = {0x10, 0x20, 0x30, 0x90, 0x80, 0x70, 0xff, 0x01, 0x02, 0x03, 0xe0, 0xd0, 0xc0, 0xff};
    CHECK(rl_png_write_rgb24(path, 2, 2, rgb, 7));
    check_file(path, rgb_png, sizeof rgb_png - 1);
    unlink(path);
}

TEST(media_golden_one_shot_wav)
{
    char path[512];
    if (!media_path(path)) {
        CHECK(false);
        return;
    }
    const int16_t pcm[] = {0x1234, -2, -32768, 32767};
    CHECK(rl_wav_write(path, 22050, 1, pcm, 4));
    check_file(path, mono_wav, sizeof mono_wav - 1);
    CHECK(!rl_wav_write(path, 22050, 1, pcm, UINT32_MAX));
    check_file(path, mono_wav, sizeof mono_wav - 1);
    unlink(path);
}

TEST(media_golden_crc32_incremental)
{
    const uint8_t *vector = (const uint8_t *)"123456789";
    CHECK_EQ(rl_crc32(0, vector, 9), 0xcbf43926u);
    uint32_t prefix = rl_crc32(0, vector, 4);
    CHECK_EQ(rl_crc32(prefix, vector + 4, 5), 0xcbf43926u);
    CHECK_EQ(rl_crc32(prefix, NULL, 0), prefix);
}

TEST(media_golden_zip_crc32)
{
    CHECK_EQ(rl_zip_crc32((const uint8_t *)"123456789", 9), 0xcbf43926u);
    CHECK_EQ(rl_zip_crc32(NULL, 0), 0);
}
