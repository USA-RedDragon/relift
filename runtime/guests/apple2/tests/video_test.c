/**
 * @file video_test.c
 * @brief The Apple II video on synthetic screens: the scanner's address
 * sequence and the floating bus, glyphs (normal, inverse, flash, alternate
 * set), 80-column interleave, lo-res colors, hi-res patterns and the half-dot
 * shift, double lo-res and hi-res, the mixed-mode split, the NTSC decoder, line
 * timing of mode changes and a frame CRC per mode.
 */
#include "crc32.h"
#include "runner.h"
#include "video.h"

#include <string.h>

static a2_machine m;
static uint8_t win[0x10000];
static a2_video v;
static uint8_t dots[A2_VISIBLE_LINES * A2_DOTS];
static uint32_t rgba[A2_VISIBLE_LINES * A2_DOTS];
static a2_display disp;

static void boot_card(a2_model model, a2_auxcard card)
{
    memset(win, 0, sizeof win);
    a2_config cfg = {.model = model, .aux = model >= A2_IIE, .auxcard = card, .lang_card = false, .audio_rate = 44100};
    memset(&m, 0, sizeof m);
    CHECK_EQ(a2_init(&m, &cfg, win), 0);
    a2_video_init(&v, model);
}

static void boot(a2_model model) { boot_card(model, A2_AUXCARD_DEFAULT); }

static void sw(uint16_t a) { a2_read(&m, a, 1); }
static void swr(uint16_t a) { a2_write(&m, a, 0, 1); }

static void put(bool aux, uint16_t addr, uint8_t b) { a2_load_ram(&m, aux, addr, &b, 1); }

static void fill(bool aux, uint16_t addr, unsigned n, uint8_t b)
{
    for (unsigned i = 0; i < n; i++)
        put(aux, (uint16_t)(addr + i), b);
}

static uint32_t rgba_of(uint32_t rgb)
{
    return 0xFF000000u | ((rgb & 0xFFu) << 16) | (rgb & 0xFF00u) | ((rgb >> 16) & 0xFFu);
}

static uint32_t px(unsigned line, unsigned d) { return rgba[line * A2_DOTS + d]; }
static uint8_t dot(unsigned line, unsigned d) { return dots[line * A2_DOTS + d]; }

static void draw(void) { a2_video_frame(&v, &m, dots, rgba); }

static void check_dots(unsigned line, unsigned from, const char *want)
{
    for (unsigned i = 0; want[i]; i++)
        CHECK_EQ(dot(line, from + i), want[i] == '1' ? 1 : 0);
}

TEST(a2_scan_text_page_addresses)
{
    boot(A2_IIE_ENH);
    const a2_state *s = &m.s;
    CHECK_EQ(a2_scan_address(s, 0, 25), 0x400);
    CHECK_EQ(a2_scan_address(s, 0, 64), 0x427);
    CHECK_EQ(a2_scan_address(s, 0, 1), 0x468);
    CHECK_EQ(a2_scan_address(s, 0, 24), 0x47F);
    CHECK_EQ(a2_scan_address(s, 0, 0), 0x428);
    CHECK_EQ(a2_scan_address(s, 1, 25), 0x400);
    CHECK_EQ(a2_scan_address(s, 8, 25), 0x480);
    CHECK_EQ(a2_scan_address(s, 64, 25), 0x428);
    CHECK_EQ(a2_scan_address(s, 128, 25), 0x450);
    CHECK_EQ(a2_scan_address(s, 191, 25), 0x7D0);
    CHECK_EQ(a2_scan_address(s, 191, 64), 0x7F7);
    CHECK_EQ(a2_scan_address(s, 192, 25), 0x478);
    CHECK_EQ(a2_scan_address(s, 192, 1), 0x460);
    CHECK_EQ(a2_scan_address(s, 255, 25), 0x7F8);
    CHECK_EQ(a2_scan_address(s, 256, 25), 0x7F8);
    CHECK_EQ(a2_scan_address(s, 261, 25), 0x7F8);
    sw(0xC055);
    CHECK_EQ(a2_scan_address(s, 0, 25), 0x800);
    swr(0xC001);
    CHECK_EQ(a2_scan_address(s, 0, 25), 0x400);
}

TEST(a2_scan_hires_page_addresses_and_mixed)
{
    boot(A2_IIE_ENH);
    const a2_state *s = &m.s;
    sw(0xC057);
    CHECK_EQ(a2_scan_address(s, 0, 25), 0x400);
    sw(0xC050);
    CHECK_EQ(a2_scan_address(s, 0, 25), 0x2000);
    CHECK_EQ(a2_scan_address(s, 1, 25), 0x2400);
    CHECK_EQ(a2_scan_address(s, 7, 25), 0x3C00);
    CHECK_EQ(a2_scan_address(s, 8, 25), 0x2080);
    CHECK_EQ(a2_scan_address(s, 64, 25), 0x2028);
    CHECK_EQ(a2_scan_address(s, 191, 25), 0x3FD0);
    CHECK_EQ(a2_scan_address(s, 0, 1), 0x2068);
    CHECK_EQ(a2_scan_address(s, 0, 0), 0x2028);
    sw(0xC055);
    CHECK_EQ(a2_scan_address(s, 0, 25), 0x4000);
    sw(0xC054);
    sw(0xC053);
    CHECK_EQ(a2_scan_address(s, 159, 25), 0x3DD0);
    CHECK_EQ(a2_scan_address(s, 160, 25), 0x650);
    CHECK_EQ(a2_scan_address(s, 191, 25), 0x7D0);
    sw(0xC051);
    CHECK_EQ(a2_scan_address(s, 0, 25), 0x400);
}

TEST(a2_floating_bus_is_the_scanned_ram_byte)
{
    boot(A2_IIE_ENH);
    a2_video_attach(&m);
    put(false, 0x400, 0x5A);
    CHECK_EQ(a2_scan_byte(&m, 25), 0x5A);
    CHECK_EQ(a2_read(&m, 0xC01A, 25), 0xDA);
    CHECK_EQ(a2_read(&m, 0xC01A, A2_FRAME_CYCLES + 25), 0xDA);
    a2_write(&m, 0x401, 0x33, 1);
    CHECK_EQ(a2_scan_byte(&m, 26), 0x33);
    put(true, 0x402, 0x77);
    put(false, 0x402, 0x11);
    CHECK_EQ(a2_scan_byte(&m, 27), 0x11);
    swr(0xC00D);
    CHECK_EQ(a2_scan_byte(&m, 27), 0x11);
    put(false, 0x7D0, 0x99);
    CHECK_EQ(a2_scan_byte(&m, 191u * A2_LINE_CYCLES + 25), 0x99);
    CHECK_EQ(a2_scan_byte(&m, 192u * A2_LINE_CYCLES + 25), 0);
    put(false, 0x478, 0x42);
    CHECK_EQ(a2_scan_byte(&m, 192u * A2_LINE_CYCLES + 25), 0x42);
    CHECK_EQ(a2_in_vbl(192u * A2_LINE_CYCLES), true);
    CHECK_EQ(a2_in_vbl(192u * A2_LINE_CYCLES - 1), false);
    sw(0xC050);
    sw(0xC057);
    put(false, 0x3FD0, 0x6E);
    CHECK_EQ(a2_scan_byte(&m, 191u * A2_LINE_CYCLES + 25), 0x6E);
}

TEST(a2_floating_bus_defaults_to_zero_before_attach)
{
    boot(A2_IIE_ENH);
    put(false, 0x400, 0x5A);
    CHECK_EQ(a2_read(&m, 0xC01A, 25), 0x80);
}

TEST(a2_text_glyphs_normal_inverse_flash)
{
    boot(A2_IIE_ENH);
    put(false, 0x400, 0xC1);
    put(false, 0x401, 0x01);
    put(false, 0x402, 0x41);
    draw();
    check_dots(0, 0, "00001111110000");
    check_dots(0, 14, "11110000001111");
    check_dots(0, 28, "00001111110000");
    check_dots(3, 0, "00111111111100");
    v.flash = true;
    draw();
    check_dots(0, 28, "11110000001111");
    check_dots(0, 0, "00001111110000");
}

TEST(a2_text_alternate_set_and_mousetext)
{
    boot(A2_IIE_ENH);
    put(false, 0x400, 0x40);
    put(false, 0x401, 0x61);
    draw();
    check_dots(0, 0, "00001111110000");
    swr(0xC00F);
    draw();
    check_dots(0, 0, "00000000110000");
    boot(A2_IIE);
    put(false, 0x400, 0x40);
    swr(0xC00F);
    draw();
    check_dots(0, 0, "11110000001111");
}

TEST(a2_text_80_column_interleaves_aux_then_main)
{
    boot(A2_IIE_ENH);
    swr(0xC00D);
    put(true, 0x400, 0xC1);
    put(false, 0x400, 0xC2);
    put(true, 0x401, 0xC2);
    draw();
    check_dots(0, 0, "00111000111100");
    check_dots(0, 14, "0111100");
    check_dots(0, 21, "1100011");
}

TEST(a2_lores_colors_and_dot_pattern)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    put(false, 0x400, 0x35);
    put(false, 0x401, 0xF0);
    draw();
    CHECK_EQ(px(0, 0), rgba_of(a2_palette[5]));
    CHECK_EQ(px(3, 13), rgba_of(a2_palette[5]));
    CHECK_EQ(px(4, 0), rgba_of(a2_palette[3]));
    CHECK_EQ(px(7, 13), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 14), rgba_of(a2_palette[0]));
    CHECK_EQ(px(4, 27), rgba_of(a2_palette[15]));
    check_dots(0, 0, "1010");
    check_dots(4, 0, "1100");
    for (unsigned n = 0; n < 16; n++)
        put(false, (uint16_t)(0x480 + n), (uint8_t)(n | n << 4));
    draw();
    for (unsigned n = 0; n < 16; n++) {
        CHECK_EQ(px(8, 14 * n + 5), rgba_of(a2_palette[n]));
        CHECK_EQ(px(12, 14 * n + 9), rgba_of(a2_palette[n]));
    }
}

static void hires_screen(void)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC057);
    for (unsigned c = 0; c < 40; c++) {
        put(false, (uint16_t)(0x2000 + c), (c & 1u) ? 0x2A : 0x55);
        put(false, (uint16_t)(0x2400 + c), (c & 1u) ? 0x55 : 0x2A);
        put(false, (uint16_t)(0x2800 + c), (c & 1u) ? 0xAA : 0xD5);
        put(false, (uint16_t)(0x2C00 + c), (c & 1u) ? 0xD5 : 0xAA);
        put(false, (uint16_t)(0x3000 + c), 0x7F);
    }
    put(false, 0x3800, 0x81);
    put(false, 0x3C00, 0xFF);
}

TEST(a2_hires_colors_white_black_and_half_dot)
{
    hires_screen();
    draw();
    CHECK_EQ(px(0, 0), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 1), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 2), rgba_of(a2_palette[0]));
    CHECK_EQ(px(0, 3), rgba_of(a2_palette[0]));
    CHECK_EQ(px(0, 4), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 100), rgba_of(a2_palette[3]));
    CHECK_EQ(px(1, 0), rgba_of(a2_palette[0]));
    CHECK_EQ(px(1, 2), rgba_of(a2_palette[12]));
    CHECK_EQ(px(1, 3), rgba_of(a2_palette[12]));
    CHECK_EQ(px(2, 0), rgba_of(a2_palette[6]));
    CHECK_EQ(px(2, 4), rgba_of(a2_palette[6]));
    CHECK_EQ(px(3, 2), rgba_of(a2_palette[9]));
    CHECK_EQ(px(3, 0), rgba_of(a2_palette[0]));
    CHECK_EQ(px(4, 100), 0xFFFFFFFFu);
    CHECK_EQ(px(5, 100), 0xFF000000u);
    check_dots(0, 0, "11001100");
    check_dots(1, 0, "00110011");
    check_dots(4, 0, "11111111");
    check_dots(6, 0, "01100000");
    check_dots(7, 0, "01111111111111");
    CHECK_EQ(dot(7, 14), 0);
    CHECK_EQ(px(7, 5), 0xFFFFFFFFu);
    CHECK_EQ(px(7, 14), 0xFF000000u);
}

TEST(a2_hires_second_page_and_page2_with_80store)
{
    hires_screen();
    put(false, 0x4000, 0xFF);
    sw(0xC055);
    draw();
    CHECK_EQ(px(0, 3), 0xFFFFFFFFu);
    swr(0xC001);
    draw();
    CHECK_EQ(px(0, 0), rgba_of(a2_palette[3]));
}

TEST(a2_double_lores_cells_aux_first)
{
    boot(A2_IIE_ENH);
    swr(0xC00D);
    sw(0xC050);
    sw(0xC05E);
    put(true, 0x400, 0x05);
    put(false, 0x400, 0x03);
    draw();
    check_dots(0, 0, "1010101");
    check_dots(0, 7, "1100110");
    CHECK_EQ(px(0, 0), rgba_of(a2_palette[10]));
    CHECK_EQ(px(0, 6), rgba_of(a2_palette[10]));
    CHECK_EQ(px(0, 7), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 13), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 14), rgba_of(a2_palette[0]));
    sw(0xC05F);
    draw();
    CHECK_EQ(px(0, 0), rgba_of(a2_palette[3]));
}

TEST(a2_double_hires_nibbles)
{
    boot(A2_IIE_ENH);
    swr(0xC00D);
    sw(0xC050);
    sw(0xC057);
    sw(0xC05E);
    put(true, 0x2000, 0x03);
    put(false, 0x2000, 0x01);
    put(true, 0x2001, 0x0C);
    draw();
    check_dots(0, 0, "110000010");
    for (unsigned d = 0; d < 4; d++)
        CHECK_EQ(px(0, d), rgba_of(a2_palette[6]));
    for (unsigned d = 4; d < 8; d++)
        CHECK_EQ(px(0, d), rgba_of(a2_palette[1]));
    CHECK_EQ(dot(0, 14), 0);
    CHECK_EQ(dot(0, 16), 1);
    CHECK_EQ(dot(0, 17), 1);
    CHECK_EQ(px(0, 16), rgba_of(a2_palette[6]));
    sw(0xC05F);
    draw();
    CHECK_EQ(dot(0, 0), 1);
    CHECK_EQ(dot(0, 1), 1);
    CHECK_EQ(dot(0, 2), 0);
}

TEST(a2_iic_double_hires_needs_the_dhires_switch)
{
    boot(A2_IIC);
    swr(0xC00D);
    sw(0xC050);
    sw(0xC057);
    put(true, 0x2000, 0x03);
    put(false, 0x2000, 0x00);
    draw();
    CHECK_EQ(dot(0, 0), 0);
    sw(0xC05E);
    draw();
    check_dots(0, 0, "1100");
}

TEST(a2_mixed_mode_splits_at_line_160)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC057);
    sw(0xC053);
    fill(false, 0x3DD0, 40, 0x7F);
    put(false, 0x650, 0xC1);
    fill(false, 0x2000, 40, 0x7F);
    draw();
    CHECK_EQ(px(0, 100), 0xFFFFFFFFu);
    CHECK_EQ(dot(159, 0), 1);
    CHECK_EQ(px(159, 100), 0xFFFFFFFFu);
    check_dots(160, 0, "00001111110000");
    CHECK_EQ(px(160, 4), 0xFFFFFFFFu);
    CHECK_EQ(px(160, 0), 0xFF000000u);
    sw(0xC052);
    draw();
    CHECK_EQ(dot(160, 0), 0);
    sw(0xC056);
    sw(0xC053);
    put(false, 0x400, 0xC1);
    fill(false, 0x7D0, 40, 0xF0);
    draw();
    CHECK_EQ(px(159, 0), rgba_of(a2_palette[0]));
    CHECK_EQ(dot(191, 0), 0);
    check_dots(191, 0, "0000000000000000");
}

TEST(a2_ntsc_decodes_artifact_colors)
{
    hires_screen();
    v.color = A2_COLOR_NTSC;
    draw();
    uint32_t violet = px(0, 100), green = px(1, 100), blue = px(2, 100), orange = px(3, 100);
    CHECK(((violet >> 16) & 0xFF) > ((violet >> 8) & 0xFF) + 100u);
    CHECK((violet & 0xFF) > ((violet >> 8) & 0xFF) + 100u);
    CHECK(((green >> 8) & 0xFF) > (green & 0xFF) + 100u);
    CHECK(((green >> 8) & 0xFF) > ((green >> 16) & 0xFF) + 100u);
    CHECK(((blue >> 16) & 0xFF) > (blue & 0xFF) + 100u);
    CHECK(((blue >> 16) & 0xFF) > ((blue >> 8) & 0xFF) + 50u);
    CHECK((orange & 0xFF) > ((orange >> 16) & 0xFF) + 150u);
    CHECK((orange & 0xFF) > ((orange >> 8) & 0xFF) + 50u);
    CHECK_EQ(px(4, 100), 0xFFFFFFFFu);
    CHECK_EQ(px(5, 100), 0xFF000000u);
    CHECK_EQ(violet, rgba_of(a2_palette[3]));
    CHECK_EQ(green, rgba_of(a2_palette[12]));
    CHECK_EQ(blue, rgba_of(a2_palette[6]));
    CHECK_EQ(orange, rgba_of(a2_palette[9]));
}

TEST(a2_ntsc_lores_and_text_chroma)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    fill(false, 0x400, 40, 0x99);
    fill(false, 0x480, 40, 0xCC);
    fill(false, 0x500, 40, 0xFF);
    v.color = A2_COLOR_NTSC;
    draw();
    uint32_t o = px(0, 100), g = px(8, 100);
    CHECK((o & 0xFF) > ((o >> 16) & 0xFF) + 150u);
    CHECK(((g >> 8) & 0xFF) > (g & 0xFF) + 100u);
    CHECK_EQ(px(16, 100), 0xFFFFFFFFu);
    CHECK_EQ(px(24, 100), 0xFF000000u);
    boot(A2_IIE_ENH);
    put(false, 0x400, 0xC1);
    v.color = A2_COLOR_NTSC;
    draw();
    for (unsigned d = 0; d < 14; d++) {
        uint32_t c = px(3, d);
        CHECK_EQ(c & 0xFF, (c >> 8) & 0xFF);
        CHECK_EQ(c & 0xFF, (c >> 16) & 0xFF);
    }
    CHECK(px(3, 6) != 0xFF000000u);
}

TEST(a2_mono_color_is_the_dot_stream)
{
    hires_screen();
    v.color = A2_COLOR_MONO;
    draw();
    for (unsigned d = 0; d < A2_DOTS; d++)
        CHECK_EQ(px(0, d), dot(0, d) ? 0xFFFFFFFFu : 0xFF000000u);
}

TEST(a2_double_makes_384_lines)
{
    hires_screen();
    draw();
    static uint32_t out[2 * A2_VISIBLE_LINES * A2_DOTS];
    a2_video_double(rgba, out);
    CHECK_EQ(memcmp(&out[0], &rgba[0], A2_DOTS * 4), 0);
    CHECK_EQ(memcmp(&out[A2_DOTS], &rgba[0], A2_DOTS * 4), 0);
    CHECK_EQ(memcmp(&out[2 * A2_DOTS], &rgba[A2_DOTS], A2_DOTS * 4), 0);
    CHECK_EQ(memcmp(&out[383 * A2_DOTS], &rgba[191 * A2_DOTS], A2_DOTS * 4), 0);
}

TEST(a2_display_applies_a_mode_change_at_its_line)
{
    boot(A2_IIE_ENH);
    a2_display_init(&disp, &m);
    put(false, 0x628, 0xC1);
    a2_display_run(&disp, 98u * A2_LINE_CYCLES);
    CHECK_EQ(disp.dots[96][0], 0);
    CHECK_EQ(disp.dots[96][4], 1);
    CHECK_EQ(disp.dots[97][2], 1);
    CHECK_EQ(disp.dots[97][0], 0);
    CHECK_EQ(disp.next_line, 98u);
    sw(0xC050);
    a2_display_run(&disp, 100u * A2_LINE_CYCLES + 5);
    CHECK_EQ(disp.next_line, 100u);
    CHECK_EQ(disp.dots[98][0], 1);
    CHECK_EQ(disp.dots[98][2], 0);
    CHECK_EQ(disp.dots[97][2], 1);
    CHECK_EQ(disp.dots[99][0], 1);
    CHECK_EQ(disp.dots[100][0], 0);
    CHECK_EQ(disp.rgba[98][0], rgba_of(a2_palette[1]));
    a2_display_run(&disp, A2_FRAME_CYCLES + 10);
    CHECK_EQ(disp.frames, 1u);
    CHECK_EQ(disp.frame, 1u);
    CHECK_EQ(disp.next_line, 0u);
    CHECK_EQ(disp.dots[191][0], 0);
}

TEST(a2_display_flash_phase_follows_the_frame_counter)
{
    boot(A2_IIE_ENH);
    a2_display_init(&disp, &m);
    put(false, 0x400, 0x41);
    a2_display_run(&disp, 9u * A2_LINE_CYCLES);
    CHECK_EQ(disp.dots[0][4], 1);
    CHECK_EQ(disp.dots[0][0], 0);
    a2_display_run(&disp, 16u * A2_FRAME_CYCLES + 9u * A2_LINE_CYCLES);
    CHECK_EQ(disp.frame, 16u);
    CHECK_EQ(disp.dots[0][4], 0);
    CHECK_EQ(disp.dots[0][0], 1);
    a2_display_run(&disp, 32u * A2_FRAME_CYCLES + 9u * A2_LINE_CYCLES);
    CHECK_EQ(disp.dots[0][4], 1);
}

TEST(a2_midline_switch_changes_the_dots_at_the_column)
{
    boot(A2_IIE_ENH);
    a2_display_init(&disp, &m);
    fill(false, 0x400, 40, 0x00);
    fill(false, 0x2000, 40, 0x7F);
    fill(false, 0x2400, 40, 0x7F);
    a2_display_run(&disp, 1u * A2_LINE_CYCLES);
    sw(0xC050);
    sw(0xC057);
    a2_display_run(&disp, 1u * A2_LINE_CYCLES + 25u + 10u);
    sw(0xC056);
    a2_display_run(&disp, 3u * A2_LINE_CYCLES);
    for (unsigned d = 0; d < 140; d++)
        CHECK_EQ(disp.dots[1][d], 1);
    for (unsigned d = 140; d < 560; d++)
        CHECK_EQ(disp.dots[1][d], 0);
    CHECK_EQ(disp.dots[2][0], 0);
    CHECK_EQ(disp.rgba[1][100], 0xFFFFFFFFu);
    CHECK_EQ(disp.rgba[1][200], rgba_of(a2_palette[0]));
}

TEST(a2_midline_text_to_hires_keeps_the_left_part_text)
{
    boot(A2_IIE_ENH);
    a2_display_init(&disp, &m);
    fill(false, 0x400, 40, 0xFF);
    fill(false, 0x2000, 40, 0x7F);
    a2_display_run(&disp, 25u + 5u);
    sw(0xC050);
    sw(0xC057);
    a2_display_run(&disp, A2_LINE_CYCLES);
    CHECK_EQ(disp.dots[0][0], 0);
    CHECK_EQ(disp.dots[0][69], 0);
    CHECK_EQ(disp.dots[0][70], 1);
    CHECK_EQ(disp.dots[0][559], 1);
}

TEST(a2_double_lores_main_cell_nibble_is_rotated)
{
    boot(A2_IIE_ENH);
    swr(0xC00D);
    sw(0xC050);
    sw(0xC05E);
    put(true, 0x400, 0x01);
    put(false, 0x400, 0x01);
    draw();
    check_dots(0, 0, "1000100");
    check_dots(0, 7, "1000100");
    put(true, 0x400, 0x03);
    put(false, 0x400, 0x03);
    draw();
    check_dots(0, 0, "1100110");
    check_dots(0, 7, "1100110");
    CHECK_EQ(px(0, 0), rgba_of(a2_palette[6]));
    CHECK_EQ(px(0, 10), rgba_of(a2_palette[3]));
}

TEST(a2_hires_bit7_is_ignored_while_an3_is_clear)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC057);
    put(false, 0x2000, 0x81);
    draw();
    check_dots(0, 0, "0110000");
    sw(0xC05E);
    draw();
    check_dots(0, 0, "1100000");
    sw(0xC05F);
    draw();
    check_dots(0, 0, "0110000");
    boot(A2_IIC);
    sw(0xC050);
    sw(0xC057);
    put(false, 0x2000, 0x81);
    draw();
    check_dots(0, 0, "0110000");
    sw(0xC05E);
    draw();
    check_dots(0, 0, "1100000");
}

TEST(a2_hires_delay_carries_bit6_of_the_previous_byte)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC057);
    put(false, 0x2000, 0x40);
    put(false, 0x2001, 0x81);
    draw();
    check_dots(0, 12, "111110");
    sw(0xC05E);
    draw();
    check_dots(0, 12, "11110");
}

TEST(a2_ntsc_solid_colors_are_the_published_palette)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    v.color = A2_COLOR_NTSC;
    for (unsigned n = 0; n < 16; n++) {
        fill(false, 0x400, 40, (uint8_t)(n | n << 4));
        draw();
        CHECK_EQ(px(0, 100), rgba_of(a2_palette[n]));
        CHECK_EQ(px(0, 101), rgba_of(a2_palette[n]));
        CHECK_EQ(px(0, 102), rgba_of(a2_palette[n]));
        CHECK_EQ(px(0, 103), rgba_of(a2_palette[n]));
    }
}

TEST(a2_ntsc_hires_colors_and_edges)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC057);
    sw(0xC05F);
    for (unsigned c = 0; c < 40; c++) {
        put(false, (uint16_t)(0x2000 + c), (c & 1u) ? 0x2A : 0x55);
        put(false, (uint16_t)(0x2400 + c), (c & 1u) ? 0x55 : 0x2A);
        put(false, (uint16_t)(0x2800 + c), (c & 1u) ? 0xAA : 0xD5);
        put(false, (uint16_t)(0x2C00 + c), (c & 1u) ? 0xD5 : 0xAA);
        put(false, (uint16_t)(0x3000 + c), 0x7F);
    }
    v.color = A2_COLOR_NTSC;
    draw();
    CHECK_EQ(px(0, 100), rgba_of(a2_palette[3]));
    CHECK_EQ(px(1, 100), rgba_of(a2_palette[12]));
    CHECK_EQ(px(2, 100), rgba_of(a2_palette[6]));
    CHECK_EQ(px(3, 100), rgba_of(a2_palette[9]));
    CHECK_EQ(px(4, 100), 0xFFFFFFFFu);
    CHECK_EQ(px(5, 100), 0xFF000000u);
    CHECK(px(4, 0) != 0xFFFFFFFFu);
}

TEST(a2_ntsc_has_no_chroma_in_text)
{
    boot(A2_IIE_ENH);
    fill(false, 0x400, 40, 0x99);
    v.color = A2_COLOR_NTSC;
    draw();
    for (unsigned d = 40; d < 520; d++) {
        uint32_t c = px(3, d);
        CHECK_EQ(c & 0xFF, (c >> 8) & 0xFF);
        CHECK_EQ(c & 0xFF, (c >> 16) & 0xFF);
    }
}

static void lores7m_cells(void)
{
    sw(0xC050);
    put(false, 0x400, 0x05);
    put(false, 0x401, 0x05);
    put(false, 0x402, 0x0A);
    put(false, 0x403, 0x0A);
    put(false, 0x404, 0x0F);
    put(false, 0x405, 0x00);
    put(false, 0x406, 0x09);
    put(false, 0x407, 0x09);
    put(false, 0x408, 0x50);
}

static void check_lores7m_dots(unsigned line)
{
    check_dots(line, 0, "11001100110011");
    check_dots(line, 14, "11001100110011");
    check_dots(line, 28, "00110011001100");
    check_dots(line, 42, "00110011001100");
    check_dots(line, 56, "11111111111111");
    check_dots(line, 70, "00000000000000");
    check_dots(line, 84, "11000011110000");
    check_dots(line, 98, "00111100001111");
}

TEST(a2_lores_7m_runs_the_nibble_at_hires_speed_when_an3_is_clear)
{
    boot(A2_IIE_ENH);
    lores7m_cells();
    draw();
    check_dots(0, 0, "10101010101010");
    sw(0xC05E);
    draw();
    check_lores7m_dots(0);
    check_lores7m_dots(3);
    check_dots(0, 112, "00000000000000");
    check_dots(4, 112, "11001100110011");
    put(false, 0x408, 0x55);
    draw();
    check_dots(0, 112, "11001100110011");
    check_dots(4, 112, "11001100110011");
    sw(0xC05F);
    draw();
    check_dots(0, 0, "10101010101010");
}

TEST(a2_lores_7m_odd_cell_nibble_is_rotated_two_dots_of_the_14m_pattern)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC05E);
    put(false, 0x400, 0x01);
    put(false, 0x401, 0x01);
    put(false, 0x402, 0x02);
    put(false, 0x403, 0x02);
    draw();
    check_dots(0, 0, "11000000110000");
    check_dots(0, 14, "00001100000011");
    check_dots(0, 28, "00110000001100");
    check_dots(0, 42, "00000011000000");
}

TEST(a2_lores_7m_solid_patterns_have_the_undelayed_hires_colors)
{
    boot(A2_IIE_ENH);
    lores7m_cells();
    sw(0xC05E);
    draw();
    CHECK_EQ(px(0, 0), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 1), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 2), rgba_of(a2_palette[0]));
    CHECK_EQ(px(0, 4), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 12), rgba_of(a2_palette[15]));
    CHECK_EQ(px(0, 14), rgba_of(a2_palette[15]));
    CHECK_EQ(px(0, 16), rgba_of(a2_palette[0]));
    CHECK_EQ(px(0, 18), rgba_of(a2_palette[12]));
    CHECK_EQ(px(0, 30), rgba_of(a2_palette[12]));
    CHECK_EQ(px(0, 44), rgba_of(a2_palette[3]));
    CHECK_EQ(px(0, 58), rgba_of(a2_palette[15]));
    CHECK_EQ(px(0, 70), rgba_of(a2_palette[0]));
    CHECK_EQ(px(0, 84), rgba_of(a2_palette[3]));
}

TEST(a2_lores_7m_needs_graphics_and_80col_clear)
{
    static uint8_t kept[A2_DOTS];
    boot(A2_IIE_ENH);
    lores7m_cells();
    sw(0xC051);
    draw();
    memcpy(kept, &dots[0], A2_DOTS);
    sw(0xC05E);
    draw();
    CHECK_EQ(memcmp(kept, &dots[0], A2_DOTS), 0);
    sw(0xC050);
    draw();
    check_lores7m_dots(0);
    swr(0xC00D);
    draw();
    check_dots(0, 0, "00000001010101");
    swr(0xC00C);
    sw(0xC05F);
    draw();
    check_dots(0, 0, "10101010101010");
}

TEST(a2_lores_7m_covers_the_graphics_rows_of_mixed_mode)
{
    static uint8_t kept[A2_DOTS];
    boot(A2_IIE_ENH);
    lores7m_cells();
    put(false, 0x5D0, 0x05);
    put(false, 0x650, 0x05);
    sw(0xC053);
    draw();
    memcpy(kept, &dots[160 * A2_DOTS], A2_DOTS);
    check_dots(152, 0, "10101010101010");
    sw(0xC05E);
    draw();
    check_lores7m_dots(0);
    check_dots(152, 0, "11001100110011");
    check_dots(159, 0, "00000000000000");
    CHECK_EQ(memcmp(kept, &dots[160 * A2_DOTS], A2_DOTS), 0);
}

TEST(a2_lores_7m_on_the_iic_follows_the_dhires_switch)
{
    boot(A2_IIC);
    lores7m_cells();
    draw();
    check_dots(0, 0, "10101010101010");
    sw(0xC05E);
    draw();
    check_lores7m_dots(0);
    sw(0xC05F);
    draw();
    check_dots(0, 0, "10101010101010");
}

TEST(a2_lores_7m_while_control_reset_is_held)
{
    boot(A2_IIE_ENH);
    lores7m_cells();
    draw();
    check_dots(0, 0, "10101010101010");
    a2_reset_hold(&m, true);
    CHECK(!m.s.text);
    draw();
    check_lores7m_dots(0);
    a2_reset_hold(&m, false);
    draw();
    check_dots(0, 0, "10101010101010");
    swr(0xC00D);
    sw(0xC05E);
    a2_reset_hold(&m, true);
    CHECK(!m.s.col80);
    CHECK(!m.s.text);
    draw();
    check_lores7m_dots(0);
}

TEST(a2_reset_hold_keeps_text_and_mixed_and_forces_hires_undelayed)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC057);
    sw(0xC053);
    put(false, 0x2000, 0x81);
    draw();
    check_dots(0, 0, "0110000");
    a2_reset_hold(&m, true);
    CHECK(!m.s.hires);
    CHECK(m.s.mixed);
    CHECK(!m.s.text);
    sw(0xC057);
    draw();
    check_dots(0, 0, "1100000");
    a2_reset_hold(&m, false);
    draw();
    check_dots(0, 0, "0110000");
}

TEST(a2_auxcard_defaults_resolve_per_model)
{
    boot(A2_IIE);
    CHECK_EQ(m.cfg.auxcard, A2_AUXCARD_EXTENDED_64K);
    CHECK(m.cfg.aux);
    boot(A2_IIC);
    CHECK_EQ(m.cfg.auxcard, A2_AUXCARD_EXTENDED_64K);
    boot_card(A2_IIC, A2_AUXCARD_NONE);
    CHECK_EQ(m.cfg.auxcard, A2_AUXCARD_EXTENDED_64K);
    CHECK(m.cfg.aux);
    boot(A2_II);
    CHECK_EQ(m.cfg.auxcard, A2_AUXCARD_NONE);
    CHECK(!m.cfg.aux);
    boot_card(A2_IIE_ENH, A2_AUXCARD_NONE);
    CHECK(!m.cfg.aux);
    boot_card(A2_IIE_ENH, A2_AUXCARD_80COL_1K);
    CHECK(m.cfg.aux);
    CHECK_EQ(m.cfg.auxcard, A2_AUXCARD_80COL_1K);
    a2_config cfg = {.model = A2_IIE, .aux = false, .auxcard = A2_AUXCARD_EXTENDED_64K};
    memset(&m, 0, sizeof m);
    CHECK_EQ(a2_init(&m, &cfg, win), 0);
    CHECK(m.cfg.aux);
}

TEST(a2_an3_reaches_the_video_only_through_a_64k_card)
{
    static const a2_auxcard cards[3] = {A2_AUXCARD_NONE, A2_AUXCARD_80COL_1K, A2_AUXCARD_EXTENDED_64K};
    for (unsigned k = 0; k < 3; k++) {
        bool ext = cards[k] == A2_AUXCARD_EXTENDED_64K;
        boot_card(A2_IIE_ENH, cards[k]);
        sw(0xC050);
        sw(0xC057);
        put(false, 0x2000, 0x81);
        sw(0xC05E);
        draw();
        check_dots(0, 0, ext ? "1100000" : "0110000");
        sw(0xC056);
        lores7m_cells();
        draw();
        if (ext)
            check_lores7m_dots(0);
        else
            check_dots(0, 0, "10101010101010");
        sw(0xC05F);
        a2_reset_hold(&m, true);
        draw();
        if (ext)
            check_lores7m_dots(0);
        else
            check_dots(0, 0, "10101010101010");
    }
}

TEST(a2_double_modes_need_the_64k_card_for_an3)
{
    for (unsigned k = 0; k < 2; k++) {
        boot_card(A2_IIE_ENH, k ? A2_AUXCARD_80COL_1K : A2_AUXCARD_EXTENDED_64K);
        swr(0xC00D);
        sw(0xC050);
        sw(0xC05E);
        put(true, 0x400, 0x01);
        put(false, 0x400, 0x01);
        draw();
        if (k)
            check_dots(0, 0, "10001000100010");
        else
            check_dots(0, 0, "10001001000100");
        sw(0xC057);
        put(true, 0x2000, 0x03);
        put(false, 0x2000, 0x00);
        draw();
        check_dots(0, 0, k ? "0000000" : "1100000");
    }
}

TEST(a2_one_k_card_holds_only_the_text_page_of_aux_ram)
{
    boot_card(A2_IIE_ENH, A2_AUXCARD_80COL_1K);
    put(true, 0x400, 0x41);
    put(true, 0x2000, 0x55);
    CHECK_EQ(m.s.aux[0x400], 0x41);
    CHECK_EQ(m.s.aux[0x2000], 0);
    swr(0xC005);
    a2_write(&m, 0x2000, 0x66, 1);
    a2_write(&m, 0x401, 0x42, 1);
    a2_flush(&m);
    CHECK_EQ(m.s.aux[0x2000], 0);
    CHECK_EQ(m.s.aux[0x401], 0x42);
    CHECK_EQ(m.s.ram[0x2000], 0x66);
    boot_card(A2_IIE_ENH, A2_AUXCARD_EXTENDED_64K);
    swr(0xC005);
    a2_write(&m, 0x2000, 0x66, 1);
    a2_flush(&m);
    CHECK_EQ(m.s.aux[0x2000], 0x66);
}

TEST(a2_iie_cuts_off_the_far_right_delayed_hires_dot)
{
    boot(A2_IIE_ENH);
    sw(0xC050);
    sw(0xC057);
    put(false, 0x2027, 0xC0);
    put(false, 0x2428, 0x80);
    draw();
    check_dots(0, 546, "00000000000001");
    CHECK(!a2_video_edge_dot(&m, 0));
    put(false, 0x2428, 0x00);
    CHECK(!a2_video_edge_dot(&m, 0));
    boot(A2_IIE);
    sw(0xC050);
    sw(0xC057);
    put(false, 0x2027, 0xC0);
    put(false, 0x2428, 0x80);
    CHECK(!a2_video_edge_dot(&m, 0));
}

TEST(a2_ii_far_right_dot_depends_on_the_msb_of_the_first_hbl_byte)
{
    static const a2_model models[2] = {A2_II, A2_IIPLUS};
    for (unsigned k = 0; k < 2; k++) {
        boot(models[k]);
        sw(0xC050);
        sw(0xC057);
        put(false, 0x2027, 0xC0);
        CHECK_EQ(a2_scan_address(&m.s, 1, 0), 0x2428);
        put(false, 0x2428, 0x80);
        CHECK(a2_video_edge_dot(&m, 0));
        put(false, 0x2428, 0xFF);
        CHECK(a2_video_edge_dot(&m, 0));
        put(false, 0x2428, 0x7F);
        CHECK(!a2_video_edge_dot(&m, 0));
        put(false, 0x2428, 0x00);
        CHECK(!a2_video_edge_dot(&m, 0));
        put(false, 0x2428, 0x80);
        put(false, 0x2027, 0xBF);
        CHECK(!a2_video_edge_dot(&m, 0));
        put(false, 0x2027, 0x80);
        CHECK(!a2_video_edge_dot(&m, 0));
        put(false, 0x2027, 0xC0);
        sw(0xC051);
        CHECK(!a2_video_edge_dot(&m, 0));
        sw(0xC050);
        sw(0xC056);
        CHECK(!a2_video_edge_dot(&m, 0));
        sw(0xC057);
        draw();
        check_dots(0, 546, "00000000000001");
    }
}

static uint32_t crc_bytes(const uint8_t *p, size_t n) { return rl_crc32(0, p, n); }

static uint32_t crc_rgba(void)
{
    uint32_t crc = 0;
    for (size_t i = 0; i < (size_t)A2_VISIBLE_LINES * A2_DOTS; i++) {
        uint8_t b[4] = {(uint8_t)rgba[i], (uint8_t)(rgba[i] >> 8), (uint8_t)(rgba[i] >> 16), (uint8_t)(rgba[i] >> 24)};
        crc = rl_crc32(crc, b, 4);
    }
    return crc;
}

static void pattern_screen(unsigned mode)
{
    static uint8_t pm[0x4000], pa[0x4000];
    boot(A2_IIE_ENH);
    for (unsigned i = 0; i < sizeof pm; i++) {
        pm[i] = (uint8_t)((i * 37u + 11u) ^ (i >> 8));
        pa[i] = (uint8_t)((i * 91u + 5u) ^ (i >> 5));
    }
    a2_load_ram(&m, false, 0x400, pm, 0x800);
    a2_load_ram(&m, true, 0x400, pa, 0x800);
    a2_load_ram(&m, false, 0x2000, pm, 0x4000);
    a2_load_ram(&m, true, 0x2000, pa, 0x4000);
    switch (mode) {
    case 1: swr(0xC00D); swr(0xC00F); break;
    case 2: sw(0xC050); break;
    case 3: swr(0xC00D); sw(0xC050); sw(0xC05E); break;
    case 4: sw(0xC050); sw(0xC057); break;
    case 5: swr(0xC00D); sw(0xC050); sw(0xC057); sw(0xC05E); break;
    case 6: sw(0xC050); sw(0xC057); sw(0xC053); break;
    case 7: sw(0xC055); v.flash = true; break;
    default: break;
    }
}

static const uint32_t pinned[8][3] = {
    {0x0909F5B5, 0x94F64CB0, 0x73B4F7AD},
    {0x296262E4, 0x9338CC4E, 0x4A1B6F70},
    {0x8DE42758, 0x08F4980F, 0x8413366A},
    {0xD9666826, 0x62649A09, 0x6E431BB3},
    {0x0901B708, 0x5AD0BAF3, 0x885C68C5},
    {0x4D4B1517, 0xFFCC41B1, 0x405A0E30},
    {0xDDB5B052, 0x72B9AAF1, 0x806002C3},
    {0x7485106D, 0xCB242103, 0xA690B4E9},
};

TEST(a2_frame_crc_per_mode)
{
    uint32_t got[8][3];
    for (unsigned mode = 0; mode < 8; mode++) {
        pattern_screen(mode);
        v.color = A2_COLOR_IDEAL;
        draw();
        uint32_t cd = crc_bytes(dots, sizeof dots), ci = crc_rgba();
        v.color = A2_COLOR_NTSC;
        draw();
        uint32_t cn = crc_rgba();
        got[mode][0] = cd;
        got[mode][1] = ci;
        got[mode][2] = cn;
    }
    for (unsigned mode = 0; mode < 8; mode++)
        for (unsigned k = 0; k < 3; k++)
            CHECK_EQ(got[mode][k], pinned[mode][k]);
}
