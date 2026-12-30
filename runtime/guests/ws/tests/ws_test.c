/**
 * @file ws_test.c
 * @brief The WonderSwan machine without a CPU on synthetic images (bank
 * index bytes, no game data): the top-aligned bank mapping, the post-boot
 * ports for mono and Color, the interrupt controller's base, enable, status
 * and acknowledge, the line counter's VBlank and line-compare interrupts,
 * the HBlank timer, the boot ROM overlay until lockout, and the internal
 * EEPROM defaults and user image.
 */
#include "runner.h"
#include "ws.h"

#include <stdlib.h>
#include <string.h>

static uint8_t mem[WS_MEM_SIZE];

static uint8_t *image(size_t banks)
{
    uint8_t *r = malloc(banks * 0x10000u);
    for (size_t b = 0; b < banks; b++)
        memset(r + b * 0x10000u, (int)b, 0x10000u);
    return r;
}

/**
 * coverage-test: ws/io port.bank_rom0 port.bank_rom1 port.bank_rom2
 */
TEST(the_banks_map_top_aligned_with_padding_below_a_size_not_a_power_of_two)
{
    uint8_t *rom = image(3);
    ws m;
    ws_config cfg = {.color = true, .rom = rom, .rom_len = 3u * 0x10000u};
    CHECK(ws_init(&m, mem, &cfg) == 0);
    CHECK_EQ(mem[0xF0000], 2);
    CHECK_EQ(mem[0x20000], 2);
    CHECK_EQ(ws_rom_bank(&m, 0x40000), -1);
    CHECK_EQ(mem[0x40000], 0xFF);
    CHECK_EQ(ws_rom_bank(&m, 0x50000), 0);
    CHECK_EQ(ws_rom_bank(&m, 0xF0000), 2);
    ws_port_write(&m, WS_PORT_BANK_ROM0, 0x01);
    CHECK_EQ(mem[0x20000], 0);
    ws_port_write(&m, WS_PORT_BANK_ROM0, 0x00);
    CHECK_EQ(mem[0x2FFFF], 0xFF);
    CHECK(ws_rom_offset(&m, 0x20000) < 0);
    ws_port_write(&m, WS_PORT_BANK_ROM1, 0x02);
    CHECK_EQ(mem[0x30000], 1);
    CHECK_EQ(ws_port_read(&m, WS_PORT_BANK_ROM1), 0x02);
    ws_port_write(&m, 0xCF, 1);
    CHECK_EQ(ws_port_read(&m, WS_PORT_BANK_ROM2), 1);
    ws_port_write(&m, 0xD2, 2);
    ws_port_write(&m, 0xD3, 0);
    ws_port_write(&m, 0xD4, 3);
    ws_port_write(&m, 0xD5, 0);
    CHECK_EQ(mem[0x20000], 1);
    CHECK_EQ(mem[0x30000], 2);
    ws_free(&m);
    free(rom);
}

/**
 * coverage-test: ws/io boot.state port.hw_flags
 */
TEST(post_boot_ports_differ_between_mono_and_color_only_where_ares_does)
{
    uint8_t *rom = image(1);
    ws m;
    ws_config mono = {.rom = rom, .rom_len = 0x10000u};
    CHECK(ws_init(&m, mem, &mono) == 0);
    CHECK_EQ(ws_port_read(&m, WS_PORT_HW_FLAGS), 0x80);
    CHECK_EQ(ws_port_read(&m, 0x9E), 2);
    CHECK_EQ(ws_port_read(&m, WS_PORT_BANK_ROM2), 0xFF);
    CHECK_EQ(ws_port_read(&m, WS_PORT_VTOTAL), 158);
    CHECK_EQ(mem[0x4000], 0x90);
    ws_regs r;
    ws_boot_regs(&m, &r);
    CHECK_EQ(r.cs, 0xFFFF);
    CHECK_EQ(r.psw, 0x8000);
    ws_free(&m);
    ws_config color = {.color = true, .rom = rom, .rom_len = 0x10000u};
    CHECK(ws_init(&m, mem, &color) == 0);
    CHECK_EQ(ws_port_read(&m, WS_PORT_HW_FLAGS), 0x82);
    ws_port_write(&m, WS_PORT_HW_FLAGS, 0x0C);
    CHECK_EQ(ws_port_read(&m, WS_PORT_HW_FLAGS), 0x8E);
    CHECK_EQ(ws_port_read(&m, 0x9E), 3);
    CHECK_EQ(mem[0x4000], 0);
    CHECK_EQ(ws_port_read(&m, 0x100), 0x00);
    ws_free(&m);
    free(rom);
}

/**
 * coverage-test: ws/io port.int_base port.int_enable port.int_status port.int_ack
 */
TEST(the_controller_raises_only_enabled_sources_and_reads_its_vector)
{
    uint8_t *rom = image(1);
    ws m;
    ws_config cfg = {.color = true, .rom = rom, .rom_len = 0x10000u};
    CHECK(ws_init(&m, mem, &cfg) == 0);
    ws_raise(&m, WS_IRQ_VBLANK);
    CHECK_EQ(ws_request(&m), -1);
    ws_port_write(&m, WS_PORT_INT_BASE, 0x27);
    ws_port_write(&m, WS_PORT_INT_ENABLE, 0x50);
    ws_raise(&m, WS_IRQ_VBLANK);
    ws_raise(&m, WS_IRQ_LINE);
    CHECK_EQ(ws_request(&m), 0x26);
    CHECK_EQ(ws_port_read(&m, WS_PORT_INT_BASE), 0x26);
    CHECK_EQ(ws_port_read(&m, WS_PORT_INT_STATUS), 0x50);
    ws_port_write(&m, WS_PORT_INT_ENABLE, 0x00);
    CHECK_EQ(ws_request(&m), 0x26);
    ws_port_write(&m, WS_PORT_INT_ACK, 0x40);
    CHECK_EQ(ws_request(&m), 0x24);
    ws_port_write(&m, WS_PORT_INT_ACK, 0xFF);
    CHECK_EQ(ws_request(&m), -1);
    ws_free(&m);
    free(rom);
}

/**
 * coverage-test: ws/io port.line_cur port.line_cmp port.vtotal
 */
TEST(vblank_comes_at_line_144_once_a_frame_of_159_lines)
{
    uint8_t *rom = image(1);
    ws m;
    ws_config cfg = {.color = true, .rom = rom, .rom_len = 0x10000u};
    CHECK(ws_init(&m, mem, &cfg) == 0);
    ws_port_write(&m, WS_PORT_INT_ENABLE, 0x50);
    ws_port_write(&m, WS_PORT_LINE_CMP, 10);
    ws_catch_up(&m, 10u * WS_LINE_CLOCKS - 1u);
    CHECK_EQ(m.raised[WS_IRQ_LINE], 0);
    ws_catch_up(&m, 10u * WS_LINE_CLOCKS);
    CHECK_EQ(m.raised[WS_IRQ_LINE], 1);
    CHECK_EQ(ws_port_read(&m, WS_PORT_LINE_CUR), 10);
    ws_catch_up(&m, 144u * WS_LINE_CLOCKS - 1u);
    CHECK_EQ(m.raised[WS_IRQ_VBLANK], 0);
    ws_catch_up(&m, 144u * WS_LINE_CLOCKS);
    CHECK_EQ(m.raised[WS_IRQ_VBLANK], 1);
    ws_catch_up(&m, (159u + 144u) * WS_LINE_CLOCKS);
    CHECK_EQ(m.raised[WS_IRQ_VBLANK], 2);
    CHECK_EQ(m.frames, 1);
    ws_free(&m);
    free(rom);
}

/**
 * coverage-test: ws/io port.timer_ctrl port.htimer_freq port.htimer_ctr
 */
TEST(the_hblank_timer_counts_lines_and_reloads_when_repeating)
{
    uint8_t *rom = image(1);
    ws m;
    ws_config cfg = {.color = true, .rom = rom, .rom_len = 0x10000u};
    CHECK(ws_init(&m, mem, &cfg) == 0);
    ws_port_write(&m, WS_PORT_INT_ENABLE, 0x80);
    ws_port_write(&m, WS_PORT_HTMR_FREQ, 3);
    ws_port_write(&m, WS_PORT_HTMR_FREQ + 1, 0);
    ws_port_write(&m, WS_PORT_TMR_CTRL, 0x03);
    ws_catch_up(&m, 2u * WS_LINE_CLOCKS);
    CHECK_EQ(m.raised[WS_IRQ_HBLANK_TIMER], 1);
    ws_catch_up(&m, 5u * WS_LINE_CLOCKS);
    CHECK_EQ(m.raised[WS_IRQ_HBLANK_TIMER], 2);
    CHECK_EQ(ws_port_read(&m, WS_PORT_HTMR_CTR), 3);
    ws_free(&m);
    free(rom);
}

/**
 * coverage-test: ws/io port.bank_sram
 */
TEST(sram_banks_retain_distinct_data_and_reject_uneven_windows)
{
    uint8_t *rom = image(1);
    ws m;
    ws_config cfg = {.color = true, .rom = rom, .rom_len = 0x10000u, .sram_len = 0x10001u};
    CHECK_EQ(ws_init(&m, mem, &cfg), -1);
    cfg.sram_len = 0x20000u;
    CHECK_EQ(ws_init(&m, mem, &cfg), 0);
    mem[WS_SRAM_BASE] = 42;
    ws_port_write(&m, WS_PORT_BANK_SRAM, 0);
    CHECK_EQ(mem[WS_SRAM_BASE], 0);
    mem[WS_SRAM_BASE] = 7;
    ws_port_write(&m, 0xD0, 1);
    CHECK_EQ(mem[WS_SRAM_BASE], 42);
    ws_port_write(&m, WS_PORT_BANK_SRAM, 0);
    CHECK_EQ(mem[WS_SRAM_BASE], 7);
    ws_free(&m);
    free(rom);
}

/**
 * coverage-test: ws/io port.vtimer_freq port.vtimer_ctr port.vsync port.vtotal
 */
TEST(the_vblank_timer_counts_once_per_frame_even_at_maximum_vtotal)
{
    uint8_t *rom = image(1);
    ws m;
    ws_config cfg = {.color = true, .rom = rom, .rom_len = 0x10000u};
    CHECK_EQ(ws_init(&m, mem, &cfg), 0);
    ws_port_write(&m, WS_PORT_VTOTAL, 255);
    ws_port_write(&m, WS_PORT_VSYNC, 150);
    CHECK_EQ(ws_port_read(&m, WS_PORT_VSYNC), 150);
    ws_port_write(&m, WS_PORT_INT_ENABLE, 0x20);
    ws_port_write(&m, WS_PORT_VTMR_FREQ, 2);
    ws_port_write(&m, WS_PORT_TMR_CTRL, 4);
    ws_catch_up(&m, 144u * WS_LINE_CLOCKS);
    CHECK_EQ(ws_port_read(&m, WS_PORT_VTMR_CTR), 1);
    CHECK_EQ(m.raised[WS_IRQ_VBLANK_TIMER], 0);
    ws_catch_up(&m, (256u + 144u) * WS_LINE_CLOCKS);
    CHECK_EQ(m.frames, 1);
    CHECK_EQ(ws_port_read(&m, WS_PORT_VTMR_CTR), 0);
    CHECK_EQ(m.raised[WS_IRQ_VBLANK_TIMER], 1);
    ws_free(&m);
    free(rom);
}

TEST(a_boot_rom_covers_the_top_until_the_lockout_bit_is_set)
{
    uint8_t *rom = image(1);
    static uint8_t boot[WS_BOOT_COLOR];
    memset(boot, 0xEA, sizeof boot);
    ws m;
    ws_config cfg = {.color = true, .rom = rom, .rom_len = 0x10000u, .boot = boot, .boot_len = sizeof boot};
    CHECK(ws_init(&m, mem, &cfg) == 0);
    CHECK(ws_boot_covers(&m, 0xFFFF0));
    CHECK(!ws_boot_covers(&m, 0xFDFFF));
    CHECK_EQ(mem[0xFFFF0], 0xEA);
    ws_port_write(&m, WS_PORT_HW_FLAGS, 0x01);
    CHECK(!ws_boot_covers(&m, 0xFFFF0));
    CHECK_EQ(mem[0xFFFF0], 0);
    ws_port_write(&m, WS_PORT_HW_FLAGS, 0x00);
    CHECK_EQ(ws_port_read(&m, WS_PORT_HW_FLAGS) & 1u, 1);
    ws_config bad = cfg;
    bad.boot_len = WS_BOOT_MONO;
    CHECK(ws_init(&m, mem, &bad) == -1);
    ws_free(&m);
    free(rom);
}

TEST(the_internal_eeprom_takes_the_users_image_or_the_factory_defaults)
{
    uint8_t *rom = image(1);
    ws m;
    ws_config cfg = {.rom = rom, .rom_len = 0x10000u};
    CHECK(ws_init(&m, mem, &cfg) == 0);
    CHECK_EQ(m.eeprom_len, WS_EEPROM_MONO);
    CHECK_EQ(m.eeprom[0x60], 'W' - 'A' + 0x0B);
    CHECK_EQ(m.eeprom[0x78], 0x24);
    static uint8_t user[WS_EEPROM_COLOR];
    memset(user, 0x5A, sizeof user);
    ws_config color = {.color = true, .rom = rom, .rom_len = 0x10000u, .eeprom = user, .eeprom_len = sizeof user};
    CHECK(ws_init(&m, mem, &color) == 0);
    CHECK_EQ(m.eeprom[0x7FF], 0x5A);
    ws_free(&m);
    free(rom);
}
