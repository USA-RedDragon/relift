/** @file eeprom_test.c
 * @brief Serial EEPROM tests through the two wire pins, without a cartridge mapper.
 */
#include "bus.h"
#include "md_eeprom.h"
#include "runner.h"

#include <relift/filesave.h>
#include <stdlib.h>
#include <string.h>

static md_bus board_bus;
static uint8_t board_data[256];

static void board_write(uint32_t wr, unsigned lane, uint8_t data)
{
    if (wr == 0x300000)
        md_bus_write16(&board_bus, 0, wr, data);
    else
        md_bus_write8(&board_bus, 0, wr + lane, data);
}

static bool board_bit(uint32_t wr, uint32_t rd, unsigned scl, unsigned sda, unsigned out, bool high)
{
    uint8_t bit = high ? (uint8_t)(1u << (sda & 7u)) : 0;
    unsigned sda_addr = sda < 8u;
    unsigned scl_addr = scl < 8u;
    uint8_t set = (uint8_t)(1u << (scl & 7u));
    board_write(wr, sda_addr, bit);
    board_write(wr, scl_addr, (uint8_t)((scl_addr == sda_addr ? bit : 0) | set));
    bool pin = ((md_bus_read8(&board_bus, 0, rd + (out < 8u)) >> (out & 7u)) & 1u) != 0;
    board_write(wr, scl_addr, scl_addr == sda_addr ? bit : 0);
    return pin;
}

TEST(md_cart_eeprom_decodes_each_supported_board_sda_and_scl_wiring)
{
    static const struct {
        md_eeprom_wiring wiring;
        uint32_t wr, rd;
        unsigned scl, sda, out;
    } cases[] = {
        {MD_EEPROM_WIRE_01, 0x200000, 0x200000, 1, 0, 0},
        {MD_EEPROM_WIRE_67, 0x200000, 0x200000, 6, 7, 7},
        {MD_EEPROM_WIRE_READ1, 0x200000, 0x200000, 1, 0, 1},
        {MD_EEPROM_WIRE_SPLIT, 0x200000, 0x200000, 8, 0, 0},
        {MD_EEPROM_WIRE_SEPARATE, 0x300000, 0x380000, 1, 0, 7},
    };
    unsigned ack_mask = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        md_eeprom_config config = {.model = MD_EEPROM_X24C02, .wiring = cases[i].wiring};
        md_cart cart = {.sram = board_data, .sram_size = sizeof board_data, .eeprom = &config};
        md_bus_reset(&board_bus, &cart, false);
        board_bus.open_bus = 0xffffu;
        uint32_t wr = cases[i].wr;
        unsigned scl = cases[i].scl, sda = cases[i].sda;
        if (config.wiring == MD_EEPROM_WIRE_SPLIT)
            md_bus_write16(&board_bus, 0, wr, 0);
        uint8_t pulse = (uint8_t)(1u << (scl & 7u));
        board_write(wr, scl < 8u, pulse);
        if ((scl < 8u) != (sda < 8u))
            board_write(wr, sda < 8u, 0);
        board_write(wr, scl < 8u, 0);
        for (unsigned n = 0; n < 8; n++)
            (void)board_bit(wr, cases[i].rd, scl, sda, cases[i].out, ((0xa0u >> (7u - n)) & 1u) != 0);
        if (!board_bit(wr, cases[i].rd, scl, sda, cases[i].out, true))
            ack_mask |= 1u << i;
        CHECK_EQ(md_bus_read16(&board_bus, 0, 0x400000), 0xffffu);
    }
    CHECK_EQ(ack_mask, 0x1fu);
}

static void board_byte(uint8_t value)
{
    for (unsigned n = 0; n < 8; n++)
        (void)board_bit(0x200000, 0x200000, 1, 0, 0, ((value >> (7u - n)) & 1u) != 0);
}

TEST(md_cart_eeprom_programmed_bytes_persist_only_after_stop)
{
    const char *dir = getenv("TMPDIR");
    char path[4096];
    CHECK(dir && *dir);
    CHECK(rl_file_save_path_in(path, sizeof path, dir, "genesis-cart-i2c.eeprom"));
    const md_eeprom_config config = {.model = MD_EEPROM_X24C02, .wiring = MD_EEPROM_WIRE_01};
    md_cart cart = {.sram = board_data, .sram_size = sizeof board_data, .eeprom = &config};
    memset(board_data, 0, sizeof board_data);
    md_bus_reset(&board_bus, &cart, false);
    CHECK_EQ(md_cart_save_attach(&board_bus, path), 0);
    md_bus_write8(&board_bus, 0, 0x200001, 2);
    board_byte(0xa0);
    CHECK(!board_bit(0x200000, 0x200000, 1, 0, 0, true));
    board_byte(0x55);
    CHECK(!board_bit(0x200000, 0x200000, 1, 0, 0, true));
    board_byte(0x6e);
    CHECK(!board_bit(0x200000, 0x200000, 1, 0, 0, true));
    CHECK_EQ(md_cart_save_flush(&board_bus), 0);
    CHECK(fopen(path, "rb") == NULL);
    md_bus_write8(&board_bus, 0, 0x200001, 0);
    md_bus_write8(&board_bus, 0, 0x200001, 2);
    md_bus_write8(&board_bus, 0, 0x200001, 3);
    CHECK_EQ(board_data[0x55], 0x6e);
    CHECK_EQ(md_cart_save_flush(&board_bus), 0);
    memset(board_data, 0, sizeof board_data);
    md_bus_reset(&board_bus, &cart, false);
    CHECK_EQ(md_cart_save_attach(&board_bus, path), 0);
    CHECK_EQ(board_data[0x55], 0x6e);
    CHECK_EQ(remove(path), 0);
}

static void start(md_eeprom *chip)
{
    md_eeprom_lines(chip, false, true);
    md_eeprom_lines(chip, true, true);
    md_eeprom_lines(chip, true, false);
}

static void stop(md_eeprom *chip)
{
    md_eeprom_lines(chip, false, false);
    md_eeprom_lines(chip, true, false);
    md_eeprom_lines(chip, true, true);
}

static bool clock_bit(md_eeprom *chip, bool sda)
{
    md_eeprom_lines(chip, false, sda);
    md_eeprom_lines(chip, true, sda);
    bool line = md_eeprom_read(chip);
    md_eeprom_lines(chip, false, sda);
    return line;
}

static void send_bits(md_eeprom *chip, uint8_t byte, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        clock_bit(chip, ((byte >> (7 - i)) & 1) != 0);
}

static bool send_byte(md_eeprom *chip, uint8_t byte)
{
    send_bits(chip, byte, 8);
    return !clock_bit(chip, true);
}

static uint8_t recv_byte(md_eeprom *chip, bool ack)
{
    uint8_t value = 0;
    for (unsigned i = 0; i < 8; i++)
        value = (uint8_t)((value << 1) | clock_bit(chip, true));
    clock_bit(chip, !ack);
    return value;
}

typedef struct eeprom_case {
    md_eeprom_model model;
    size_t capacity;
    size_t page;
    size_t address;
    uint8_t write_select;
    unsigned address_bytes;
} eeprom_case;

static const eeprom_case geometries[] = {
    { MD_EEPROM_X24C01,  128,  4, 0x007f, 0xfe, 0 },
    { MD_EEPROM_X24C02,  256,  4, 0x00ff, 0xa0, 1 },
    { MD_EEPROM_M24C02,  256,  8, 0x00ff, 0xa0, 1 },
    { MD_EEPROM_M24C04,  512, 16, 0x01ff, 0xa2, 1 },
    { MD_EEPROM_M24C08, 1024, 16, 0x03ff, 0xa6, 1 },
    { MD_EEPROM_M24C16, 2048, 16, 0x07ff, 0xae, 1 },
    { MD_EEPROM_M24C65, 8192, 64, 0x1fff, 0xa0, 2 },
};

static bool seek(md_eeprom *chip, const eeprom_case *g)
{
    start(chip);
    if (!send_byte(chip, g->write_select))
        return false;
    if (g->address_bytes == 2 && !send_byte(chip, (uint8_t)(g->address >> 8)))
        return false;
    return g->address_bytes == 0 || send_byte(chip, (uint8_t)g->address);
}

TEST(md_eeprom_ack_occupies_only_the_ninth_clock)
{
    md_eeprom chip;
    uint8_t data[256] = { 0 };
    CHECK(md_eeprom_init(&chip, MD_EEPROM_X24C02, data, sizeof(data)));
    CHECK(md_eeprom_read(&chip));
    CHECK(clock_bit(&chip, true));
    start(&chip);
    CHECK(send_byte(&chip, 0xa0));
    send_bits(&chip, 0x01, 7);
    CHECK(clock_bit(&chip, true));
    CHECK(!clock_bit(&chip, true));
    CHECK(clock_bit(&chip, true));
    stop(&chip);
    CHECK(md_eeprom_read(&chip));
    CHECK(!chip.dirty);
}

TEST(md_eeprom_unrecognized_control_byte_nacks_until_start)
{
    md_eeprom chip;
    uint8_t data[256] = { 0 };
    CHECK(md_eeprom_init(&chip, MD_EEPROM_M24C02, data, sizeof(data)));
    start(&chip);
    CHECK(!send_byte(&chip, 0x80));
    CHECK(!send_byte(&chip, 0xa0));
    start(&chip);
    CHECK(send_byte(&chip, 0xa0));
    CHECK(send_byte(&chip, 0x12));
    stop(&chip);
    CHECK(!chip.dirty);
}

TEST(md_eeprom_random_reads_wrap_at_capacity_and_nack_releases_bus)
{
    for (size_t i = 0; i < sizeof(geometries) / sizeof(geometries[0]); i++) {
        const eeprom_case *g = &geometries[i];
        md_eeprom chip;
        uint8_t data[8193] = { 0 };
        data[g->address] = 0x96;
        data[0] = 0x53;
        data[g->capacity] = 0x2b;
        CHECK(md_eeprom_init(&chip, g->model, data, sizeof(data)));
        CHECK(seek(&chip, g));
        start(&chip);
        CHECK(send_byte(&chip, (uint8_t)(g->write_select | 1)));
        CHECK_EQ(recv_byte(&chip, true), 0x96);
        CHECK_EQ(recv_byte(&chip, false), 0x53);
        for (unsigned n = 0; n < 9; n++)
            CHECK(clock_bit(&chip, true));
        stop(&chip);
        CHECK(md_eeprom_read(&chip));
        CHECK(!chip.dirty);
    }
}

TEST(md_eeprom_page_geometries_wrap_and_commit_on_stop)
{
    for (size_t i = 0; i < sizeof(geometries) / sizeof(geometries[0]); i++) {
        const eeprom_case *g = &geometries[i];
        md_eeprom chip;
        uint8_t data[8193] = { 0 };
        size_t page_base = g->capacity - g->page;
        CHECK(!md_eeprom_init(&chip, g->model, data, g->capacity - 1));
        CHECK(md_eeprom_init(&chip, g->model, data, sizeof(data)));
        CHECK(seek(&chip, g));
        CHECK(send_byte(&chip, 0x96));
        CHECK(send_byte(&chip, 0x53));
        CHECK(send_byte(&chip, 0x2b));
        CHECK_EQ(data[g->address], 0);
        CHECK_EQ(data[page_base], 0);
        CHECK(!chip.dirty);
        stop(&chip);
        CHECK(chip.dirty);
        CHECK_EQ(data[g->address], 0x96);
        CHECK_EQ(data[page_base], 0x53);
        CHECK_EQ(data[page_base + 1], 0x2b);
        CHECK_EQ(data[page_base - 1], 0);
        CHECK_EQ(data[g->capacity], 0);
        chip.dirty = false;
        CHECK(seek(&chip, g));
        CHECK(send_byte(&chip, 0x96));
        CHECK(send_byte(&chip, 0x53));
        CHECK(send_byte(&chip, 0x2b));
        stop(&chip);
        CHECK(!chip.dirty);
    }
}

TEST(md_eeprom_partial_byte_or_restart_does_not_program_data)
{
    md_eeprom chip;
    uint8_t data[128] = { 0 };
    CHECK(md_eeprom_init(&chip, MD_EEPROM_X24C01, data, sizeof(data)));
    start(&chip);
    CHECK(send_byte(&chip, 0x4a));
    send_bits(&chip, 0xff, 4);
    stop(&chip);
    CHECK_EQ(data[0x25], 0);
    CHECK(!chip.dirty);
    start(&chip);
    CHECK(send_byte(&chip, 0x4a));
    CHECK(send_byte(&chip, 0xff));
    start(&chip);
    CHECK(send_byte(&chip, 0x4b));
    CHECK_EQ(recv_byte(&chip, false), 0);
    stop(&chip);
    CHECK_EQ(data[0x25], 0);
    CHECK(!chip.dirty);
}
