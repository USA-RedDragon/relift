/** @file spi_eeprom_test.c
 * @brief Synthetic 25LC512 pin transactions, independent of cartridge routing.
 * @details The bounded fixture uses immediate completion at /CS deassertion,
 * WIP clear, /WP inactive, and high for undriven SO. It does not model hardware
 * busy duration, electrical timing, power cycling, or erase/power commands.
 * Protocol: Microchip DS20002065D, sections 2 and 3.1–3.6.
 */
#include "bus.h"
#include "md_spi_eeprom.h"
#include "runner.h"

enum {
    SI = 1,
    SCK = 2,
    HOLD_HIGH = 4,
    CS_HIGH = 8,
    CAPACITY = 65536,
    WRSR = 0x01,
    WRITE = 0x02,
    READ = 0x03,
    WRDI = 0x04,
    RDSR = 0x05,
    WREN = 0x06,
};

static md_bus board_bus;
static uint8_t board_rom[0x400000];
static uint8_t board_save[CAPACITY];

static uint8_t board_transfer(uint8_t input)
{
    uint8_t out = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        uint8_t pins = (input & (0x80u >> bit)) ? HOLD_HIGH | SI : HOLD_HIGH;
        md_bus_write8(&board_bus, 0, 0xa13009, pins);
        md_bus_write8(&board_bus, 0, 0xa13009, pins | SCK);
        out = (uint8_t)((out << 1) | (md_bus_read8(&board_bus, 0, 0xa13009) & 1u));
        md_bus_write8(&board_bus, 0, 0xa13009, pins);
    }
    return out;
}

TEST(md_spi_cartridge_routes_time_bits_and_banks_only_the_three_upper_slots)
{
    board_rom[0x080000] = 0x32;
    board_rom[0x100000] = 0x43;
    board_rom[0x180000] = 0x54;
    board_save[0x4321] = 0xc3;
    md_cart cart = {.rom = board_rom, .rom_size = sizeof board_rom, .sram = board_save,
                    .sram_size = sizeof board_save, .spi_eeprom = true};
    md_bus_reset(&board_bus, &cart, false);
    board_bus.open_bus = 0xfffeu;
    md_bus_write8(&board_bus, 0, 0xa13002, 1);
    CHECK_EQ(md_bus_read8(&board_bus, 0, 0x280000), 0u);
    md_bus_write8(&board_bus, 0, 0xa13003, 0xe1);
    md_bus_write8(&board_bus, 0, 0xa13005, 2);
    md_bus_write8(&board_bus, 0, 0xa13007, 3);
    CHECK_EQ(md_bus_read8(&board_bus, 0, 0x280000), 0x32u);
    CHECK_EQ(md_bus_read8(&board_bus, 0, 0x300000), 0x43u);
    CHECK_EQ(md_bus_read8(&board_bus, 0, 0x380000), 0x54u);
    CHECK_EQ(md_bus_read8(&board_bus, 0, 0x080000), 0x32u);
    md_bus_write8(&board_bus, 0, 0xa13009, HOLD_HIGH);
    (void)board_transfer(READ);
    (void)board_transfer(0x43);
    (void)board_transfer(0x21);
    CHECK_EQ(board_transfer(0), 0xc3u);
    md_bus_write8(&board_bus, 0, 0xa13009, HOLD_HIGH | CS_HIGH);
    CHECK(!board_bus.save_dirty);
    md_bus_write8(&board_bus, 0, 0xa13009, HOLD_HIGH);
    (void)board_transfer(WREN);
    md_bus_write8(&board_bus, 0, 0xa13009, HOLD_HIGH | CS_HIGH);
    md_bus_write8(&board_bus, 0, 0xa13009, HOLD_HIGH);
    (void)board_transfer(WRITE);
    (void)board_transfer(0x43);
    (void)board_transfer(0x21);
    (void)board_transfer(0x51);
    CHECK_EQ(board_save[0x4321], 0xc3u);
    md_bus_write8(&board_bus, 0, 0xa13009, HOLD_HIGH | CS_HIGH);
    CHECK_EQ(board_save[0x4321], 0x51u);
    CHECK(board_bus.save_dirty);
}

static void select_chip(md_spi_eeprom *chip)
{
    md_spi_eeprom_lines(chip, HOLD_HIGH);
}

static void deselect_chip(md_spi_eeprom *chip)
{
    md_spi_eeprom_lines(chip, CS_HIGH | HOLD_HIGH);
}

static bool clock_bit(md_spi_eeprom *chip, bool bit)
{
    uint8_t pins = bit ? HOLD_HIGH | SI : HOLD_HIGH;
    md_spi_eeprom_lines(chip, pins);
    md_spi_eeprom_lines(chip, pins | SCK);
    bool out = md_spi_eeprom_read(chip);
    md_spi_eeprom_lines(chip, pins);
    return out;
}

static void send_bits(md_spi_eeprom *chip, uint8_t value, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        clock_bit(chip, (value & (0x80u >> i)) != 0);
}

static void send_byte(md_spi_eeprom *chip, uint8_t value)
{
    send_bits(chip, value, 8);
}

static uint8_t recv_byte(md_spi_eeprom *chip)
{
    uint8_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value = (uint8_t)(((unsigned)value << 1) | clock_bit(chip, false));
    return value;
}

static void command(md_spi_eeprom *chip, uint8_t opcode)
{
    select_chip(chip);
    send_byte(chip, opcode);
    deselect_chip(chip);
}

static uint8_t status(md_spi_eeprom *chip)
{
    select_chip(chip);
    send_byte(chip, RDSR);
    uint8_t value = recv_byte(chip);
    deselect_chip(chip);
    return value;
}

static void seek(md_spi_eeprom *chip, uint8_t opcode, uint16_t address)
{
    select_chip(chip);
    send_byte(chip, opcode);
    send_byte(chip, (uint8_t)(address >> 8));
    send_byte(chip, (uint8_t)address);
}

static void write_one(md_spi_eeprom *chip, uint16_t address, uint8_t value)
{
    seek(chip, WRITE, address);
    send_byte(chip, value);
    deselect_chip(chip);
}

TEST(md_spi_eeprom_owns_no_array_and_reads_through_address_wrap)
{
    md_spi_eeprom chip;
    uint8_t data[CAPACITY + 1] = { [0xffff] = 0x16, [0] = 0xc3, [1] = 0x5a, [CAPACITY] = 0xa9 };
    CHECK(!md_spi_eeprom_init(&chip, data, CAPACITY - 1));
    CHECK(!md_spi_eeprom_init(&chip, NULL, CAPACITY));
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    CHECK(md_spi_eeprom_read(&chip));
    for (unsigned i = 0; i < 8; ++i) {
        md_spi_eeprom_lines(&chip, CS_HIGH | HOLD_HIGH);
        md_spi_eeprom_lines(&chip, CS_HIGH | HOLD_HIGH | SCK);
        CHECK(md_spi_eeprom_read(&chip));
    }
    deselect_chip(&chip);
    seek(&chip, READ, 0xffff);
    CHECK(!md_spi_eeprom_read(&chip));
    CHECK_EQ(recv_byte(&chip), 0x16);
    CHECK_EQ(recv_byte(&chip), 0xc3);
    CHECK_EQ(recv_byte(&chip), 0x5a);
    deselect_chip(&chip);
    CHECK(md_spi_eeprom_read(&chip));
    CHECK(!chip.dirty);
    CHECK_EQ(data[CAPACITY], 0xa9);
}

TEST(md_spi_eeprom_requires_complete_write_enable_frames)
{
    md_spi_eeprom chip;
    uint8_t data[CAPACITY] = { 0 };
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    CHECK_EQ(status(&chip), 0);
    write_one(&chip, 0x1234, 0x55);
    select_chip(&chip);
    send_bits(&chip, WREN, 7);
    deselect_chip(&chip);
    CHECK_EQ(status(&chip), 0);
    select_chip(&chip);
    send_byte(&chip, WREN);
    send_byte(&chip, WRITE);
    send_byte(&chip, 0x12);
    send_byte(&chip, 0x34);
    send_byte(&chip, 0x55);
    deselect_chip(&chip);
    CHECK_EQ(status(&chip), 0);
    CHECK_EQ(data[0x1234], 0);
    CHECK(!chip.dirty);
    command(&chip, WREN);
    CHECK_EQ(status(&chip), 2);
    command(&chip, WRDI);
    CHECK_EQ(status(&chip), 0);
    write_one(&chip, 0x1234, 0x55);
    CHECK_EQ(data[0x1234], 0);
    CHECK(!chip.dirty);
}

TEST(md_spi_eeprom_commits_at_cs_and_wraps_inside_one_page)
{
    md_spi_eeprom chip;
    uint8_t data[CAPACITY] = { [0x127e] = 0x29, [0x1300] = 0x18 };
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    command(&chip, WREN);
    seek(&chip, WRITE, 0x127f);
    send_byte(&chip, 0x96);
    send_byte(&chip, 0x53);
    send_byte(&chip, 0x2b);
    CHECK_EQ(data[0x127f], 0);
    CHECK_EQ(data[0x1200], 0);
    CHECK(!chip.dirty);
    deselect_chip(&chip);
    CHECK_EQ(data[0x127f], 0x96);
    CHECK_EQ(data[0x1200], 0x53);
    CHECK_EQ(data[0x1201], 0x2b);
    CHECK_EQ(data[0x127e], 0x29);
    CHECK_EQ(data[0x1300], 0x18);
    CHECK(chip.dirty);
    CHECK_EQ(status(&chip), 0);
    chip.dirty = false;
    command(&chip, WREN);
    write_one(&chip, 0x127f, 0x96);
    CHECK(!chip.dirty);
    CHECK_EQ(status(&chip), 0);
}

TEST(md_spi_eeprom_full_page_latches_keep_only_final_byte_per_offset)
{
    md_spi_eeprom chip;
    uint8_t data[CAPACITY] = { [0x20ff] = 0xff, [0x2100] = 0x4c };
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    command(&chip, WREN);
    seek(&chip, WRITE, 0x20ff);
    for (unsigned i = 0; i < 128; ++i)
        send_byte(&chip, (uint8_t)(i ^ 0x55));
    send_byte(&chip, 0xff);
    send_byte(&chip, 0xb4);
    deselect_chip(&chip);
    CHECK_EQ(data[0x20ff], 0xff);
    CHECK_EQ(data[0x2080], 0xb4);
    for (unsigned i = 2; i < 128; ++i)
        CHECK_EQ(data[0x207f + i], i ^ 0x55);
    CHECK_EQ(data[0x2100], 0x4c);
    CHECK(chip.dirty);
}

TEST(md_spi_eeprom_rejects_empty_and_partial_write_frames)
{
    md_spi_eeprom chip;
    uint8_t data[CAPACITY] = { 0 };
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    command(&chip, WREN);
    seek(&chip, WRITE, 0x1234);
    deselect_chip(&chip);
    CHECK_EQ(status(&chip), 2);
    seek(&chip, WRITE, 0x1234);
    send_byte(&chip, 0xa5);
    send_bits(&chip, 0xff, 3);
    deselect_chip(&chip);
    CHECK_EQ(data[0x1234], 0);
    CHECK(!chip.dirty);
    CHECK_EQ(status(&chip), 2);
    write_one(&chip, 0x1234, 0x5a);
    CHECK_EQ(data[0x1234], 0x5a);
    CHECK(chip.dirty);
}

TEST(md_spi_eeprom_status_writes_gate_all_protection_ranges)
{
    static const uint16_t addresses[] = { 0, 0x7fff, 0x8000, 0xbfff, 0xc000, 0xffff };
    static const unsigned writable[] = { 6, 4, 2, 0 };
    md_spi_eeprom chip;
    uint8_t data[CAPACITY] = { 0 };
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    select_chip(&chip);
    send_byte(&chip, WRSR);
    send_byte(&chip, 0xff);
    deselect_chip(&chip);
    CHECK_EQ(status(&chip), 0);

    command(&chip, WREN);
    select_chip(&chip);
    send_byte(&chip, WRSR);
    send_bits(&chip, 0xff, 7);
    deselect_chip(&chip);
    CHECK_EQ(status(&chip), 2);

    for (unsigned bp = 0; bp < 4; ++bp) {
        command(&chip, WREN);
        chip.dirty = false;
        select_chip(&chip);
        send_byte(&chip, WRSR);
        send_byte(&chip, (uint8_t)(0xf3 | (bp << 2)));
        deselect_chip(&chip);
        uint8_t expected = (uint8_t)(0x80 | (bp << 2));
        CHECK_EQ(status(&chip), expected);
        CHECK(!chip.dirty);
        for (unsigned i = 0; i < sizeof(addresses) / sizeof(addresses[0]); ++i) {
            uint8_t old = data[addresses[i]];
            bool allowed = i < writable[bp];
            command(&chip, WREN);
            chip.dirty = false;
            write_one(&chip, addresses[i], (uint8_t)(0x90u + bp));
            CHECK_EQ(data[addresses[i]], allowed ? 0x90u + bp : old);
            CHECK_EQ(chip.dirty, allowed);
            CHECK_EQ(status(&chip), expected | (allowed ? 0 : 2));
        }
    }
    seek(&chip, READ, 0xffff);
    CHECK_EQ(recv_byte(&chip), 0x90);
    deselect_chip(&chip);
}

TEST(md_spi_eeprom_hold_pauses_shift_and_releases_so)
{
    md_spi_eeprom chip;
    uint8_t data[CAPACITY] = { [0x3456] = 0x25, [0x3457] = 0xa6 };
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    select_chip(&chip);
    send_bits(&chip, READ, 4);
    md_spi_eeprom_lines(&chip, 0);
    for (unsigned i = 0; i < 11; ++i) {
        md_spi_eeprom_lines(&chip, SI | SCK);
        CHECK(md_spi_eeprom_read(&chip));
        md_spi_eeprom_lines(&chip, SI);
    }
    md_spi_eeprom_lines(&chip, HOLD_HIGH);
    send_bits(&chip, (uint8_t)(READ << 4), 4);
    send_byte(&chip, 0x34);
    send_byte(&chip, 0x56);

    CHECK(!md_spi_eeprom_read(&chip));
    md_spi_eeprom_lines(&chip, HOLD_HIGH | SCK);
    CHECK(!md_spi_eeprom_read(&chip));
    md_spi_eeprom_lines(&chip, SCK);
    CHECK(md_spi_eeprom_read(&chip));
    md_spi_eeprom_lines(&chip, 0);
    md_spi_eeprom_lines(&chip, SCK);
    md_spi_eeprom_lines(&chip, HOLD_HIGH | SCK);
    CHECK(!md_spi_eeprom_read(&chip));
    md_spi_eeprom_lines(&chip, HOLD_HIGH);
    CHECK(!clock_bit(&chip, false));
    CHECK(clock_bit(&chip, false));
    CHECK(!clock_bit(&chip, false));
    CHECK(!clock_bit(&chip, false));
    CHECK(clock_bit(&chip, false));
    CHECK(!clock_bit(&chip, false));
    CHECK(clock_bit(&chip, false));
    CHECK_EQ(recv_byte(&chip), 0xa6);

    md_spi_eeprom_lines(&chip, 0);
    md_spi_eeprom_lines(&chip, CS_HIGH);
    CHECK(md_spi_eeprom_read(&chip));
    deselect_chip(&chip);
    CHECK_EQ(status(&chip), 0);
}

TEST(md_spi_eeprom_unknown_opcode_ignores_clocks_until_deselect)
{
    md_spi_eeprom chip;
    uint8_t data[CAPACITY] = { 0 };
    CHECK(md_spi_eeprom_init(&chip, data, sizeof(data)));
    select_chip(&chip);
    send_byte(&chip, 0xff);
    send_byte(&chip, RDSR);
    CHECK_EQ(recv_byte(&chip), 0xff);
    deselect_chip(&chip);
    CHECK_EQ(status(&chip), 0);
}
