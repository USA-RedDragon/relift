/**
 * @file cart_test.c
 * @brief Cartridge banking by CAR type: synthetic ROMs whose every 4 KB
 * block holds its own index, read back through the windows after each
 * kind of bank switch.
 */
#include "cart.h"
#include "runner.h"

static rl_a8_cart cart;
static uint8_t rom[1024 * 1024];

static void fill(size_t size)
{
    for (size_t i = 0; i < size; i++)
        rom[i] = (uint8_t)(i >> 12);
}

static bool insert(uint32_t type, size_t kib)
{
    fill(kib * 1024u);
    return rl_a8_cart_insert(&cart, type, rom, kib * 1024u);
}

static int at(uint16_t addr)
{
    if (!rl_a8_cart_drives(&cart, addr))
        return -1;
    return rl_a8_cart_peek(&cart, addr, 0x55);
}

TEST(cart_rejects_unknown_types_and_wrong_sizes)
{
    CHECK(!rl_a8_cart_insert(&cart, 4, rom, 32768));
    CHECK(!rl_a8_cart_insert(&cart, 1, rom, 4096));
    CHECK(!rl_a8_cart_rd5(&cart));
    CHECK(!rl_a8_cart_supported(68));
    CHECK(rl_a8_cart_supported(42));
}

TEST(cart_standard_8k_16k_right_and_small_mirrors)
{
    CHECK(insert(1, 8));
    CHECK_EQ(at(0x8000), -1);
    CHECK_EQ(at(0xA000), 0);
    CHECK_EQ(at(0xBFFF), 1);
    CHECK(rl_a8_cart_rd5(&cart));
    CHECK(!rl_a8_cart_rd4(&cart));
    CHECK(insert(2, 16));
    CHECK_EQ(at(0x8000), 0);
    CHECK_EQ(at(0xB000), 3);
    CHECK(insert(21, 8));
    CHECK_EQ(at(0x9000), 1);
    CHECK_EQ(at(0xA000), -1);
    CHECK(insert(57, 2));
    rom[0x7FF] = 0xEE;
    CHECK_EQ(at(0xA7FF), 0xEE);
    CHECK_EQ(at(0xBFFF), 0xEE);
    CHECK(insert(58, 4));
    CHECK_EQ(at(0xA000), 0);
    CHECK(insert(59, 4));
    CHECK_EQ(at(0x9000), 0);
    CHECK_EQ(at(0xA000), -1);
}

TEST(cart_oss_034m_banks_by_address_low_nibble)
{
    CHECK(insert(3, 16));
    CHECK_EQ(at(0xB000), 3);
    rl_a8_cart_cctl_read(&cart, 0x03, 0);
    CHECK_EQ(at(0xA000), 1);
    rl_a8_cart_cctl_write(&cart, 0x04, 0);
    CHECK_EQ(at(0xA000), 2);
    rl_a8_cart_cctl_read(&cart, 0x01, 0);
    CHECK_EQ(at(0xA000), 0);
    rl_a8_cart_cctl_read(&cart, 0x02, 0);
    CHECK_EQ(at(0xA000), 0xFF);
    CHECK(rl_a8_cart_rd5(&cart));
    rl_a8_cart_cctl_read(&cart, 0x08, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
}

TEST(cart_oss_m091_banks_by_a3_and_a0)
{
    CHECK(insert(15, 16));
    CHECK_EQ(at(0xB000), 0);
    CHECK_EQ(at(0xA000), 1);
    rl_a8_cart_cctl_read(&cart, 0x01, 0);
    CHECK_EQ(at(0xA000), 3);
    rl_a8_cart_cctl_read(&cart, 0x09, 0);
    CHECK_EQ(at(0xA000), 2);
    rl_a8_cart_cctl_read(&cart, 0x08, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
}

TEST(cart_db_32k_switches_8000_by_address)
{
    CHECK(insert(5, 32));
    CHECK_EQ(at(0xA000), 6);
    rl_a8_cart_cctl_read(&cart, 0x02, 0);
    CHECK_EQ(at(0x8000), 4);
}

TEST(cart_williams_express_diamond_sdx_banks_and_disable)
{
    CHECK(insert(8, 64));
    rl_a8_cart_cctl_read(&cart, 0x05, 0);
    CHECK_EQ(at(0xA000), 10);
    rl_a8_cart_cctl_write(&cart, 0x08, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
    rl_a8_cart_cctl_write(&cart, 0x01, 0);
    CHECK_EQ(at(0xA000), 2);
    CHECK(insert(22, 32));
    rl_a8_cart_cctl_read(&cart, 0x07, 0);
    CHECK_EQ(at(0xA000), 6);
    CHECK(insert(9, 64));
    rl_a8_cart_cctl_read(&cart, 0x76, 0);
    CHECK_EQ(at(0xA000), 2);
    rl_a8_cart_cctl_read(&cart, 0x06, 0);
    CHECK_EQ(at(0xA000), 2);
    rl_a8_cart_cctl_read(&cart, 0x78, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
    CHECK(insert(10, 64));
    rl_a8_cart_cctl_read(&cart, 0xD0, 0);
    CHECK_EQ(at(0xA000), 14);
    CHECK(insert(11, 64));
    rl_a8_cart_cctl_write(&cart, 0xE7, 0);
    CHECK_EQ(at(0xA000), 0);
    rl_a8_cart_cctl_write(&cart, 0xE8, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
}

TEST(cart_xegs_switches_8000_by_written_data_on_writes_only)
{
    CHECK(insert(13, 64));
    CHECK_EQ(at(0xA000), 14);
    CHECK_EQ(at(0x8000), 0);
    rl_a8_cart_cctl_read(&cart, 0x03, 0);
    CHECK_EQ(at(0x8000), 0);
    rl_a8_cart_cctl_write(&cart, 0x00, 0x0B);
    CHECK_EQ(at(0x8000), 6);
    rl_a8_cart_cctl_write(&cart, 0x00, 0x80);
    CHECK(rl_a8_cart_rd5(&cart));
    CHECK(insert(25, 1024));
    CHECK_EQ(at(0xA000), 254);
    rl_a8_cart_cctl_write(&cart, 0x00, 0x7F);
    CHECK_EQ(at(0x9000), 255);
}

TEST(cart_switchable_xegs_bit_7_disables_both_windows)
{
    CHECK(insert(34, 64));
    rl_a8_cart_cctl_write(&cart, 0x00, 0x02);
    CHECK_EQ(at(0x8000), 4);
    rl_a8_cart_cctl_write(&cart, 0x00, 0x80);
    CHECK(!rl_a8_cart_rd4(&cart));
    CHECK(!rl_a8_cart_rd5(&cart));
    rl_a8_cart_cctl_write(&cart, 0x00, 0x01);
    CHECK_EQ(at(0x8000), 2);
    CHECK_EQ(at(0xA000), 14);
}

TEST(cart_megacart_16k_banks_and_atrax)
{
    CHECK(insert(26, 16));
    rl_a8_cart_cctl_write(&cart, 0x00, 0x80);
    CHECK(!rl_a8_cart_rd4(&cart));
    rl_a8_cart_cctl_write(&cart, 0x00, 0x00);
    CHECK_EQ(at(0x8000), 0);
    CHECK(insert(29, 128));
    rl_a8_cart_cctl_write(&cart, 0x00, 0x05);
    CHECK_EQ(at(0x8000), 20);
    CHECK_EQ(at(0xB000), 23);
    CHECK(insert(17, 128));
    rl_a8_cart_cctl_write(&cart, 0x00, 0x0F);
    CHECK_EQ(at(0xA000), 30);
    rl_a8_cart_cctl_write(&cart, 0x00, 0x80);
    CHECK(!rl_a8_cart_rd5(&cart));
}

TEST(cart_bounty_bob_switches_on_window_accesses)
{
    CHECK(insert(18, 40));
    CHECK_EQ(at(0x8000), 0);
    CHECK_EQ(at(0x9000), 4);
    CHECK_EQ(at(0xA000), 8);
    rl_a8_cart_read(&cart, 0x8FF8, 0);
    CHECK_EQ(at(0x8000), 2);
    rl_a8_cart_write(&cart, 0x9FF9, 0);
    CHECK_EQ(at(0x9000), 7);
    rl_a8_cart_read(&cart, 0x8FF5, 0);
    CHECK_EQ(at(0x8000), 2);
}

TEST(cart_phoenix_blizzard_turn_off_on_any_access)
{
    CHECK(insert(39, 8));
    CHECK(rl_a8_cart_rd5(&cart));
    rl_a8_cart_cctl_read(&cart, 0x42, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
    rl_a8_cart_power_on(&cart);
    CHECK(rl_a8_cart_rd5(&cart));
    CHECK(insert(40, 16));
    rl_a8_cart_cctl_write(&cart, 0x00, 0);
    CHECK(!rl_a8_cart_rd4(&cart));
}

TEST(cart_atarimax_banks_by_address)
{
    CHECK(insert(41, 128));
    rl_a8_cart_cctl_read(&cart, 0x0C, 0);
    CHECK_EQ(at(0xA000), 24);
    rl_a8_cart_cctl_read(&cart, 0x20, 0);
    CHECK_EQ(at(0xA000), 24);
    rl_a8_cart_cctl_write(&cart, 0x10, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
    CHECK(insert(42, 1024));
    rl_a8_cart_cctl_write(&cart, 0x7F, 0);
    CHECK_EQ(at(0xB000), 255);
    rl_a8_cart_cctl_read(&cart, 0x80, 0);
    CHECK(!rl_a8_cart_rd5(&cart));
}
