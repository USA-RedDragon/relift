/**
 * @file machine_test.c
 * @brief The Supervision machine on synthetic data: bank switching, VRAM to
 * pixels with scroll, field and frame timing, the display enable and blank,
 * the field fetch with its quirk line, the LCD DMA's directions, wrap and
 * speed, the timer on prescaler edges, the frame NMI and its enable, the IRQ
 * masks, flags and acknowledges, the joypad and the link port.
 */
#include "machine.h"
#include "runner.h"
#include <relift/settings.h>

#include <string.h>

static sv_machine m;
static uint8_t mem[0x10000];
static uint8_t rom[8 * SV_BANK_SIZE];

static void boot(size_t banks)
{
    for (size_t b = 0; b < banks; b++)
        for (size_t i = 0; i < SV_BANK_SIZE; i++)
            rom[b * SV_BANK_SIZE + i] = (uint8_t)(b * 16u + (i & 15u));
    CHECK_EQ(sv_init(&m, mem, rom, banks * SV_BANK_SIZE, 44100), 0);
}

static void run_frame(void) { sv_catch_up(&m, m.now + 2u * sv_field_clocks(&m)); }

TEST(sv_banks_window_and_fixed_last_bank)
{
    boot(4);
    CHECK_EQ(mem[0x8000], 0x00);
    CHECK_EQ(mem[0xC000], 0x30);
    CHECK_EQ(mem[0xFFFF], 0x3F);
    sv_write(&m, 0x2026, 2u << 5, 10);
    CHECK_EQ(mem[0x8000], 0x20);
    CHECK_EQ(mem[0xBFFF], 0x2F);
    CHECK_EQ(mem[0xC000], 0x30);
    sv_write(&m, 0x2026, 5u << 5, 20);
    CHECK_EQ(mem[0x8001], 0x11);
    uint32_t off;
    CHECK_EQ(sv_code_source(&m, 0x8123, &off), 1u);
    CHECK_EQ(off, 0x123u);
    CHECK_EQ(sv_code_source(&m, 0xC010, &off), SV_SRC_FIXED);
    CHECK_EQ(sv_code_source(&m, 0x0200, &off), 0xFFu);
    CHECK_EQ(sv_write(&m, 0x8000, 0x55, 30), 0u);
    CHECK_EQ(mem[0x8000], 0x10);
    boot(2);
    CHECK_EQ(mem[0xC000], 0x10);
    CHECK_EQ(mem[0x8000], 0x00);
}

TEST(sv_registers_mirror_and_open_bus)
{
    boot(2);
    sv_write(&m, 0x2006, 0x24, 0);
    CHECK_EQ(m.lcd.x_scroll, 0x24);
    CHECK_EQ(sv_read(&m, 0x2002, 1), 0x24);
    sv_write(&m, 0x202C, 0x51, 2);
    CHECK_EQ(m.snd.noise_fv, 0x51);
    (void)sv_read(&m, 0x1234, 3);
    mem[0x1234] = 0x9A;
    CHECK_EQ(sv_read(&m, 0x1234, 4), 0x9A);
    CHECK_EQ(sv_read(&m, 0x3000, 5), 0x9A);
    CHECK_EQ(sv_read(&m, 0x7000, 6), 0x9A);
}

TEST(sv_field_and_frame_timing)
{
    boot(2);
    CHECK_EQ(sv_field_clocks(&m), 39360u);
    run_frame();
    CHECK_EQ(m.lcd.frames, 1u);
    sv_catch_up(&m, 100u * 78720u);
    CHECK_EQ(m.lcd.frames, 100u);
    sv_write(&m, 0x2000, 0xA3, m.now);
    CHECK_EQ(sv_field_clocks(&m), 39360u);
    sv_write(&m, 0x2000, 0xC4, m.now);
    sv_write(&m, 0x2001, 0x80, m.now);
    CHECK_EQ(sv_field_clocks(&m), (uint64_t)((0xC4 / 4 + 1) * 6 * 0x80));
    printf("    fields %.4f Hz, frames %.4f Hz at A0h/A0h\n", 4e6 / 39360.0, 4e6 / 78720.0);
}

static void plot(uint32_t x, uint32_t y, uint8_t level, uint32_t pitch)
{
    uint32_t a = SV_VRAM_BASE + y * pitch + x / 4u;
    mem[a] = (uint8_t)((mem[a] & ~(3u << (2u * (x & 3u)))) | (uint32_t)level << (2u * (x & 3u)));
}

TEST(sv_vram_to_pixels_four_greys)
{
    boot(2);
    for (uint32_t x = 0; x < 4; x++)
        plot(x, 0, (uint8_t)x, 0x30);
    plot(159, 159, 3, 0x30);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    for (uint8_t x = 0; x < 4; x++) {
        CHECK_EQ(m.lcd.plane[0][0][x], x & 1u);
        CHECK_EQ(m.lcd.plane[1][0][x], x >> 1);
        CHECK_EQ(sv_pixel(&m, x, 0), x);
    }
    CHECK_EQ(sv_pixel(&m, 159, 159), 3);
    CHECK_EQ(sv_pixel(&m, 158, 159), 0);
    static uint32_t pic[SV_LCD_W * SV_LCD_H];
    rl_settings_declare_monochrome();
    sv_render(&m, pic, SV_LCD_W);
    CHECK_EQ(pic[0], 0x93C29Au);
    CHECK_EQ(pic[1], 0x83B08Fu);
    CHECK_EQ(pic[2], 0x5E8677u);
    CHECK_EQ(pic[3], 0x456967u);
    rl_settings_reset();
}

TEST(sv_screen_colors_change_without_advancing_the_lcd)
{
    boot(2);
    for (uint32_t x = 0; x < 4; x++)
        plot(x, 0, (uint8_t)x, 0x30);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    static uint32_t pic[SV_LCD_W * SV_LCD_H];
    rl_settings_declare_monochrome();
    CHECK_EQ(rl_settings_set("picture.monochrome_palette", "grayscale"), RL_SETTING_OK);
    sv_render(&m, pic, SV_LCD_W);
    CHECK_EQ(pic[0], 0xFFFFFFu);
    CHECK_EQ(pic[1], 0xAAAAAAu);
    CHECK_EQ(pic[2], 0x555555u);
    CHECK_EQ(pic[3], 0x000000u);
    CHECK_EQ(rl_settings_set("picture.monochrome_palette", "original"), RL_SETTING_OK);
    sv_render(&m, pic, SV_LCD_W);
    CHECK_EQ(pic[0], 0x93C29Au);
    CHECK_EQ(pic[3], 0x456967u);
    rl_settings_reset();
}

static sv_panel panel;
static uint8_t screen[SV_LCD_W * SV_LCD_H * 3u];

static void check_screen(uint8_t level)
{
    sv_present_rgb(&m, screen);
    uint32_t rgb = (uint32_t)screen[0] << 16 | (uint32_t)screen[1] << 8 | screen[2];
    CHECK_EQ(rgb, sv_rgb(level));
}

TEST(sv_panel_pairs_the_later_fetch_without_changing_the_raw_picture)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE, 1, 0);
    sv_write(&m, SV_VRAM_BASE, 2, sv_field_clocks(&m));
    sv_catch_up(&m, 2 * sv_field_clocks(&m));
    CHECK_EQ(sv_pixel(&m, 0, 0), 3);
    CHECK_EQ(sv_read(&m, SV_VRAM_BASE, m.now), 2);
    check_screen(2);
    sv_write(&m, SV_VRAM_BASE, 0, m.now);
    sv_catch_up(&m, m.now + sv_field_clocks(&m) + 24);
    check_screen(2);
    CHECK_EQ(sv_pixel(&m, 0, 0), 3);
}

static void stripe(unsigned x, unsigned rows, uint8_t value)
{
    for (unsigned y = 0; y < rows; y++)
        for (unsigned i = 0; i < 4; i++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + (20 + y) * 0x30 + x + i), value, m.now);
}

static uint64_t stripe_picture(void)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, 0x2002, 5, 0);
    sv_write(&m, 0x2003, 2, 0);
    sv_write(&m, SV_VRAM_BASE + 100, 3, 0);
    stripe(4, 12, 0xff);
    run_frame();
    return sv_field_clocks(&m);
}

TEST(sv_panel_shows_a_refill_that_missed_both_fields)
{
    uint64_t field = stripe_picture();
    run_frame();
    stripe(4, 12, 0);
    sv_catch_up(&m, 5 * field + field / 2);
    stripe(4, 12, 0xff);
    sv_catch_up(&m, 6 * field);
    CHECK_EQ(sv_pixel(&m, 11, 18), 0);
    CHECK_EQ(panel.scan[18][11], 0);
    CHECK_EQ(panel.shown[18][11], 3);
    CHECK_EQ(panel.shown[29][26], 3);
}

TEST(sv_panel_keeps_an_earlier_field_only_during_a_matching_refill)
{
    uint64_t field = stripe_picture();
    run_frame();
    sv_catch_up(&m, 5 * field);
    stripe(4, 12, 0);
    sv_catch_up(&m, 5 * field + field / 2);
    stripe(4, 4, 0xff);
    sv_catch_up(&m, 6 * field);
    CHECK_EQ(sv_pixel(&m, 11, 18), 1);
    CHECK_EQ(panel.scan[18][11], 0);
    CHECK_EQ(panel.shown[18][11], 3);
    CHECK_EQ(panel.shown[29][26], 3);
    run_frame();
    CHECK_EQ(panel.shown[18][11], 3);
    CHECK_EQ(panel.shown[29][26], 0);
}

TEST(sv_panel_rejects_a_single_matching_dot_during_motion)
{
    uint64_t field = stripe_picture();
    run_frame();
    sv_catch_up(&m, 5 * field);
    stripe(4, 12, 0);
    sv_catch_up(&m, 5 * field + field / 2);
    sv_write(&m, SV_VRAM_BASE + 20 * 0x30 + 4, 3, m.now);
    sv_catch_up(&m, 6 * field);
    CHECK_EQ(panel.shown[29][26], 0);
}

TEST(sv_panel_rejects_a_refill_beside_displaced_rows)
{
    uint64_t field = stripe_picture();
    run_frame();
    sv_catch_up(&m, 5 * field);
    stripe(4, 12, 0);
    for (unsigned y = 34; y < 46; y++)
        for (unsigned i = 0; i < 4; i++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 0x30 + 4 + i), 0xff, m.now);
    sv_catch_up(&m, 5 * field + field / 2);
    stripe(4, 4, 0xff);
    sv_catch_up(&m, 6 * field);
    CHECK_EQ(panel.shown[29][26], 0);
    CHECK_EQ(panel.shown[32][11], 3);
}

TEST(sv_panel_does_not_cover_motion_or_deletion_between_fields)
{
    uint64_t field = stripe_picture();
    run_frame();
    sv_catch_up(&m, 5 * field);
    stripe(4, 12, 0);
    stripe(12, 12, 0xff);
    sv_catch_up(&m, 5 * field + field / 2);
    stripe(4, 4, 0xff);
    sv_catch_up(&m, 6 * field);
    CHECK_EQ(panel.shown[18][11], 0);
    CHECK_EQ(panel.shown[18][43], 3);
    sv_catch_up(&m, 7 * field);
    stripe(12, 12, 0);
    sv_catch_up(&m, 8 * field);
    CHECK_EQ(panel.shown[18][43], 0);
}

TEST(sv_panel_leaves_an_alternating_band_alone)
{
    uint64_t field = stripe_picture();
    stripe(4, 12, 0);
    sv_catch_up(&m, 3 * field + field / 2);
    stripe(4, 12, 0xff);
    sv_catch_up(&m, 4 * field);
    CHECK_EQ(panel.shown[18][11], 0);
}

static void sweep(uint8_t value, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        sv_write(&m, (uint16_t)(SV_VRAM_BASE + i), value, m.now + 10u);
}

static void first_paint(void)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE + 480, 3, 0);
    sweep(0xff, 400);
    uint64_t field = sv_field_clocks(&m);
    sv_catch_up(&m, 2 * field);
    check_screen(3);
    sv_catch_up(&m, 2 * field + field / 2);
    sweep(0, 80);
    sweep(0, 400);
    sv_catch_up(&m, 4 * field);
    CHECK_EQ(sv_pixel(&m, 0, 0), 1);
    CHECK_EQ(panel.scan[0][0], 0);
    check_screen(3);
    sweep(0x15, 200);
    sv_catch_up(&m, 6 * field);
    CHECK_EQ(sv_pixel(&m, 3, 0), 0);
    CHECK_EQ(panel.shown[0][3], 3);
}

TEST(sv_panel_preserves_first_paint_across_a_sweep_between_fields)
{
    first_paint();
    uint64_t field = sv_field_clocks(&m);
    sweep(0x15, 400);
    sv_catch_up(&m, 8 * field);
    check_screen(1);
    CHECK_EQ(panel.shown[0][3], 0);
}

TEST(sv_panel_releases_an_abandoned_first_paint)
{
    first_paint();
    run_frame();
    check_screen(1);
    CHECK_EQ(panel.shown[0][3], 0);
    CHECK_EQ(panel.shown[6][0], 0);
}

TEST(sv_panel_does_not_extend_first_paint_for_slow_progress)
{
    first_paint();
    uint64_t field = sv_field_clocks(&m);
    sv_write(&m, SV_VRAM_BASE + 200, 1, m.now);
    sv_catch_up(&m, 8 * field);
    check_screen(3);
    sv_write(&m, SV_VRAM_BASE + 201, 1, m.now);
    sv_catch_up(&m, 10 * field);
    check_screen(1);
    CHECK_EQ(panel.shown[6][0], 0);
}

TEST(sv_panel_does_not_hold_a_single_clear_or_a_cut)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE + 480, 3, 0);
    sweep(0xff, 400);
    run_frame();
    sweep(0, 400);
    run_frame();
    check_screen(0);
    first_paint();
    sv_write(&m, 0x2026, 0, m.now);
    run_frame();
    check_screen(0);
}

TEST(sv_panel_does_not_hold_a_local_overlapping_object)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE + 1440, 3, 0);
    for (unsigned pass = 0; pass < 2; pass++) {
        for (unsigned i = 0; i < (pass ? 440u : 400u); i++) {
            unsigned cell = i % 400;
            uint16_t a = (uint16_t)(SV_VRAM_BASE + cell / 20 * 48 + cell % 20);
            sv_write(&m, a, pass ? 0 : 0xff, m.now + 10u);
        }
        if (pass) {
            uint64_t field = sv_field_clocks(&m);
            sv_catch_up(&m, 3 * field + field / 2);
            sv_write(&m, SV_VRAM_BASE + 1440, 3, m.now);
            for (unsigned i = 0; i < 256; i++)
                sv_write(&m, (uint16_t)(SV_VRAM_BASE + 1500 + i), 0, m.now + 10u);
            sv_catch_up(&m, 4 * field);
        } else {
            run_frame();
        }
        check_screen(pass ? 0 : 3);
    }
}

static void repeated_wipe(void)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE + 480, 3, 0);
    sweep(0, 400);
    sweep(0xff, 400);
    sv_catch_up(&m, 2 * sv_field_clocks(&m));
    sweep(0, 400);
    sv_catch_up(&m, 4 * sv_field_clocks(&m));
    CHECK_EQ(sv_pixel(&m, 0, 0), 1);
    CHECK_EQ(sv_read(&m, SV_VRAM_BASE, m.now), 0);
    check_screen(3);
}

TEST(sv_panel_releases_a_wipe_on_rewrite_or_expiry)
{
    repeated_wipe();
    sv_write(&m, SV_VRAM_BASE, 0x55, m.now);
    run_frame();
    check_screen(1);
    repeated_wipe();
    run_frame();
    check_screen(3);
    run_frame();
    run_frame();
    check_screen(0);
}

TEST(sv_panel_drops_held_pixels_at_display_boundaries)
{
    repeated_wipe();
    sv_write(&m, 0x2002, 4, m.now);
    run_frame();
    check_screen(0);
    repeated_wipe();
    sv_write(&m, 0x2003, 1, m.now);
    run_frame();
    check_screen(0);
    repeated_wipe();
    sv_write(&m, 0x2000, 156, m.now);
    run_frame();
    check_screen(0);
    repeated_wipe();
    sv_write(&m, 0x200c, 1, m.now);
    sv_write(&m, 0x200d, 0x80, m.now);
    run_frame();
    check_screen(0);
    repeated_wipe();
    sv_write(&m, 0x2026, 0, m.now);
    run_frame();
    check_screen(0);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, m.now);
    run_frame();
    check_screen(0);
}

TEST(sv_panel_does_not_extend_an_erase_or_trail_a_small_object)
{
    repeated_wipe();
    sv_write(&m, SV_VRAM_BASE, 0, m.now);
    run_frame();
    check_screen(3);
    run_frame();
    sv_write(&m, SV_VRAM_BASE, 0, m.now);
    run_frame();
    check_screen(0);
    repeated_wipe();
    sweep(0xff, 8);
    run_frame();
    check_screen(3);
    sweep(0, 8);
    run_frame();
    check_screen(0);
}

TEST(sv_panel_discards_a_blank_or_scene_cut)
{
    repeated_wipe();
    sv_write(&m, SV_VRAM_BASE + 480, 0, m.now);
    run_frame();
    check_screen(0);
    repeated_wipe();
    for (unsigned i = 512; i < 4608; i++)
        sv_write(&m, (uint16_t)(SV_VRAM_BASE + i), 0x55, m.now + 6u);
    sv_catch_up(&m, 6 * sv_field_clocks(&m));
    check_screen(0);
}

TEST(sv_panel_ignores_sparse_art_inside_a_broad_clear)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE + 480, 3, 0);
    sweep(0, 400);
    sweep(0xff, 64);
    sv_catch_up(&m, 2 * sv_field_clocks(&m));
    check_screen(3);
    sweep(0, 400);
    sv_catch_up(&m, 4 * sv_field_clocks(&m));
    check_screen(0);
}

TEST(sv_panel_repeated_zeros_cannot_pin_a_missing_object)
{
    repeated_wipe();
    for (unsigned i = 0; i < 4; i++) {
        sweep(0, 400);
        sv_catch_up(&m, (6 + 2 * i) * sv_field_clocks(&m));
    }
    check_screen(0);
}

static void clear_view(unsigned clocks)
{
    for (unsigned y = 8; y < 96; y++)
        for (unsigned x = 0; x < 40; x++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), 0, m.now + clocks);
}

static void draw_view(unsigned column)
{
    for (unsigned y = 32; y < 96; y++) {
        for (unsigned x = 0; x < 3; x++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), 0x55, m.now + 20);
        sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + column), 0xff, m.now + 20);
    }
}

static void instruments(uint8_t digit)
{
    for (unsigned y = 112; y < 120; y++)
        for (unsigned x = 0; x < 40; x++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), x == 20 ? digit : 0xaa, m.now + 40);
}

static void learned_view(unsigned clocks)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    instruments(0x55);
    run_frame();
    clear_view(clocks);
    draw_view(12);
    instruments(0);
    instruments(0x55);
    sv_catch_up(&m, 6 * sv_field_clocks(&m));
    CHECK_EQ(panel.shown[80][48], 3);
}

TEST(sv_panel_covers_a_sparse_view_across_the_burst_window)
{
    learned_view(15);
    clear_view(15);
    sv_catch_up(&m, 8 * sv_field_clocks(&m));
    CHECK_EQ(panel.scan[80][0], 0);
    CHECK_EQ(sv_read(&m, SV_VRAM_BASE + 80 * 48, m.now), 0);
    CHECK_EQ(panel.shown[80][0], 1);
    run_frame();
    run_frame();
    run_frame();
    CHECK_EQ(panel.shown[80][0], 0);
}

TEST(sv_panel_releases_a_repainted_view_without_a_trail)
{
    learned_view(8);
    clear_view(8);
    sv_catch_up(&m, 8 * sv_field_clocks(&m));
    CHECK_EQ(panel.shown[80][48], 3);
    draw_view(24);
    run_frame();
    CHECK_EQ(panel.shown[80][48], 0);
    CHECK_EQ(panel.shown[80][96], 3);
}

TEST(sv_panel_publishes_a_different_scene_in_the_same_view)
{
    learned_view(8);
    clear_view(8);
    sv_catch_up(&m, 8 * sv_field_clocks(&m) - 7200);
    for (unsigned y = 8; y < 96; y++)
        for (unsigned x = 0; x < 40; x++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), x < 2 ? 0xaa : 0, m.now + 2);
    sv_catch_up(&m, 8 * sv_field_clocks(&m));
    CHECK_EQ(panel.shown[80][0], 2);
    CHECK_EQ(panel.shown[80][48], 0);
}

TEST(sv_panel_covers_short_gaps_in_a_recurring_background_copy)
{
    learned_view(15);
    clear_view(15);
    draw_view(12);
    sv_catch_up(&m, 8 * sv_field_clocks(&m));
    instruments(0);
    sv_catch_up(&m, 10 * sv_field_clocks(&m));
    CHECK_EQ(panel.scan[112][80], 0);
    CHECK_EQ(panel.shown[112][80], 1);
    instruments(0xff);
    run_frame();
    CHECK_EQ(panel.shown[112][80], 3);
}

TEST(sv_panel_keeps_the_original_view_during_a_partial_edge_repaint)
{
    learned_view(15);
    clear_view(15);
    sv_write(&m, SV_VRAM_BASE + 96 * 48 + 2, 1, m.now);
    sv_write(&m, SV_VRAM_BASE + 80 * 48, 0, m.now + 1);
    sv_write(&m, SV_VRAM_BASE + 80 * 48 + 1, 0, m.now + 2);
    sv_catch_up(&m, 8 * sv_field_clocks(&m));
    CHECK_EQ(panel.shown[80][0], 1);
    CHECK_EQ(panel.shown[80][4], 1);
}

TEST(sv_panel_does_not_return_to_an_older_burst_after_a_raster)
{
    learned_view(15);
    for (unsigned pass = 0; pass < 2; pass++) {
        uint64_t start = m.now;
        clear_view(15);
        for (unsigned y = 80; y < 96; y++)
            for (unsigned x = 0; x < 32; x++)
                sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), 0xff, m.now + 10);
        if (!pass)
            sv_catch_up(&m, start + 8 * sv_field_clocks(&m));
    }
    uint64_t cycle = 2 * sv_field_clocks(&m);
    sv_catch_up(&m, 9 * cycle - 36000);
    clear_view(15);
    draw_view(20);
    sv_catch_up(&m, 11 * cycle);
    CHECK_EQ(panel.shown[90][48], 0);
    sv_catch_up(&m, 12 * cycle);
    CHECK_EQ(panel.shown[90][48], 0);
}

TEST(sv_panel_keeps_a_view_when_the_terrain_crosses_its_edge)
{
    learned_view(15);
    clear_view(15);
    for (unsigned y = 94; y <= 96; y++)
        for (unsigned x = 0; x < 40; x++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), 0x55, m.now + 100);
    sv_catch_up(&m, 8 * sv_field_clocks(&m));
    CHECK_EQ(panel.shown[80][48], 3);
    draw_view(24);
    instruments(0x55);
    run_frame();
    CHECK_EQ(panel.shown[80][48], 0);
    CHECK_EQ(panel.shown[80][96], 3);
}

static void scatter(uint8_t value, unsigned column)
{
    for (unsigned y = 16; y < 144; y++)
        sv_write(&m, (uint16_t)(SV_VRAM_BASE + 48 * y + column), value, m.now + 20);
}

TEST(sv_panel_does_not_lose_a_scattered_repaint_between_scans)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE, 1, 0);
    scatter(0xff, 8);
    run_frame();
    scatter(0, 8);
    scatter(0xff, 10);
    uint64_t field = sv_field_clocks(&m);
    sv_catch_up(&m, 4 * field);
    scatter(0, 10);
    sv_catch_up(&m, 6 * field);
    CHECK_EQ(panel.scan[140][40], 0);
    CHECK_EQ(panel.shown[140][40], 3);
    scatter(0xff, 12);
    sv_catch_up(&m, 8 * field);
    CHECK_EQ(panel.shown[140][40], 0);
    CHECK_EQ(panel.shown[140][48], 3);
    sv_catch_up(&m, 9 * field);
    scatter(0, 12);
    sv_catch_up(&m, 10 * field);
    CHECK_EQ(panel.shown[140][48], 3);
    run_frame();
    run_frame();
    CHECK_EQ(panel.shown[140][48], 0);
}

TEST(sv_panel_does_not_switch_policy_midway_through_a_scattered_animation)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE, 1, 0);
    scatter(0xff, 8);
    run_frame();
    scatter(0, 8);
    scatter(0xff, 10);
    run_frame();
    scatter(0, 10);
    scatter(0xff, 8);
    run_frame();
    for (unsigned y = 0; y < 96; y++)
        for (unsigned x = 20; x < 30; x++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + 48 * y + x), 0x55, m.now + 5);
    scatter(0, 8);
    run_frame();
    CHECK_EQ(panel.shown[140][32], 3);
}

TEST(sv_panel_does_not_learn_scattered_motion_from_an_expanding_scene)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE, 1, 0);
    scatter(0xff, 8);
    run_frame();
    scatter(0, 8);
    scatter(0xff, 10);
    scatter(0xff, 12);
    run_frame();
    scatter(0, 10);
    run_frame();
    CHECK_EQ(panel.shown[140][40], 0);
    CHECK_EQ(panel.shown[140][48], 3);
}

TEST(sv_panel_does_not_stabilize_a_single_scattered_text_band)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE + 64 * 48, 1, 0);
    for (unsigned step = 0; step < 4; step++) {
        for (unsigned y = 64; y < 80; y++)
            for (unsigned x = 8; x < 12; x++)
                sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), step % 2 ? 0 : 0x55, m.now + 20);
        run_frame();
    }
    CHECK_EQ(panel.shown[70][32], 0);
}

TEST(sv_panel_does_not_freeze_a_dense_background_for_one_erased_column)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    for (unsigned y = 0; y < 160; y++)
        for (unsigned x = 20; x < 36; x++)
            sv_write(&m, (uint16_t)(SV_VRAM_BASE + 48 * y + x), 0x55, m.now + 5);
    scatter(0xff, 8);
    run_frame();
    scatter(0, 8);
    scatter(0xff, 10);
    run_frame();
    scatter(0, 10);
    sv_write(&m, SV_VRAM_BASE + 24, 0xaa, m.now + 5);
    run_frame();
    CHECK_EQ(panel.shown[0][96], 2);
    CHECK_EQ(panel.shown[140][40], 0);
}

TEST(sv_panel_recognizes_repeated_short_rows_during_a_long_repaint)
{
    boot(2);
    sv_attach_panel(&m, &panel);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_write(&m, SV_VRAM_BASE, 1, 0);
    for (unsigned step = 0; step < 4; step++) {
        for (unsigned y = 84; y < 144; y++)
            for (unsigned x = 0; x < 4; x++)
                sv_write(&m, (uint16_t)(SV_VRAM_BASE + y * 48 + x), step % 2 ? 0 : 0x55, m.now + 20);
        run_frame();
    }
    CHECK_EQ(panel.shown[140][0], 1);
    CHECK_EQ(panel.scan[140][0], 0);
}

TEST(sv_scroll_moves_the_picture)
{
    boot(2);
    plot(10, 20, 3, 0x30);
    sv_write(&m, 0x2003, 5, 0);
    sv_write(&m, 0x2002, 4 + 2, 0);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 10 - 6, 20 - 5), 3);
    CHECK_EQ(sv_pixel(&m, 10, 20), 0);
    boot(2);
    plot(0, 0, 3, 0x30);
    sv_write(&m, 0x2003, 0xAA, 0);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 0, 0), 3);
    boot(2);
    plot(0, 1, 2, 0x30);
    sv_write(&m, 0x2003, 0xA9, 0);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 0, 2), 2);
}

TEST(sv_display_off_blanks_and_wide_lines_step_0x70)
{
    boot(2);
    plot(0, 0, 3, 0x30);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 0, 0), 0);
    boot(2);
    plot(0, 1, 3, 0x70);
    sv_write(&m, 0x2000, 0xC4, 0);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 0, 1), 3);
}

#define FRAME 78720u
#define LINE 246u

TEST(sv_render_keeps_the_completed_pair_while_the_next_field_scans)
{
    static uint32_t pic[SV_LCD_W * SV_LCD_H];
    boot(2);
    plot(0, 0, 3, 0x30);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_catch_up(&m, FRAME);
    sv_write(&m, SV_VRAM_BASE, 0, FRAME);
    sv_catch_up(&m, FRAME + LINE);
    CHECK_EQ(m.lcd.plane[0][0][0], 0);
    sv_render(&m, pic, SV_LCD_W);
    CHECK_EQ(pic[0], sv_rgb(3));
    sv_catch_up(&m, 2u * FRAME);
    sv_render(&m, pic, SV_LCD_W);
    CHECK_EQ(pic[0], sv_rgb(0));
}

TEST(sv_lcd_enable_waits_for_the_frame_and_writes_blank_it)
{
    boot(2);
    plot(0, 0, 3, 0x30);
    plot(0, 159, 3, 0x30);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 1000);
    sv_catch_up(&m, FRAME);
    CHECK_EQ(sv_pixel(&m, 0, 0), 0);
    CHECK_EQ(m.lcd.frames, 1u);
    sv_catch_up(&m, 2u * FRAME);
    CHECK_EQ(sv_pixel(&m, 0, 0), 3);
    CHECK_EQ(sv_pixel(&m, 0, 159), 3);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 2u * FRAME + 10u);
    sv_catch_up(&m, 3u * FRAME);
    CHECK_EQ(m.lcd.frames, 3u);
    CHECK_EQ(sv_pixel(&m, 0, 0), 1);
    CHECK_EQ(sv_pixel(&m, 0, 159), 0);
    sv_catch_up(&m, 4u * FRAME);
    CHECK_EQ(sv_pixel(&m, 0, 0), 3);
    CHECK_EQ(sv_pixel(&m, 0, 159), 3);
}

TEST(sv_lcd_scroll_takes_effect_per_field_and_line)
{
    boot(2);
    mem[SV_VRAM_BASE + 150u * 0x30u] = 0x0C;
    mem[SV_VRAM_BASE + 100u * 0x30u] = 0x0C;
    mem[SV_VRAM_BASE + 101u * 0x30u] = 0x0C;
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    sv_catch_up(&m, FRAME);
    sv_write(&m, 0x2002, 1, FRAME + 100u * LINE + 50u);
    sv_write(&m, 0x2002, 5, FRAME + 120u * LINE);
    sv_catch_up(&m, 2u * FRAME);
    CHECK_EQ(m.lcd.plane[0][100][1], 1);
    CHECK_EQ(m.lcd.plane[0][101][0], 1);
    CHECK_EQ(m.lcd.plane[0][150][0], 1);
    CHECK_EQ(m.lcd.plane[1][150][0], 0);
}

TEST(sv_lcd_quirk_line_jumps_past_0x1fe0)
{
    boot(2);
    mem[SV_VRAM_BASE + 0x0020u] = 0x03;
    mem[SV_VRAM_BASE + 0x0028u] = 0xC0;
    sv_write(&m, 0x2003, 0xA9, 0);
    sv_write(&m, 0x2002, 0x23, 0);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 157, 0), 3);
    CHECK_EQ(sv_pixel(&m, 0, 1), 3);
}

static void dma(uint16_t cbus, uint16_t vbus, uint8_t len)
{
    sv_write(&m, 0x2008, (uint8_t)cbus, m.now);
    sv_write(&m, 0x2009, (uint8_t)(cbus >> 8), m.now);
    sv_write(&m, 0x200A, (uint8_t)vbus, m.now);
    sv_write(&m, 0x200B, (uint8_t)(vbus >> 8), m.now);
    sv_write(&m, 0x200C, len, m.now);
}

TEST(sv_lcd_dma_direction_wrap_and_speed)
{
    boot(2);
    for (int i = 0; i < 64; i++)
        mem[0x0100 + i] = (uint8_t)(i + 1);
    dma(0x0100, 0x4000, 2);
    CHECK_EQ(sv_write(&m, 0x200D, 0x80, 0), 32u);
    CHECK_EQ(mem[0x4000], 1);
    CHECK_EQ(mem[0x401F], 32);
    CHECK_EQ(mem[0x4020], 0);
    CHECK_EQ(sv_write(&m, 0x200D, 0x80, 100), 4096u);
    CHECK_EQ(mem[0x4020], 33);
    CHECK_EQ(m.dma_faults, 0u);
    dma(0xC000, 0x1FF8, 1);
    sv_write(&m, 0x200D, 0x80, 5000);
    CHECK_EQ(mem[0x5FF8], mem[0xC000]);
    CHECK_EQ(mem[0x4000], mem[0xC008]);
    for (int i = 0; i < 16; i++)
        mem[0x4010 + i] = (uint8_t)(0xA0 + i);
    dma(0x0300, 0x0010, 1);
    sv_write(&m, 0x200D, 0x80, 6000);
    CHECK_EQ(mem[0x0300], 0xA0);
    CHECK_EQ(mem[0x030F], 0xAF);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 7000);
    sv_catch_up(&m, FRAME);
    dma(0x0100, 0x4000, 1);
    CHECK_EQ(sv_write(&m, 0x200D, 0x80, FRAME + 6u), 20u);
    dma(0x0100, 0x4000, 1);
    CHECK_EQ(sv_write(&m, 0x200D, 0x80, FRAME + 601u), 19u);
    dma(0x0100, 0x4000, 0);
    CHECK_EQ(sv_write(&m, 0x200D, 0x80, FRAME + 1201u), 4915u);
}

TEST(sv_timer_counts_prescaler_edges)
{
    boot(2);
    sv_write(&m, 0x2026, SV_SYS_IRQ, 100);
    sv_write(&m, 0x2023, 3, 1000);
    CHECK_EQ(sv_next_event(&m, 1000), 1792u);
    CHECK_EQ(sv_read(&m, 0x2023, 1151), 3);
    CHECK_EQ(sv_read(&m, 0x2023, 1152), 2);
    sv_catch_up(&m, 1791);
    CHECK(!sv_irq(&m));
    CHECK_EQ(sv_read(&m, 0x2023, 1664), 0);
    sv_catch_up(&m, 1792);
    CHECK(sv_irq(&m));
    CHECK_EQ(sv_read(&m, 0x2027, 1800), SV_IRQ_TIMER);
    sv_write(&m, 0x2024, 0, 1810);
    CHECK(!sv_irq(&m));
    sv_catch_up(&m, 1900);
    CHECK(!sv_irq(&m));
    sv_write(&m, 0x2023, 0, 2000);
    CHECK(!sv_irq(&m));
    CHECK_EQ(sv_next_event(&m, 2000), 2048u);
    sv_catch_up(&m, 2048);
    CHECK(sv_irq(&m));
    (void)sv_read(&m, 0x2024, 2050);
    sv_write(&m, 0x2023, 0, 2100);
    CHECK(sv_irq(&m));
    (void)sv_read(&m, 0x2024, 2101);
    sv_write(&m, 0x2026, SV_SYS_IRQ | SV_SYS_SLOW_TIMER, 20000);
    sv_write(&m, 0x2023, 2, 20000);
    CHECK_EQ(sv_next_event(&m, 20000), 49152u);
    sv_catch_up(&m, 49151);
    CHECK(!sv_irq(&m));
    sv_catch_up(&m, 49152);
    CHECK(sv_irq(&m));
    (void)sv_read(&m, 0x2024, 49153);
    sv_write(&m, 0x2026, SV_SYS_IRQ, 65536u + 8192u);
    sv_write(&m, 0x2023, 5, 65536u + 8192u);
    sv_write(&m, 0x2026, SV_SYS_IRQ | SV_SYS_SLOW_TIMER, 65536u + 8193u);
    CHECK_EQ(sv_read(&m, 0x2023, 65536u + 8194u), 4);
    sv_write(&m, 0x2026, 0, 200000);
    sv_write(&m, 0x2023, 0, 200000);
    CHECK(!sv_irq(&m));
    CHECK_EQ(sv_read(&m, 0x2027, 200001), SV_IRQ_TIMER);
}

TEST(sv_irq_masks_are_separate_and_flags_ignore_them)
{
    boot(2);
    mem[0x0100] = 0xFF;
    sv_write(&m, 0x2018, 0x00, 0);
    sv_write(&m, 0x2019, 0x01, 0);
    sv_write(&m, 0x201A, 1, 0);
    sv_write(&m, 0x201B, 0x08, 0);
    sv_write(&m, 0x2026, SV_SYS_IRQ, 0);
    sv_write(&m, 0x201C, 0x80, 0);
    uint8_t l, r;
    sv_sound_level(&m.snd, 256, &l, &r);
    CHECK_EQ(l, 15);
    sv_catch_up(&m, 33u * 256u);
    CHECK_EQ(sv_read(&m, 0x2027, 33u * 256u), SV_IRQ_DMA);
    CHECK(!sv_irq(&m));
    sv_write(&m, 0x2026, SV_SYS_ADMA_IRQ, 9000);
    CHECK(sv_irq(&m));
    sv_write(&m, 0x2025, 0, 9001);
    CHECK(!sv_irq(&m));
    CHECK_EQ(sv_read(&m, 0x2027, 9002), 0);
    mem[0x4000] = 0xFF;
    sv_write(&m, 0x2018, 0x00, 10000);
    sv_write(&m, 0x2019, 0x40, 10000);
    sv_write(&m, 0x201C, 0x80, 10000);
    sv_sound_level(&m.snd, 10256, &l, &r);
    CHECK_EQ(l, 0);
}
TEST(sv_nmi_every_65536_with_enable)
{
    boot(2);
    sv_catch_up(&m, 3u * 65536u);
    CHECK(!m.nmi);
    sv_write(&m, 0x2026, SV_SYS_NMI, 3u * 65536u + 5u);
    CHECK_EQ(sv_next_event(&m, m.now), 4u * 65536u);
    sv_catch_up(&m, 4u * 65536u - 1u);
    CHECK(!m.nmi);
    sv_catch_up(&m, 4u * 65536u);
    CHECK(m.nmi);
    CHECK_EQ(m.nmi_cycle, 4u * 65536u);
    m.nmi = false;
    sv_catch_up(&m, 10u * 65536u + 1u);
    CHECK(m.nmi);
    CHECK_EQ(m.nmi_cycle, 5u * 65536u);
    printf("    NMI %.4f Hz\n", 4e6 / 65536.0);
}

TEST(sv_joypad_bits_active_low)
{
    boot(2);
    CHECK_EQ(sv_read(&m, 0x2020, 0), 0xFF);
    sv_set_pad(&m, SV_PAD_START | SV_PAD_LEFT);
    CHECK_EQ(sv_read(&m, 0x2020, 1), (uint8_t)~(0x80u | 0x02u));
    sv_set_pad(&m, SV_PAD_A | SV_PAD_B | SV_PAD_UP | SV_PAD_DOWN | SV_PAD_RIGHT | SV_PAD_SELECT);
    CHECK_EQ(sv_read(&m, 0x2020, 2), 0x82);
}

TEST(sv_link_port_data_2021_direction_2022)
{
    boot(2);
    (void)sv_read(&m, 0x2020, 0);
    CHECK_EQ(sv_read(&m, 0x2021, 1), 0xFF);
    sv_write(&m, 0x2022, 0x0C, 2);
    sv_write(&m, 0x2021, 0x01, 3);
    mem[0x10] = 0x50;
    (void)sv_read(&m, 0x0010, 4);
    CHECK_EQ(sv_read(&m, 0x2021, 5), 0x5D);
    sv_write(&m, 0x2022, 0x0F, 6);
    (void)sv_read(&m, 0x0010, 7);
    CHECK_EQ(sv_read(&m, 0x2021, 8), 0x5F);
}
