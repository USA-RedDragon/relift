/**
 * @file oracle_test.c
 * @brief Synthetic test cartridges for a black-box comparison against an
 * unmodified reference emulator, and the values this machine predicts for
 * them. No oracle is installed here, so the comparison itself is not run:
 * with RELIFT_SV_ORACLE_DIR set the test writes the cartridges there
 * (sv_video.sv, sv_sound.sv) and the predicted frame and audio as raw
 * files (sv_video.rgb: 160x160 0x00RRGGBB little endian; sv_sound.s16:
 * 44100 Hz stereo 16-bit, the first second), to set beside the oracle's
 * screenshot and WAV recording.
 *
 * sv_video.sv (32 KiB): sizes A0h/A0h, scroll 0, display on, then fills
 * VRAM byte i (0x4000 + i) with (i & 0xFF) ^ (0x40 + (i >> 8)) and loops.
 * sv_sound.sv (32 KiB): channel 1 at F=99 (1250 Hz) 50% duty volume 15
 * continuous on the right, the noise at divisor 2048 (frequency 7) volume 8
 * on both sides, 15-bit, continuous, then loops.
 */
#include "machine.h"
#include "runner.h"
#include <relift/settings.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t cart[2 * SV_BANK_SIZE];
static size_t pc;

static void emit(int n, ...)
{
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++)
        cart[SV_BANK_SIZE + pc++] = (uint8_t)va_arg(ap, int);
    va_end(ap);
}

static void sta(uint16_t a) { emit(3, 0x8D, a & 0xFF, a >> 8); }

static void lda(uint8_t v) { emit(2, 0xA9, v); }

static void prologue(void)
{
    memset(cart, 0xFF, sizeof cart);
    pc = 0;
    emit(1, 0x78);
    emit(3, 0xA2, 0xFF, 0x9A);
}

static void vectors(uint16_t reset, uint16_t rti)
{
    cart[sizeof cart - 6] = (uint8_t)rti;
    cart[sizeof cart - 5] = (uint8_t)(rti >> 8);
    cart[sizeof cart - 4] = (uint8_t)reset;
    cart[sizeof cart - 3] = (uint8_t)(reset >> 8);
    cart[sizeof cart - 2] = (uint8_t)rti;
    cart[sizeof cart - 1] = (uint8_t)(rti >> 8);
}

static void build_video(void)
{
    prologue();
    lda(0xA0);
    sta(0x2000);
    sta(0x2001);
    lda(0x00);
    sta(0x2002);
    sta(0x2003);
    lda(SV_SYS_DISPLAY);
    sta(0x2026);
    emit(4, 0xA9, 0x00, 0x85, 0x00);
    emit(4, 0xA9, 0x40, 0x85, 0x01);
    emit(2, 0xA0, 0x00);
    uint16_t loop = (uint16_t)(0xC000u + pc);
    emit(1, 0x98);
    emit(2, 0x45, 0x01);
    emit(2, 0x91, 0x00);
    emit(1, 0xC8);
    emit(2, 0xD0, (uint8_t)(loop - (0xC000u + pc + 2u)));
    emit(2, 0xE6, 0x01);
    emit(2, 0xA5, 0x01);
    emit(2, 0xC9, 0x60);
    emit(2, 0xD0, (uint8_t)(loop - (0xC000u + pc + 2u)));
    emit(2, 0x80, 0xFE);
    uint16_t rti = (uint16_t)(0xC000u + pc);
    emit(1, 0x40);
    vectors(0xC000, rti);
}

static void build_sound(void)
{
    prologue();
    lda(99);
    sta(0x2010);
    lda(0);
    sta(0x2011);
    lda(0x6F);
    sta(0x2012);
    lda(0x78);
    sta(0x2028);
    lda(0x1F);
    sta(0x202A);
    emit(2, 0x80, 0xFE);
    uint16_t rti = (uint16_t)(0xC000u + pc);
    emit(1, 0x40);
    vectors(0xC000, rti);
}

static uint64_t fnv(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

static void save(const char *dir, const char *name, const void *p, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(fwrite(p, 1, n, f), n);
        fclose(f);
    }
}

static sv_machine m;
static uint8_t mem[0x10000];
static uint32_t pic[SV_LCD_W * SV_LCD_H];
static int16_t pcm[2 * 44100];

TEST(sv_oracle_video_cart_and_prediction)
{
    build_video();
    CHECK_EQ(cart[sizeof cart - 4], 0x00);
    CHECK_EQ(cart[sizeof cart - 3], 0xC0);
    CHECK_EQ(cart[SV_BANK_SIZE], 0x78);
    CHECK_EQ(sv_init(&m, mem, cart, sizeof cart, 44100), 0);
    for (uint32_t i = 0; i < SV_VRAM_SIZE; i++)
        mem[SV_VRAM_BASE + i] = (uint8_t)((i & 0xFFu) ^ (0x40u + (i >> 8)));
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_catch_up(&m, 2u * sv_field_clocks(&m));
    rl_settings_declare_monochrome();
    CHECK_EQ(rl_settings_set("picture.monochrome_palette", "grayscale"), RL_SETTING_OK);
    sv_render(&m, pic, SV_LCD_W);
    printf("    sv_video predicted frame fnv64 %016llx\n", (unsigned long long)fnv(pic, sizeof pic));
    CHECK_EQ(pic[0], sv_rgb(0x40 & 3u));
    rl_settings_reset();
    const char *dir = getenv("RELIFT_SV_ORACLE_DIR");
    if (dir) {
        save(dir, "sv_video.sv", cart, sizeof cart);
        save(dir, "sv_video.rgb", pic, sizeof pic);
    }
}

TEST(sv_oracle_sound_cart_and_prediction)
{
    build_sound();
    CHECK_EQ(sv_init(&m, mem, cart, sizeof cart, 44100), 0);
    sv_write(&m, 0x2010, 99, 0);
    sv_write(&m, 0x2011, 0, 0);
    sv_write(&m, 0x2012, 0x6F, 0);
    sv_write(&m, 0x2028, 0x78, 0);
    sv_write(&m, 0x202A, 0x1F, 0);
    size_t n = 0;
    for (uint64_t c = 0; n < 44100u; c += SV_CLOCK_HZ / 100u)
        n += sv_audio_take(&m, c + SV_CLOCK_HZ / 100u, pcm + 2u * n, 44100u - n);
    CHECK_EQ(n, 44100u);
    uint32_t right_high = 0;
    for (size_t k = 0; k < n; k++)
        right_high += pcm[2 * k + 1] >= 15 * SV_SOUND_SCALE;
    printf("    sv_sound predicted audio fnv64 %016llx, right at 15: %u of 44100\n",
           (unsigned long long)fnv(pcm, sizeof pcm), right_high);
    CHECK(right_high >= 21000u && right_high <= 23100u);
    const char *dir = getenv("RELIFT_SV_ORACLE_DIR");
    if (dir) {
        save(dir, "sv_sound.sv", cart, sizeof cart);
        save(dir, "sv_sound.s16", pcm, sizeof pcm);
    }
}
