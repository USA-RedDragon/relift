/**
 * @file bus_test.c
 * @brief The ST's bus: RAM bank sizing through $FF8001, the bus error and
 * address error rules, supervisor-only areas, ROM and cartridge windows,
 * byte lane behaviour of I/O, wait-state rounding and the ST/STE register
 * differences.
 */
#include "fixture.h"

static rl_st m;

static uint32_t rd(uint32_t a, unsigned n, bool sup, rl_st_status *s)
{
    uint32_t v = 0;
    *s = rl_st_read(&m, a, n, sup, 0, &v);
    return v;
}

TEST(ram_bank_sizing)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 1024));
    rl_st_status s;
    CHECK_EQ(rd8(&m, 0xFF8001, 0), 0x05);
    wr8(&m, 0x7FFFF, 0x5A, 0);
    wr8(&m, 0x80000, 0xA5, 0);
    wr8(&m, 0xFFFFF, 0x77, 0);
    CHECK_EQ(rd8(&m, 0x7FFFF, 0), 0x5A);
    CHECK_EQ(rd8(&m, 0x80000, 0), 0xA5);
    CHECK_EQ(rd8(&m, 0xFFFFF, 0), 0x77);
    rd(0x100000, 1, true, &s);
    CHECK_EQ(s, RL_ST_BUS_ERROR);
    wr8(&m, 0xFF8001, 0x00, 0);
    CHECK_EQ(rd8(&m, 0xFF8001, 0), 0x00);
    rd(0x3FFFF, 1, true, &s);
    CHECK_EQ(s, RL_ST_OK);
    rd(0x40000, 1, true, &s);
    CHECK_EQ(s, RL_ST_BUS_ERROR);
    wr8(&m, 0x20000, 1, 0);
    CHECK_EQ(rd8(&m, 0x20000, 0), 1);
    rl_st_free(&m);
}

TEST(ram_configurations)
{
    static const unsigned kib[] = {256, 512, 640, 1024, 2048, 2176, 2560, 4096};
    static const uint32_t top[] = {0x40000, 0x80000, 0xA0000, 0x100000, 0x200000, 0x220000, 0x280000, 0x400000};
    for (unsigned i = 0; i < 8; i++) {
        CHECK(boot(&m, RL_ST_MODEL_ST, false, false, kib[i]));
        rl_st_status s;
        rd(top[i] - 1, 1, true, &s);
        CHECK_EQ(s, RL_ST_OK);
        rd(top[i], 1, true, &s);
        CHECK_EQ(s, RL_ST_BUS_ERROR);
        rl_st_free(&m);
    }
    CHECK(!boot(&m, RL_ST_MODEL_ST, false, false, 768));
}

TEST(memconfig_bank_mapping_and_mirroring)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 640));
    CHECK_EQ(rd8(&m, 0xFF8001, 0), 0x04);
    wr8(&m, 0x80000, 0x11, 0);
    wr8(&m, 0x9FFFF, 0x22, 0);
    CHECK_EQ(rd8(&m, 0x80000, 0), 0x11);
    CHECK_EQ(rd8(&m, 0x9FFFF, 0), 0x22);
    wr8(&m, 0xFF8001, 0x00, 0);
    CHECK_EQ(rd8(&m, 0x20000, 0), 0x11);
    rl_st_free(&m);
}

TEST(supervisor_and_low_memory_rules)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    rl_st_status s;
    rd(0x0, 4, false, &s);
    CHECK_EQ(s, RL_ST_BUS_ERROR);
    rd(0x7FF, 1, false, &s);
    CHECK_EQ(s, RL_ST_BUS_ERROR);
    rd(0x800, 1, false, &s);
    CHECK_EQ(s, RL_ST_OK);
    rd(0x0, 4, true, &s);
    CHECK_EQ(s, RL_ST_OK);
    rd(0xFF8001, 1, false, &s);
    CHECK_EQ(s, RL_ST_BUS_ERROR);
    rd(0xFFFFFF, 1, false, &s);
    CHECK_EQ(s, RL_ST_BUS_ERROR);
    CHECK_EQ(rl_st_write(&m, 0x100, 2, false, 0, 1), RL_ST_BUS_ERROR);
    CHECK_EQ(rl_st_write(&m, 0xFF8240, 2, false, 0, 1), RL_ST_BUS_ERROR);
    CHECK_EQ(rl_st_write(&m, 0x1000, 2, false, 0, 0x1234), RL_ST_OK);
    rl_st_free(&m);
}

TEST(unmapped_regions_bus_error)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    static const uint32_t bad[] = {0x400000, 0x800000, 0xDFFFFF, 0xF00000, 0xF9FFFF, 0xFF0000, 0xFF7FFF,
                                   0xFF8010, 0xFF8300, 0xFF8400, 0xFF9000, 0xFFFB00, 0xFFFC08, 0xFF8900};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        rl_st_status s;
        rd(bad[i], 1, true, &s);
        CHECK_EQ(s, RL_ST_BUS_ERROR);
        CHECK_EQ(rl_st_write(&m, bad[i], 1, true, 0, 0), RL_ST_BUS_ERROR);
    }
    rl_st_free(&m);
}

TEST(odd_word_and_long_access_is_address_error)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    rl_st_status s;
    rd(0x1001, 2, true, &s);
    CHECK_EQ(s, RL_ST_ADDRESS_ERROR);
    rd(0x1002, 4, true, &s);
    CHECK_EQ(s, RL_ST_OK);
    rd(0x1003, 4, true, &s);
    CHECK_EQ(s, RL_ST_ADDRESS_ERROR);
    CHECK_EQ(rl_st_write(&m, 0xFF8240, 2, true, 0, 0), RL_ST_OK);
    CHECK_EQ(rl_st_write(&m, 0xFF8241, 2, true, 0, 0), RL_ST_ADDRESS_ERROR);
    CHECK_EQ(rl_st_write(&m, 0x1001, 4, true, 0, 0), RL_ST_ADDRESS_ERROR);
    rl_st_free(&m);
}

TEST(big_endian_word_and_long_access)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    CHECK_EQ(rl_st_write(&m, 0x2000, 4, true, 0, 0x12345678u), RL_ST_OK);
    CHECK_EQ(rd8(&m, 0x2000, 0), 0x12);
    CHECK_EQ(rd8(&m, 0x2003, 0), 0x78);
    CHECK_EQ(rd16(&m, 0x2002, 0), 0x5678);
    rl_st_status s;
    CHECK_EQ(rd(0x2000, 4, true, &s), 0x12345678u);
    rl_st_free(&m);
}

TEST(rom_windows_cartridge_and_vectors)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    static uint8_t rom[0x80000];
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u + 1u);
    CHECK(rl_st_load_rom(&m, rom, 0x30000, RL_ST_ROM_FC0000));
    CHECK_EQ(rd8(&m, 0xFC0000, 0), rom[0]);
    CHECK_EQ(rd8(&m, 0xFC1234, 0), rom[0x1234]);
    CHECK_EQ(rd8(&m, 0xFEFFFF, 0), rom[0x2FFFF]);
    CHECK_EQ(rd8(&m, 0xE00000, 0), 0xFF);
    CHECK_EQ(rd8(&m, 0x0, 0), rom[0]);
    CHECK_EQ(rd8(&m, 0x7, 0), rom[7]);
    CHECK_EQ(rd8(&m, 0x8, 0), 0);
    CHECK_EQ(rl_st_write(&m, 0xFC0000, 1, true, 0, 1), RL_ST_BUS_ERROR);
    CHECK_EQ(rl_st_write(&m, 0xFA0000, 1, true, 0, 1), RL_ST_BUS_ERROR);
    uint8_t cart[0x400];
    for (size_t i = 0; i < sizeof cart; i++)
        cart[i] = (uint8_t)(i ^ 0xA5u);
    CHECK(rl_st_load_cart(&m, cart, sizeof cart));
    CHECK_EQ(rd8(&m, 0xFA0000, 0), cart[0]);
    CHECK_EQ(rd8(&m, 0xFA03FF, 0), cart[0x3FF]);
    CHECK_EQ(rd8(&m, 0xFA0400, 0), 0xFF);
    CHECK(!rl_st_load_cart(&m, cart, 0x20001));
    CHECK(rl_st_load_rom(&m, rom, 0x80000, RL_ST_ROM_E00000));
    CHECK_EQ(rd8(&m, 0xE00010, 0), rom[0x10]);
    CHECK_EQ(rd8(&m, 0xFC0000, 0), 0xFF);
    CHECK(!rl_st_load_rom(&m, rom, 0x30000, 0x123456));
    CHECK_EQ(rl_st_peek(&m, 0xE00010), rom[0x10]);
    CHECK_EQ(rl_st_peek(&m, 0xFF8001), -1);
    CHECK_EQ(rl_st_peek(&m, 0x500000), -1);
    rl_st_free(&m);
}

TEST(io_byte_lanes)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    CHECK_EQ(rd8(&m, 0xFF8000, 0), 0xFF);
    CHECK_EQ(rd8(&m, 0xFF8001, 0), 0x04);
    wr16(&m, 0xFF8000, 0x0009, 0);
    CHECK_EQ(rd8(&m, 0xFF8001, 0), 0x09);
    wr8(&m, 0xFF8000, 0x03, 0);
    CHECK_EQ(rd8(&m, 0xFF8001, 0), 0x09);
    wr8(&m, 0xFF8800, 7, 0);
    CHECK_EQ(rd8(&m, 0xFF8801, 0), 0xFF);
    wr8(&m, 0xFFFA00, 0x55, 0);
    CHECK_EQ(rd8(&m, 0xFFFA00, 0), 0xFF);
    rl_st_free(&m);
}

TEST(wait_state_rounding_to_four_clock_slots)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    CHECK_EQ(rl_st_wait(0), 0u);
    CHECK_EQ(rl_st_wait(1), 3u);
    CHECK_EQ(rl_st_wait(2), 2u);
    CHECK_EQ(rl_st_wait(3), 1u);
    CHECK_EQ(rl_st_wait(4), 0u);
    CHECK_EQ(rl_st_wait(1001), 3u);
    for (uint64_t c = 0; c < 4000; c += 7)
        CHECK_EQ((c + rl_st_wait(c)) % 4u, 0u);
    rl_st_free(&m);
}

TEST(cycle_and_time_conversion_round_trips)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    for (uint64_t c = 0; c < 20000000ull; c += 999983ull) {
        CHECK_EQ(rl_st_cycle(&m, rl_st_ns(&m, c)), c);
    }
    CHECK_EQ(rl_st_cycle(&m, 1000000000ull), RL_ST_CPU_HZ_PAL);
    rl_st_free(&m);
    CHECK(boot(&m, RL_ST_MODEL_ST, true, false, 512));
    CHECK_EQ(rl_st_cycle(&m, 1000000000ull), RL_ST_CPU_HZ_NTSC);
    rl_st_free(&m);
}

TEST(video_base_registers_st_versus_ste)
{
    CHECK(boot(&m, RL_ST_MODEL_ST, false, false, 512));
    wr8(&m, 0xFF8201, 0x01, 0);
    wr8(&m, 0xFF8203, 0x23, 0);
    wr8(&m, 0xFF820D, 0x45, 0);
    CHECK_EQ(rd8(&m, 0xFF8201, 0), 0x01);
    CHECK_EQ(rd8(&m, 0xFF8203, 0), 0x23);
    CHECK_EQ(rd8(&m, 0xFF820D, 0), 0xFF);
    wr8(&m, 0xFF820F, 0x10, 0);
    CHECK_EQ(rd8(&m, 0xFF820F, 0), 0xFF);
    wr16(&m, 0xFF8240, 0xFFFF, 0);
    CHECK_EQ(rd16(&m, 0xFF8240, 0), 0x0777);
    rl_st_free(&m);
    CHECK(boot(&m, RL_ST_MODEL_STE, false, false, 1024));
    wr8(&m, 0xFF8201, 0x01, 0);
    wr8(&m, 0xFF8203, 0x23, 0);
    wr8(&m, 0xFF820D, 0x45, 0);
    CHECK_EQ(rd8(&m, 0xFF820D, 0), 0x44);
    wr8(&m, 0xFF820F, 0x10, 0);
    CHECK_EQ(rd8(&m, 0xFF820F, 0), 0x10);
    wr16(&m, 0xFF8240, 0xFFFF, 0);
    CHECK_EQ(rd16(&m, 0xFF8240, 0), 0x0FFF);
    wr8(&m, 0xFF8265, 0x1F, 0);
    CHECK_EQ(rd8(&m, 0xFF8265, 0), 0x0F);
    rl_st_free(&m);
}
