/**
 * @file bus_test.c
 * @brief The 68000 and Z80 maps: ROM pages, RAM mirrors, SRAM and its
 * toggle, the SSF2 banks, the Z80 window and the bus request handshake,
 * the Z80 bank window and its costs, the port routing, TMSS and the
 * expansion hooks. The expected values follow ares md/bus, md/cpu/io.cpp,
 * md/apu and the standard and banked cartridge boards.
 */
#include "runner.h"
#include "bus.h"

#include <stdlib.h>
#include <string.h>

static md_bus b;
static uint8_t rom[0x500000];
static uint8_t sram[0x8000];

typedef struct port_log {
    uint32_t port[16];
    uint16_t data[16];
    bool upper[16], lower[16];
    uint64_t at[16];
    int n;
    int ym_writes;
    uint8_t ym_port, ym_data;
    uint8_t io_reg, io_data;
    int io_writes;
    int restarts;
} port_log;

static port_log lg;

static uint16_t vdp_read(void *o, uint64_t now, uint32_t port, bool upper, bool lower, uint16_t open)
{
    (void)o;
    (void)now;
    (void)upper;
    (void)lower;
    (void)open;
    return (uint16_t)(0x1100u + port);
}

static void vdp_write(void *o, uint64_t now, uint32_t port, bool upper, bool lower, uint16_t data)
{
    (void)o;
    if (lg.n < 16) {
        lg.port[lg.n] = port;
        lg.data[lg.n] = data;
        lg.upper[lg.n] = upper;
        lg.lower[lg.n] = lower;
        lg.at[lg.n] = now;
        lg.n++;
    }
}

static uint8_t ym_read(void *o, uint64_t now, uint32_t port)
{
    (void)o;
    (void)now;
    return (uint8_t)(0x80u | port);
}

static void ym_write(void *o, uint64_t now, uint32_t port, uint8_t data)
{
    (void)o;
    (void)now;
    lg.ym_writes++;
    lg.ym_port = (uint8_t)port;
    lg.ym_data = data;
}

static uint8_t io_read(void *o, uint64_t now, uint32_t reg)
{
    (void)o;
    (void)now;
    return (uint8_t)(0xA0u | reg);
}

static void io_write(void *o, uint64_t now, uint32_t reg, uint8_t data)
{
    (void)o;
    (void)now;
    lg.io_writes++;
    lg.io_reg = (uint8_t)reg;
    lg.io_data = data;
}

static void z80_restart(void *o, uint64_t now)
{
    (void)o;
    (void)now;
    lg.restarts++;
}

static void fill_rom(uint32_t size)
{
    for (uint32_t i = 0; i < size; i += 2) {
        uint32_t w = i >> 1;
        rom[i] = (uint8_t)(w >> 16 ^ w >> 8);
        rom[i + 1] = (uint8_t)w;
    }
    for (uint32_t i = 0; i < 8; i++) {
        uint32_t at = i << 19;
        if (at + 2 <= size) {
            rom[at] = 0xB0;
            rom[at + 1] = (uint8_t)i;
        }
    }
}

static uint16_t rom_at(uint32_t off) { return (uint16_t)(rom[off] << 8 | rom[off + 1]); }

static void boot(uint32_t rom_size, bool ssf2, bool with_sram)
{
    memset(&lg, 0, sizeof lg);
    memset(&b, 0, sizeof b);
    b.ports = (md_bus_ports){
        .vdp_read = vdp_read,
        .vdp_write = vdp_write,
        .ym_read = ym_read,
        .ym_write = ym_write,
        .io_read = io_read,
        .io_write = io_write,
        .z80_restart = z80_restart,
    };
    fill_rom(rom_size);
    memset(sram, 0, sizeof sram);
    md_cart c = {.rom = rom, .rom_size = rom_size, .ssf2 = ssf2};
    if (with_sram) {
        c.sram = sram;
        c.sram_size = sizeof sram;
        c.sram_start = 0x200001;
        c.sram_end = 0x20FFFF;
        c.sram_lanes = MD_SRAM_ODD;
    }
    md_bus_reset(&b, &c, false);
    b.open_bus = 0x4E71;
}

typedef struct time_log {
    uint32_t addr;
    uint64_t at;
    uint16_t data;
    bool upper, lower;
    unsigned reads, writes;
} time_log;

static uint16_t time_read(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open)
{
    time_log *log = opaque;
    *log = (time_log){addr, now, open, upper, lower, log->reads + 1, log->writes};
    return 0xabcd;
}

static bool time_write(void *opaque, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    time_log *log = opaque;
    *log = (time_log){addr, now, data, upper, lower, log->reads, log->writes + 1};
    return addr == 0xa13002u;
}

TEST(md_bus_time_routes_every_cartridge_select_access_with_its_byte_lanes)
{
    boot(0x100000, true, false);
    time_log log = {0};
    const md_cart_time time = {.opaque = &log, .read = time_read, .write = time_write};
    md_cart cart = b.cart;
    cart.time = &time;
    md_bus_reset(&b, &cart, false);
    b.open_bus = 0x4e71u;
    CHECK_EQ(md_bus_read8(&b, 14, 0xa13001), 0xcd);
    CHECK_EQ(log.reads, 1u);
    CHECK_EQ(log.addr, 0xa13000u);
    CHECK_EQ(log.at, 14u);
    CHECK_EQ(log.data, 0x4e71u);
    CHECK(!log.upper && log.lower);
    md_bus_write8(&b, 35, 0xa13002, 0x35);
    CHECK_EQ(log.writes, 1u);
    CHECK_EQ(log.addr, 0xa13002u);
    CHECK_EQ(log.at, 35u);
    CHECK_EQ(log.data, 0x3535u);
    CHECK(log.upper && !log.lower);
    md_bus_write16(&b, 42, 0xa130f2, 0x0000);
    CHECK_EQ(log.writes, 2u);
    CHECK(log.upper && log.lower);
    CHECK_EQ(md_bus_read16(&b, 42, 0x080000), 0xb000u);
    CHECK_EQ(md_bus_read8(&b, 49, 0xa130ff), 0xcdu);
    CHECK_EQ(log.reads, 2u);
    CHECK_EQ(log.addr, 0xa130feu);
    CHECK_EQ(md_bus_read16(&b, 56, 0xa13100), 0x4e71u);
    md_bus_write16(&b, 63, 0xa13100, 0xffff);
    CHECK_EQ(log.reads, 2u);
    CHECK_EQ(log.writes, 2u);
}

TEST(md_bus_preserves_the_final_byte_of_an_odd_length_cartridge)
{
    boot(0x100001u, false, false);
    rom[0x0ffffeu] = 0xab;
    rom[0x0fffffu] = 0xcd;
    rom[0x100000u] = 0x92;
    rom[0x100001u] = 0x38;
    CHECK_EQ(md_bus_read16(&b, 0, 0x0ffffeu), 0xabcdu);
    CHECK_EQ(md_bus_read16(&b, 0, 0x100002u), 0x4e71u);
    CHECK_EQ(md_bus_read8(&b, 0, 0x100001u), 0x71u);
    CHECK_EQ(md_bus_read8(&b, 0, 0x100000u), 0x92u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x100000u), 0x9271u);

    b.z80_bank = 0x20u;
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x8000u), 0x92u);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x8001u), 0x71u);
}

TEST(md_bus_time_bank_writes_only_switch_banks_on_a_banked_cartridge)
{
    boot(0x100000, false, false);
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), 0xB001);
    md_bus_write8(&b, 0, 0xA130F3, 0);
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), 0xB001);
}

TEST(md_bus_rainbow_selects_all_eight_page_bits_only_in_rainbow_mode)
{
    static md_bus bus;
    static uint8_t rainbow_rom[0x8000000];
    rainbow_rom[0x0000000] = 0x10;
    rainbow_rom[0x0080000] = 0x11;
    rainbow_rom[0x1f80000] = 0x3f;
    rainbow_rom[0x7f80000] = 0xb5;
    md_cart cart = {.rom = rainbow_rom, .rom_size = sizeof rainbow_rom, .ssf2 = true, .rainbow = true};
    md_bus_reset(&bus, &cart, false);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x080000), 0x11u);
    md_bus_write8(&bus, 0, 0xa130f3, 0xff);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x080000), 0x3fu);
    md_bus_write8(&bus, 0, 0xa13000, 1);
    md_bus_write8(&bus, 0, 0xa130f3, 0xff);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x080000), 0x3fu);
    md_bus_write8(&bus, 0, 0xa13001, 1);
    md_bus_write8(&bus, 0, 0xa130f3, 0xff);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x080000), 0xb5u);
    CHECK_EQ(md_bus_read8(&bus, 0, 0), 0x10u);
    md_bus_reset(&bus, &cart, false);
    md_bus_write8(&bus, 0, 0xa130f3, 0xff);
    CHECK_EQ(md_bus_read8(&bus, 0, 0x080000), 0x3fu);
}

TEST(md_bus_tas_returns_the_old_byte_without_unwanted_lane_writes)
{
    for (unsigned write_back = 0; write_back < 2; write_back++) {
        boot(0x100000, false, false);
        md_bus_write16(&b, 0, 0xff0020, 0x2305);
        CHECK_EQ(md_bus_tas(&b, 10, 0xff0021, write_back != 0), 0x05);
        CHECK_EQ(md_bus_read16(&b, 10, 0xff0020), write_back ? 0x2385 : 0x2305);
        CHECK_EQ(md_bus_tas(&b, 20, 0xff0020, write_back != 0), 0x23);
        CHECK_EQ(md_bus_read16(&b, 20, 0xff0020), write_back ? 0xa385 : 0x2305);
        CHECK_EQ(md_bus_tas(&b, 30, 0xff0020, write_back != 0), write_back ? 0xa3 : 0x23);
    }
}

TEST(md_bus_rom_pages_read_in_place_and_ram_mirrors_over_e00000)
{
    boot(0x100000, false, false);
    CHECK_EQ(md_bus_page_kind(&b, 0x000000), MD_PAGE_ROM);
    CHECK_EQ(md_bus_read16(&b, 0, 0x01234), rom_at(0x01234));
    CHECK_EQ(md_bus_read8(&b, 0, 0x01235), rom[0x01235]);
    CHECK_EQ(md_bus_page_kind(&b, 0x100000), MD_PAGE_OPEN);
    CHECK_EQ(md_bus_read16(&b, 0, 0x100000), 0x4E71);
    md_bus_write16(&b, 0, 0xFF1234, 0xBEEF);
    CHECK_EQ(md_bus_read16(&b, 0, 0xE01234), 0xBEEF);
    CHECK_EQ(md_bus_read16(&b, 0, 0xEF1234), 0xBEEF);
    md_bus_write8(&b, 0, 0xFF1235, 0x42);
    CHECK_EQ(md_bus_read16(&b, 0, 0xFF1234), 0xBE42);
    md_bus_write16(&b, 0, 0x001234, 0);
    CHECK_EQ(md_bus_read16(&b, 0, 0x001234), rom_at(0x1234));
}

TEST(md_bus_cartridge_word_write_uses_the_fitted_sram_lane)
{
    for (unsigned lanes = MD_SRAM_ODD; lanes <= MD_SRAM_WORD; lanes++) {
        boot(0x100000, false, true);
        md_cart cart = b.cart;
        cart.sram_lanes = (md_sram_lanes)lanes;
        cart.sram_start = 0x200000u + (lanes == MD_SRAM_ODD);
        cart.sram_end = 0x20fffeu + (lanes != MD_SRAM_EVEN);
        md_bus_reset(&b, &cart, false);
        md_bus_write16(&b, 0, 0x200000, 0xa65b);
        CHECK_EQ(sram[0], lanes == MD_SRAM_ODD ? 0x5b : 0xa6);
        CHECK_EQ(sram[1], lanes == MD_SRAM_WORD ? 0x5b : 0);
        md_bus_write8(&b, 0, 0x200000, 0x41);
        md_bus_write8(&b, 0, 0x200001, 0x73);
        CHECK_EQ(sram[0], lanes == MD_SRAM_ODD ? 0x73 : 0x41);
        CHECK_EQ(sram[1], lanes == MD_SRAM_WORD ? 0x73 : 0);
    }
}

TEST(md_bus_sram_on_a_small_cart_is_always_mapped_and_a130f1_write_protects_it)
{
    boot(0x100000, false, true);
    CHECK_EQ(md_bus_page_kind(&b, 0x200000), MD_PAGE_CART);
    md_bus_write8(&b, 0, 0x200001, 0x5A);
    CHECK_EQ(sram[0], 0x5A);
    CHECK_EQ(md_bus_read8(&b, 0, 0x200001), 0x5A);
    CHECK_EQ(md_bus_read16(&b, 0, 0x200000), 0x5A5A);
    md_bus_write8(&b, 0, 0x200003, 0x11);
    CHECK_EQ(sram[1], 0x11);
    md_bus_write8(&b, 0, 0xA130F1, 0x03);
    md_bus_write8(&b, 0, 0x200001, 0x77);
    CHECK_EQ(sram[0], 0x5A);
    md_bus_write8(&b, 0, 0xA130F1, 0x01);
    md_bus_write8(&b, 0, 0x200001, 0x77);
    CHECK_EQ(sram[0], 0x77);
}

TEST(md_bus_sram_over_rom_needs_a130f1_bit0)
{
    boot(0x400000, false, true);
    CHECK_EQ(md_bus_read16(&b, 0, 0x200010), rom_at(0x200010));
    md_bus_write8(&b, 0, 0xA130F1, 0x01);
    sram[8] = 0x99;
    CHECK_EQ(md_bus_read8(&b, 0, 0x200011), 0x99);
    md_bus_write8(&b, 0, 0xA130F1, 0x00);
    CHECK_EQ(md_bus_read16(&b, 0, 0x200010), rom_at(0x200010));
    CHECK_EQ(md_bus_read16(&b, 0, 0x210000), rom_at(0x210000));
}

TEST(md_bus_extended_ssf_uses_word_registers_and_maps_page_31_as_backup)
{
    boot(0x500000, false, false);
    md_cart cart = b.cart;
    cart.ssf_extended = true;
    cart.sram = sram;
    cart.sram_size = sizeof sram;
    md_bus_reset(&b, &cart, false);
    b.open_bus = 0x4e71u;
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), 0xb001u);
    md_bus_write8(&b, 0, 0xa130f3, 8);
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), 0xb001u);
    md_bus_write16(&b, 0, 0xa130f2, 0xffe8u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), rom_at(0x400000));
    CHECK_EQ(md_bus_read16(&b, 0, 0xa130f2), 0x4e71u);
    md_bus_write16(&b, 0, 0xa130f0, 3);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000000), 0xb000u);
    md_bus_write16(&b, 0, 0xa130f0, 0x8003u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000000), 0xb003u);
    md_bus_write16(&b, 0, 0xa130fe, 31);
    md_bus_write16(&b, 0, 0x380000, 0xfaceu);
    CHECK_EQ(md_bus_read16(&b, 0, 0x380000), 0);
    md_bus_write16(&b, 0, 0xa130f0, 0xa003u);
    md_bus_write16(&b, 0, 0x380000, 0xfaceu);
    CHECK_EQ(md_bus_read16(&b, 0, 0x380000), 0xfaceu);
    CHECK_EQ(sram[0], 0xfau);
    CHECK_EQ(sram[1], 0xceu);
    md_bus_write16(&b, 0, 0xa130f0, 0x8803u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000000), 0x4e71u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x400000), 0xb003u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x780000), 0xfaceu);
    md_bus_write16(&b, 0, 0xa130f0, 0x8003u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000000), 0xb003u);
    CHECK_EQ(md_bus_read16(&b, 0, 0x380000), 0xfaceu);
}

TEST(md_bus_ssf2_banks_remap_512k_windows)
{
    boot(0x500000, true, false);
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), 0xB001);
    md_bus_write8(&b, 0, 0xA130F3, 0x09);
    CHECK_EQ(md_bus_page_kind(&b, 0x080000), MD_PAGE_ROM);
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), rom_at(0x480000));
    CHECK_EQ(md_bus_read16(&b, 0, 0x0A0002), rom_at(0x4A0002));
    md_bus_write8(&b, 0, 0xA130FF, 0x08);
    CHECK_EQ(md_bus_read16(&b, 0, 0x380000), rom_at(0x400000));
    md_bus_write8(&b, 0, 0xA130FD, 0x20);
    CHECK_EQ(md_bus_read16(&b, 0, 0x300000), 0xFFFF);
    md_bus_write16(&b, 0, 0xA130F2, 0x0300);
    CHECK_EQ(md_bus_read16(&b, 0, 0x080000), 0xB000);
}

TEST(md_bus_ssf2_switch_is_seen_by_z80_banked_rom_reads)
{
    boot(0x500000, true, false);
    for (unsigned i = 0; i < 9; i++)
        md_bus_z80_write(&b, 0, 0x6000, (uint8_t)((0x380000u >> (15u + i)) & 1u));
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x8001), 7u);
    md_bus_write8(&b, 100, 0xa130ff, 8);
    CHECK_EQ(md_bus_z80_read(&b, 110, 0x8001), rom[0x400001]);
    CHECK_EQ(md_bus_read16(&b, 110, 0x000000), 0xb000u);
    md_bus_write8(&b, 200, 0xa130ff, 7);
    CHECK_EQ(md_bus_z80_read(&b, 210, 0x8001), 7u);
}

TEST(md_bus_ssf2_fitted_capacity_limits_both_cpus_without_changing_bank_zero)
{
    for (unsigned pages = 9; pages <= 10; pages++) {
        boot(pages << 19, true, false);
        rom[0x400001] = 8;
        rom[0x480000] = 0xb0;
        rom[0x480001] = 9;
        b.open_bus = 0x4e71;
        for (unsigned i = 0; i < 9; i++)
            md_bus_z80_write(&b, 0, 0x6000, (uint8_t)((0x380000u >> (15u + i)) & 1u));
        md_bus_write8(&b, 100, 0xa130ff, 9);
        CHECK_EQ(md_bus_read16(&b, 110, 0x380000), pages == 10 ? 0xb009u : 0xffffu);
        CHECK_EQ(md_bus_z80_read(&b, 120, 0x8001), pages == 10 ? 9u : 0xffu);
        md_bus_write8(&b, 200, 0xa130ff, 8);
        CHECK_EQ(md_bus_z80_read(&b, 210, 0x8001), 8u);
        CHECK_EQ(md_bus_read16(&b, 220, 0x000000), 0xb000u);
    }
}

TEST(md_bus_upload_survives_reset_and_mailbox_waits_for_bus_grant)
{
    static const uint8_t program[] = {0x3E, 0x5A, 0x32, 0xFF, 0x1F, 0x76};
    boot(0x100000, false, false);
    md_bus_write16(&b, 0, 0xA11200, 0);
    md_bus_write16(&b, 10, 0xA11100, 0x0100);
    md_bus_write16(&b, 20, 0xA11200, 0x0100);
    for (unsigned i = 0; i < sizeof program; i++)
        md_bus_write8(&b, 40 + 60 * i, 0xA00000 + i, program[i]);
    md_bus_write16(&b, 500, 0xA11200, 0);
    md_bus_write16(&b, 2000, 0xA11200, 0x0100);
    md_bus_write16(&b, 2030, 0xA11100, 0);
    md_bus_z80_step(&b);
    CHECK(md_bus_z80_runs(&b));
    for (unsigned i = 0; i < sizeof program; i++)
        CHECK_EQ(md_bus_z80_read(&b, 2100 + 60 * i, (uint16_t)i), program[i]);
    md_bus_z80_write(&b, 2500, 0x1FFF, 0x5A);
    md_bus_write16(&b, 2600, 0xA11100, 0x0100);
    CHECK_EQ(md_bus_read8(&b, 2610, 0xA11100) & 1, 1);
    md_bus_write8(&b, 2620, 0xA01FFF, 0xF0);
    md_bus_z80_step(&b);
    CHECK_EQ(md_bus_read8(&b, 2650, 0xA11100) & 1, 0);
    CHECK_EQ(md_bus_read8(&b, 2700, 0xA01FFF), 0x5A);
    md_bus_write8(&b, 2800, 0xA01FFF, 0xA5);
    md_bus_write16(&b, 2900, 0xA11100, 0);
    md_bus_z80_step(&b);
    CHECK_EQ(md_bus_z80_read(&b, 3000, 0x1FFF), 0xA5);
}

TEST(md_bus_z80_window_needs_the_bus_and_the_busy_flag_follows_the_latch)
{
    boot(0x100000, false, false);
    CHECK_EQ(md_bus_read16(&b, 0, 0xA11100) & 0x100, 0x100);
    md_bus_write16(&b, 0, 0xFF0000, 0x1234);
    md_bus_write16(&b, 0, 0xA11100, 0x0100);
    md_bus_z80_step(&b);
    CHECK(!md_bus_z80_granted(&b));
    CHECK_EQ(md_bus_read16(&b, 0, 0xA11100) & 0x100, 0x100);
    md_bus_write16(&b, 0, 0xA11200, 0x0100);
    CHECK_EQ(lg.restarts, 1);
    CHECK(md_bus_z80_granted(&b));
    CHECK(!md_bus_z80_runs(&b));
    CHECK_EQ(md_bus_read8(&b, 0, 0xA11100) & 1, 0);
    md_bus_write8(&b, 0, 0xA00010, 0xAB);
    md_bus_write8(&b, 0, 0xA00011, 0xCD);
    CHECK_EQ(b.zram[0x10], 0xAB);
    CHECK_EQ(b.zram[0x11], 0xCD);
    CHECK_EQ(md_bus_read16(&b, 0, 0xA00010), 0xABAB);
    CHECK_EQ(md_bus_read8(&b, 0, 0xA00011), 0xCD);
    CHECK_EQ(md_bus_read8(&b, 0, 0xA02011), 0xCD);
    CHECK_EQ(md_bus_read8(&b, 0, 0xA08011), 0xCD);
    md_bus_write16(&b, 0, 0xA00020, 0x1234);
    CHECK_EQ(b.zram[0x20], 0x12);
    CHECK_EQ(b.zram[0x21], 0x00);
    CHECK_EQ(b.m68k_wait, 7u * MD_BUS_Z80_WAIT);
    md_bus_write16(&b, 0, 0xA11100, 0x0000);
    CHECK(md_bus_z80_granted(&b));
    md_bus_z80_step(&b);
    CHECK(md_bus_z80_runs(&b));
    CHECK_EQ(md_bus_read16(&b, 0, 0xA11100) & 0x100, 0x100);
    CHECK_EQ(md_bus_read16(&b, 0, 0xA00010), 0x4E71);
    md_bus_write8(&b, 0, 0xA00010, 0x00);
    CHECK_EQ(b.zram[0x10], 0xAB);
    md_bus_write8(&b, 0, 0xA11101, 0x01);
    md_bus_z80_step(&b);
    CHECK(md_bus_z80_runs(&b));
}

TEST(md_bus_z80_reset_holds_the_z80_and_refuses_the_bus)
{
    boot(0x100000, false, false);
    md_bus_write16(&b, 0, 0xA11200, 0x0100);
    md_bus_z80_step(&b);
    CHECK(md_bus_z80_runs(&b));
    md_bus_write16(&b, 0, 0xA11100, 0x0100);
    md_bus_z80_step(&b);
    md_bus_write16(&b, 0, 0xA11200, 0x0000);
    CHECK(!md_bus_z80_runs(&b));
    CHECK(!md_bus_z80_granted(&b));
    md_bus_z80_step(&b);
    CHECK(!md_bus_z80_granted(&b));
    md_bus_write16(&b, 0, 0xA11200, 0x0100);
    CHECK_EQ(lg.restarts, 2);
    CHECK(md_bus_z80_granted(&b));
}

TEST(md_bus_z80_map_ram_ym_bank_and_window)
{
    boot(0x100000, false, false);
    md_bus_z80_write(&b, 0, 0x0123, 0x77);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x2123), 0x77);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x4000), 0x80);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x5FF2), 0x82);
    md_bus_z80_write(&b, 0, 0x4002, 0x2B);
    CHECK_EQ(lg.ym_port, 2);
    CHECK_EQ(lg.ym_data, 0x2B);
    uint32_t target = 0x0A8000;
    for (int i = 0; i < 9; i++)
        md_bus_z80_write(&b, 0, 0x6000, (uint8_t)((target >> (15 + i)) & 1u));
    CHECK_EQ(b.z80_bank, 0x15);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x8000), rom[0x0A8000]);
    CHECK_EQ(md_bus_z80_read(&b, 100, 0x8123), rom[0x0A8123]);
    CHECK_EQ(b.z80_wait, MD_BUS_Z80_EXTERNAL);
    CHECK_EQ(b.m68k_wait, 2u * MD_BUS_Z80_STEAL);
    b.dma_until = 100 + 45 + 150;
    CHECK_EQ(md_bus_z80_read(&b, 100, 0x8123), rom[0x0A8123]);
    CHECK_EQ(b.z80_wait, MD_BUS_Z80_EXTERNAL + 10u);
    for (int i = 0; i < 9; i++)
        md_bus_z80_write(&b, 0, 0x6000, 1);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x8000), 0xFF);
    md_bus_z80_write(&b, 0, 0x8001, 0x3C);
    CHECK_EQ(b.ram[0x8001], 0x3C);
}

TEST(md_bus_z80_psg_port_reaches_the_vdp_port_0x11)
{
    boot(0x100000, false, false);
    md_bus_z80_write(&b, 0, 0x7F11, 0x9F);
    CHECK_EQ(lg.n, 1);
    CHECK_EQ(lg.port[0], 0x10u);
    CHECK(!lg.upper[0]);
    CHECK(lg.lower[0]);
    CHECK_EQ(lg.data[0] & 0xFF, 0x9F);
    CHECK_EQ(lg.at[0], (uint64_t)MD_BUS_Z80_EXTERNAL * MD_Z80_DIV);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x7F04), 0x11);
    CHECK_EQ(md_bus_z80_read(&b, 0, 0x7F05), 0x04);
}

TEST(md_bus_vdp_ports_mirror_and_undecoded_addresses_read_open)
{
    boot(0x100000, false, false);
    CHECK_EQ(md_bus_read16(&b, 0, 0xC00004), 0x1104);
    CHECK_EQ(md_bus_read16(&b, 0, 0xC0FF04), 0x1104);
    CHECK_EQ(md_bus_read16(&b, 0, 0xC00008), 0x1108);
    CHECK_EQ(md_bus_read16(&b, 0, 0xC0000C), 0x4E71);
    CHECK_EQ(md_bus_read16(&b, 0, 0xC00024), 0x4E71);
    CHECK_EQ(md_bus_read16(&b, 0, 0xC10004), 0x4E71);
    md_bus_write8(&b, 0, 0xC00011, 0x90);
    CHECK_EQ(lg.n, 1);
    CHECK_EQ(lg.port[0], 0x10u);
    md_bus_write16(&b, 0, 0xC00024, 0);
    CHECK_EQ(lg.n, 1);
}

TEST(md_bus_io_area_reaches_the_io_chip_on_odd_bytes)
{
    boot(0x100000, false, false);
    CHECK_EQ(md_bus_read8(&b, 0, 0xA10003), 0xA1);
    CHECK_EQ(md_bus_read16(&b, 0, 0xA10002), 0xA1A1);
    CHECK_EQ(md_bus_read8(&b, 0, 0xA10023), 0xA1);
    CHECK_EQ(md_bus_read8(&b, 0, 0xA10002), 0x71);
    md_bus_write8(&b, 0, 0xA10009, 0x40);
    CHECK_EQ(lg.io_writes, 1);
    CHECK_EQ(lg.io_reg, 4);
    CHECK_EQ(lg.io_data, 0x40);
    md_bus_write8(&b, 0, 0xA10008, 0x40);
    CHECK_EQ(lg.io_writes, 1);
}

TEST(md_bus_tmss_registers_are_there_only_on_a_tmss_console)
{
    boot(0x100000, false, false);
    md_bus_write16(&b, 0, 0xA14000, 0x5345);
    CHECK(b.tmss_vdp[0]);
    md_cart c = b.cart;
    md_bus_reset(&b, &c, true);
    CHECK(!b.tmss_vdp[0]);
    md_bus_write16(&b, 0, 0xA14000, 0x5345);
    md_bus_write16(&b, 0, 0xA14002, 0x4741);
    CHECK(b.tmss_vdp[0]);
    CHECK(b.tmss_vdp[1]);
    md_bus_write8(&b, 0, 0xA14000, 0x53);
    CHECK(b.tmss_vdp[0]);
    static uint8_t tm[0x800];
    tm[0] = 0x12;
    tm[1] = 0x34;
    b.tmss_rom = tm;
    b.tmss_rom_size = sizeof tm;
    md_bus_reset(&b, &c, true);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000000), 0x1234);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000800), 0x1234);
    md_bus_write8(&b, 0, 0xA14101, 0x01);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000000), rom_at(0));
}

static uint32_t exp_addr;
static int exp_io;

static uint16_t exp_read(void *o, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open)
{
    (void)o;
    (void)now;
    (void)upper;
    (void)lower;
    (void)open;
    exp_addr = addr;
    return 0xCD00;
}

static void exp_write(void *o, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t data)
{
    (void)o;
    (void)now;
    (void)upper;
    (void)lower;
    (void)data;
    exp_addr = addr;
}

static uint16_t exp_read_io(void *o, uint64_t now, uint32_t addr, bool upper, bool lower, uint16_t open)
{
    (void)o;
    (void)now;
    (void)upper;
    (void)lower;
    (void)open;
    exp_io++;
    return (uint16_t)addr;
}

TEST(md_bus_expansion_hooks_take_400000_and_a12000_and_can_boot)
{
    boot(0x100000, false, false);
    rl_md_expansion e = {.read = exp_read, .write = exp_write, .read_io = exp_read_io};
    md_bus_set_expansion(&b, &e);
    CHECK_EQ(md_bus_page_kind(&b, 0x400000), MD_PAGE_EXP);
    CHECK_EQ(md_bus_read16(&b, 0, 0x412344), 0xCD00);
    CHECK_EQ(exp_addr, 0x412344u);
    md_bus_write16(&b, 0, 0x7FFFFE, 1);
    CHECK_EQ(exp_addr, 0x7FFFFEu);
    CHECK_EQ(md_bus_read16(&b, 0, 0xA12002), 0x2002);
    CHECK_EQ(exp_io, 1);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000100), rom_at(0x100));
    e.boot = true;
    md_bus_set_expansion(&b, &e);
    CHECK_EQ(md_bus_read16(&b, 0, 0x000100), 0xCD00);
    CHECK_EQ(md_bus_read16(&b, 0, 0x400100), rom_at(0x100));
    md_bus_set_expansion(&b, NULL);
    CHECK_EQ(md_bus_page_kind(&b, 0x400000), MD_PAGE_CART);
    CHECK_EQ(md_bus_read16(&b, 0, 0x400000), 0x4E71);
}
