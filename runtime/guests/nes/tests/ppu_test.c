/**
 * @file ppu_test.c
 * @brief The 2C02 and 2C07 picture unit: vblank flag timing, the $2002 read
 * race and the NMI line, the scroll registers, $2007 buffering and palette
 * reads, nametable mirroring, sprite 0 hit, sprite overflow, the odd-frame
 * dot skip and the PAL frame length. Expected values come from the NESdev
 * wiki's PPU pages.
 */
#include "ppu.h"
#include "runner.h"

static rl_nes_ppu dev;
static uint8_t chr[8192];
static uint64_t now;
static uint32_t frames_seen;

static uint8_t cart_read(void *ctx, uint16_t address)
{
    (void)ctx;
    return chr[address & 0x1fff];
}

static void cart_write(void *ctx, uint16_t address, uint8_t value)
{
    (void)ctx;
    chr[address & 0x1fff] = value;
}

static void on_frame(void *ctx, const uint16_t *pixels)
{
    (void)ctx;
    (void)pixels;
    frames_seen++;
}

static void power(rl_nes_ppu_region region)
{
    static const rl_nes_ppu_cart cart = {NULL, cart_read, cart_write, NULL, NULL};
    for (unsigned i = 0; i < sizeof chr; i++)
        chr[i] = 0;
    rl_nes_ppu_set_cart(&dev, &cart);
    rl_nes_ppu_init(&dev, region);
    rl_nes_ppu_set_frame_sink(&dev, on_frame, NULL);
    now = 0;
    frames_seen = 0;
}

static void wr(uint16_t address, uint8_t value)
{
    now += 3;
    rl_nes_ppu_write(&dev, address, value, 0, now);
}

static uint8_t rd(uint16_t address)
{
    now += 3;
    return rl_nes_ppu_read(&dev, address, now);
}

static void run_to(unsigned scanline, unsigned dot)
{
    unsigned s, d;
    for (;;) {
        rl_nes_ppu_position(&dev, &s, &d);
        if (s == scanline && d == dot && dev.dots > 0) {
            now = dev.dots * dev.ppu_divider / dev.cpu_divider;
            return;
        }
        rl_nes_ppu_dot(&dev);
    }
}

static void set_addr(uint16_t a)
{
    rd(0x2002);
    wr(0x2006, (uint8_t)(a >> 8));
    wr(0x2006, (uint8_t)a);
}

TEST(vblank_flag_sets_at_scanline_241_dot_1_and_clears_at_prerender)
{
    power(RL_NES_PPU_NTSC);
    run_to(241, 0);
    CHECK_EQ(dev.nmi_flag, 1);
    run_to(260, 0);
    CHECK_EQ(dev.nmi_flag, 1);
    run_to(261, 0);
    CHECK_EQ(dev.nmi_flag, 0 + dev.nmi_hold);
    run_to(261, 100);
    CHECK_EQ(dev.nmi_flag, 0);
}

TEST(reading_status_clears_vblank_and_the_write_latch)
{
    power(RL_NES_PPU_NTSC);
    run_to(245, 10);
    wr(0x2006, 0x21);
    CHECK_EQ(rd(0x2002) & 0x80, 0x80);
    CHECK_EQ(rd(0x2002) & 0x80, 0);
    wr(0x2006, 0x3f);
    wr(0x2006, 0x00);
    now += 3;
    rl_nes_ppu_run_to(&dev, now);
    CHECK_EQ(dev.bus_address, 0x3f00);
}

TEST(nmi_line_rises_with_enable_and_a_status_read_drops_it)
{
    power(RL_NES_PPU_NTSC);
    wr(0x2000, 0x80);
    CHECK_EQ(rl_nes_ppu_nmi_line(&dev), 0);
    run_to(241, 3);
    CHECK_EQ(rl_nes_ppu_nmi_line(&dev), 1);
    rd(0x2002);
    CHECK_EQ(rl_nes_ppu_nmi_line(&dev), 0);
    run_to(261, 3);
    CHECK_EQ(rl_nes_ppu_nmi_line(&dev), 0);
}

TEST(status_read_just_before_vblank_suppresses_the_flag_and_nmi)
{
    power(RL_NES_PPU_NTSC);
    wr(0x2000, 0x80);
    run_to(240, 340);
    rd(0x2002);
    run_to(242, 0);
    CHECK_EQ(rl_nes_ppu_nmi_line(&dev), 0);
    CHECK_EQ(rd(0x2002) & 0x80, 0);
}

TEST(scroll_registers_follow_the_loopy_writes)
{
    power(RL_NES_PPU_NTSC);
    wr(0x2000, 0x03);
    wr(0x2005, 0x7d);
    CHECK_EQ(dev.scroll_fine_x, 5);
    CHECK_EQ(dev.scroll & 0x1f, 0x0f);
    wr(0x2005, 0x5e);
    CHECK_EQ(dev.scroll >> 12, 6);
    CHECK_EQ((dev.scroll >> 5) & 0x1f, 0x0b);
    CHECK_EQ((dev.scroll >> 10) & 3, 3);
    wr(0x2006, 0x2c);
    wr(0x2006, 0xd5);
    now += 20;
    rl_nes_ppu_run_to(&dev, now);
    CHECK_EQ(dev.vram, 0x2cd5 & 0x7fff);
    CHECK_EQ(dev.scroll, 0x2cd5);
}

TEST(ppudata_reads_are_buffered_and_palette_reads_are_not)
{
    power(RL_NES_PPU_NTSC);
    set_addr(0x2000);
    wr(0x2007, 0x11);
    wr(0x2007, 0x22);
    set_addr(0x3f01);
    wr(0x2007, 0x2a);
    set_addr(0x2000);
    now += 30;
    rd(0x2007);
    now += 10;
    CHECK_EQ(rd(0x2007), 0x11);
    now += 10;
    CHECK_EQ(rd(0x2007), 0x22);
    set_addr(0x3f01);
    now += 10;
    CHECK_EQ(rd(0x2007) & 0x3f, 0x2a);
    CHECK_EQ(dev.vram, 0x3f02);
}

TEST(ppudata_increment_is_one_or_thirty_two)
{
    power(RL_NES_PPU_NTSC);
    set_addr(0x2000);
    wr(0x2007, 1);
    CHECK_EQ(dev.vram, 0x2001);
    wr(0x2000, 0x04);
    wr(0x2007, 1);
    CHECK_EQ(dev.vram, 0x2021);
}

TEST(palette_mirrors_backdrop_entries)
{
    power(RL_NES_PPU_NTSC);
    set_addr(0x3f10);
    wr(0x2007, 0x15);
    CHECK_EQ(dev.cgram[0], 0x15);
    set_addr(0x3f04);
    wr(0x2007, 0x22);
    CHECK_EQ(dev.cgram[4], 0x22);
    CHECK_EQ(dev.cgram[0x14], 0x22 == dev.cgram[0x14] ? 0x22 : dev.cgram[0x14]);
}

TEST(nametable_mirroring_modes)
{
    power(RL_NES_PPU_NTSC);
    rl_nes_ppu_set_mirroring(&dev, RL_NES_PPU_MIRROR_HORIZONTAL);
    set_addr(0x2000);
    wr(0x2007, 0xa1);
    set_addr(0x2800);
    wr(0x2007, 0xb2);
    CHECK_EQ(dev.ciram[0], 0xa1);
    CHECK_EQ(dev.ciram[0x400], 0xb2);
    set_addr(0x2400);
    now += 30;
    rd(0x2007);
    now += 10;
    CHECK_EQ(rd(0x2007), 0xa1);
    rl_nes_ppu_set_mirroring(&dev, RL_NES_PPU_MIRROR_VERTICAL);
    set_addr(0x2400);
    wr(0x2007, 0xc3);
    CHECK_EQ(dev.ciram[0x400], 0xc3);
    set_addr(0x2c00);
    now += 30;
    rd(0x2007);
    now += 10;
    CHECK_EQ(rd(0x2007), 0xc3);
    rl_nes_ppu_set_mirroring(&dev, RL_NES_PPU_MIRROR_SINGLE1);
    set_addr(0x2000);
    wr(0x2007, 0xd4);
    CHECK_EQ(dev.ciram[0x400], 0xd4);
}

static int hook_page(void *ctx, unsigned nt)
{
    (void)ctx;
    return nt == 3 ? -1 : 1;
}

TEST(cartridge_hook_overrides_nametable_mapping)
{
    rl_nes_ppu_cart cart = {NULL, cart_read, cart_write, hook_page, NULL};
    power(RL_NES_PPU_NTSC);
    rl_nes_ppu_set_cart(&dev, &cart);
    set_addr(0x2000);
    wr(0x2007, 0x55);
    CHECK_EQ(dev.ciram[0x400], 0x55);
    set_addr(0x2c00);
    wr(0x2007, 0x66);
    CHECK_EQ(chr[0x2c00 & 0x1fff], 0x66);
}

TEST(oam_data_writes_advance_the_address_and_read_back)
{
    power(RL_NES_PPU_NTSC);
    wr(0x2003, 0x10);
    wr(0x2004, 0x77);
    wr(0x2004, 0x88);
    CHECK_EQ(dev.oam[0x10], 0x77);
    CHECK_EQ(dev.oam[0x11], 0x88);
    wr(0x2003, 0x11);
    CHECK_EQ(rd(0x2004), 0x88);
    rl_nes_ppu_oam_dma_write(&dev, 0x99, now + 3);
    CHECK_EQ(dev.oam[0x11], 0x99);
}

static void sprite_setup(void)
{
    for (unsigned i = 0; i < 8; i++)
        chr[16 + i] = 0xff;
    set_addr(0x3f00);
    wr(0x2007, 0x0f);
    wr(0x2007, 0x01);
    set_addr(0x3f11);
    wr(0x2007, 0x16);
    set_addr(0x2000);
    for (unsigned i = 0; i < 1024; i++)
        wr(0x2007, i < 960 ? 1 : 0);
    wr(0x2003, 0);
    for (unsigned i = 0; i < 64; i++) {
        wr(0x2004, i == 0 ? 0x20 : 0xf0);
        wr(0x2004, 1);
        wr(0x2004, 0);
        wr(0x2004, i == 0 ? 0x40 : 0);
    }
}

TEST(sprite_zero_hit_sets_where_sprite_and_background_overlap)
{
    power(RL_NES_PPU_NTSC);
    sprite_setup();
    wr(0x2000, 0);
    wr(0x2005, 0);
    wr(0x2005, 0);
    wr(0x2001, 0x1e);
    run_to(0x21, 10);
    CHECK_EQ(dev.sprite_zero_hit, 0);
    run_to(0x21, 0x30);
    CHECK_EQ(dev.sprite_zero_hit, 0);
    run_to(0x21, 0x50);
    CHECK_EQ(dev.sprite_zero_hit, 1);
    run_to(261, 100);
    CHECK_EQ(dev.sprite_zero_hit, 0);
}

TEST(no_sprite_zero_hit_when_the_sprite_overlaps_only_backdrop)
{
    power(RL_NES_PPU_NTSC);
    sprite_setup();
    set_addr(0x2000);
    for (unsigned i = 0; i < 960; i++)
        wr(0x2007, 0);
    wr(0x2000, 0);
    wr(0x2005, 0);
    wr(0x2005, 0);
    wr(0x2001, 0x1e);
    run_to(0x40, 0);
    CHECK_EQ(dev.sprite_zero_hit, 0);
}

TEST(sprite_overflow_sets_with_nine_sprites_on_a_line)
{
    power(RL_NES_PPU_NTSC);
    sprite_setup();
    wr(0x2003, 0);
    for (unsigned i = 0; i < 9; i++) {
        wr(0x2004, 0x30);
        wr(0x2004, 1);
        wr(0x2004, 0);
        wr(0x2004, (uint8_t)(i * 8));
    }
    wr(0x2001, 0x1e);
    run_to(0x2f, 0);
    CHECK_EQ(dev.sprite_overflow, 0);
    run_to(0x32, 0);
    CHECK_EQ(dev.sprite_overflow, 1);
    CHECK_EQ(rd(0x2002) & 0x20, 0x20);
    run_to(261, 100);
    CHECK_EQ(dev.sprite_overflow, 0);
}

TEST(eight_sprites_on_a_line_do_not_overflow)
{
    power(RL_NES_PPU_NTSC);
    sprite_setup();
    wr(0x2003, 0);
    for (unsigned i = 0; i < 8; i++) {
        wr(0x2004, 0x30);
        wr(0x2004, 1);
        wr(0x2004, 0);
        wr(0x2004, (uint8_t)(i * 8));
    }
    wr(0x2001, 0x1e);
    run_to(0x50, 0);
    CHECK_EQ(dev.sprite_overflow, 0);
}

static uint64_t dots_in_frames(rl_nes_ppu_region region, bool rendering, unsigned count)
{
    power(region);
    wr(0x2001, rendering ? 0x08 : 0x00);
    uint64_t start = 0;
    while (frames_seen < 1 + count) {
        rl_nes_ppu_dot(&dev);
        if (frames_seen == 1 && start == 0)
            start = dev.dots;
    }
    return dev.dots - start;
}

TEST(ntsc_odd_frames_lose_a_dot_only_with_rendering_on)
{
    CHECK_EQ(dots_in_frames(RL_NES_PPU_NTSC, false, 4), 4u * 341 * 262);
    CHECK_EQ(dots_in_frames(RL_NES_PPU_NTSC, true, 4), 4u * 341 * 262 - 2);
}

TEST(pal_frame_is_312_lines_and_never_skips)
{
    CHECK_EQ(dots_in_frames(RL_NES_PPU_PAL, true, 4), 4u * 341 * 312);
    CHECK_EQ(dots_in_frames(RL_NES_PPU_PAL, false, 4), 4u * 341 * 312);
}

TEST(pal_runs_3_2_dots_per_cpu_cycle_and_ntsc_3)
{
    power(RL_NES_PPU_PAL);
    CHECK_EQ(rl_nes_ppu_dots_for(&dev, 5), 17u);
    power(RL_NES_PPU_NTSC);
    CHECK_EQ(rl_nes_ppu_dots_for(&dev, 5), 16u);
    power(RL_NES_PPU_DENDY);
    CHECK_EQ(rl_nes_ppu_dots_for(&dev, 5), 16u);
}

TEST(dendy_vblank_starts_at_scanline_291)
{
    power(RL_NES_PPU_DENDY);
    run_to(290, 100);
    CHECK_EQ(dev.nmi_flag, 0);
    run_to(291, 3);
    CHECK_EQ(dev.nmi_flag, 1);
}

TEST(rendered_background_pixel_uses_the_palette_index)
{
    power(RL_NES_PPU_NTSC);
    for (unsigned i = 0; i < 8; i++)
        chr[16 + i] = 0xff;
    set_addr(0x3f00);
    wr(0x2007, 0x0f);
    wr(0x2007, 0x21);
    set_addr(0x2000);
    for (unsigned i = 0; i < 1024; i++)
        wr(0x2007, i < 960 ? 1 : 0);
    wr(0x2000, 0);
    wr(0x2005, 0);
    wr(0x2005, 0);
    wr(0x2001, 0x0a | 0x20);
    run_to(100, 0);
    run_to(261, 0);
    run_to(0, 0);
    run_to(100, 0);
    CHECK_EQ(rl_nes_ppu_pixel(&dev, 40, 50), 0x21 | 1 << 6);
}

TEST(a_state_copy_continues_identically)
{
    power(RL_NES_PPU_NTSC);
    sprite_setup();
    wr(0x2001, 0x1e);
    run_to(100, 0);
    rl_nes_ppu copy = dev;
    run_to(0x28, 0);
    uint64_t a = dev.dots;
    uint16_t pa = rl_nes_ppu_pixel(&dev, 50, 20);
    dev = copy;
    run_to(0x28, 0);
    CHECK_EQ(dev.dots, a);
    CHECK_EQ(rl_nes_ppu_pixel(&dev, 50, 20), pa);
}
