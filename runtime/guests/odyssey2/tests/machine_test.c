/**
 * @file machine_test.c
 * @brief The Odyssey 2 machine on synthetic data (a made-up BIOS, character
 * ROM and cartridge images): grid, sprite and character pixels, sprite
 * collisions with the grid and with each other, a register write in the
 * middle of a frame, the vertical blank interrupt into the MCS-48 hook at
 * its cycle, T1 as the blank signal, the sound shift register at the sample
 * level, the keyboard and joystick scan, the four boards and the frame rate.
 */
#include "odyssey2.h"
#include "runner.h"

static odyssey2 m;
static o2_vdc v;
static uint8_t mem[RL_MCS48_WINDOW];
static uint8_t bios[O2_BIOS_SIZE];
static uint8_t charset[O2_VDC_CHARSET_SIZE];
static uint8_t rom[0x4000];
static uint32_t pic[O2_VDC_HEIGHT * O2_VDC_WIDTH];

static void boot(o2_board board, size_t rom_len, o2_region region)
{
    for (size_t i = 0; i < sizeof bios; i++)
        bios[i] = (uint8_t)(i ^ 0xA5);
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i >> 8);
    CHECK_EQ(odyssey2_init(&m, mem, bios, sizeof bios, charset, rom, rom_len, board, region, 44100), 0);
}

static void frame(void)
{
    o2_vdc_advance(&v, (v.px / o2_vdc_frame_pixels(&v) + 1u) * o2_vdc_frame_pixels(&v));
    o2_vdc_render(&v, pic, O2_VDC_WIDTH);
}

static uint32_t at(int x, int y) { return pic[y * (int)O2_VDC_WIDTH + x]; }

static void vdc_boot(o2_vdc_kind kind)
{
    for (size_t i = 0; i < sizeof charset; i++)
        charset[i] = 0;
    o2_vdc_init(&v, kind, charset, 44100);
}

TEST(background_and_grid_pixels)
{
    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_COLOR, 0x07 | 0x08);
    o2_vdc_write(&v, O2_VDC_HGRID0 + 1, 0x01);
    o2_vdc_write(&v, O2_VDC_VGRID + 2, 0x02);
    o2_vdc_write(&v, O2_VDC_CONTROL, O2_CTL_GRID);
    frame();
    CHECK_EQ(at(0, 0), o2_vdc_rgb(4));
    CHECK_EQ(at(58, 24), o2_vdc_rgb(7));
    CHECK_EQ(at(58 + 35, 26), o2_vdc_rgb(7));
    CHECK_EQ(at(58 + 36, 26), o2_vdc_rgb(4));
    CHECK_EQ(at(58, 27), o2_vdc_rgb(4));
    CHECK_EQ(at(90, 48), o2_vdc_rgb(7));
    CHECK_EQ(at(93, 71), o2_vdc_rgb(7));
    CHECK_EQ(at(94, 71), o2_vdc_rgb(4));
    CHECK_EQ(at(90, 72), o2_vdc_rgb(4));
    CHECK_EQ(o2_vdc_read(&v, O2_VDC_HGRID0 + 1), 0);
}

TEST(sprite_pixels_colour_zoom_and_shift)
{
    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, 0x00, 40);
    o2_vdc_write(&v, 0x01, 20);
    o2_vdc_write(&v, 0x02, 0x10);
    o2_vdc_write(&v, 0x80, 0x81);
    o2_vdc_write(&v, 0x04, 80);
    o2_vdc_write(&v, 0x05, 20);
    o2_vdc_write(&v, 0x06, 0x18 | 0x04 | 0x01);
    o2_vdc_write(&v, 0x88, 0x01);
    o2_vdc_write(&v, O2_VDC_CONTROL, O2_CTL_OBJECTS);
    frame();
    CHECK_EQ(at(50, 40), o2_vdc_rgb(10));
    CHECK_EQ(at(51, 41), o2_vdc_rgb(10));
    CHECK_EQ(at(52, 40), o2_vdc_rgb(0));
    CHECK_EQ(at(64, 40), o2_vdc_rgb(10));
    CHECK_EQ(at(65, 40), o2_vdc_rgb(10));
    CHECK_EQ(at(50, 42), o2_vdc_rgb(0));
    CHECK_EQ(at(51, 80), o2_vdc_rgb(0));
    CHECK_EQ(at(52, 80), o2_vdc_rgb(11));
    CHECK_EQ(at(55, 83), o2_vdc_rgb(11));
    CHECK_EQ(at(56, 80), o2_vdc_rgb(0));
    CHECK_EQ(o2_vdc_read(&v, 0x00), 0);
}

TEST(single_and_quad_characters_from_the_charset)
{
    vdc_boot(O2_VDC_8244);
    for (int r = 0; r < 8; r++) {
        charset[0x10 + r] = 0x80;
        charset[0x30 + r] = 0x01;
    }
    o2_vdc_write(&v, 0x10, 0x20);
    o2_vdc_write(&v, 0x11, 30);
    o2_vdc_write(&v, 0x12, 0x00);
    o2_vdc_write(&v, 0x13, 0x06);
    o2_vdc_write(&v, 0x40, 0x40);
    o2_vdc_write(&v, 0x41, 10);
    for (int j = 0; j < 4; j++) {
        o2_vdc_write(&v, (uint8_t)(0x42 + 4 * j), 0x10);
        o2_vdc_write(&v, (uint8_t)(0x43 + 4 * j), 0x02);
    }
    o2_vdc_write(&v, O2_VDC_CONTROL, O2_CTL_OBJECTS);
    frame();
    CHECK_EQ(at(70, 0x20), o2_vdc_rgb(11));
    CHECK_EQ(at(71, 0x20 + 13), o2_vdc_rgb(11));
    CHECK_EQ(at(70, 0x20 + 14), o2_vdc_rgb(0));
    CHECK_EQ(at(72, 0x20), o2_vdc_rgb(0));
    CHECK_EQ(at(84, 0x20), o2_vdc_rgb(0));
    for (int j = 0; j < 4; j++) {
        CHECK_EQ(at(30 + 16 * j + 14, 0x40), o2_vdc_rgb(9));
        CHECK_EQ(at(30 + 16 * j, 0x40), o2_vdc_rgb(0));
    }
}

TEST(sprite_over_grid_and_sprite_over_sprite_collide)
{
    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_HGRID0 + 1, 0x01);
    o2_vdc_write(&v, 0x00, 24);
    o2_vdc_write(&v, 0x01, 25);
    o2_vdc_write(&v, 0x80, 0x01);
    o2_vdc_write(&v, O2_VDC_COLLISION, 0x20);
    o2_vdc_write(&v, O2_VDC_CONTROL, O2_CTL_GRID | O2_CTL_OBJECTS);
    frame();
    CHECK_EQ(o2_vdc_read(&v, O2_VDC_COLLISION) & 0x01, 0x01);
    CHECK_EQ(o2_vdc_read(&v, O2_VDC_COLLISION), 0);

    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, 0x00, 100);
    o2_vdc_write(&v, 0x01, 50);
    o2_vdc_write(&v, 0x80, 0x01);
    o2_vdc_write(&v, 0x04, 100);
    o2_vdc_write(&v, 0x05, 50);
    o2_vdc_write(&v, 0x88, 0x01);
    o2_vdc_write(&v, 0x08, 150);
    o2_vdc_write(&v, 0x09, 90);
    o2_vdc_write(&v, 0x90, 0x01);
    o2_vdc_write(&v, O2_VDC_COLLISION, 0x01);
    o2_vdc_write(&v, O2_VDC_CONTROL, O2_CTL_OBJECTS);
    frame();
    CHECK_EQ(o2_vdc_read(&v, O2_VDC_COLLISION), 0x02);

    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, 0x00, 100);
    o2_vdc_write(&v, 0x01, 50);
    o2_vdc_write(&v, 0x80, 0x01);
    o2_vdc_write(&v, 0x04, 100);
    o2_vdc_write(&v, 0x05, 60);
    o2_vdc_write(&v, 0x88, 0x01);
    o2_vdc_write(&v, O2_VDC_COLLISION, 0x01);
    o2_vdc_write(&v, O2_VDC_CONTROL, O2_CTL_OBJECTS);
    frame();
    CHECK_EQ(o2_vdc_read(&v, O2_VDC_COLLISION), 0);
}

TEST(mid_frame_write_changes_only_later_lines)
{
    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_COLOR, 0x08);
    o2_vdc_advance(&v, 100u * 455u);
    o2_vdc_write(&v, O2_VDC_COLOR, 0x20);
    frame();
    CHECK_EQ(at(0, 0), o2_vdc_rgb(4));
    CHECK_EQ(at(359, 99), o2_vdc_rgb(4));
    CHECK_EQ(at(0, 100), o2_vdc_rgb(1));
    CHECK_EQ(at(359, 242), o2_vdc_rgb(1));
    o2_vdc_advance(&v, v.px + 100u * 455u + 180u);
    o2_vdc_write(&v, O2_VDC_COLOR, 0x10);
    frame();
    CHECK_EQ(at(179, 100), o2_vdc_rgb(1));
    CHECK_EQ(at(180, 100), o2_vdc_rgb(2));
    CHECK_EQ(at(0, 101), o2_vdc_rgb(2));
}

TEST(vblank_interrupt_reaches_the_mcs48_hook_at_its_cycle)
{
    static const rl_guest_desc guest = {.name = "odyssey2-test", .page_size = 0x1000, .address_bits = 17,
                                        .tick_hz = 357955};
    CHECK(rl_core_init(&guest, rl_mcs48_cpu()) == 0);
    struct rl_thread *th = rl_thread_alloc();
    CHECK(th != NULL);
    rl_ctx *c = th->ctx;
    boot(O2_BOARD_STANDARD, 0x800, O2_NTSC);
    uint64_t irq_px = 242u * 455u + 365u;
    uint64_t due = (irq_px + 19u) / 20u;
    CHECK_EQ(due, 5524u);
    CHECK_EQ(odyssey2_next_event(&m), due);
    odyssey2_catch_up(&m, due - 1u);
    CHECK(!odyssey2_int_pin(&m));
    c->ints = odyssey2_ints(&m);
    c->xie = 1;
    rl_irq_hook *hook = rl_mcs48_irq_hook();
    CHECK_EQ(hook(c, mem, 0x123), RL_NO_IRQ);
    odyssey2_catch_up(&m, due);
    CHECK(odyssey2_int_pin(&m));
    CHECK_EQ(rl_mcs48_bus_read(odyssey2_bus(&m), RL_MCS48_INT, due), 1u);
    CHECK_EQ(hook(c, mem, 0x123), RL_MCS48_ENTRY + RL_MCS48_ENTRY_EXTERNAL);
    CHECK_EQ(c->pc, 0x123);
    odyssey2_port_out(&m, 1, 0x37, due + 1u);
    CHECK_EQ(odyssey2_movx_read(&m, O2_VDC_STATUS, due + 2u) & 0x08, 0x08);
    CHECK(!odyssey2_int_pin(&m));
    rl_thread_free(th);
}

TEST(t1_follows_the_blank_signal)
{
    boot(O2_BOARD_STANDARD, 0x800, O2_NTSC);
    CHECK_EQ(odyssey2_test(&m, 1, 0), 1);
    CHECK_EQ(odyssey2_test(&m, 1, 228), 0);
    CHECK_EQ(odyssey2_test(&m, 1, 246), 1);
    CHECK_EQ(odyssey2_test(&m, 1, 251), 0);
    CHECK_EQ(odyssey2_test(&m, 1, (243u * 455u) / 20u), 1);
    CHECK_EQ(odyssey2_test(&m, 0, 6000), 0);
    const rl_mcs48_bus *bus = odyssey2_bus(&m);
    CHECK_EQ(rl_mcs48_bus_read(bus, RL_MCS48_T1, 6000), 1u);
}

static unsigned rising_edges(o2_vdc *d, unsigned lines)
{
    static int16_t buf[2 * 4096];
    unsigned edges = 0;
    int16_t last = 0;
    uint64_t end = d->px + (uint64_t)lines * 455u;
    while (d->px < end) {
        uint64_t step = d->px + 40u * 455u;
        o2_vdc_advance(d, step < end ? step : end);
        size_t n = o2_vdc_audio_take(d, buf, 4096);
        for (size_t i = 0; i < n; i++) {
            if (buf[2 * i] && !last)
                edges++;
            last = buf[2 * i];
        }
    }
    return edges;
}

TEST(sound_tone_frequency_volume_and_noise_at_the_sample_level)
{
    static int16_t buf[2 * 4096];
    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_SHIFT3, 0x01);
    o2_vdc_write(&v, O2_VDC_SOUND, 0x8F);
    CHECK_EQ(rising_edges(&v, 4u * 384u), 4u);
    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_SHIFT3, 0x01);
    o2_vdc_write(&v, O2_VDC_SOUND, 0xAF);
    CHECK_EQ(rising_edges(&v, 4u * 384u), 16u);

    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_SHIFT3, 0xFF);
    o2_vdc_write(&v, O2_VDC_SHIFT2, 0xFF);
    o2_vdc_write(&v, O2_VDC_SHIFT1, 0xFF);
    o2_vdc_write(&v, O2_VDC_SOUND, 0x88);
    o2_vdc_advance(&v, 40u * 455u);
    size_t n = o2_vdc_audio_take(&v, buf, 4096);
    CHECK(n > 0);
    CHECK_EQ(buf[2 * (n - 1)], O2_VDC_SOUND_LEVEL / 2);
    CHECK_EQ(buf[2 * (n - 1) + 1], O2_VDC_SOUND_LEVEL / 2);
    o2_vdc_write(&v, O2_VDC_SOUND, 0x08);
    o2_vdc_advance(&v, v.px + 455u);
    n = o2_vdc_audio_take(&v, buf, 4096);
    CHECK_EQ(buf[2 * (n - 1)], 0);

    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_SHIFT3, 0x5A);
    o2_vdc_write(&v, O2_VDC_SHIFT2, 0x3C);
    o2_vdc_write(&v, O2_VDC_SHIFT1, 0x81);
    o2_vdc_write(&v, O2_VDC_SOUND, 0xAF);
    o2_vdc_advance(&v, (4u * 24u + 2u) * 455u);
    uint32_t tone = v.reg[O2_VDC_SHIFT3] | (uint32_t)v.reg[O2_VDC_SHIFT2] << 8 | (uint32_t)v.reg[O2_VDC_SHIFT1] << 16;
    CHECK_EQ(tone, 0x813C5Au);
    vdc_boot(O2_VDC_8244);
    o2_vdc_write(&v, O2_VDC_SHIFT3, 0x5A);
    o2_vdc_write(&v, O2_VDC_SHIFT2, 0x3C);
    o2_vdc_write(&v, O2_VDC_SHIFT1, 0x81);
    o2_vdc_write(&v, O2_VDC_SOUND, 0xBF);
    o2_vdc_advance(&v, (4u * 24u + 2u) * 455u);
    uint32_t noise = v.reg[O2_VDC_SHIFT3] | (uint32_t)v.reg[O2_VDC_SHIFT2] << 8 | (uint32_t)v.reg[O2_VDC_SHIFT1] << 16;
    CHECK(noise != 0x813C5Au);
    uint32_t s = 0x813C5Au;
    for (int i = 0; i < 24; i++) {
        uint32_t out = s & 1u, fb = out;
        s >>= 1;
        fb ^= s >> 4 & 1u;
        s = (s & ~0x8000u) | fb << 15;
        s |= fb << 23;
    }
    CHECK_EQ(noise, s);
}

TEST(keyboard_and_joysticks_through_the_scan)
{
    boot(O2_BOARD_STANDARD, 0x800, O2_NTSC);
    uint8_t keys[8] = {0};
    keys[0] = 0x20;
    keys[3] = 0x0C;
    odyssey2_set_input(&m, 10, keys, O2_UP | O2_FIRE, O2_LEFT);
    odyssey2_port_out(&m, 1, 0xFF, 11);
    odyssey2_port_out(&m, 2, 0x00, 11);
    CHECK_EQ(odyssey2_port_in(&m, 2, 12), 0xFF);
    CHECK_EQ(odyssey2_port_in(&m, 0, 12), 0xFF);
    odyssey2_port_out(&m, 1, 0xFB, 13);
    CHECK_EQ(odyssey2_port_in(&m, 2, 14), (uint8_t)(5u << 5 | 0x0Fu));
    CHECK_EQ(odyssey2_port_in(&m, 0, 14), (uint8_t)~(O2_UP | O2_FIRE));
    odyssey2_port_out(&m, 2, 0x01, 15);
    CHECK_EQ(odyssey2_port_in(&m, 2, 16), 0xFF);
    CHECK_EQ(odyssey2_port_in(&m, 0, 16), (uint8_t)~O2_LEFT);
    odyssey2_port_out(&m, 2, 0x03, 17);
    CHECK_EQ(odyssey2_port_in(&m, 2, 18), (uint8_t)(2u << 5 | 0x0Fu));
    CHECK_EQ(odyssey2_port_in(&m, 0, 18), 0xFF);
    CHECK_EQ(rl_mcs48_bus_read(odyssey2_bus(&m), RL_MCS48_PORT2, 19), (uint8_t)(2u << 5 | 0x0Fu));
}

TEST(external_bus_decodes_ram_and_vdc_by_p1)
{
    boot(O2_BOARD_STANDARD, 0x800, O2_NTSC);
    odyssey2_port_out(&m, 1, 0xAF, 1);
    odyssey2_movx_write(&m, 0x10, 0x5C, 2);
    odyssey2_movx_write(&m, 0x90, 0x11, 2);
    CHECK_EQ(m.ram[0x10], 0x5C);
    CHECK_EQ(odyssey2_movx_read(&m, 0x10, 3), 0x5C);
    CHECK_EQ(odyssey2_movx_read(&m, 0x90, 3), 0xFF);
    odyssey2_port_out(&m, 1, 0xB7, 4);
    odyssey2_movx_write(&m, O2_VDC_COLOR, 0x38, 5);
    CHECK_EQ(m.vdc.reg[O2_VDC_COLOR], 0x38);
    odyssey2_port_out(&m, 1, 0xF7, 6);
    odyssey2_movx_write(&m, 0x10, 0x00, 7);
    CHECK_EQ(m.ram[0x10], 0x5C);
    CHECK_EQ(m.vdc.lum, 0);
    odyssey2_port_out(&m, 1, 0x37, 8);
    CHECK_EQ(m.vdc.lum, 8);
}

TEST(boards_bank_as_wired)
{
    boot(O2_BOARD_STANDARD, 0x2000, O2_NTSC);
    CHECK_EQ(mem[0x0000], 0xA5);
    CHECK_EQ(mem[0x0400], 0x18);
    odyssey2_port_out(&m, 1, 0xFC, 1);
    CHECK_EQ(mem[0x0400], 0x00);
    CHECK_EQ(mem[0x0BFF], 0x07);
    CHECK_EQ(mem[0x0C00], 0x04);
    odyssey2_port_out(&m, 1, 0xFD, 2);
    CHECK_EQ(mem[0x0400], 0x08);
    boot(O2_BOARD_STANDARD, 0x400, O2_NTSC);
    CHECK_EQ(mem[0x0400], 0x00);
    CHECK_EQ(mem[0x0C00], 0x00);
    CHECK_EQ(mem[0x07FF], 0x03);

    boot(O2_BOARD_PAGE3K, 0x3000, O2_NTSC);
    odyssey2_port_out(&m, 1, 0xFD, 1);
    CHECK_EQ(mem[0x0400], 0x0C);
    CHECK_EQ(mem[0x0BFF], 0x13);
    CHECK_EQ(mem[0x0C00], 0x14);
    CHECK_EQ(mem[0x0FFF], 0x17);

    boot(O2_BOARD_LATCH16K, 0x4000, O2_NTSC);
    CHECK_EQ(mem[0x0400], 0x38);
    odyssey2_port_out(&m, 1, 0xAE, 1);
    CHECK_EQ(mem[0x0400], 0x00);
    odyssey2_movx_write(&m, 0x80, 3, 2);
    CHECK_EQ(mem[0x0400], 0x18);
    CHECK_EQ(mem[0x0C00], 0x1C);
    odyssey2_port_out(&m, 1, 0xBE, 3);
    odyssey2_movx_write(&m, 0x80, 5, 4);
    CHECK_EQ(mem[0x0400], 0x18);
    odyssey2_port_out(&m, 1, 0xAF, 5);
    CHECK_EQ(mem[0x0400], 0x38);

    boot(O2_BOARD_P2DATA, 0x1000, O2_NTSC);
    CHECK_EQ(mem[0x0400], 0x04);
    CHECK_EQ(mem[0x0FFF], 0x0F);
    odyssey2_port_out(&m, 2, 0x09, 1);
    CHECK_EQ(odyssey2_movx_read(&m, 0x80, 2), 0x09);
    odyssey2_port_out(&m, 1, 0xFD, 3);
    CHECK_EQ(odyssey2_movx_read(&m, 0x80, 4), 0xFF);

    CHECK_EQ(odyssey2_init(&m, mem, bios, sizeof bios, charset, rom, 0x1800, O2_BOARD_STANDARD, O2_NTSC, 0), -1);
    CHECK_EQ(odyssey2_init(&m, mem, bios, 0x800, charset, rom, 0x800, O2_BOARD_STANDARD, O2_NTSC, 0), -1);
    CHECK_EQ(odyssey2_init(&m, mem, bios, sizeof bios, charset, rom, 0x800, O2_BOARD_LATCH16K, O2_NTSC, 0), -1);
}

TEST(frames_per_second_ntsc_and_pal)
{
    boot(O2_BOARD_STANDARD, 0x800, O2_NTSC);
    CHECK_EQ(o2_vdc_frame_pixels(&m.vdc), 455u * 263u);
    CHECK_EQ(odyssey2_frame_start(&m, 1), 5984u);
    CHECK_EQ(m.hz_num * 1000u * m.ppc / (m.hz_den * o2_vdc_frame_pixels(&m.vdc)), 59826u);
    odyssey2_catch_up(&m, odyssey2_frame_start(&m, 60) - 1u);
    CHECK_EQ(m.vdc.frames, 59u);
    odyssey2_catch_up(&m, odyssey2_frame_start(&m, 60));
    CHECK_EQ(m.vdc.frames, 60u);
    boot(O2_BOARD_STANDARD, 0x800, O2_PAL);
    CHECK_EQ(o2_vdc_frame_pixels(&m.vdc), 456u * 313u);
    CHECK_EQ(odyssey2_frame_start(&m, 1), 7930u);
    CHECK_EQ(m.hz_num * 1000u * m.ppc / (m.hz_den * o2_vdc_frame_pixels(&m.vdc)), 49701u);
    odyssey2_catch_up(&m, odyssey2_frame_start(&m, 50));
    CHECK_EQ(m.vdc.frames, 50u);
}

TEST(render_gives_the_finished_frame_in_rgb)
{
    boot(O2_BOARD_STANDARD, 0x800, O2_NTSC);
    odyssey2_port_out(&m, 1, 0x37, 0);
    odyssey2_movx_write(&m, O2_VDC_COLOR, 0x38, 0);
    odyssey2_catch_up(&m, odyssey2_frame_start(&m, 1));
    odyssey2_render(&m, pic, O2_VDC_WIDTH);
    CHECK_EQ(pic[0], 0xFFFFFFu);
    CHECK_EQ(pic[O2_VDC_HEIGHT * O2_VDC_WIDTH - 1u], 0xFFFFFFu);
}
