/**
 * @file vdp_test.c
 * @brief The VDP: the control and data ports, VRAM and CRAM writes, the
 * counters, the frame and line interrupts and their predicted positions,
 * the frame edge and a mode 4 picture.
 */
#include "runner.h"
#include "vdp.h"

static sms_vdp v;
static int frames;
static int irq_changes;

static void on_frame(void *user)
{
    (void)user;
    frames++;
}

static void on_irq(void *user, bool level)
{
    (void)user;
    (void)level;
    irq_changes++;
}

static void reset(sms_vdp_mode mode)
{
    v.on_frame = on_frame;
    v.on_irq = on_irq;
    v.user = NULL;
    sms_vdp_reset(&v, mode, 2, false);
    frames = 0;
    irq_changes = 0;
}

static void reg(unsigned r, uint8_t value)
{
    sms_vdp_control(&v, value);
    sms_vdp_control(&v, (uint8_t)(0x80u | r));
}

static void vram_at(uint16_t a)
{
    sms_vdp_control(&v, (uint8_t)a);
    sms_vdp_control(&v, (uint8_t)(0x40u | (a >> 8)));
}

static uint64_t line_pos(uint32_t line) { return (uint64_t)line * SMS_VDP_LINE; }

TEST(vdp_registers_and_vram_go_through_the_two_byte_control_port)
{
    reset(SMS_VDP_MS);
    reg(1, 0x60);
    CHECK(v.display);
    CHECK(v.frame_enable);
    reg(7, 0x13);
    CHECK_EQ(v.backdrop, 3);
    vram_at(0x1234);
    sms_vdp_data_write(&v, 0xAB);
    sms_vdp_data_write(&v, 0xCD);
    CHECK_EQ(v.vram[0x1234], 0xAB);
    CHECK_EQ(v.vram[0x1235], 0xCD);
    sms_vdp_control(&v, 0x34);
    sms_vdp_control(&v, 0x12);
    CHECK_EQ(sms_vdp_data_read(&v), 0xAB);
    CHECK_EQ(sms_vdp_data_read(&v), 0xCD);
}

TEST(vdp_cram_is_six_bits_on_a_master_system_and_latched_pairs_on_a_game_gear)
{
    reset(SMS_VDP_MS);
    sms_vdp_control(&v, 0x05);
    sms_vdp_control(&v, 0xC0);
    sms_vdp_data_write(&v, 0xFF);
    CHECK_EQ(v.cram[5], 0x3F);
    reset(SMS_VDP_GG);
    sms_vdp_control(&v, 0x0A);
    sms_vdp_control(&v, 0xC0);
    sms_vdp_data_write(&v, 0x34);
    CHECK_EQ(v.cram[5], 0);
    sms_vdp_data_write(&v, 0xF2);
    CHECK_EQ(v.cram[5], 0x234);
}

TEST(vdp_frame_interrupt_rises_at_the_line_after_the_picture_and_status_clears_it)
{
    reset(SMS_VDP_MS);
    reg(1, 0x20);
    uint64_t at = sms_vdp_next_irq(&v);
    CHECK_EQ(at, line_pos(193));
    sms_vdp_run(&v, at - 1);
    CHECK(!v.irq_level);
    sms_vdp_run(&v, at);
    CHECK(v.irq_level);
    CHECK_EQ(sms_vdp_next_irq(&v), UINT64_MAX);
    CHECK_EQ(sms_vdp_status(&v) & 0x80, 0x80);
    CHECK(!v.irq_level);
    CHECK_EQ(irq_changes, 2);
}

TEST(vdp_line_interrupt_counts_down_from_register_10)
{
    reset(SMS_VDP_MS);
    reg(10, 2);
    sms_vdp_run(&v, 0);
    CHECK(v.line_pending);
    sms_vdp_status(&v);
    reg(0, 0x10);
    CHECK(!v.irq_level);
    uint64_t at = sms_vdp_next_irq(&v);
    CHECK_EQ(at, line_pos(3));
    sms_vdp_run(&v, at);
    CHECK(v.irq_level);
    sms_vdp_status(&v);
    CHECK_EQ(sms_vdp_next_irq(&v), line_pos(6));
}

TEST(vdp_v_counter_skips_back_after_line_218)
{
    reset(SMS_VDP_MS);
    sms_vdp_run(&v, line_pos(218));
    CHECK_EQ(sms_vdp_vcounter(&v), 218);
    sms_vdp_run(&v, line_pos(219));
    CHECK_EQ(sms_vdp_vcounter(&v), 213);
    sms_vdp_run(&v, line_pos(261));
    CHECK_EQ(sms_vdp_vcounter(&v), 255);
}

TEST(vdp_h_counter_reads_the_latched_count)
{
    reset(SMS_VDP_MS);
    sms_vdp_run(&v, 99);
    sms_vdp_latch_h(&v);
    CHECK_EQ(sms_vdp_hcounter(&v), 25);
    sms_vdp_run(&v, 599);
    sms_vdp_latch_h(&v);
    CHECK_EQ(sms_vdp_hcounter(&v), (600 + 340) >> 2);
}

TEST(vdp_frame_edge_is_the_start_of_line_240)
{
    reset(SMS_VDP_MS);
    CHECK_EQ(sms_vdp_frame_edge(&v), line_pos(240));
    sms_vdp_run(&v, line_pos(240) - 1);
    CHECK_EQ(frames, 0);
    sms_vdp_run(&v, line_pos(240));
    CHECK_EQ(frames, 1);
    CHECK_EQ(sms_vdp_frame_edge(&v), line_pos(240 + 262));
}

static void legacy_scene(unsigned revision, sms_vdp_mode mode, uint8_t r1, uint8_t r7)
{
    reset(mode);
    sms_vdp_reset(&v, mode, (uint8_t)revision, false);
    reg(0, 0);
    reg(1, r1);
    reg(2, 4);
    reg(3, 0x40);
    reg(4, 1);
    reg(5, 0x30);
    reg(6, 5);
    reg(7, r7);
    reg(8, 19);
    reg(9, 11);
}

static void legacy_cram_write(sms_vdp_mode mode, uint8_t entry, uint16_t color)
{
    sms_vdp_control(&v, mode == SMS_VDP_GG ? (uint8_t)(entry * 2u) : entry);
    sms_vdp_control(&v, 0xc0);
    sms_vdp_data_write(&v, (uint8_t)color);
    if (mode == SMS_VDP_GG)
        sms_vdp_data_write(&v, (uint8_t)(color >> 8));
}

static void seed_legacy_geometry_colors(sms_vdp_mode mode)
{
    if (mode == SMS_VDP_MS)
        return;
    legacy_cram_write(mode, 19, mode == SMS_VDP_GG ? 0x0f0 : 0x0c);
    legacy_cram_write(mode, 21, mode == SMS_VDP_GG ? 0xf00 : 0x30);
    legacy_cram_write(mode, 25, mode == SMS_VDP_GG ? 0x00f : 0x03);
    legacy_cram_write(mode, 31, mode == SMS_VDP_GG ? 0xfff : 0x3f);
}

static void legacy_sprites(uint16_t table)
{
    vram_at(table);
    for (unsigned i = 0; i < 5; ++i) {
        sms_vdp_data_write(&v, 0xFF);
        sms_vdp_data_write(&v, (uint8_t)(24 + i * 8));
        sms_vdp_data_write(&v, 1);
        sms_vdp_data_write(&v, 15);
    }
    sms_vdp_data_write(&v, 0xD0);
    vram_at(0x2808);
    for (unsigned i = 0; i < 8; ++i)
        sms_vdp_data_write(&v, 0xFF);
}

TEST(vdp_legacy_text_fetches_six_columns_and_disables_sprites)
{
    for (unsigned profile = 0; profile < 4; ++profile) {
        const sms_vdp_mode mode = profile < 2 ? SMS_VDP_MS : (sms_vdp_mode)(profile - 1);
        uint16_t foreground = mode == SMS_VDP_MS ? 0x30 : 0xF00;
        uint16_t backdrop = mode == SMS_VDP_MS ? 0x03 : 0x00F;
        legacy_scene(profile == 0 ? 1u : 2u, mode, 0x50, 0x59);
        seed_legacy_geometry_colors(mode);
        vram_at(0x1000);
        sms_vdp_data_write(&v, 1);
        sms_vdp_data_write(&v, 2);
        vram_at(0x1000 + 39);
        sms_vdp_data_write(&v, 1);
        sms_vdp_data_write(&v, 2);
        vram_at(0x0808);
        sms_vdp_data_write(&v, 0x87);
        vram_at(0x0810);
        sms_vdp_data_write(&v, 0x44);
        legacy_sprites(0x1800);
        sms_vdp_run(&v, line_pos(9));
        CHECK_EQ(v.pixels[8], foreground);
        CHECK_EQ(v.pixels[7], backdrop);
        CHECK_EQ(v.pixels[9], backdrop);
        CHECK_EQ(v.pixels[13], foreground);
        CHECK_EQ(v.pixels[14], backdrop);
        CHECK_EQ(v.pixels[15], foreground);
        CHECK_EQ(v.pixels[24], backdrop);
        CHECK_EQ(v.pixels[247], foreground);
        CHECK_EQ(v.pixels[248], backdrop);
        CHECK_EQ(v.pixels[8 * SMS_VDP_W + 9], foreground);
        CHECK_EQ(sms_vdp_status(&v) & 0x60u, 0);
    }
}

static void check_gg_legacy_cram(sms_vdp_mode mode, uint16_t bg_on, uint16_t bg_off, uint16_t sprite)
{
    legacy_scene(2, mode, 0x40, 7);
    reg(3, 0x20);
    vram_at(0x1000);
    sms_vdp_data_write(&v, 8);
    vram_at(0x0840);
    for (unsigned y = 0; y < 8; ++y)
        sms_vdp_data_write(&v, 0x80);
    vram_at(0x0801);
    sms_vdp_data_write(&v, 0x56);
    legacy_sprites(0x1800);
    sms_vdp_control(&v, 0);
    sms_vdp_control(&v, 0xc0);
    for (uint8_t c = 0; c < 32; ++c) {
        sms_vdp_data_write(&v, c);
        if (mode == SMS_VDP_GG)
            sms_vdp_data_write(&v, 1);
    }
    CHECK(v.cram[5] != v.cram[21]);
    CHECK(v.cram[15] != v.cram[31]);
    sms_vdp_run(&v, line_pos(1));
    CHECK_EQ(v.pixels[0], bg_on);
    CHECK_EQ(v.pixels[1], bg_off);
    CHECK_EQ(v.pixels[24], sprite);
    legacy_cram_write(mode, 21, 0x22a);
    legacy_cram_write(mode, 31, 0x303);
    sms_vdp_run(&v, line_pos(3));
    CHECK_EQ(v.pixels[2 * SMS_VDP_W], mode == SMS_VDP_GG ? 0x22a : 0xaaa);
    CHECK_EQ(v.pixels[2 * SMS_VDP_W + 1], bg_off);
    CHECK_EQ(v.pixels[2 * SMS_VDP_W + 24], mode == SMS_VDP_GG ? 0x303 : 0x00f);
}

TEST(vdp_gg_native_legacy_background_and_sprite_colors_use_second_cram_bank)
{
    check_gg_legacy_cram(SMS_VDP_GG, 0x115, 0x116, 0x11f);
}

TEST(vdp_gg_compat_legacy_background_and_sprite_colors_use_second_cram_bank)
{
    check_gg_legacy_cram(SMS_VDP_GG_MS, 0x555, 0x55a, 0x5ff);
}

TEST(vdp_legacy_multicolor_fetches_four_dot_blocks_and_four_sprites)
{
    for (unsigned profile = 0; profile < 4; ++profile) {
        const sms_vdp_mode mode = profile < 2 ? SMS_VDP_MS : (sms_vdp_mode)(profile - 1);
        uint16_t green = mode == SMS_VDP_MS ? 0x0C : 0x0F0;
        uint16_t blue = mode == SMS_VDP_MS ? 0x30 : 0xF00;
        uint16_t red = mode == SMS_VDP_MS ? 0x03 : 0x00F;
        legacy_scene(profile == 0 ? 1u : 2u, mode, 0x48, 0x09);
        seed_legacy_geometry_colors(mode);
        vram_at(0x1000);
        sms_vdp_data_write(&v, 1);
        vram_at(0x1020);
        sms_vdp_data_write(&v, 1);
        vram_at(0x0808);
        sms_vdp_data_write(&v, 0x35);
        sms_vdp_data_write(&v, 0x50);
        sms_vdp_data_write(&v, 0x93);
        legacy_sprites(0x1800);
        sms_vdp_run(&v, line_pos(9));
        CHECK_EQ(v.pixels[0], green);
        CHECK_EQ(v.pixels[3], green);
        CHECK_EQ(v.pixels[4], blue);
        CHECK_EQ(v.pixels[7], blue);
        CHECK_EQ(v.pixels[3 * SMS_VDP_W], green);
        CHECK_EQ(v.pixels[4 * SMS_VDP_W], blue);
        CHECK_EQ(v.pixels[4 * SMS_VDP_W + 4], red);
        CHECK_EQ(v.pixels[8 * SMS_VDP_W], red);
        CHECK_EQ(v.pixels[8 * SMS_VDP_W + 4], green);
        for (unsigned i = 0; i < 4; ++i)
            CHECK_EQ(v.pixels[24 + i * 8], mode == SMS_VDP_MS ? 0x3F : 0xFFF);
        CHECK_EQ(v.pixels[56], red);
        CHECK_EQ(sms_vdp_status(&v) & 0x7Fu, 0x44);
    }
}

TEST(vdp_mode_4_draws_a_tile_with_its_palette)
{
    reset(SMS_VDP_MS);
    reg(0, 0x06);
    reg(1, 0x40);
    reg(2, 0xFF);
    vram_at(0x3800);
    sms_vdp_data_write(&v, 0x01);
    sms_vdp_data_write(&v, 0x00);
    vram_at(0x0020);
    for (int row = 0; row < 8; row++) {
        sms_vdp_data_write(&v, 0x80);
        sms_vdp_data_write(&v, 0x80);
        sms_vdp_data_write(&v, 0x00);
        sms_vdp_data_write(&v, 0x00);
    }
    sms_vdp_control(&v, 0x03);
    sms_vdp_control(&v, 0xC0);
    sms_vdp_data_write(&v, 0x2A);
    sms_vdp_run(&v, line_pos(1));
    CHECK_EQ(v.pixels[0], 0x2A);
    CHECK_EQ(v.pixels[1], 0);
}

static void scroll_scene(void)
{
    reg(0, 0x06);
    reg(1, 0x40);
    reg(2, 0xff);
    reg(5, 0x7e);
    vram_at(0x3f00);
    sms_vdp_data_write(&v, 0xd0);
    for (unsigned tile = 1; tile <= 3; ++tile) {
        vram_at((uint16_t)(tile * 32));
        for (unsigned row = 0; row < 8; ++row)
            for (unsigned bit = 0; bit < 4; ++bit)
                sms_vdp_data_write(&v, tile & (1u << bit) ? 0xff : 0);
    }
    vram_at(0x3800);
    for (unsigned y = 0; y < 28; ++y) {
        for (unsigned x = 0; x < 32; ++x) {
            sms_vdp_data_write(&v, (uint8_t)(y == 1 ? 2 : x == 0 ? 3 : 1));
            sms_vdp_data_write(&v, 0);
        }
    }
    bool gg = v.mode == SMS_VDP_GG;
    sms_vdp_control(&v, gg ? 2 : 1);
    sms_vdp_control(&v, 0xc0);
    for (unsigned c = 1; c <= 3; ++c) {
        sms_vdp_data_write(&v, (uint8_t)(0x11u * c));
        if (gg)
            sms_vdp_data_write(&v, 0);
    }
}

static uint16_t scroll_sample(sms_vdp_mode mode, unsigned color)
{
    static const uint16_t compat[] = {0x505, 0xa0a, 0xf0f};
    return mode == SMS_VDP_GG_MS ? compat[color - 1] : (uint16_t)(0x11u * color);
}

TEST(vdp_mode4_horizontal_lock_clears_fine_scroll_in_top_two_rows)
{
    for (unsigned mode = SMS_VDP_MS; mode <= SMS_VDP_GG_MS; ++mode) {
        reset((sms_vdp_mode)mode);
        scroll_scene();
        reg(0, 0x46);
        reg(8, 3);
        sms_vdp_run(&v, line_pos(17));
        CHECK_EQ(v.pixels[15 * SMS_VDP_W], scroll_sample((sms_vdp_mode)mode, 2));
        CHECK_EQ(v.pixels[15 * SMS_VDP_W + 7], scroll_sample((sms_vdp_mode)mode, 2));
        CHECK_EQ(v.pixels[16 * SMS_VDP_W + 8], scroll_sample((sms_vdp_mode)mode, 3));
    }
}

TEST(vdp_mode4_vertical_lock_uses_physical_columns_after_horizontal_scroll)
{
    for (unsigned mode = SMS_VDP_MS; mode <= SMS_VDP_GG_MS; ++mode) {
        reset((sms_vdp_mode)mode);
        scroll_scene();
        reg(0, 0x86);
        reg(8, 8);
        reg(9, 8);
        sms_vdp_run(&v, line_pos(1));
        CHECK_EQ(v.pixels[191], scroll_sample((sms_vdp_mode)mode, 2));
        CHECK_EQ(v.pixels[192], scroll_sample((sms_vdp_mode)mode, 1));
        CHECK_EQ(v.pixels[255], scroll_sample((sms_vdp_mode)mode, 1));
    }
}

TEST(vdp_mode4_active_vertical_scroll_write_keeps_the_current_frame)
{
    reset(SMS_VDP_MS);
    scroll_scene();
    sms_vdp_run(&v, line_pos(1) - 1);
    CHECK_EQ(v.pixels[16], 0x11u);
    reg(9, 8);
    sms_vdp_run(&v, line_pos(2) - 1);
    CHECK_EQ(v.pixels[SMS_VDP_W + 16], 0x11u);
    sms_vdp_run(&v, line_pos(263) - 1);
    CHECK_EQ(v.pixels[16], 0x22u);
}

TEST(vdp_mode4_vertical_wrap_uses_the_active_mode_name_table_height)
{
    static const struct {
        uint8_t r1;
        uint8_t scroll;
        uint16_t name_base;
        unsigned last_row;
    } cases[] = {{0x40, 223, 0x3800, 27}, {0x50, 255, 0x3700, 31}, {0x48, 255, 0x3700, 31}};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        reset(SMS_VDP_MS);
        scroll_scene();
        reg(1, cases[i].r1);
        vram_at((uint16_t)(cases[i].name_base + 4));
        sms_vdp_data_write(&v, 1);
        sms_vdp_data_write(&v, 0);
        vram_at((uint16_t)(cases[i].name_base + 4 + 64 * cases[i].last_row));
        sms_vdp_data_write(&v, 2);
        sms_vdp_data_write(&v, 0);
        reg(9, cases[i].scroll);
        sms_vdp_run(&v, line_pos(2) - 1);
        CHECK_EQ(v.pixels[16], 0x22u);
        CHECK_EQ(v.pixels[SMS_VDP_W + 16], 0x11u);
    }
}

TEST(vdp_lines_below_the_picture_hold_nothing_from_earlier_frames)
{
    reset(SMS_VDP_MS);
    reg(0, 0x06);
    reg(1, 0x40);
    v.pixels[200 * SMS_VDP_W + 3] = 0x15;
    v.pixels[230 * SMS_VDP_W + 3] = 0x15;
    sms_vdp_run(&v, line_pos(201));
    CHECK_EQ(v.pixels[200 * SMS_VDP_W + 3], 0);
    CHECK_EQ(v.pixels[230 * SMS_VDP_W + 3], 0x15);
}

static void mode4_name_scene(sms_vdp_mode mode)
{
    reset(mode);
    reg(0, 4);
    reg(1, 0x40);
    reg(2, 15);
    reg(5, 0x7e);
    vram_at(0x3f00);
    sms_vdp_data_write(&v, 0xd0);
    sms_vdp_control(&v, 0);
    sms_vdp_control(&v, 0xc0);
    for (uint8_t i = 0; i < 32; ++i) {
        sms_vdp_data_write(&v, i);
        if (mode == SMS_VDP_GG)
            sms_vdp_data_write(&v, 0);
    }
}

static void mode4_name_word(uint16_t a, uint16_t word)
{
    vram_at(a);
    sms_vdp_data_write(&v, (uint8_t)word);
    sms_vdp_data_write(&v, (uint8_t)(word >> 8));
}

static void mode4_pattern_row(unsigned tile, unsigned row, const uint8_t planes[4])
{
    vram_at((uint16_t)(tile * 32 + row * 4));
    for (unsigned i = 0; i < 4; ++i)
        sms_vdp_data_write(&v, planes[i]);
}

static void mode4_name_render(bool dots, unsigned lines)
{
    if (dots) {
        for (uint64_t at = 0; at < line_pos(lines); ++at)
            sms_vdp_run(&v, at);
    } else {
        sms_vdp_run(&v, line_pos(lines));
    }
}

TEST(vdp_original_name_table_mirrors_only_with_register_two_bit_zero_clear)
{
    for (unsigned profile = 0; profile < 3; ++profile) {
        for (unsigned unmasked = 0; unmasked < 2; ++unmasked) {
            mode4_name_scene(profile == 2 ? SMS_VDP_GG : SMS_VDP_MS);
            v.revision = profile == 0 ? 1 : 2;
            reg(2, (uint8_t)(14u | unmasked));
            mode4_name_word(0x3800, 1);
            mode4_name_word(0x3c00, 2);
            mode4_pattern_row(1, 0, (const uint8_t[]){0x80, 0, 0, 0});
            mode4_pattern_row(2, 0, (const uint8_t[]){0, 0x80, 0, 0});
            sms_vdp_run(&v, line_pos(129));
            CHECK_EQ(v.pixels[0], 1u);
            CHECK_EQ(v.pixels[128u * SMS_VDP_W], profile == 0 && !unmasked ? 1u : 2u);
        }
    }
}

TEST(vdp_mode4_name_selects_all_nine_pattern_bits)
{
    static const uint16_t tiles[] = {0, 1, 2, 4, 8, 16, 32, 64, 128, 256, 255, 511};
    for (unsigned variant = 0; variant < 3; ++variant) {
        mode4_name_scene(variant == 2 ? SMS_VDP_GG : SMS_VDP_MS);
        for (unsigned c = 0; c < sizeof tiles / sizeof tiles[0]; ++c) {
            uint8_t planes[4];
            for (unsigned bit = 0; bit < 4; ++bit)
                planes[bit] = (c + 1) & (1u << bit) ? 0xff : 0;
            mode4_name_word((uint16_t)(0x3800 + c * 2), tiles[c]);
            mode4_pattern_row(tiles[c], 0, planes);
        }
        mode4_name_render(variant == 1, 1);
        for (unsigned c = 0; c < sizeof tiles / sizeof tiles[0]; ++c)
            for (unsigned x = 0; x < 8; ++x)
                CHECK_EQ(v.pixels[c * 8 + x], c + 1);
    }
}

TEST(vdp_mode4_name_flips_axes_independently_and_selects_either_palette)
{
    static const uint8_t first[] = {1, 2, 4, 8, 3, 5, 9, 6};
    static const uint8_t last[] = {8, 4, 2, 1, 6, 10, 12, 15};
    for (unsigned variant = 0; variant < 3; ++variant) {
        mode4_name_scene(variant == 2 ? SMS_VDP_GG : SMS_VDP_MS);
        mode4_pattern_row(1, 0, (const uint8_t[]){0x8e, 0x49, 0x25, 0x12});
        mode4_pattern_row(1, 7, (const uint8_t[]){0x11, 0x2d, 0x4b, 0x87});
        for (unsigned y = 1; y < 7; ++y) {
            uint8_t planes[4];
            for (unsigned i = 0; i < 4; ++i)
                planes[i] = (y & (1u << i)) ? 0xff : 0;
            mode4_pattern_row(1, y, planes);
        }
        for (unsigned c = 0; c < 8; ++c)
            mode4_name_word((uint16_t)(0x3800 + c * 2), (uint16_t)(1 | (c << 9)));
        mode4_name_render(variant == 1, 8);
        for (unsigned c = 0; c < 8; ++c)
            for (unsigned y = 0; y < 8; ++y)
                for (unsigned x = 0; x < 8; ++x) {
                    unsigned row = c & 2u ? 7 - y : y;
                    unsigned col = c & 1u ? 7 - x : x;
                    unsigned color = row == 0 ? first[col] : row == 7 ? last[col] : row;
                    CHECK_EQ(v.pixels[y * SMS_VDP_W + c * 8 + x], color + (c & 4u ? 16 : 0));
                }
    }
}

TEST(vdp_mode4_name_priority_treats_color_zero_as_transparent_and_ignores_upper_bits)
{
    static const uint16_t expected[] = {19, 1, 19, 19, 1, 1, 19, 1};
    for (unsigned mode = SMS_VDP_MS; mode <= SMS_VDP_GG; ++mode)
        for (unsigned high = 0; high < 8; ++high) {
            mode4_name_scene((sms_vdp_mode)mode);
            mode4_pattern_row(1, 0, (const uint8_t[]){0xd0, 0, 0, 0});
            mode4_pattern_row(2, 0, (const uint8_t[]){0xb0, 0xb0, 0, 0});
            mode4_name_word(0x3f00, 0xffff);
            vram_at(0x3f02);
            sms_vdp_data_write(&v, 0xd0);
            mode4_name_word(0x3f80, 0x0210);
            mode4_name_word(0x3f82, 0x0218);
            uint8_t tag = (uint8_t)(high << 5);
            mode4_name_word(0x3804, (uint16_t)(1 | ((uint16_t)tag << 8)));
            mode4_name_word(0x3806, (uint16_t)(1 | ((uint16_t)(tag | 0x10) << 8)));
            sms_vdp_control(&v, 6);
            sms_vdp_control(&v, 0x38);
            CHECK_EQ(sms_vdp_data_read(&v), 1);
            CHECK_EQ(sms_vdp_data_read(&v), tag | 0x10u);
            mode4_name_render(false, 1);
            for (unsigned i = 0; i < 8; ++i)
                CHECK_EQ(v.pixels[(i < 4 ? 16 : 20) + i], expected[i]);
        }
}

static void mode4_sprite_slot(unsigned slot, uint8_t y, uint8_t x, uint8_t tile)
{
    vram_at((uint16_t)(0x3f00 + slot));
    sms_vdp_data_write(&v, y);
    mode4_name_word((uint16_t)(0x3f80 + slot * 2), (uint16_t)(x | ((uint16_t)tile << 8)));
}

TEST(vdp_mode4_scroll_priority_left_mask_and_line_irq)
{
    for (unsigned masked = 0; masked < 2; ++masked) {
        mode4_name_scene(SMS_VDP_MS);
        reg(0, (uint8_t)(0x14u | (masked << 5)));
        reg(7, 5);
        reg(8, 8);
        reg(9, 8);
        reg(10, 0);
        mode4_name_word(0x387e, 1);
        mode4_name_word(0x3840, 2);
        mode4_name_word(0x3842, 0x1002);
        mode4_name_word(0x3844, 3);
        mode4_pattern_row(1, 1, (const uint8_t[]){0xff, 0, 0, 0});
        mode4_pattern_row(2, 1, (const uint8_t[]){0, 0xff, 0, 0});
        mode4_pattern_row(3, 1, (const uint8_t[]){0, 0, 0xff, 0});
        mode4_pattern_row(4, 0, (const uint8_t[]){0xff, 0xff, 0xff, 0});
        mode4_sprite_slot(0, 0, 8, 4);
        mode4_sprite_slot(1, 0, 16, 4);
        mode4_sprite_slot(2, 0xd0, 0, 0);

        sms_vdp_run(&v, 0);
        CHECK(v.irq_level);
        (void)sms_vdp_status(&v);
        CHECK(!v.irq_level);
        sms_vdp_run(&v, line_pos(1) - 1);
        CHECK(!v.irq_level);
        sms_vdp_run(&v, line_pos(1));
        CHECK(v.irq_level);
        (void)sms_vdp_status(&v);
        CHECK(!v.irq_level);
        sms_vdp_run(&v, line_pos(2) - 1);
        const uint16_t expected[] = {masked ? 21u : 1u, 23, 2, 4};
        for (unsigned x = 0; x < 32; ++x)
            CHECK_EQ(v.pixels[SMS_VDP_W + x], expected[x / 8u]);
    }
}

TEST(vdp_original_sprite_attribute_mask_selects_first_sat_half)
{
    for (unsigned profile = 0; profile < 3; ++profile) {
        for (unsigned enabled = 0; enabled < 2; ++enabled) {
            sms_vdp_mode mode = profile == 2 ? SMS_VDP_GG : SMS_VDP_MS;
            mode4_name_scene(mode);
            v.revision = profile == 0 ? 1 : 2;
            reg(5, (uint8_t)(0x7cu | enabled));
            reg(6, 3);
            mode4_name_word(0x3e00, 0x0200);
            mode4_name_word(0x3e02, 0x00d0);
            mode4_name_word(0x3e80, 0x0320);
            mode4_pattern_row(2, 0, (const uint8_t[]){0x80, 0, 0, 0});
            mode4_pattern_row(3, 0, (const uint8_t[]){0, 0x80, 0, 0});
            sms_vdp_run(&v, line_pos(2));
            bool masked = profile == 0 && !enabled;
            CHECK_EQ(v.pixels[SMS_VDP_W], masked ? 17u : 0u);
            CHECK_EQ(v.pixels[SMS_VDP_W + 32], masked ? 0u : 18u);
        }
    }
}

TEST(vdp_original_sprite_pattern_mask_selects_each_address_bit_independently)
{
    for (unsigned profile = 0; profile < 3; ++profile) {
        for (unsigned bits = 0; bits < 4; ++bits) {
            sms_vdp_mode mode = profile == 2 ? SMS_VDP_GG : SMS_VDP_MS;
            mode4_name_scene(mode);
            v.revision = profile == 0 ? 1 : 2;
            reg(5, 0x7f);
            reg(6, (uint8_t)(4u | bits));
            mode4_sprite_slot(0, 0, 32, 0xc2);
            mode4_sprite_slot(1, 0xd0, 0, 0);
            for (unsigned tag = 0; tag < 4; ++tag)
                mode4_pattern_row(0x102u + 0x40u * tag, 0,
                                 (const uint8_t[]){tag & 1u ? 0x80 : 0, tag & 2u ? 0x80 : 0, 0x80, 0});
            sms_vdp_run(&v, line_pos(2));
            CHECK_EQ(v.pixels[SMS_VDP_W + 32], 20u + (profile == 0 ? bits : 3u));
        }
    }
}

TEST(vdp_mode4_sat_checks_slot_63_but_not_64_and_limits_admission_to_eight)
{
    for (unsigned profile = 0; profile < 3; ++profile) {
        for (unsigned variant = 0; variant < 3; ++variant) {
            sms_vdp_mode mode = profile == 2 ? SMS_VDP_GG : SMS_VDP_MS;
            mode4_name_scene(mode);
            v.revision = profile == 0 ? 1 : 2;
            reg(5, 0x7f);
            reg(6, 3);
            vram_at(0x3f00);
            for (unsigned i = 0; i < 64; ++i)
                sms_vdp_data_write(&v, 0x50);
            if (variant == 2) {
                vram_at(0x3f0a);
                sms_vdp_data_write(&v, 0xd0);
            }
            for (unsigned i = variant == 1 ? 55 : 56; i < 64; ++i)
                mode4_sprite_slot(i, 0, i == 63 ? 252 : 48, i == 63 ? 3 : 4);
            vram_at(0x3f40);
            sms_vdp_data_write(&v, 0);
            mode4_pattern_row(3, 0, (const uint8_t[]){0xff, 0, 0, 0});
            sms_vdp_run(&v, line_pos(2));
            CHECK_EQ(v.pixels[SMS_VDP_W + 251], 0);
            CHECK_EQ(v.pixels[SMS_VDP_W + 252], variant == 0 ? 17 : 0);
            CHECK_EQ(v.pixels[SMS_VDP_W + 255], variant == 0 ? 17 : 0);
            CHECK_EQ(v.pixels[SMS_VDP_W], 0);
            CHECK_EQ(sms_vdp_status(&v) & 0x40u, variant == 1 ? 0x40u : 0u);
            CHECK_EQ(sms_vdp_status(&v) & 0x40u, 0);
        }
    }
}

static void mode4_alias_scene(sms_vdp_mode mode, uint8_t revision, uint8_t r0, uint8_t r1)
{
    sms_vdp_reset(&v, mode, revision, false);
    reg(0, r0);
    reg(1, r1);
    reg(2, 0xff);
    reg(5, 0x7f);
    reg(6, 3);
    mode4_name_word(0x3800, 1);
    mode4_pattern_row(1, 0, (const uint8_t[]){0xc0, 0, 0, 0});
    mode4_pattern_row(2, 0, (const uint8_t[]){0, 0x80, 0, 0});
    mode4_pattern_row(3, 0, (const uint8_t[]){0, 0, 0x80, 0});
    mode4_sprite_slot(0, 0, 32, 2);
    mode4_sprite_slot(1, 0xd0, 0, 0);
    mode4_sprite_slot(2, 0, 48, 3);
    sms_vdp_control(&v, 0);
    sms_vdp_control(&v, 0xc0);
    for (uint8_t c = 0; c < 32; ++c) {
        sms_vdp_data_write(&v, c);
        if (mode == SMS_VDP_GG)
            sms_vdp_data_write(&v, 0);
    }
}

TEST(vdp_r0_m4_selects_programmable_palette_and_mode4_name_words)
{
    for (unsigned profile = 0; profile < 3; ++profile) {
        sms_vdp_mode mode = profile == 2 ? SMS_VDP_GG : SMS_VDP_MS;
        uint8_t revision = profile == 0 ? 1 : 2;
        mode4_alias_scene(mode, revision, 0, 0x40);
        mode4_name_render(false, 2);
        CHECK_EQ(v.pixels[0], mode == SMS_VDP_GG ? 0x10 : 0);
        mode4_alias_scene(mode, revision, 4, 0x40);
        mode4_name_render(false, 2);
        CHECK_EQ(v.pixels[0], 1);
        CHECK_EQ(v.pixels[1], 1);
        CHECK_EQ(v.pixels[2], 0);
        CHECK_EQ(v.pixels[SMS_VDP_W + 32], 18);
    }
}

TEST(vdp_r0_m3_enables_extended_height_only_on_the_later_chip)
{
    static const sms_vdp_mode modes[] = {SMS_VDP_MS, SMS_VDP_MS, SMS_VDP_GG, SMS_VDP_GG_MS};
    for (unsigned profile = 0; profile < sizeof modes / sizeof *modes; ++profile) {
        for (unsigned height = 0; height < 2; ++height) {
            sms_vdp_reset(&v, modes[profile], profile == 0 ? 1 : 2, false);
            reg(1, height ? 0x50 : 0x48);
            reg(0, 4);
            CHECK_EQ(sms_vdp_vlines(&v), 192);
            reg(0, 6);
            CHECK_EQ(sms_vdp_vlines(&v), profile == 0 ? 192 : height ? 224 : 240);
            reg(0, 4);
            CHECK_EQ(sms_vdp_vlines(&v), 192);
        }
    }
}

static void check_mode4_selector_alias(uint8_t r0, uint8_t r1)
{
    static uint16_t ordinary[192u * SMS_VDP_W];
    for (uint8_t revision = 1; revision <= 2; ++revision) {
        for (unsigned dots = 0; dots < 2; ++dots) {
            mode4_alias_scene(SMS_VDP_MS, revision, 4, 0x40);
            mode4_name_render(dots != 0, 194);
            CHECK_EQ(v.pixels[0], 1);
            CHECK_EQ(v.pixels[1], 1);
            CHECK_EQ(v.pixels[2], 0);
            CHECK_EQ(v.pixels[SMS_VDP_W + 32], 18);
            CHECK_EQ(v.pixels[SMS_VDP_W + 48], 0);
            uint8_t status = sms_vdp_status(&v);
            uint8_t counter = sms_vdp_vcounter(&v);
            CHECK_EQ(status & 0xe0u, 0x80);
            for (unsigned i = 0; i < 192u * SMS_VDP_W; ++i)
                ordinary[i] = v.pixels[i];
            mode4_alias_scene(SMS_VDP_MS, revision, r0, r1);
            mode4_name_render(dots != 0, 194);
            CHECK_EQ(sms_vdp_vlines(&v), 192);
            CHECK_EQ(v.pixels[0], 1);
            CHECK_EQ(v.pixels[SMS_VDP_W + 32], 18);
            CHECK_EQ(v.pixels[SMS_VDP_W + 48], 0);
            CHECK_EQ(sms_vdp_vcounter(&v), counter);
            CHECK_EQ(sms_vdp_status(&v), status);
            for (unsigned i = 0; i < 192u * SMS_VDP_W; ++i)
                CHECK_EQ(v.pixels[i], ordinary[i]);
        }
    }
}

TEST(vdp_mode_1010_matches_the_ordinary_192_line_picture)
{
    check_mode4_selector_alias(6, 0x40);
}

TEST(vdp_mode_1100_matches_the_ordinary_192_line_picture)
{
    check_mode4_selector_alias(4, 0x48);
}

TEST(vdp_display_bit_masks_and_restores_mode4_background_and_sprites)
{
    static const struct {
        sms_vdp_mode mode;
        uint8_t revision;
        uint16_t bg, obj, border;
    } kinds[] = {
        {SMS_VDP_MS, 1, 1, 18, 21}, {SMS_VDP_MS, 2, 1, 18, 21},
        {SMS_VDP_GG, 2, 1, 18, 21}, {SMS_VDP_GG_MS, 2, 0x005, 0x50a, 0x555},
    };
    for (unsigned variant = 0; variant < sizeof kinds / sizeof kinds[0]; ++variant) {
        for (unsigned dots = 0; dots < 2; ++dots) {
            mode4_alias_scene(kinds[variant].mode, kinds[variant].revision, 4, 0x40);
            reg(7, 5);
            for (unsigned row = 0; row < 8; ++row) {
                mode4_pattern_row(1, row, (const uint8_t[]){0xff, 0, 0, 0});
                mode4_pattern_row(2, row, (const uint8_t[]){0, 0x80, 0, 0});
            }
            mode4_name_render(dots != 0, 2);
            CHECK_EQ(v.pixels[SMS_VDP_W], kinds[variant].bg);
            CHECK_EQ(v.pixels[SMS_VDP_W + 32], kinds[variant].obj);
            reg(1, 0);
            mode4_name_render(dots != 0, 4);
            CHECK_EQ(v.pixels[3 * SMS_VDP_W], kinds[variant].border);
            CHECK_EQ(v.pixels[3 * SMS_VDP_W + 32], kinds[variant].border);
            reg(1, 0x40);
            mode4_name_render(dots != 0, 6);
            CHECK_EQ(v.pixels[5 * SMS_VDP_W], kinds[variant].bg);
            CHECK_EQ(v.pixels[5 * SMS_VDP_W + 32], kinds[variant].obj);
        }
    }
}

static void mode_e_render(bool pal, uint8_t revision, uint8_t r1)
{
    sms_vdp_reset(&v, SMS_VDP_MS, revision, pal);
    reg(0, 6);
    reg(1, r1);
    reg(2, 0xff);
    reg(5, 0x7e);
    mode4_sprite_slot(0, 0xd0, 0, 0);
    mode4_name_word(0x3800, 1);
    mode4_name_word(0x3700, 2);
    mode4_pattern_row(1, 0, (const uint8_t[]){0x80, 0, 0, 0});
    mode4_pattern_row(2, 0, (const uint8_t[]){0, 0x80, 0, 0});
    sms_vdp_control(&v, 1);
    sms_vdp_control(&v, 0xc0);
    sms_vdp_data_write(&v, 0x12);
    sms_vdp_data_write(&v, 0x23);
    sms_vdp_run(&v, line_pos(243));
}

TEST(vdp_original_mode_1110_uses_the_ordinary_name_table_and_counter)
{
    static const unsigned expected[] = {237, 186};
    for (unsigned pal = 0; pal < 2; ++pal) {
        mode_e_render(pal != 0, 1, 0x40);
        CHECK_EQ(v.pixels[0], 0x12);
        CHECK_EQ(sms_vdp_vcounter(&v), expected[pal]);
        mode_e_render(pal != 0, 1, 0x48);
        CHECK_EQ(sms_vdp_vlines(&v), 192);
        CHECK_EQ(v.pixels[0], 0x12);
        CHECK_EQ(sms_vdp_vcounter(&v), expected[pal]);
    }
}

TEST(vdp_later_pal_mode_1110_keeps_its_extended_name_table_and_counter)
{
    mode_e_render(true, 2, 0x40);
    CHECK_EQ(sms_vdp_vlines(&v), 192);
    CHECK_EQ(v.pixels[0], 0x12);
    CHECK_EQ(sms_vdp_vcounter(&v), 186);
    mode_e_render(true, 2, 0x48);
    CHECK_EQ(sms_vdp_vlines(&v), 240);
    CHECK_EQ(v.pixels[0], 0x23);
    CHECK_EQ(sms_vdp_vcounter(&v), 243);
}

TEST(vdp_later_ntsc_and_gg_mode_1110_select_internal_240_line_timing)
{
    static const sms_vdp_mode modes[] = {SMS_VDP_MS, SMS_VDP_GG, SMS_VDP_GG_MS};
    for (unsigned n = 0; n < sizeof modes / sizeof modes[0]; ++n) {
        reset(modes[n]);
        reg(0, 6);
        reg(1, 0x40);
        CHECK_EQ(sms_vdp_vlines(&v), 192);
        reg(1, 0x48);
        CHECK_EQ(sms_vdp_vlines(&v), 240);
        sms_vdp_run(&v, line_pos(243));
        CHECK_EQ(sms_vdp_vcounter(&v), 243);
    }
}

TEST(vdp_mode4_extended_sprite_raw_cf_is_not_an_empty_slot)
{
    mode4_name_scene(SMS_VDP_MS);
    reg(0, 6);
    reg(1, 0x50);
    vram_at(0x3f00);
    for (unsigned i = 0; i < 64; ++i)
        sms_vdp_data_write(&v, 0xd8);
    mode4_sprite_slot(0, 0xcf, 32, 2);
    mode4_sprite_slot(1, 0xd0, 48, 3);
    mode4_pattern_row(2, 0, (const uint8_t[]){0x80, 0, 0, 0});
    mode4_pattern_row(3, 0, (const uint8_t[]){0, 0x80, 0, 0});
    sms_vdp_run(&v, line_pos(211));
    CHECK_EQ(v.pixels[209 * SMS_VDP_W + 48], 18);
    CHECK_EQ(v.pixels[208 * SMS_VDP_W + 32], 17);
}

TEST(vdp_mode4_line_pending_survives_interrupt_mask_until_status_read)
{
    mode4_alias_scene(SMS_VDP_MS, 2, 0x14, 0x40);
    reg(10, 0);
    sms_vdp_run(&v, line_pos(1));
    CHECK(v.irq_level);
    reg(0, 4);
    CHECK(!v.irq_level);
    reg(0, 0x14);
    CHECK_EQ(v.irq_level, true);
    reg(0, 4);
    (void)sms_vdp_status(&v);
    reg(0, 0x14);
    CHECK(!v.irq_level);
}

TEST(vdp_mode4_line_event_while_masked_asserts_when_enabled)
{
    mode4_alias_scene(SMS_VDP_MS, 2, 4, 0x40);
    reg(10, 0);
    (void)sms_vdp_status(&v);
    sms_vdp_run(&v, line_pos(1));
    CHECK(!v.irq_level);
    reg(0, 0x14);
    CHECK(v.irq_level);
    (void)sms_vdp_status(&v);
    CHECK(!v.irq_level);
}

TEST(vdp_mode4_tall_sprites_select_even_pairs_in_both_pattern_banks)
{
    for (unsigned variant = 0; variant < 8; ++variant) {
        mode4_name_scene(variant & 4u ? SMS_VDP_GG : SMS_VDP_MS);
        bool tall = (variant & 1u) != 0;
        unsigned bank = variant & 2u ? 256 : 0;
        reg(1, tall ? 0x42 : 0x40);
        reg(6, bank ? 4 : 0);
        mode4_sprite_slot(0, 0xff, 16, 15);
        vram_at(0x3f01);
        sms_vdp_data_write(&v, 0xd0);
        for (unsigned y = 0; y < 8; ++y) {
            mode4_pattern_row(bank + 14, y, (const uint8_t[]){0xff, 0, 0, 0});
            mode4_pattern_row(bank + 15, y, (const uint8_t[]){0, 0xff, 0, 0});
        }
        sms_vdp_run(&v, line_pos(17));
        CHECK_EQ(v.pixels[16], tall ? 17 : 18);
        CHECK_EQ(v.pixels[7 * SMS_VDP_W + 23], tall ? 17 : 18);
        CHECK_EQ(v.pixels[7 * SMS_VDP_W + 24], 0);
        CHECK_EQ(v.pixels[8 * SMS_VDP_W + 16], tall ? 18 : 0);
        CHECK_EQ(v.pixels[15 * SMS_VDP_W + 23], tall ? 18 : 0);
        CHECK_EQ(v.pixels[16 * SMS_VDP_W + 16], 0);
    }
}

TEST(vdp_legacy_sprite_size_decodes_the_register_in_four_quadrants)
{
    for (unsigned tall = 0; tall < 2; ++tall) {
        reset(SMS_VDP_MS);
        reg(1, (uint8_t)(0x40 | (tall << 1)));
        reg(5, 0x10);
        reg(7, 0);
        vram_at(0x0800);
        for (unsigned i = 0; i < 5; ++i) {
            static const uint8_t sat[] = {0xff, 8, 7, 15, 0xd0};
            sms_vdp_data_write(&v, sat[i]);
        }
        for (unsigned i = 0; i < 4; ++i) {
            vram_at((uint16_t)(0x20 + i * 8));
            sms_vdp_data_write(&v, (uint8_t)(0x80u >> i));
        }
        sms_vdp_run(&v, line_pos(17));
        CHECK_EQ(v.pixels[8], tall ? 0x3f : 0);
        CHECK_EQ(v.pixels[11], tall ? 0 : 0x3f);
        CHECK_EQ(v.pixels[18], tall ? 0x3f : 0);
        CHECK_EQ(v.pixels[8 * SMS_VDP_W + 9], tall ? 0x3f : 0);
        CHECK_EQ(v.pixels[8 * SMS_VDP_W + 19], tall ? 0x3f : 0);
        CHECK_EQ(v.pixels[16 * SMS_VDP_W + 8], 0);
    }
}

TEST(vdp_legacy_coincidence_uses_set_pattern_bits_not_visible_color)
{
    for (unsigned variant = 0; variant < 4; ++variant) {
        reset(SMS_VDP_MS);
        reg(1, 0x40);
        reg(5, 0x10);
        vram_at(0x0800);
        const uint8_t sat[] = {
            0, 8, 1, variant == 3 ? 15 : 0,
            0, 8, variant == 0 ? 2 : 1, variant == 2 ? 15 : 0,
            0xd0,
        };
        for (unsigned i = 0; i < sizeof sat; ++i)
            sms_vdp_data_write(&v, sat[i]);
        vram_at(0x0008);
        sms_vdp_data_write(&v, 0x80);
        sms_vdp_run(&v, line_pos(3));
        CHECK_EQ(v.pixels[SMS_VDP_W + 8], variant >= 2 ? 0x3f : 0);
        CHECK_EQ(sms_vdp_status(&v) & 0x60u, variant == 0 ? 0 : 0x20);
        CHECK_EQ(sms_vdp_status(&v) & 0x60u, 0);
    }
}

TEST(vdp_original_mode4_zoom_doubles_every_y_but_only_early_x)
{
    static const unsigned sizes[] = {2, 4, 5, 6, 8};
    for (unsigned n = 0; n < sizeof sizes / sizeof sizes[0]; ++n) {
        unsigned count = sizes[n];
        mode4_alias_scene(SMS_VDP_MS, 1, 4, 0x41);
        reg(5, 0x7f);
        mode4_pattern_row(3, 0, (const uint8_t[]){0, 0, 0x80, 0});
        mode4_pattern_row(3, 1, (const uint8_t[]){0, 0x40, 0, 0});
        mode4_pattern_row(3, 7, (const uint8_t[]){0, 0x80, 0, 0});
        for (unsigned i = 0; i < count; ++i)
            mode4_sprite_slot(i, 0, (uint8_t)(16 + i * 24), 3);
        mode4_sprite_slot(count, 0xd0, 0, 0);
        sms_vdp_run(&v, line_pos(18));
        for (unsigned i = 0; i < count; ++i) {
            unsigned x = 16 + i * 24;
            CHECK_EQ(v.pixels[SMS_VDP_W + x], 20);
            CHECK_EQ(v.pixels[2 * SMS_VDP_W + x], 20);
            CHECK_EQ(v.pixels[SMS_VDP_W + x + 1], i + 4 < count ? 20 : 0);
            CHECK_EQ(v.pixels[2 * SMS_VDP_W + x + 1], i + 4 < count ? 20 : 0);
            unsigned next_x = x + (i + 4 < count ? 2u : 1u);
            CHECK_EQ(v.pixels[3 * SMS_VDP_W + next_x], 18);
            CHECK_EQ(v.pixels[4 * SMS_VDP_W + next_x], 18);
            CHECK_EQ(v.pixels[15 * SMS_VDP_W + x], 18);
            CHECK_EQ(v.pixels[16 * SMS_VDP_W + x], 18);
            CHECK_EQ(v.pixels[17 * SMS_VDP_W + x], 0);
        }
    }
}

TEST(vdp_original_mode4_zoom_counts_transparent_followers)
{
    mode4_alias_scene(SMS_VDP_MS, 1, 4, 0x41);
    reg(5, 0x7f);
    mode4_pattern_row(3, 0, (const uint8_t[]){0, 0, 0x80, 0});
    mode4_sprite_slot(3, 0x50, 100, 3);
    for (unsigned n = 0; n < 6; ++n)
        mode4_sprite_slot(n < 3 ? n : n + 1, 0, (uint8_t)(16 + n * 24), n < 3 ? 3 : 4);
    mode4_sprite_slot(7, 0xd0, 0, 0);
    sms_vdp_run(&v, line_pos(3));
    for (unsigned n = 0; n < 3; ++n) {
        unsigned x = 16 + n * 24;
        CHECK_EQ(v.pixels[SMS_VDP_W + x], 20);
        CHECK_EQ(v.pixels[SMS_VDP_W + x + 1], n < 2 ? 20 : 0);
    }
    CHECK_EQ(v.pixels[SMS_VDP_W + 88], 0);
}

TEST(vdp_later_mode4_zoom_doubles_every_tall_sprite_in_both_axes)
{
    static const struct {
        sms_vdp_mode mode;
        uint16_t top, bottom;
    } kinds[] = {{SMS_VDP_MS, 20, 18}, {SMS_VDP_GG, 20, 18}, {SMS_VDP_GG_MS, 0x550, 0x50a}};
    for (unsigned p = 0; p < sizeof kinds / sizeof kinds[0]; ++p) {
        for (unsigned zoom = 0; zoom < 2; ++zoom) {
            mode4_alias_scene(kinds[p].mode, 2, 4, (uint8_t)(0x42 | zoom));
            mode4_pattern_row(2, 0, (const uint8_t[]){0, 0, 0xff, 0});
            mode4_pattern_row(3, 0, (const uint8_t[]){0, 0xff, 0, 0});
            mode4_pattern_row(3, 7, (const uint8_t[]){0, 0xff, 0, 0});
            for (unsigned n = 0; n < 8; ++n)
                mode4_sprite_slot(n, 0, (uint8_t)(16 + n * 24), 3);
            mode4_sprite_slot(8, 0xd0, 0, 0);
            sms_vdp_run(&v, line_pos(34));
            unsigned width = zoom ? 16u : 8u;
            unsigned height = zoom ? 32u : 16u;
            for (unsigned n = 0; n < 8; ++n) {
                unsigned x = 16 + n * 24;
                CHECK_EQ(v.pixels[SMS_VDP_W + x + width - 1], kinds[p].top);
                CHECK_EQ(v.pixels[SMS_VDP_W + x + width], 0);
                CHECK_EQ(v.pixels[2 * SMS_VDP_W + x], zoom ? kinds[p].top : 0);
                CHECK_EQ(v.pixels[(1u + height / 2u) * SMS_VDP_W + x], kinds[p].bottom);
                CHECK_EQ(v.pixels[height * SMS_VDP_W + x], kinds[p].bottom);
                CHECK_EQ(v.pixels[(height + 1u) * SMS_VDP_W + x], 0);
            }
        }
    }
}

TEST(vdp_mode4_collision_requires_opaque_pixels_and_clears_on_status_read)
{
    for (unsigned variant = 0; variant < 3; ++variant) {
        mode4_name_scene(SMS_VDP_MS);
        if (variant == 2)
            reg(1, 0);
        mode4_sprite_slot(0, 0xff, 16, 2);
        mode4_sprite_slot(1, 0xff, 16, 3);
        vram_at(0x3f02);
        sms_vdp_data_write(&v, 0xd0);
        mode4_pattern_row(2, 0, (const uint8_t[]){0x80, 0, 0, 0});
        mode4_pattern_row(3, 0, (const uint8_t[]){0, variant == 1 ? 0 : 0x80, 0, 0});
        sms_vdp_run(&v, line_pos(2));
        CHECK_EQ(v.pixels[16], variant == 2 ? 16 : 17);
        CHECK_EQ(sms_vdp_status(&v) & 0x60u, variant == 0 ? 0x20u : 0);
        CHECK_EQ(sms_vdp_status(&v) & 0x60u, 0);
    }
}

TEST(vdp_tile_bulk_matches_single_dot_catch_up)
{
    static sms_vdp dot;
    for (unsigned variant = 0; variant < 16; variant++) {
        reset(SMS_VDP_MS);
        v.display = variant != 7;
        v.video_mode = variant & 8 ? 0 : 8;
        v.name_table = 14;
        v.sprite_attr = 0x7e;
        v.revision = 1 + (variant & 1);
        v.hscroll = variant == 6 ? 3 : 8 * variant;
        v.vscroll = 219;
        v.vscroll_lock = variant & 2;
        v.left_clip = variant & 4;
        for (unsigned i = 0; i < sizeof v.vram; i++)
            v.vram[i] = (uint8_t)(i * 79 + (i >> 6));
        v.vram[0x3f00] = 0xd0;
        for (unsigned i = 0; i < 32; i++)
            v.cram[i] = (uint16_t)i;
        dot = v;
        for (unsigned line = 0; line < 10; line++) {
            uint64_t pos = line_pos(line);
            sms_vdp_run(&v, pos + 18);
            sms_vdp_run(&v, pos + 511);
            for (unsigned h = 0; h < 512; h++)
                sms_vdp_run(&dot, pos + h);
            for (unsigned x = 0; x < SMS_VDP_W; x++) {
                unsigned i = line * SMS_VDP_W + x;
                CHECK_EQ(v.pixels[i], dot.pixels[i]);
            }
            CHECK_EQ(v.collision, dot.collision);
        }
    }
}
