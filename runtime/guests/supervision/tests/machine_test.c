/**
 * @file machine_test.c
 * @brief The Supervision machine on synthetic data: bank switching, VRAM to
 * pixels with scroll, field and frame timing, the LCD DMA's copy and cost,
 * the IRQ timer, the frame NMI and its enable, the IRQ status and its
 * acknowledges, the joypad and the link port.
 */
#include "machine.h"
#include "runner.h"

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
    for (uint8_t x = 0; x < 4; x++)
        CHECK_EQ(sv_pixel(&m, x, 0), x);
    CHECK_EQ(sv_pixel(&m, 159, 159), 3);
    CHECK_EQ(sv_pixel(&m, 158, 159), 0);
    static uint32_t pic[SV_LCD_W * SV_LCD_H];
    sv_render(&m, pic, SV_LCD_W);
    CHECK_EQ(pic[0], 0xFFFFFFu);
    CHECK_EQ(pic[1], 0xAAAAAAu);
    CHECK_EQ(pic[2], 0x555555u);
    CHECK_EQ(pic[3], 0x000000u);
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

TEST(sv_display_off_blanks_and_wide_lines_double_the_pitch)
{
    boot(2);
    plot(0, 0, 3, 0x30);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 0, 0), 0);
    boot(2);
    plot(0, 2, 3, 0x30);
    sv_write(&m, 0x2000, 0xC4, 0);
    sv_write(&m, 0x2026, SV_SYS_DISPLAY, 0);
    run_frame();
    CHECK_EQ(sv_pixel(&m, 0, 1), 3);
}

TEST(sv_lcd_dma_copies_and_stalls)
{
    boot(2);
    for (int i = 0; i < 64; i++)
        mem[0x0100 + i] = (uint8_t)(i + 1);
    sv_write(&m, 0x2008, 0x00, 0);
    sv_write(&m, 0x2009, 0x01, 0);
    sv_write(&m, 0x200A, 0x00, 0);
    sv_write(&m, 0x200B, 0x40, 0);
    sv_write(&m, 0x200C, 2, 0);
    uint32_t stall = sv_write(&m, 0x200D, 0x80, 0);
    CHECK_EQ(stall, 32u);
    CHECK_EQ(mem[0x4000], 1);
    CHECK_EQ(mem[0x401F], 32);
    CHECK_EQ(mem[0x4020], 0);
    stall = sv_write(&m, 0x200D, 0x80, 0);
    CHECK_EQ(stall, 4096u);
    CHECK_EQ(mem[0x4020], 33);
    CHECK_EQ(m.dma_faults, 0u);
    sv_write(&m, 0x200B, 0x20, 0);
    sv_write(&m, 0x200C, 1, 0);
    sv_write(&m, 0x200D, 0x80, 0);
    CHECK_EQ(m.dma_faults, 16u);
}

TEST(sv_timer_irq_at_its_clock)
{
    boot(2);
    sv_write(&m, 0x2026, SV_SYS_IRQ, 100);
    sv_write(&m, 0x2023, 3, 1000);
    CHECK_EQ(sv_next_event(&m, 1000), 1000u + 3u * 256u);
    sv_catch_up(&m, 1000 + 3 * 256 - 1);
    CHECK(!sv_irq(&m));
    CHECK_EQ(sv_read(&m, 0x2023, 1000 + 256 + 5), 2);
    sv_catch_up(&m, 1000 + 3 * 256);
    CHECK(sv_irq(&m));
    CHECK_EQ(sv_read(&m, 0x2027, 1000 + 3 * 256), SV_IRQ_TIMER);
    CHECK_EQ(sv_read(&m, 0x2023, 1000 + 3 * 256 + 9999), 0);
    (void)sv_read(&m, 0x2024, 1000 + 3 * 256 + 10000);
    CHECK(!sv_irq(&m));
    sv_write(&m, 0x2026, SV_SYS_IRQ | SV_SYS_SLOW_TIMER, 20000);
    sv_write(&m, 0x2023, 2, 20000);
    sv_catch_up(&m, 20000 + 2 * 16384 - 1);
    CHECK(!sv_irq(&m));
    sv_catch_up(&m, 20000 + 2 * 16384);
    CHECK(sv_irq(&m));
    (void)sv_read(&m, 0x2024, 60000);
    sv_write(&m, 0x2023, 0, 60001);
    CHECK(sv_irq(&m));
    (void)sv_read(&m, 0x2024, 60002);
    sv_write(&m, 0x2026, 0, 60003);
    sv_write(&m, 0x2023, 0, 60004);
    CHECK(!sv_irq(&m));
    CHECK_EQ(sv_read(&m, 0x2027, 60005), SV_IRQ_TIMER);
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

TEST(sv_link_port_reads_idle_high)
{
    boot(2);
    (void)sv_read(&m, 0x2020, 0);
    CHECK_EQ(sv_read(&m, 0x2022, 1), 0xFF);
    sv_write(&m, 0x2021, 0x0C, 2);
    sv_write(&m, 0x2022, 0x01, 3);
    mem[0x10] = 0x50;
    (void)sv_read(&m, 0x0010, 4);
    CHECK_EQ(sv_read(&m, 0x2022, 5), 0x5D);
}
