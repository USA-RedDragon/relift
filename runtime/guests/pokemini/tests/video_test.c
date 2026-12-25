/**
 * @file video_test.c
 * @brief The Pokémon Mini PRC and LCD controller on synthetic register
 * sequences: the PRC's registers, counter, divider, interrupts, stall, map
 * and sprite stages and frame copy, and the LCD controller's commands, bus
 * holder, read-modify-write, status, electronic volume and the panel's
 * blended luminance.
 */
#include "pokemini.h"
#include "runner.h"

#include <string.h>

static pokemini m;
static uint8_t mem[POKEMINI_MEM_SIZE];
static uint8_t rom[0x4000];

enum { LOG = 64 };
static struct {
    uint8_t irq;
    uint64_t when;
} raised[LOG];
static unsigned nraised, nframes;
static uint64_t frame_at[LOG];

static void log_irq(void *opaque, uint8_t irq, uint64_t when)
{
    pokemini *mm = opaque;
    if (nraised < LOG) {
        raised[nraised].irq = irq;
        raised[nraised].when = when;
    }
    nraised++;
    pm_irq_raise(&mm->irq, irq);
}

static void log_frame(void *opaque, const uint8_t *frame, uint64_t when)
{
    (void)opaque;
    (void)frame;
    if (nframes < LOG)
        frame_at[nframes] = when;
    nframes++;
}

static void boot(void)
{
    memset(rom, 0, sizeof rom);
    for (unsigned t = 0; t < 256u; t++)
        for (unsigned c = 0; c < 8u; c++)
            rom[0x3000u + t * 8u + c] = (uint8_t)(t ^ (c * 0x11u));
    CHECK_EQ(pokemini_init(&m, mem, rom, sizeof rom), 0);
    m.prc.irq = log_irq;
    m.prc.frame = log_frame;
    nraised = 0;
    nframes = 0;
}

enum { F0 = 56494, FRAME = 55638 };

static uint64_t count_at(uint64_t start, unsigned count)
{
    return start + ((uint64_t)(count - 1u) * FRAME + 64u) / 65u;
}

static uint64_t first(uint8_t irq)
{
    for (unsigned i = 0; i < nraised && i < LOG; i++)
        if (raised[i].irq == irq)
            return raised[i].when;
    return PM_NEVER;
}

TEST(prc_registers_power_on_and_masks)
{
    boot();
    CHECK_EQ(pokemini_io_class(0x80), POKEMINI_IO_PRC);
    CHECK_EQ(pokemini_io_class(0x8F), POKEMINI_IO_PRC);
    CHECK_EQ(pokemini_io_class(0xFE), POKEMINI_IO_LCD);
    CHECK_EQ(pokemini_io_read(&m, 0x81, 0), 0x07);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, 0), 0x00);
    static const uint8_t mask[16] = {0x3F, 0x0F, 0xF8, 0xFF, 0x1F, 0x7F, 0x7F, 0xC0,
                                     0xFF, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    for (unsigned r = 0; r < 16u; r++) {
        if (r == 1u || r == 10u)
            continue;
        pokemini_io_write(&m, (uint8_t)(0x80u + r), 0xFF, 1);
        CHECK_EQ(pokemini_io_read(&m, (uint8_t)(0x80u + r), 1), mask[r]);
    }
    pokemini_io_write(&m, 0x8A, 0x55, 1);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, 1), 0x00);
    CHECK_EQ(m.unhandled[0x80], 0u);
}

TEST(prc_counter_and_frame_length)
{
    boot();
    CHECK_EQ(pokemini_io_read(&m, 0x8A, 855), 0x00);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, 856), 0x01);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, 55638u - 1u), 0x40);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, 55638u), 0x41);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, F0 - 1u), 0x41);
    CHECK_EQ(nframes, 0u);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, F0), 0x01);
    CHECK_EQ(nframes, 1u);
    CHECK_EQ(frame_at[0], F0);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, count_at(F0, 0x02) - 1u), 0x01);
    CHECK_EQ(pokemini_io_read(&m, 0x8A, count_at(F0, 0x02)), 0x02);
    pokemini_catch_up(&m, F0 + 10u * FRAME);
    CHECK_EQ(nframes, 11u);
    CHECK_EQ(frame_at[10] - frame_at[0], 10u * FRAME);
}

TEST(prc_divider_and_frame_interrupt)
{
    boot();
    pokemini_io_write(&m, 0x81, 0x08, 0);
    uint64_t f0 = F0;
    pokemini_catch_up(&m, f0);
    CHECK_EQ(pokemini_io_read(&m, 0x81, f0), 0x18);
    CHECK_EQ(first(PM_PRC_IRQ_FRAME), PM_NEVER);
    pokemini_catch_up(&m, f0 + 55638u);
    CHECK_EQ(first(PM_PRC_IRQ_FRAME), f0 + 55638u);
    CHECK_EQ(pokemini_io_read(&m, 0x81, f0 + 55638u), 0x08);
    CHECK(pm_irq_active(&m.irq, PM_PRC_IRQ_FRAME));
    pokemini_io_write(&m, 0x81, 0x09, f0 + 55638u);
    CHECK_EQ(pokemini_io_read(&m, 0x81, f0 + 2u * 55638u), 0x19);
    pokemini_io_write(&m, 0x81, 0x00, f0 + 2u * 55638u);
    CHECK_EQ(pokemini_io_read(&m, 0x81, f0 + 2u * 55638u), 0x00);
    CHECK_EQ(pokemini_next_event(&m) <= f0 + 3u * 55638u, 1);
}

TEST(prc_copy_interrupt_stall_and_lcd_ram)
{
    boot();
    for (unsigned i = 0; i < 0x300u; i++)
        mem[0x1000u + i] = (uint8_t)(i * 3u);
    pokemini_io_write(&m, 0x81, 0x08, 0);
    pokemini_io_write(&m, 0x80, 0x08, 0);
    uint64_t copy = count_at(F0, PM_PRC_COPY_COUNT);
    CHECK_EQ(pokemini_stall_end(&m, copy - 1u), copy - 1u);
    CHECK_EQ(first(PM_PRC_IRQ_COPY), PM_NEVER);
    uint64_t resume = count_at(F0 + FRAME, 0x03);
    CHECK_EQ(pokemini_stall_end(&m, copy), resume);
    CHECK_EQ(first(PM_PRC_IRQ_COPY), copy);
    CHECK_EQ(pokemini_stall_end(&m, resume - 1u), resume);
    CHECK_EQ(pokemini_stall_end(&m, resume), resume);
    CHECK_EQ(m.prc.renders, 0u);
    CHECK_EQ(m.lcd.ram[0][0], 0x00);
    CHECK_EQ(m.lcd.ram[1][5], (uint8_t)((96u + 5u) * 3u));
    CHECK_EQ(m.lcd.ram[7][95], (uint8_t)(0x2FFu * 3u));
    CHECK_EQ(m.lcd.page, 7);
    CHECK_EQ(m.lcd.column, 96);
}

TEST(prc_stage_enabled_during_its_count_runs_next_clock)
{
    boot();
    pokemini_io_write(&m, 0x81, 0x08, 0);
    uint64_t c18 = count_at(F0, PM_PRC_RENDER_COUNT);
    pokemini_io_write(&m, 0x80, 0x0A, c18 + 10u);
    CHECK_EQ(m.prc.renders, 0u);
    pokemini_catch_up(&m, c18 + 11u);
    CHECK_EQ(m.prc.renders, 1u);
    CHECK_EQ(pokemini_stall_end(&m, c18 + 11u) > c18 + 11u, 1);
    CHECK_EQ(m.prc.stall_from, c18 + 11u);
}

TEST(prc_map_render_sizes_scroll_and_invert)
{
    boot();
    pokemini_io_write(&m, 0x82, 0x00, 0);
    pokemini_io_write(&m, 0x83, 0x30, 0);
    pokemini_io_write(&m, 0x84, 0x00, 0);
    for (unsigned i = 0; i < 24u * 17u; i++)
        mem[0x1360u + i] = (uint8_t)i;
    pokemini_io_write(&m, 0x80, 0x02, 0);
    pm_prc_render(&m.prc);
    CHECK_EQ(mem[0x1000], rom[0x3000]);
    CHECK_EQ(mem[0x1009], rom[0x3000u + 1u * 8u + 1u]);
    CHECK_EQ(mem[0x1000u + 96u], rom[0x3000u + 12u * 8u]);
    pokemini_io_write(&m, 0x86, 0x05, 0);
    CHECK_EQ(pokemini_io_read(&m, 0x86, 0), 0x05);
    CHECK_EQ(m.prc.map_px, 0);
    pokemini_io_write(&m, 0x80, 0x32, 0);
    pokemini_io_write(&m, 0x86, 0x05, 0);
    pokemini_io_write(&m, 0x85, 0x03, 0);
    CHECK_EQ(m.prc.map_px, 5);
    CHECK_EQ(m.prc.map_py, 3);
    pm_prc_render(&m.prc);
    uint8_t top = rom[0x3000u + 0u * 8u + 5u], bottom = rom[0x3000u + 24u * 8u + 5u];
    CHECK_EQ(mem[0x1000], (uint8_t)(top >> 3 | bottom << 5));
    pokemini_io_write(&m, 0x80, 0x33, 0);
    pm_prc_render(&m.prc);
    CHECK_EQ(mem[0x1000], (uint8_t)~(top >> 3 | bottom << 5));
    pokemini_io_write(&m, 0x85, 0x7F, 0);
    CHECK_EQ(m.prc.map_py, 3);
    CHECK_EQ(pokemini_io_read(&m, 0x85, 0), 0x7F);
}

TEST(prc_sprites_mask_flip_invert_and_order)
{
    boot();
    memset(rom + 0x3000, 0, 16u * 8u);
    for (unsigned c = 0; c < 8u; c++) {
        rom[0x3000u + 0u * 8u + c] = 0x0F;
        rom[0x3000u + 2u * 8u + c] = 0xFF;
        rom[0x3000u + 8u * 8u + c] = 0x00;
        rom[0x3000u + 10u * 8u + c] = (uint8_t)(1u << c);
    }
    CHECK_EQ(pokemini_init(&m, mem, rom, sizeof rom), 0);
    memset(mem + 0x1000, 0xAA, 0x300);
    memset(mem + 0x1300, 0, 0x60);
    pokemini_io_write(&m, 0x87, 0x00, 0);
    pokemini_io_write(&m, 0x88, 0x30, 0);
    pokemini_io_write(&m, 0x80, 0x04, 0);
    mem[0x1300] = 16;
    mem[0x1301] = 16;
    mem[0x1302] = 0;
    mem[0x1303] = 0x08;
    pm_prc_render(&m.prc);
    CHECK_EQ(mem[0x1000], (uint8_t)((0xAAu & 0x0Fu) | 0xF0u));
    mem[0x1303] = 0x0C;
    memset(mem + 0x1000, 0xAA, 0x300);
    pm_prc_render(&m.prc);
    CHECK_EQ(mem[0x1000], 0x0A);
    mem[0x1301] = 20;
    mem[0x1303] = 0x08;
    memset(mem + 0x1000, 0x00, 0x300);
    pm_prc_render(&m.prc);
    CHECK_EQ(mem[0x1000], 0x00);
    CHECK_EQ(mem[0x1000u + 96u], 0x0F);
    mem[0x1301] = 16;
    mem[0x1304] = 16;
    mem[0x1305] = 16;
    mem[0x1306] = 1;
    mem[0x1307] = 0x08;
    mem[0x1302] = 0;
    mem[0x1303] = 0x08;
    memset(mem + 0x1000, 0x00, 0x300);
    pm_prc_render(&m.prc);
    CHECK_EQ(mem[0x1000], 0xF1);
    CHECK_EQ(mem[0x1001], 0xF2);
    mem[0x1303] = 0x0B;
    mem[0x1307] = 0x00;
    memset(mem + 0x1000, 0xAA, 0x300);
    pm_prc_render(&m.prc);
    CHECK_EQ(mem[0x1000u + 96u + 8u], (uint8_t)((0xAAu & 0xF0u) | 0x0Fu));
    CHECK_EQ(mem[0x1000u + 8u], 0x00);
    CHECK_EQ(mem[0x1000], 0x00);
}

TEST(lcd_commands_data_and_bus_holder)
{
    boot();
    pm_lcd *l = &m.lcd;
    CHECK_EQ(pokemini_io_read(&m, 0xFE, 0), 0x60);
    pokemini_io_write(&m, 0xFE, 0xB2, 0);
    pokemini_io_write(&m, 0xFE, 0x15, 0);
    pokemini_io_write(&m, 0xFE, 0x03, 0);
    CHECK_EQ(l->page, 2);
    CHECK_EQ(l->column, 0x53);
    pokemini_io_write(&m, 0xFF, 0x11, 0);
    pokemini_io_write(&m, 0xFF, 0x22, 0);
    CHECK_EQ(l->ram[2][0x53], 0x11);
    CHECK_EQ(l->ram[2][0x54], 0x22);
    pokemini_io_write(&m, 0xFE, 0x15, 0);
    pokemini_io_write(&m, 0xFE, 0x03, 0);
    CHECK_EQ(pokemini_io_read(&m, 0xFF, 0), 0x22);
    CHECK_EQ(pokemini_io_read(&m, 0xFF, 0), 0x11);
    CHECK_EQ(pokemini_io_read(&m, 0xFF, 0), 0x22);
    pokemini_io_write(&m, 0xFE, 0x18, 0);
    pokemini_io_write(&m, 0xFE, 0x03, 0);
    for (unsigned i = 0; i < 4u; i++)
        pokemini_io_write(&m, 0xFF, 0x77, 0);
    CHECK_EQ(l->column, 131);
    CHECK_EQ(l->ram[2][131], 0x77);
    pokemini_io_write(&m, 0xFE, 0xB8, 0);
    pokemini_io_write(&m, 0xFE, 0x00, 0);
    pokemini_io_write(&m, 0xFE, 0x10, 0);
    pokemini_io_write(&m, 0xFF, 0xFF, 0);
    (void)pokemini_io_read(&m, 0xFF, 0);
    pokemini_io_write(&m, 0xFE, 0x00, 0);
    (void)pokemini_io_read(&m, 0xFF, 0);
    CHECK_EQ(pokemini_io_read(&m, 0xFF, 0), 0x01);
}

TEST(lcd_read_modify_write_adc_and_reset)
{
    boot();
    pm_lcd *l = &m.lcd;
    pokemini_io_write(&m, 0xFE, 0xB0, 0);
    pokemini_io_write(&m, 0xFE, 0x14, 0);
    pokemini_io_write(&m, 0xFE, 0x00, 0);
    pokemini_io_write(&m, 0xFE, 0xE0, 0);
    pokemini_io_write(&m, 0xFE, 0x10, 0);
    CHECK_EQ(l->column, 0x40);
    (void)pokemini_io_read(&m, 0xFF, 0);
    (void)pokemini_io_read(&m, 0xFF, 0);
    CHECK_EQ(l->column, 0x40);
    pokemini_io_write(&m, 0xFF, 0x5A, 0);
    pokemini_io_write(&m, 0xFF, 0x5B, 0);
    CHECK_EQ(l->column, 0x42);
    pokemini_io_write(&m, 0xFE, 0xEE, 0);
    CHECK_EQ(l->column, 0x40);
    CHECK_EQ(l->ram[0][0x41], 0x5B);
    pokemini_io_write(&m, 0xFE, 0xA1, 0);
    CHECK_EQ(pokemini_io_read(&m, 0xFE, 0), 0x20);
    pokemini_io_write(&m, 0xFE, 0x00, 0);
    pokemini_io_write(&m, 0xFE, 0x10, 0);
    pokemini_io_write(&m, 0xFF, 0x99, 0);
    CHECK_EQ(l->ram[0][131], 0x99);
    pokemini_io_write(&m, 0xFE, 0xAF, 0);
    pokemini_io_write(&m, 0xFE, 0x47, 0);
    pokemini_io_write(&m, 0xFE, 0xA3, 0);
    pokemini_io_write(&m, 0xFE, 0xE2, 0);
    CHECK_EQ(l->on, 1);
    CHECK_EQ(l->adc, 1);
    CHECK_EQ(l->bias, 1);
    CHECK_EQ(l->start, 0);
    CHECK_EQ(l->column, 0);
    CHECK_EQ(l->volume, 0x20);
    CHECK_EQ(l->ram[0][131], 0x99);
    pm_lcd_reset(l, PM_LCD_PM_ALL);
    CHECK_EQ(pm_lcd_status(l), 0x40);
    l->on = 1;
    l->adc = 1;
    pm_lcd_command(l, 0xE2);
    CHECK_EQ(l->on, 0);
    CHECK_EQ(l->adc, 0);
}

TEST(lcd_electronic_volume_and_two_byte_commands)
{
    boot();
    pm_lcd *l = &m.lcd;
    CHECK_EQ(l->volume, 0x20);
    pokemini_io_write(&m, 0xFE, 0x81, 0);
    pokemini_io_write(&m, 0xFE, 0xAE, 0);
    CHECK_EQ(l->volume, 0x2E);
    CHECK_EQ(l->on, 0);
    pokemini_io_write(&m, 0xFE, 0x81, 0);
    pokemini_io_write(&m, 0xFF, 0x05, 0);
    CHECK_EQ(l->volume, 0x05);
    CHECK_EQ(l->dark1, 11);
    pokemini_io_write(&m, 0xFE, 0x81, 0);
    CHECK_EQ(pokemini_io_read(&m, 0xFF, 0), 0x00);
    CHECK_EQ(l->volume, 0x3F);
    pokemini_io_write(&m, 0xFE, 0xAD, 0);
    pokemini_io_write(&m, 0xFE, 0x03, 0);
    CHECK_EQ(l->indicator, 1);
    CHECK_EQ(l->indicator_mode, 3);
    CHECK_EQ(l->column, 0);
    pokemini_io_write(&m, 0xFE, 0xAC, 0);
    CHECK_EQ(l->indicator, 0);
    pokemini_io_write(&m, 0xFE, 0x25, 0);
    CHECK_EQ(l->ratio, 5);
    pokemini_io_write(&m, 0xFE, 0xF1, 0);
    CHECK_EQ(l->test, 1);
    pokemini_io_write(&m, 0xFE, 0xE3, 0);
    CHECK_EQ(l->test, 0);
}

TEST(lcd_panel_window_start_scan_and_blend)
{
    boot();
    pm_lcd *l = &m.lcd;
    pm_lcd_command(l, 0x2F);
    pm_lcd_command(l, 0xAF);
    pm_lcd_command(l, 0x81);
    pm_lcd_command(l, 0x3F);
    l->ram[0][3] = 0x01;
    l->ram[0][4] = 0x02;
    CHECK(pm_lcd_lit(l, 3, 0));
    CHECK(!pm_lcd_lit(l, 4, 0));
    pm_lcd_command(l, 0x41);
    CHECK(pm_lcd_lit(l, 4, 0));
    CHECK(pm_lcd_lit(l, 3, 63));
    pm_lcd_command(l, 0xC8);
    CHECK(pm_lcd_lit(l, 4, 63));
    CHECK(pm_lcd_lit(l, 3, 62) == 0);
    pm_lcd_command(l, 0x40);
    CHECK(pm_lcd_lit(l, 3, 63));
    pm_lcd_command(l, 0xC0);
    pm_lcd_command(l, 0xA7);
    CHECK(!pm_lcd_lit(l, 3, 0));
    CHECK(pm_lcd_lit(l, 5, 0));
    pm_lcd_command(l, 0xA5);
    CHECK(pm_lcd_lit(l, 3, 0));
    pm_lcd_command(l, 0xA4);
    pm_lcd_command(l, 0xA6);
    pm_lcd_command(l, 0x2B);
    CHECK(!pm_lcd_lit(l, 3, 0));
    pm_lcd_command(l, 0x2F);
    pm_lcd_refresh(l);
    CHECK_EQ(l->frame[3], (uint8_t)(255u - ((240u * 3u + 255u) >> 2)));
    CHECK_EQ(l->frame[0], 15);
    pm_lcd_refresh(l);
    pm_lcd_refresh(l);
    pm_lcd_refresh(l);
    CHECK_EQ(l->frame[3], 0);
    pm_lcd_command(l, 0xAE);
    pm_lcd_refresh(l);
    CHECK_EQ(l->frame[3], (uint8_t)(255u - ((240u + 255u * 3u) >> 2)));
    CHECK_EQ(pokemini_frame(&m), m.lcd.frame);
}
