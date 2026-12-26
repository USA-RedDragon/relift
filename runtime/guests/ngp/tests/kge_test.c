/**
 * @file kge_test.c
 * @brief The K1GE and K2GE: registers and memories, raster timing and the
 * interrupt lines, tile planes and priority, sprites with chaining and flips,
 * the window and background, the mono and 12-bit palettes, the compatibility
 * mode and save states.
 */
#include "kge.h"
#include "runner.h"

#define LINE 515u
#define FRAME (LINE * 199u)

static ngp_kge dev;
static unsigned ti0_edges;
static unsigned int4_edges;
static unsigned frames;
static bool ti0_level;
static bool int4_level;
static uint64_t last_ti0;
static uint64_t last_int4;

static void on_line(void *user, ngp_kge_line_id line, bool level, uint64_t time)
{
    (void)user;
    if (line == NGP_KGE_TI0) {
        ti0_edges++;
        ti0_level = level;
        last_ti0 = time;
    } else if (line == NGP_KGE_INT4) {
        int4_edges++;
        int4_level = level;
        last_int4 = time;
    } else {
        frames++;
    }
}

static void boot(ngp_kge_model model)
{
    ti0_edges = 0;
    int4_edges = 0;
    frames = 0;
    ti0_level = true;
    int4_level = true;
    ngp_kge_reset(&dev, model, on_line, NULL);
    ngp_kge_write(&dev, 0, 0x8004, 160, true);
    ngp_kge_write(&dev, 0, 0x8005, 152, true);
}

static uint64_t now(void)
{
    return dev.s.next ? dev.s.next - 1 : 0;
}

static void w(uint32_t address, uint8_t data)
{
    ngp_kge_write(&dev, now(), address, data, true);
}

static uint8_t r(uint32_t address)
{
    return ngp_kge_read(&dev, now(), address);
}

static void solid_tile(unsigned character, unsigned index)
{
    unsigned value = index | index << 2 | index << 4 | index << 6;
    for (unsigned row = 0; row < 8; row++) {
        w(0xA000 + character * 16 + row * 2, (uint8_t)value);
        w(0xA000 + character * 16 + row * 2 + 1, (uint8_t)value);
    }
}

static void render_frame(void)
{
    ngp_kge_catch_up(&dev, dev.s.next + 2 * FRAME);
}

TEST(reset_matches_the_ares_defaults)
{
    boot(NGP_KGE_K2);
    CHECK_EQ(r(0x8006), 0xC6);
    CHECK_EQ(r(0x8000), 0xC0);
    CHECK_EQ(r(0x8009), 0);
    CHECK_EQ(r(0x8400), 0x07);
    CHECK_EQ(r(0x8402), 0x80);
    CHECK_EQ(r(0x87FE), 0x3F);
    CHECK_EQ(ngp_kge_next(&dev), 0);
}

TEST(a_line_is_515_clocks_and_a_frame_199_lines)
{
    boot(NGP_KGE_K2);
    ngp_kge_catch_up(&dev, LINE - 1);
    CHECK_EQ(ngp_kge_read(&dev, LINE - 1, 0x8009), 0);
    CHECK_EQ(ngp_kge_read(&dev, LINE, 0x8009), 0);
    CHECK_EQ(ngp_kge_read(&dev, LINE + 1, 0x8009), 1);
    ngp_kge_catch_up(&dev, FRAME - 1);
    CHECK_EQ(ngp_kge_read(&dev, FRAME - 1, 0x8009), 198);
    CHECK_EQ(ngp_kge_read(&dev, FRAME, 0x8009), 198);
    CHECK_EQ(ngp_kge_read(&dev, FRAME + 1, 0x8009), 0);
}

TEST(the_h_counter_advances_three_clocks_per_pixel)
{
    boot(NGP_KGE_K2);
    CHECK_EQ(ngp_kge_read(&dev, 1, 0x8008), 0);
    CHECK_EQ(ngp_kge_read(&dev, 4, 0x8008), 1);
    CHECK_EQ(ngp_kge_read(&dev, 100, 0x8008), 25);
    CHECK_EQ(ngp_kge_read(&dev, 490, 0x8008), 120);
}

TEST(hblank_asserts_after_the_last_pixel_of_lines_0_to_150)
{
    boot(NGP_KGE_K2);
    ngp_kge_catch_up(&dev, 479);
    CHECK_EQ(ti0_edges, 0);
    ngp_kge_catch_up(&dev, 480);
    CHECK_EQ(ti0_edges, 0);
    ngp_kge_catch_up(&dev, 481);
    CHECK_EQ(ti0_edges, 1);
    CHECK(!ti0_level);
    CHECK_EQ(last_ti0, 480);
    ngp_kge_catch_up(&dev, LINE + 1);
    CHECK(ti0_level);
    CHECK_EQ(last_ti0, LINE);
}

TEST(hblank_follows_its_enable_bit)
{
    boot(NGP_KGE_K2);
    w(0x8000, 0x80);
    ngp_kge_catch_up(&dev, 481);
    CHECK(ti0_level);
    CHECK(ti0_edges >= 1);
}

TEST(vblank_asserts_at_line_152_and_frames_complete)
{
    boot(NGP_KGE_K2);
    ngp_kge_catch_up(&dev, LINE * 152 - 1);
    CHECK_EQ(int4_edges, 0);
    CHECK_EQ(frames, 0);
    ngp_kge_catch_up(&dev, LINE * 152 + 1);
    CHECK_EQ(int4_edges, 1);
    CHECK(!int4_level);
    CHECK_EQ(frames, 1);
    CHECK_EQ(r(0x8010) & 0x40, 0x40);
    ngp_kge_catch_up(&dev, FRAME + 1);
    CHECK(int4_level);
    CHECK_EQ(r(0x8010) & 0x40, 0);
    CHECK_EQ(last_int4, FRAME);
}

TEST(vlines_cannot_go_below_the_screen_height)
{
    boot(NGP_KGE_K2);
    w(0x8006, 100);
    CHECK_EQ(r(0x8006), 152);
    w(0x8006, 0xFF);
    CHECK_EQ(r(0x8006), 0xFF);
}

TEST(the_reset_register_restores_the_io_defaults)
{
    boot(NGP_KGE_K2);
    w(0x8006, 0xFF);
    w(0x8000, 0);
    w(0x87E0, 0x51);
    CHECK_EQ(r(0x8006), 0xFF);
    w(0x87E0, 0x52);
    CHECK_EQ(r(0x8006), 0xC6);
    CHECK_EQ(r(0x8000), 0xC0);
}

TEST(a_k1_chip_has_no_color_registers)
{
    boot(NGP_KGE_K1);
    w(0x8200, 0x12);
    CHECK_EQ(r(0x8200), 0);
    w(0x8118, 0x07);
    CHECK_EQ(r(0x8118), 0);
    w(0x8C00, 5);
    CHECK_EQ(r(0x8C00), 0);
    w(0x87E2, 0x80);
    CHECK_EQ(r(0x87E2), 0);
}

TEST(color_ram_is_twelve_bits_per_entry)
{
    boot(NGP_KGE_K2);
    w(0x8200, 0xCD);
    w(0x8201, 0xFB);
    CHECK_EQ(r(0x8200), 0xCD);
    CHECK_EQ(r(0x8201), 0x0B);
    CHECK_EQ(dev.s.colors[0], 0xBCD);
}

TEST(character_ram_packs_four_pixels_per_byte)
{
    boot(NGP_KGE_K2);
    w(0xA010, 0x1B);
    w(0xA011, 0xE4);
    CHECK_EQ(dev.s.characters[1][0][7], 3);
    CHECK_EQ(dev.s.characters[1][0][6], 2);
    CHECK_EQ(dev.s.characters[1][0][5], 1);
    CHECK_EQ(dev.s.characters[1][0][4], 0);
    CHECK_EQ(dev.s.characters[1][0][3], 0);
    CHECK_EQ(dev.s.characters[1][0][0], 3);
    CHECK_EQ(r(0xA010), 0x1B);
    CHECK_EQ(r(0xA011), 0xE4);
}

TEST(object_and_attribute_memories_round_trip)
{
    boot(NGP_KGE_K2);
    w(0x8804, 0xAB);
    w(0x8805, 0xFF);
    w(0x8806, 0x12);
    w(0x8807, 0x34);
    CHECK_EQ(r(0x8804), 0xAB);
    CHECK_EQ(r(0x8805), 0xFF);
    CHECK_EQ(r(0x8806), 0x12);
    CHECK_EQ(r(0x8807), 0x34);
    w(0x9002, 0x55);
    w(0x9003, 0xFF);
    CHECK_EQ(r(0x9002), 0x55);
    CHECK_EQ(r(0x9003), 0xFF);
    w(0x8C01, 0xFA);
    CHECK_EQ(r(0x8C01), 0x0A);
}

TEST(the_mono_palette_ignores_writes_to_index_zero)
{
    boot(NGP_KGE_K1);
    w(0x8100, 7);
    w(0x8101, 5);
    w(0x8109, 3);
    CHECK_EQ(r(0x8100), 0);
    CHECK_EQ(r(0x8101), 5);
    CHECK_EQ(r(0x8109), 3);
}

TEST(a_k2_plane_one_tile_uses_its_tile_code_palette)
{
    boot(NGP_KGE_K2);
    solid_tile(1, 2);
    w(0x9000, 1);
    w(0x9001, 3 << 1);
    w(0x8200 + (0x40 + 3 * 4 + 2) * 2, 0x34);
    w(0x8201 + (0x40 + 3 * 4 + 2) * 2, 0x02);
    render_frame();
    CHECK_EQ(dev.fb[0], 0x234);
    CHECK_EQ(dev.fb[7], 0x234);
    CHECK_EQ(dev.fb[8], 0x000);
}

TEST(plane_priority_swaps_the_planes)
{
    boot(NGP_KGE_K2);
    solid_tile(1, 1);
    solid_tile(2, 1);
    w(0x9000, 1);
    w(0x9800, 2);
    w(0x8200 + (0x40 + 1) * 2, 0x11);
    w(0x8200 + (0x80 + 1) * 2, 0x22);
    render_frame();
    CHECK_EQ(dev.fb[0], 0x011);
    w(0x8030, 0x80);
    render_frame();
    CHECK_EQ(dev.fb[0], 0x022);
}

TEST(scroll_wraps_the_planes_on_a_256_pixel_map)
{
    boot(NGP_KGE_K2);
    solid_tile(1, 1);
    w(0x9000 + 2 * 31, 1);
    w(0x8200 + (0x40 + 1) * 2, 0x77);
    w(0x8032, 248);
    render_frame();
    CHECK_EQ(dev.fb[0], 0x077);
    CHECK_EQ(dev.fb[8], 0x000);
}

TEST(flips_mirror_a_tile_in_both_axes)
{
    boot(NGP_KGE_K2);
    w(0xA000 + 16, 0x40);
    w(0xA000 + 16 + 1, 0x00);
    w(0x9000, 1);
    w(0x9001, 0x80);
    w(0x8200 + (0x40 + 1) * 2, 0x55);
    render_frame();
    CHECK_EQ(dev.fb[3], 0x055);
    CHECK_EQ(dev.fb[7], 0x000);
}

TEST(a_sprite_draws_on_its_lines_and_hides_at_priority_zero)
{
    boot(NGP_KGE_K2);
    solid_tile(3, 1);
    w(0x8800, 3);
    w(0x8801, 0x08);
    w(0x8802, 20);
    w(0x8803, 10);
    w(0x8C00, 4);
    w(0x8200 + (4 * 4 + 1) * 2, 0xAA);
    w(0x8201 + (4 * 4 + 1) * 2, 0x00);
    render_frame();
    CHECK_EQ(dev.fb[10 * 160 + 20], 0x0AA);
    CHECK_EQ(dev.fb[17 * 160 + 27], 0x0AA);
    CHECK_EQ(dev.fb[18 * 160 + 20], 0x000);
    CHECK_EQ(dev.fb[9 * 160 + 20], 0x000);
    w(0x8801, 0x00);
    render_frame();
    CHECK_EQ(dev.fb[10 * 160 + 20], 0x000);
}

TEST(chained_sprites_add_the_previous_position)
{
    boot(NGP_KGE_K2);
    solid_tile(3, 1);
    w(0x8800, 3);
    w(0x8801, 0x08);
    w(0x8802, 20);
    w(0x8803, 10);
    w(0x8804, 3);
    w(0x8805, 0x08 | 0x04 | 0x02);
    w(0x8806, 8);
    w(0x8807, 8);
    w(0x8200 + 1 * 2, 0x99);
    render_frame();
    CHECK_EQ(dev.fb[10 * 160 + 20], 0x099);
    CHECK_EQ(dev.fb[18 * 160 + 28], 0x099);
    CHECK_EQ(dev.fb[10 * 160 + 28], 0x000);
}

TEST(sprite_scroll_offsets_every_sprite)
{
    boot(NGP_KGE_K2);
    solid_tile(3, 1);
    w(0x8800, 3);
    w(0x8801, 0x08);
    w(0x8802, 20);
    w(0x8803, 10);
    w(0x8020, 5);
    w(0x8021, 6);
    w(0x8200 + 1 * 2, 0x31);
    render_frame();
    CHECK_EQ(dev.fb[16 * 160 + 25], 0x031);
    CHECK_EQ(dev.fb[16 * 160 + 24], 0x000);
    CHECK_EQ(dev.fb[15 * 160 + 25], 0x000);
}

TEST(the_window_draws_its_color_outside_the_rectangle)
{
    boot(NGP_KGE_K2);
    w(0x8002, 10);
    w(0x8003, 20);
    w(0x8004, 30);
    w(0x8005, 40);
    w(0x8012, 3);
    w(0x8200 + (0xF8 + 3) * 2, 0xEF);
    w(0x8201 + (0xF8 + 3) * 2, 0x0E);
    render_frame();
    CHECK_EQ(dev.fb[0], 0xEEF);
    CHECK_EQ(dev.fb[20 * 160 + 10], 0x000);
    CHECK_EQ(dev.fb[59 * 160 + 39], 0x000);
    CHECK_EQ(dev.fb[60 * 160 + 39], 0xEEF);
    CHECK_EQ(dev.fb[20 * 160 + 40], 0xEEF);
}

TEST(the_background_color_shows_when_mode_bit_zero_is_clear)
{
    boot(NGP_KGE_K2);
    w(0x8118, 0x05);
    w(0x8200 + (0xF0 + 5) * 2, 0x21);
    w(0x8201 + (0xF0 + 5) * 2, 0x03);
    render_frame();
    CHECK_EQ(dev.fb[0], 0x321);
    w(0x8118, 0x45);
    render_frame();
    CHECK_EQ(dev.fb[0], 0x000);
}

TEST(a_write_at_the_clock_of_a_pixel_reaches_that_pixel)
{
    boot(NGP_KGE_K2);
    w(0x8118, 0x05);
    w(0x8200 + (0xF0 + 5) * 2, 0x21);
    w(0x8201 + (0xF0 + 5) * 2, 0x03);
    uint64_t at = 2 * LINE + 3 * 64;
    ngp_kge_write(&dev, at, 0x8200 + (0xF0 + 5) * 2, 0x56, true);
    ngp_kge_write(&dev, at, 0x8201 + (0xF0 + 5) * 2, 0x04, true);
    CHECK_EQ(ngp_kge_read(&dev, at, 0x8008), (uint8_t)((3 * 64) >> 2));
    ngp_kge_catch_up(&dev, at + 4);
    CHECK_EQ(dev.fb[2 * 160 + 63], 0x321);
    CHECK_EQ(dev.fb[2 * 160 + 64], 0x456);
    CHECK_EQ(dev.fb[2 * 160 + 65], 0x456);
}

TEST(a_k1_chip_outputs_three_bit_shades_and_can_negate)
{
    boot(NGP_KGE_K1);
    solid_tile(1, 2);
    w(0x9000, 1);
    w(0x810A, 6);
    render_frame();
    CHECK_EQ(dev.fb[0], 6);
    w(0x8012, 0x80);
    render_frame();
    CHECK_EQ(dev.fb[0], 1);
    CHECK_EQ(ngp_kge_rgb(NGP_KGE_K1, 0), 0xFFFFFF);
    CHECK_EQ(ngp_kge_rgb(NGP_KGE_K1, 7), 0x000000);
}

TEST(compatible_mode_needs_a_privileged_write_and_uses_the_k1_palettes)
{
    boot(NGP_KGE_K2);
    ngp_kge_write(&dev, now(), 0x87E2, 0x80, false);
    CHECK_EQ(r(0x87E2), 0);
    w(0x87E2, 0x80);
    CHECK_EQ(r(0x87E2), 0x80);
    solid_tile(1, 2);
    w(0x9000, 1);
    w(0x810A, 5);
    w(0x8200 + (0xD0 + 5) * 2, 0x88);
    render_frame();
    CHECK_EQ(dev.fb[0], 0x088);
}

TEST(rgb_expands_four_bit_channels)
{
    CHECK_EQ(ngp_kge_rgb(NGP_KGE_K2, 0x000), 0x000000);
    CHECK_EQ(ngp_kge_rgb(NGP_KGE_K2, 0xFFF), 0xFFFFFF);
    CHECK_EQ(ngp_kge_rgb(NGP_KGE_K2, 0x123), 0x332211);
    CHECK_EQ(ngp_kge_rgb(NGP_KGE_K2, 0x00F), 0xFF0000);
}

TEST(save_and_restore_replay_the_same_frame)
{
    boot(NGP_KGE_K2);
    solid_tile(1, 3);
    w(0x9000, 1);
    w(0x8200 + (0x40 + 3) * 2, 0x42);
    render_frame();
    ngp_kge_state saved;
    ngp_kge_save(&dev, &saved);
    uint16_t a[NGP_KGE_WIDTH * NGP_KGE_HEIGHT];
    render_frame();
    for (unsigned i = 0; i < NGP_KGE_WIDTH * NGP_KGE_HEIGHT; i++)
        a[i] = dev.fb[i];
    unsigned edges = ti0_edges;
    ngp_kge_restore(&dev, &saved);
    render_frame();
    CHECK(ti0_edges > edges);
    for (unsigned i = 0; i < NGP_KGE_WIDTH * NGP_KGE_HEIGHT; i++)
        CHECK_EQ(dev.fb[i], a[i]);
}
