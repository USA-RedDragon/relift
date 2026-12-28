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

TEST(vdp_legacy_multicolor_fetches_four_dot_blocks_and_four_sprites)
{
    for (unsigned profile = 0; profile < 4; ++profile) {
        const sms_vdp_mode mode = profile < 2 ? SMS_VDP_MS : (sms_vdp_mode)(profile - 1);
        uint16_t green = mode == SMS_VDP_MS ? 0x0C : 0x0F0;
        uint16_t blue = mode == SMS_VDP_MS ? 0x30 : 0xF00;
        uint16_t red = mode == SMS_VDP_MS ? 0x03 : 0x00F;
        legacy_scene(profile == 0 ? 1u : 2u, mode, 0x48, 0x09);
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
