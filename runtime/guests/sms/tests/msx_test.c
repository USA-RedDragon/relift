/**
 * @file msx_test.c
 * @brief The MSX1 machine with a synthetic BIOS: primary slots and an
 * expanded slot's subslot register, the plain board's load pages, the ASCII8,
 * ASCII16, Konami and Konami SCC bank registers, the VDP interrupt on INT,
 * the ASCII8 and ASCII16 boards with battery SRAM, keyboard reads through the PPI, joystick reads through the AY and the M1
 * wait setting.
 */
#include "runner.h"

#include "sms.h"

static sms m;
static uint8_t rom[0x20000];
static uint8_t bios[0x8000];

/** @brief Byte o of the synthetic image: its 8 KiB unit in the low bits, the offset's high nibble above. */
static uint8_t at(unsigned unit, unsigned o) { return (uint8_t)((unit & 0x0Fu) | (o & 0x1000u ? 0x80u : 0)); }

static void fill(size_t len)
{
    for (size_t i = 0; i < len; i++)
        rom[i] = at((unsigned)(i >> 13), (unsigned)i);
}

static void boot_with(sms_mapper mapper, size_t len, const sms_msx_config *x)
{
    for (size_t i = 0; i < sizeof bios; i++)
        bios[i] = (uint8_t)(0xB0u ^ (i >> 8));
    sms_config cfg = {.system = SMS_SYSTEM_MSX1, .region = SMS_REGION_NTSC_J, .mapper = mapper, .bios = bios,
                      .bios_len = sizeof bios};
    if (x)
        cfg.msx = *x;
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, len), 0);
}

static void boot(sms_mapper mapper, size_t len)
{
    fill(len);
    boot_with(mapper, len, NULL);
}

static void slots(uint8_t a8) { sms_out(&m, 0xA8, a8, 0); }

TEST(msx_powers_on_with_page_n_in_slot_n)
{
    boot(SMS_MAPPER_SEGA, 0x4000);
    CHECK_EQ(sms_in(&m, 0xA8, 0), 0xE4);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xFF);
    sms_write(&m, 0xC000, 0x42, 0);
    CHECK_EQ(sms_read(&m, 0xC000, 0), 0x42);
    slots(0x00);
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0xB0);
    CHECK_EQ(sms_read(&m, 0x7FFF, 0), (uint8_t)(0xB0 ^ 0x7F));
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0xFFFF, 0), 0xFF);
    sms_write(&m, 0x0010, 0x12, 0);
    CHECK_EQ(sms_read(&m, 0x0010, 0), 0xB0);
    CHECK(sms_system_tms(SMS_SYSTEM_MSX1));
}

TEST(msx_port_a8_selects_a_primary_slot_per_page)
{
    boot(SMS_MAPPER_SEGA, 0x4000);
    slots(0xF4);
    CHECK_EQ(sms_in(&m, 0xA8, 0), 0xF4);
    CHECK_EQ(sms_read(&m, 0x0001, 0), 0xB0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0x5000, 0), at(0, 0x1000));
    CHECK_EQ(sms_read(&m, 0x6000, 0), at(1, 0));
    sms_write(&m, 0x8000, 0x5A, 0);
    sms_write(&m, 0xC123, 0xA5, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0x5A);
    CHECK_EQ(sms_read(&m, 0xC123, 0), 0xA5);
    CHECK_EQ(m.msx.ram[0xC123], 0xA5);
    slots(0xFF);
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0xFF);
    sms_write(&m, 0x0000, 0x77, 0);
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0x77);
    slots(0xA8);
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0xB0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xFF);
    sms_out(&m, 0xAB, 0x82, 0);
    CHECK_EQ(sms_in(&m, 0xA8, 0), 0xA8);
    sms_msx_page v;
    slots(0xF4);
    sms_msx_page_view(&m, 1, &v);
    CHECK_EQ(v.primary, 1);
    CHECK_EQ(v.device, SMS_MSX_CART1);
    CHECK_EQ(v.unit[0], 0);
    CHECK_EQ(v.unit[1], 1);
    CHECK_EQ(sms_slot_bank(&m, 1), 0);
    CHECK_EQ(sms_slot_bank(&m, 0), -1);
    CHECK_EQ(sms_slot_bank(&m, 3), -1);
    sms_msx_page_view(&m, 3, &v);
    CHECK_EQ(v.device, SMS_MSX_RAM);
    CHECK_EQ(v.unit[0], 6);
    CHECK_EQ(v.unit[1], 7);
}

TEST(msx_an_expanded_slot_has_a_subslot_register_at_ffff)
{
    fill(0x4000);
    sms_msx_config x = {.expanded = 1u << 3};
    boot_with(SMS_MAPPER_SEGA, 0x4000, &x);
    slots(0xC0);
    CHECK_EQ(sms_read(&m, 0xFFFF, 0), 0xFF);
    sms_write(&m, 0xC000, 0x11, 0);
    CHECK_EQ(sms_read(&m, 0xC000, 0), 0x11);
    sms_write(&m, 0xFFFF, 0x40, 0);
    CHECK_EQ(sms_read(&m, 0xFFFF, 0), 0xBF);
    CHECK_EQ(sms_read(&m, 0xC000, 0), 0xFF);
    sms_msx_page v;
    sms_msx_page_view(&m, 3, &v);
    CHECK_EQ(v.primary, 3);
    CHECK_EQ(v.secondary, 1);
    CHECK_EQ(v.device, SMS_MSX_EMPTY);
    CHECK_EQ(v.unit[0], -1);
    sms_write(&m, 0xFFFF, 0x00, 0);
    CHECK_EQ(sms_read(&m, 0xC000, 0), 0x11);
    CHECK_EQ(sms_read(&m, 0xFFFF, 0), 0xFF);
    CHECK_EQ(m.msx.ram[0xFFFF], 0xFF);
    slots(0xFC);
    sms_write(&m, 0xFFFF, 0x0C, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xFF);
    sms_write(&m, 0xFFFF, 0x00, 0);
    sms_write(&m, 0x4000, 0x33, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), 0x33);
    slots(0x00);
    CHECK_EQ(sms_read(&m, 0x7FFF, 0), (uint8_t)(0xB0 ^ 0x7F));
    sms_write(&m, 0x7FFF, 0x99, 0);
    slots(0xFF);
    CHECK_EQ(sms_read(&m, 0x7FFF, 0), 0xFF);
    CHECK_EQ(m.msx.secondary[3], 0x00);
}

TEST(msx_a_slot_that_is_not_expanded_has_ram_at_ffff)
{
    boot(SMS_MAPPER_SEGA, 0x4000);
    slots(0xC0);
    sms_write(&m, 0xFFFF, 0x5A, 0);
    CHECK_EQ(sms_read(&m, 0xFFFF, 0), 0x5A);
    CHECK_EQ(m.msx.secondary[3], 0);
}

TEST(msx_the_plain_board_loads_from_its_header)
{
    sms_msx_page v;
    fill(0x4000);
    rom[0] = 'A';
    rom[1] = 'B';
    rom[2] = 0x10;
    rom[3] = 0x80;
    boot_with(SMS_MAPPER_SEGA, 0x4000, NULL);
    slots(0x14);
    CHECK_EQ(m.msx.cart[0].base_page, 2);
    CHECK_EQ(sms_read(&m, 0x4002, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0x8002, 0), 0x10);
    CHECK_EQ(sms_read(&m, 0xA000, 0), at(1, 0));
    sms_msx_page_view(&m, 1, &v);
    CHECK_EQ(v.unit[0], -1);
    CHECK_EQ(sms_slot_bank(&m, 2), 0);

    rom[3] = 0x40;
    boot_with(SMS_MAPPER_SEGA, 0x4000, NULL);
    CHECK_EQ(m.msx.cart[0].base_page, 1);

    fill(0xC000);
    rom[0x4000] = 'A';
    rom[0x4001] = 'B';
    boot_with(SMS_MAPPER_SEGA, 0xC000, NULL);
    slots(0x55);
    CHECK_EQ(m.msx.cart[0].base_page, 0);
    CHECK_EQ(sms_read(&m, 0x0000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0x4001, 0), 'B');
    CHECK_EQ(sms_read(&m, 0xA000, 0), at(5, 0));
    CHECK_EQ(sms_read(&m, 0xC000, 0), 0xFF);
    CHECK_EQ(sms_slot_bank(&m, 2), 2);
    CHECK_EQ(sms_slot_bank(&m, 3), -1);

    fill(0x8000);
    boot_with(SMS_MAPPER_SEGA, 0x8000, &(sms_msx_config){.load = SMS_MSX_LOAD_PAGE1});
    slots(0x55);
    CHECK_EQ(sms_read(&m, 0x3FFF, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0xBFFF, 0), at(3, 0x1FFF));
    CHECK_EQ(sms_read(&m, 0xC000, 0), 0xFF);

    fill(0x10000);
    boot_with(SMS_MAPPER_SEGA, 0x10000, NULL);
    slots(0x55);
    CHECK_EQ(m.msx.cart[0].base_page, 0);
    CHECK_EQ(sms_read(&m, 0xFFFF, 0), at(7, 0x1FFF));
    CHECK_EQ(sms_slot_bank(&m, 3), 3);

    fill(0x2000);
    boot_with(SMS_MAPPER_SEGA, 0x2000, &(sms_msx_config){.load = SMS_MSX_LOAD_PAGE1});
    slots(0x55);
    CHECK_EQ(sms_read(&m, 0x4010, 0), at(0, 0x10));
    CHECK_EQ(sms_read(&m, 0x7010, 0), at(0, 0x1010));
    CHECK_EQ(sms_read(&m, 0x8010, 0), 0xFF);
    sms_msx_page_view(&m, 1, &v);
    CHECK_EQ(v.unit[0], 0);
    CHECK_EQ(v.unit[1], 0);
    CHECK_EQ(sms_slot_bank(&m, 1), -1);
}

TEST(msx_ascii8_bank_registers)
{
    boot(SMS_MAPPER_ASCII8, 0x20000);
    slots(0x55);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0xA000, 0), at(0, 0));
    sms_write(&m, 0x6000, 3, 0);
    sms_write(&m, 0x6FFF, 4, 0);
    sms_write(&m, 0x7000, 5, 0);
    sms_write(&m, 0x7800, 6, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(3, 0));
    CHECK_EQ(sms_read(&m, 0x6000, 0), at(4, 0));
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(5, 0));
    CHECK_EQ(sms_read(&m, 0xBFFF, 0), at(6, 0x1FFF));
    CHECK_EQ(sms_read(&m, 0xC000, 0), at(3, 0));
    CHECK_EQ(sms_read(&m, 0x0000, 0), at(5, 0));
    sms_write(&m, 0x5FFF, 9, 0);
    sms_write(&m, 0x8000, 9, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(3, 0));
    sms_write(&m, 0x6000, 0x10 + 2, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(2, 0));
    sms_msx_page v;
    sms_msx_page_view(&m, 1, &v);
    CHECK_EQ(v.unit[0], 2);
    CHECK_EQ(v.unit[1], 4);
    CHECK_EQ(sms_slot_bank(&m, 1), -1);
    sms_write(&m, 0x6800, 3, 0);
    CHECK_EQ(sms_slot_bank(&m, 1), 1);
}

TEST(msx_ascii16_bank_registers)
{
    boot(SMS_MAPPER_ASCII16, 0x20000);
    slots(0x55);
    CHECK_EQ(sms_slot_bank(&m, 1), 0);
    CHECK_EQ(sms_slot_bank(&m, 2), 0);
    sms_write(&m, 0x6000, 3, 0);
    sms_write(&m, 0x7000, 5, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(6, 0));
    CHECK_EQ(sms_read(&m, 0x6000, 0), at(7, 0));
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(10, 0));
    CHECK_EQ(sms_read(&m, 0xC000, 0), at(6, 0));
    CHECK_EQ(sms_read(&m, 0x0000, 0), at(10, 0));
    CHECK_EQ(sms_slot_bank(&m, 1), 3);
    CHECK_EQ(sms_slot_bank(&m, 2), 5);
    sms_write(&m, 0x77FF, 2, 0);
    CHECK_EQ(sms_slot_bank(&m, 2), 2);
    sms_write(&m, 0x6FFF, 1, 0);
    CHECK_EQ(sms_slot_bank(&m, 1), 1);
    sms_write(&m, 0x5000, 7, 0);
    CHECK_EQ(sms_slot_bank(&m, 1), 1);
}

TEST(msx_ascii8_sram_maps_at_the_bit_above_the_bank_count)
{
    boot(SMS_MAPPER_ASCII8_SRAM, 0x20000);
    slots(0x55);
    CHECK_EQ(m.cart_ram_mask, 0x1FFFu);
    CHECK_EQ(m.msx.sram_read(&m, 0), 0xFF);
    sms_write(&m, 0x7000, 0x10, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xFF);
    sms_write(&m, 0x8001, 0x5A, 0);
    sms_write(&m, 0x9FFF, 0xA5, 0);
    CHECK_EQ(sms_read(&m, 0x8001, 0), 0x5A);
    CHECK_EQ(m.msx.sram_read(&m, 1), 0x5A);
    CHECK_EQ(m.msx.sram_read(&m, 0x1FFF), 0xA5);
    CHECK(m.cart_ram_dirty);
    CHECK_EQ(sms_read(&m, 0x0001, 0), 0x5A);
    sms_msx_page v;
    sms_msx_page_view(&m, 2, &v);
    CHECK_EQ(v.unit[0], -1);
    CHECK_EQ(v.unit[1], 0);
    sms_write(&m, 0x7000, 0x0F, 0);
    CHECK_EQ(sms_read(&m, 0x8001, 0), at(15, 1));
    sms_write(&m, 0x8001, 0x11, 0);
    CHECK_EQ(m.msx.sram_read(&m, 1), 0x5A);
    sms_write(&m, 0x7000, 0x20, 0);
    CHECK_EQ(sms_read(&m, 0x8001, 0), at(0x20, 1));
}

TEST(msx_ascii8_sram_is_read_only_below_0x8000_and_shared_by_all_windows)
{
    boot(SMS_MAPPER_ASCII8_SRAM, 0x20000);
    slots(0x55);
    sms_write(&m, 0x6800, 0x10, 0);
    sms_write(&m, 0x4001, 0x77, 0);
    sms_write(&m, 0x6001, 0x77, 0);
    CHECK_EQ(m.msx.sram_read(&m, 1), 0xFF);
    CHECK(!m.cart_ram_dirty);
    CHECK_EQ(sms_read(&m, 0x6001, 0), 0xFF);
    sms_write(&m, 0x7000, 0x10, 0);
    sms_write(&m, 0x8002, 0x33, 0);
    CHECK_EQ(sms_read(&m, 0x6002, 0), 0x33);
    sms_write(&m, 0x7800, 0x10, 0);
    sms_write(&m, 0xA003, 0x44, 0);
    CHECK_EQ(sms_read(&m, 0x8003, 0), 0x44);
    sms_write(&m, 0x7000, 0x00, 0);
    sms_write(&m, 0xA004, 0x55, 0);
    CHECK_EQ(m.msx.sram_read(&m, 4), 0x55);
    sms_write(&m, 0x7800, 0x00, 0);
    sms_write(&m, 0xA004, 0x66, 0);
    CHECK_EQ(m.msx.sram_read(&m, 4), 0x55);
}

TEST(msx_ascii8_sram_bit_follows_the_rom_size)
{
    boot(SMS_MAPPER_ASCII8_SRAM, 0x8000);
    CHECK_EQ(m.msx.cart[0].sram_bit, 4u);
    boot(SMS_MAPPER_ASCII8_SRAM, 0x20000);
    CHECK_EQ(m.msx.cart[0].sram_bit, 0x10u);
    sms_write(&m, 0x6000, 0x20, 0);
    slots(0x55);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0x20, 0));
}

TEST(msx_ascii16_sram_mirrors_2_kib_and_maps_with_bit_4)
{
    boot(SMS_MAPPER_ASCII16_SRAM, 0x20000);
    slots(0x55);
    CHECK_EQ(m.cart_ram_mask, 0x7FFu);
    sms_write(&m, 0x7000, 0x10, 0);
    sms_write(&m, 0x8001, 0x5A, 0);
    sms_write(&m, 0x8802, 0xA5, 0);
    CHECK_EQ(sms_read(&m, 0x8801, 0), 0x5A);
    CHECK_EQ(sms_read(&m, 0xA002, 0), 0xA5);
    CHECK_EQ(sms_read(&m, 0xBFFF, 0), 0xFF);
    CHECK(m.cart_ram_dirty);
    sms_write(&m, 0x6000, 0x10, 0);
    CHECK_EQ(sms_read(&m, 0x4001, 0), 0x5A);
    CHECK_EQ(sms_read(&m, 0x7002, 0), 0xA5);
    sms_write(&m, 0x4003, 0x99, 0);
    sms_write(&m, 0x7003, 0x99, 0);
    CHECK_EQ(m.msx.sram_read(&m, 3), 0xFF);
    sms_write(&m, 0x7000, 0x03, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(6, 0));
    sms_write(&m, 0x8001, 0x10, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(6, 0));
    sms_write(&m, 0x6800, 0x01, 0);
    sms_write(&m, 0x7800, 0x01, 0);
    sms_write(&m, 0x7000, 0x12, 0);
    CHECK_EQ(sms_read(&m, 0x8001, 0), 0x5A);
}

TEST(msx_konami_bank_registers)
{
    boot(SMS_MAPPER_KONAMI, 0x20000);
    slots(0x55);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0x6000, 0), at(1, 0));
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0xC000, 0), 0xFF);
    sms_write(&m, 0x4000, 7, 0);
    sms_write(&m, 0x6000, 2, 0);
    sms_write(&m, 0x8000, 4, 0);
    sms_write(&m, 0xA000, 9, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0x6000, 0), at(2, 0));
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(4, 0));
    CHECK_EQ(sms_read(&m, 0xA000, 0), at(9, 0));
    sms_write(&m, 0xA000, 5, 0);
    CHECK_EQ(sms_slot_bank(&m, 2), 2);
}

TEST(msx_konami_scc_bank_registers_and_a_harmless_scc_window)
{
    boot(SMS_MAPPER_KONAMI_SCC, 0x20000);
    slots(0x55);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0xA000, 0), at(3, 0));
    CHECK_EQ(sms_slot_bank(&m, 1), 0);
    CHECK_EQ(sms_slot_bank(&m, 2), 1);
    sms_write(&m, 0x5000, 6, 0);
    sms_write(&m, 0x77FF, 7, 0);
    sms_write(&m, 0x9000, 8, 0);
    sms_write(&m, 0xB000, 9, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(6, 0));
    CHECK_EQ(sms_read(&m, 0x6000, 0), at(7, 0));
    CHECK_EQ(sms_read(&m, 0x8000, 0), at(8, 0));
    CHECK_EQ(sms_read(&m, 0xA000, 0), at(9, 0));
    sms_write(&m, 0x6000, 1, 0);
    sms_write(&m, 0x5800, 1, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(6, 0));
    sms_write(&m, 0x9000, 0x3F, 0);
    sms_write(&m, 0x9800, 0x12, 0);
    sms_write(&m, 0x988F, 0x1F, 0);
    CHECK_EQ(sms_read(&m, 0x9800, 0), at(15, 0x1800));
    CHECK_EQ(m.msx.cart[0].bank[2], 0x3F);
}

TEST(msx_a_second_cartridge_sits_in_slot_2)
{
    static uint8_t two[0x4000];
    for (size_t i = 0; i < sizeof two; i++)
        two[i] = 0xC2;
    fill(0x4000);
    sms_msx_config x = {.cart2 = two, .cart2_len = sizeof two, .cart2_load = SMS_MSX_LOAD_PAGE2};
    boot_with(SMS_MAPPER_SEGA, 0x4000, &x);
    slots(0x24);
    CHECK_EQ(sms_read(&m, 0x4000, 0), at(0, 0));
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xC2);
    sms_msx_page v;
    sms_msx_page_view(&m, 2, &v);
    CHECK_EQ(v.device, SMS_MSX_CART2);
    CHECK_EQ(sms_slot_bank(&m, 2), -1);
}

TEST(msx_the_vdp_interrupt_drives_int)
{
    boot(SMS_MAPPER_SEGA, 0x4000);
    sms_out(&m, 0x99, 0x20, 0);
    sms_out(&m, 0x99, 0x81, 0);
    uint64_t t = sms_cycle_of(&m, 192u * SMS_TMS_LINE);
    CHECK(!sms_int_line(&m, t - 1));
    CHECK(sms_int_line(&m, t));
    CHECK(!m.nmi);
    CHECK_EQ(sms_in(&m, 0x99, t) & 0x80, 0x80);
    CHECK(!sms_int_line(&m, t));
    CHECK_EQ(sms_in(&m, 0xBF, t), 0xFF);
    sms_out(&m, 0x99, 0x00, t);
    sms_out(&m, 0x99, 0x81, t);
    uint64_t next = sms_cycle_of(&m, (262u + 192u) * SMS_TMS_LINE);
    CHECK(!sms_int_line(&m, next));
    CHECK_EQ(sms_in(&m, 0x99, next) & 0x80, 0x80);
}

TEST(msx_the_ppi_reads_the_selected_keyboard_row)
{
    boot(SMS_MAPPER_SEGA, 0x4000);
    sms_out(&m, 0xAB, 0x82, 0);
    sms_out(&m, 0xAA, 0x58, 0);
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0xFF);
    m.buttons = SMS_MSX_SPACE | 0x80u << SMS_MSX_ROW8_SHIFT;
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0x7E);
    sms_msx_key(&m, 8, 5, true);
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0x5E);
    m.buttons = 0;
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0xDF);
    sms_msx_key(&m, 8, 5, false);
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0xFF);
    sms_out(&m, 0xAA, 0x56, 0);
    m.buttons = SMS_MSX_F1;
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0xDF);
    sms_out(&m, 0xAA, 0x57, 0);
    m.buttons = 0x81u << SMS_MSX_ROW7_SHIFT;
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0x7E);
    uint8_t rows[SMS_PPI_ROWS] = {0};
    rows[3] = 0x04;
    sms_msx_keys(&m, rows);
    m.buttons = 0;
    sms_out(&m, 0xAA, 0x53, 0);
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0xFB);
    sms_out(&m, 0xAA, 0x5B, 0);
    CHECK_EQ(sms_in(&m, 0xA9, 0), 0xFF);
    CHECK_EQ(sms_in(&m, 0xAA, 0), 0x5B);
}

static uint8_t ay_reg(unsigned r)
{
    sms_out(&m, 0xA0, (uint8_t)r, 0);
    return sms_in(&m, 0xA2, 0);
}

TEST(msx_the_ay_reads_the_joystick_port_that_port_b_selects)
{
    boot(SMS_MAPPER_SEGA, 0x4000);
    CHECK_EQ(ay_reg(14), 0x3F);
    m.buttons = SMS_BUTTON_UP | SMS_MSX_TRIGGER_A | (SMS_BUTTON_RIGHT | SMS_MSX_TRIGGER_B) << SMS_MSX_PORT2_SHIFT;
    CHECK_EQ(ay_reg(14), 0x2E);
    sms_out(&m, 0xA0, 15, 0);
    sms_out(&m, 0xA1, 0x40, 0);
    CHECK_EQ(ay_reg(15), 0x40);
    CHECK_EQ(ay_reg(14), 0x17);
    sms_out(&m, 0xA0, 15, 0);
    sms_out(&m, 0xA1, 0x8F, 0);
    CHECK_EQ(ay_reg(14), 0x2E);
    m.buttons = SMS_BUTTON_LEFT | SMS_BUTTON_RIGHT | SMS_MSX_TRIGGER_B;
    CHECK_EQ(ay_reg(14), 0x1F);
}

TEST(msx_the_m1_wait_is_on_unless_turned_off)
{
    boot(SMS_MAPPER_SEGA, 0x4000);
    CHECK_EQ(m.msx.m1_wait, 1);
    CHECK_EQ(sms_msx_m1_extra(&m, 0x00, 0x00), 1u);
    CHECK_EQ(sms_msx_m1_extra(&m, 0xCB, 0x00), 2u);
    CHECK_EQ(sms_msx_m1_extra(&m, 0xED, 0xB0), 2u);
    CHECK_EQ(sms_msx_m1_extra(&m, 0xDD, 0xCB), 2u);
    fill(0x4000);
    boot_with(SMS_MAPPER_SEGA, 0x4000, &(sms_msx_config){.no_m1_wait = true});
    CHECK_EQ(sms_msx_m1_extra(&m, 0xFD, 0x21), 0u);
}

TEST(msx_a_short_bios_reads_open_bus_past_its_end)
{
    fill(0x4000);
    sms_config cfg = {.system = SMS_SYSTEM_MSX1, .region = SMS_REGION_NTSC_J, .mapper = SMS_MAPPER_SEGA,
                      .bios = bios, .bios_len = 0x10};
    bios[0x0F] = 0x3C;
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, 0x4000), 0);
    CHECK_EQ(sms_read(&m, 0x000F, 0), 0x3C);
    CHECK_EQ(sms_read(&m, 0x0010, 0), 0xFF);
    sms_free(&m);
}
