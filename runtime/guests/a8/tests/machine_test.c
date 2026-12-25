/**
 * @file machine_test.c
 * @brief The memory map of each model: RAM, ROMs, open bus, register
 * mirrors, PORTB banking (OS, BASIC, self-test, XEGS game ROM, 130XE CPU
 * and ANTIC banks), the cartridge over BASIC and its TRIG3 sense, the
 * RESET key and WSYNC.
 */
#include "machine.h"
#include "runner.h"

static rl_a8_machine m;
static uint8_t os10[0x2800];
static uint8_t os16[0x4000];
static uint8_t basic[0x2000];
static uint8_t game[0x2000];
static uint8_t cart8[0x2000];

static void roms(void)
{
    for (size_t i = 0; i < sizeof os10; i++)
        os10[i] = (uint8_t)(0xA0u + (i >> 12));
    for (size_t i = 0; i < sizeof os16; i++)
        os16[i] = (uint8_t)(0xC0u + (i >> 12));
    for (size_t i = 0; i < sizeof basic; i++)
        basic[i] = 0xBA;
    for (size_t i = 0; i < sizeof game; i++)
        game[i] = 0x6A;
    for (size_t i = 0; i < sizeof cart8; i++)
        cart8[i] = 0xCA;
}

static void boot(rl_a8_model model, uint32_t ram_kib)
{
    roms();
    bool xl = rl_a8_model_is_xl(model);
    rl_a8_config cfg = { model, RL_ATARI_NTSC, ram_kib, false, false, xl ? os16 : os10, xl ? sizeof os16 : sizeof os10,
                         basic, game, NULL, NULL };
    CHECK(rl_a8_power_on(&m, &cfg));
}

static void portb(uint8_t v)
{
    rl_a8_write(&m, 0xD303, 0x30, 10);
    rl_a8_write(&m, 0xD301, 0xFF, 11);
    rl_a8_write(&m, 0xD303, 0x34, 12);
    rl_a8_write(&m, 0xD301, v, 13);
}

TEST(machine_rejects_wrong_rom_and_ram_sizes)
{
    roms();
    rl_a8_config cfg = { RL_A8_800XL, RL_ATARI_NTSC, 0, false, false, os10, sizeof os10, NULL, NULL, NULL, NULL };
    CHECK(!rl_a8_power_on(&m, &cfg));
    rl_a8_config c2 = { RL_A8_800, RL_ATARI_NTSC, 52, false, false, NULL, 0, NULL, NULL, NULL, NULL };
    CHECK(!rl_a8_power_on(&m, &c2));
}

TEST(machine_800_48k_ram_os_and_floating_c000)
{
    boot(RL_A8_800, 0);
    CHECK_EQ(m.ram_size, 48u * 1024u);
    rl_a8_write(&m, 0x0000, 0x11, 1);
    rl_a8_write(&m, 0xBFFF, 0x22, 2);
    CHECK_EQ(rl_a8_read(&m, 0x0000, 3), 0x11);
    CHECK_EQ(rl_a8_read(&m, 0xBFFF, 4), 0x22);
    CHECK_EQ(rl_a8_read(&m, 0xC123, 5), 0x22);
    CHECK_EQ(rl_a8_read(&m, 0xD800, 6), 0xA0);
    CHECK_EQ(rl_a8_read(&m, 0xFFFF, 7), 0xA2);
    rl_a8_write(&m, 0xE000, 0x00, 8);
    CHECK_EQ(rl_a8_read(&m, 0xE000, 9), 0xA0);
}

TEST(machine_400_16k_reads_floating_bus_above_ram)
{
    boot(RL_A8_400, 0);
    rl_a8_write(&m, 0x3FFF, 0x5A, 1);
    CHECK_EQ(rl_a8_read(&m, 0x3FFF, 2), 0x5A);
    CHECK_EQ(rl_a8_read(&m, 0x4000, 3), 0x5A);
    rl_a8_write(&m, 0x4000, 0x77, 4);
    CHECK_EQ(rl_a8_read(&m, 0x1000, 5), 0x00);
    CHECK_EQ(rl_a8_read(&m, 0x4000, 6), 0x00);
}

TEST(machine_xl_portb_switches_os_basic_and_self_test)
{
    boot(RL_A8_800XL, 0);
    CHECK_EQ(rl_a8_read(&m, 0xC000, 1), 0xC0);
    CHECK_EQ(rl_a8_read(&m, 0xE000, 2), 0xC2);
    CHECK_EQ(rl_a8_read(&m, 0xA000, 3), 0x00);
    CHECK_EQ(rl_a8_read(&m, 0xD100, 4), 0xFF);
    CHECK_EQ(rl_a8_read(&m, 0xD600, 5), 0xFF);
    portb(0xFE);
    rl_a8_write(&m, 0xC000, 0x31, 20);
    rl_a8_write(&m, 0xFFFE, 0x32, 21);
    CHECK_EQ(rl_a8_read(&m, 0xC000, 22), 0x31);
    CHECK_EQ(rl_a8_read(&m, 0xFFFE, 23), 0x32);
    portb(0x7D);
    CHECK_EQ(rl_a8_read(&m, 0xA000, 30), 0xBA);
    CHECK_EQ(rl_a8_read(&m, 0x5000, 31), 0xC1);
    CHECK_EQ(rl_a8_read(&m, 0x5800, 32), 0x00);
    rl_a8_write(&m, 0xA000, 0x99, 33);
    CHECK_EQ(rl_a8_read(&m, 0xA000, 34), 0xBA);
    portb(0x7C);
    CHECK_EQ(rl_a8_read(&m, 0x5000, 40), 0x00);
    CHECK_EQ(rl_a8_read(&m, 0xC000, 41), 0x31);
}

TEST(machine_ddr_inputs_pull_portb_high)
{
    boot(RL_A8_800XL, 0);
    portb(0xFE);
    CHECK(!m.os_on);
    rl_a8_write(&m, 0xD303, 0x30, 50);
    rl_a8_write(&m, 0xD301, 0x00, 51);
    CHECK(m.os_on);
    CHECK(!m.basic_on);
}

TEST(machine_1200xl_has_no_basic_and_xegs_has_a_game_rom)
{
    boot(RL_A8_1200XL, 0);
    portb(0xFD);
    CHECK_EQ(rl_a8_read(&m, 0xA000, 20), 0x00);
    boot(RL_A8_XEGS, 0);
    portb(0xBF);
    CHECK_EQ(rl_a8_read(&m, 0xA000, 20), 0x6A);
    portb(0xBD);
    CHECK_EQ(rl_a8_read(&m, 0xA000, 21), 0xBA);
}

TEST(machine_130xe_banks_cpu_and_antic_separately)
{
    boot(RL_A8_130XE, 0);
    rl_a8_write(&m, 0x4000, 0x10, 1);
    portb(0xE9);
    rl_a8_write(&m, 0x4000, 0x12, 20);
    CHECK_EQ(m.xram[2 * 0x4000], 0x12);
    CHECK_EQ(rl_a8_read(&m, 0x4000, 21), 0x12);
    CHECK_EQ(rl_a8_antic_peek(&m, 0x4000), 0x10);
    portb(0xD9);
    CHECK_EQ(rl_a8_read(&m, 0x4000, 30), 0x10);
    CHECK_EQ(rl_a8_antic_peek(&m, 0x4000), 0x12);
    portb(0xCD);
    CHECK_EQ(rl_a8_read(&m, 0x4000, 40), 0x00);
    CHECK_EQ(rl_a8_read(&m, 0x8000, 41), 0x00);
}

TEST(machine_self_test_wins_over_extended_bank)
{
    boot(RL_A8_130XE, 0);
    portb(0x61);
    CHECK_EQ(rl_a8_read(&m, 0x5000, 20), 0xC1);
    rl_a8_write(&m, 0x5000, 0x44, 21);
    CHECK_EQ(m.xram[0x1000], 0x00);
    CHECK_EQ(rl_a8_read(&m, 0x4000, 22), 0x00);
}

TEST(machine_600xl_16k_and_its_pullups)
{
    boot(RL_A8_600XL, 0);
    rl_a8_write(&m, 0x4000, 0x12, 1);
    CHECK_EQ(rl_a8_read(&m, 0x4000, 2), 0xFF);
}

TEST(machine_register_mirrors_and_stereo_pokey)
{
    boot(RL_A8_800XL, 0);
    rl_a8_write(&m, 0xD0FA, 0x34, 100);
    CHECK_EQ(m.gtia.s.colbk, 0x34);
    rl_a8_write(&m, 0xD210, 0x55, 101);
    CHECK_EQ(m.pokey[0].s.ch[0].audf, 0x55);
    rl_a8_write(&m, 0xD3FC, 0xF0, 102);
    CHECK_EQ(m.pia.s.ddra, 0xF0);
    rl_a8_write(&m, 0xD4F4, 0x03, 103);
    CHECK_EQ(m.antic.s.hscrol, 0x03);
    roms();
    rl_a8_config cfg = { RL_A8_800XL, RL_ATARI_NTSC, 0, true, false, os16, sizeof os16, basic, NULL, NULL, NULL };
    CHECK(rl_a8_power_on(&m, &cfg));
    rl_a8_write(&m, 0xD210, 0x66, 101);
    rl_a8_write(&m, 0xD200, 0x11, 102);
    CHECK_EQ(m.pokey[1].s.ch[0].audf, 0x66);
    CHECK_EQ(m.pokey[0].s.ch[0].audf, 0x11);
}

TEST(machine_cartridge_beats_basic_and_drives_trig3)
{
    boot(RL_A8_800XL, 0);
    portb(0xFD);
    CHECK_EQ(rl_a8_read(&m, 0xD013, 20) & 1, 0);
    CHECK(rl_a8_insert_cart(&m, 39, cart8, sizeof cart8, 21));
    CHECK_EQ(rl_a8_read(&m, 0xA000, 22), 0xCA);
    CHECK_EQ(rl_a8_read(&m, 0xD013, 23) & 1, 1);
    rl_a8_read(&m, 0xD500, 24);
    CHECK_EQ(rl_a8_read(&m, 0xD013, 25) & 1, 0);
    CHECK_EQ(rl_a8_read(&m, 0xA000, 26), 0xBA);
}

TEST(machine_reset_key_nmi_on_800_and_reset_line_on_xl)
{
    boot(RL_A8_800, 0);
    CHECK(!rl_a8_reset_key(&m, 1000));
    CHECK(rl_a8_take_nmi(&m, 120000));
    CHECK(!rl_a8_take_nmi(&m, 120001));
    boot(RL_A8_800XL, 0);
    portb(0xFE);
    CHECK(rl_a8_reset_key(&m, 100));
    CHECK(m.os_on);
    CHECK_EQ(rl_a8_read(&m, 0xC000, 101), 0xC0);
}

TEST(machine_wsync_holds_the_cpu_to_the_end_of_the_line)
{
    boot(RL_A8_800XL, 0);
    uint64_t t = 114u * 10u + 20u;
    uint32_t wait = rl_a8_write(&m, 0xD40A, 0, t);
    CHECK(wait > 0);
    CHECK((t + 1u + wait) % 114u >= 104u);
}

TEST(machine_os_hle_mode_reads_ff_in_the_os_range)
{
    roms();
    rl_a8_config cfg = { RL_A8_800XL, RL_ATARI_NTSC, 0, false, false, NULL, 0, NULL, NULL, NULL, NULL };
    CHECK(rl_a8_power_on(&m, &cfg));
    CHECK_EQ(rl_a8_read(&m, 0xE456, 1), 0xFF);
    CHECK(m.cfg.os == NULL);
}
