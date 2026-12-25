/**
 * @file machine_test.c
 * @brief The C64 machine core: the PLA over all 65536 input words against a
 * table generated from the published product terms, the 32 CPU banking modes
 * against the memory configuration tables of the same paper, the 6510 port,
 * RAM under ROM, the I/O mirrors, colour RAM, the VIC-II's bank and character
 * ROM view, the keyboard scan, the interrupt lines, BA stalls, cartridges and
 * the event bound. Every ROM byte is synthetic.
 */
#include "machine.h"
#include "pla_table.h"
#include "runner.h"

static rl_c64_machine m;
static uint8_t kernal[0x2000];
static uint8_t basic[0x2000];
static uint8_t chargen[0x1000];
static uint8_t cart[0x4000];

static void boot_cpu(rl_c64_model model, bool roms, rl_c64_cpu_model cpu)
{
    for (size_t i = 0; i < sizeof kernal; i++)
        kernal[i] = (uint8_t)(0xE0u + (i >> 12));
    for (size_t i = 0; i < sizeof basic; i++)
        basic[i] = 0xBA;
    for (size_t i = 0; i < sizeof chargen; i++)
        chargen[i] = (uint8_t)(0xC0u + (i >> 8));
    for (size_t i = 0; i < sizeof cart; i++)
        cart[i] = (uint8_t)(i < 0x2000u ? 0xA1u : 0xA2u);
    rl_c64_config cfg = { model, RL_CIA_6526, 0, roms ? kernal : NULL, roms ? basic : NULL, roms ? chargen : NULL, cpu };
    CHECK(rl_c64_power_on(&m, &cfg));
}

static void boot_with(rl_c64_model model, bool roms) { boot_cpu(model, roms, RL_C64_CPU_6510); }

static void boot(void) { boot_with(RL_C64_PAL, true); }

static void port(uint8_t ddr, uint8_t value, uint64_t cycle)
{
    rl_c64_write(&m, 0, ddr, cycle);
    rl_c64_write(&m, 1, value, cycle);
}

static uint16_t pla_word(bool loram, bool hiram, bool charen, bool game, bool exrom, unsigned nib, bool write)
{
    uint16_t w = RL_C64_PLA_VA14 | RL_C64_PLA_BA;
    w |= (uint16_t)((loram ? RL_C64_PLA_LORAM : 0u) | (hiram ? RL_C64_PLA_HIRAM : 0u) | (charen ? RL_C64_PLA_CHAREN : 0u));
    w |= (uint16_t)((game ? RL_C64_PLA_GAME : 0u) | (exrom ? RL_C64_PLA_EXROM : 0u) | (write ? 0u : RL_C64_PLA_RW));
    w |= (uint16_t)(((nib & 8u) ? RL_C64_PLA_A15 : 0u) | ((nib & 4u) ? RL_C64_PLA_A14 : 0u) | ((nib & 2u) ? RL_C64_PLA_A13 : 0u) |
                    ((nib & 1u) ? RL_C64_PLA_A12 : 0u));
    return w;
}

TEST(c64_pla_matches_the_published_equations_for_all_65536_inputs)
{
    for (uint32_t w = 0; w < 65536u; w++)
        CHECK_EQ(rl_c64_pla((uint16_t)w), pla_expect[w]);
}

/**
 * @brief Table A.1 to A.9 of "The C64 PLA Dissected", appendix A, for each of
 * the 16 LORAM, HIRAM, GAME, EXROM combinations: what the CPU reads at each
 * 4 KB page ($0, $1000 ... $F000) with CHAREN high and with it low
 * (r RAM, B BASIC, K KERNAL, C character ROM, I I/O, L ROML, H ROMH, - not mapped).
 */
typedef struct mode_row {
    bool loram, hiram, game, exrom;
    const char *charen1;
    const char *charen0;
    bool ultimax;
} mode_row;

static const mode_row modes[16] = {
    { 1, 1, 1, 1, "rrrrrrrrrrBBrIKK", "rrrrrrrrrrBBrCKK", false },
    { 1, 1, 1, 0, "rrrrrrrrLLBBrIKK", "rrrrrrrrLLBBrCKK", false },
    { 0, 1, 1, 1, "rrrrrrrrrrrrrIKK", "rrrrrrrrrrrrrCKK", false },
    { 0, 1, 1, 0, "rrrrrrrrrrrrrIKK", "rrrrrrrrrrrrrCKK", false },
    { 1, 0, 1, 1, "rrrrrrrrrrrrrIrr", "rrrrrrrrrrrrrCrr", false },
    { 1, 0, 1, 0, "rrrrrrrrrrrrrIrr", "rrrrrrrrrrrrrCrr", false },
    { 0, 0, 1, 1, "rrrrrrrrrrrrrrrr", "rrrrrrrrrrrrrrrr", false },
    { 0, 0, 1, 0, "rrrrrrrrrrrrrrrr", "rrrrrrrrrrrrrrrr", false },
    { 1, 1, 0, 0, "rrrrrrrrLLHHrIKK", "rrrrrrrrLLHHrCKK", false },
    { 0, 1, 0, 0, "rrrrrrrrrrHHrIKK", "rrrrrrrrrrHHrCKK", false },
    { 1, 0, 0, 0, "rrrrrrrrrrrrrIrr", "rrrrrrrrrrrrrrrr", false },
    { 0, 0, 0, 0, "rrrrrrrrrrrrrrrr", "rrrrrrrrrrrrrrrr", false },
    { 1, 1, 0, 1, "r-------LL---IHH", "r-------LL---IHH", true },
    { 0, 1, 0, 1, "r-------LL---IHH", "r-------LL---IHH", true },
    { 1, 0, 0, 1, "r-------LL---IHH", "r-------LL---IHH", true },
    { 0, 0, 0, 1, "r-------LL---IHH", "r-------LL---IHH", true },
};

static rl_c64_source expect_source(char c)
{
    switch (c) {
    case 'r':
        return RL_C64_SRC_RAM;
    case 'B':
        return RL_C64_SRC_BASIC;
    case 'K':
        return RL_C64_SRC_KERNAL;
    case 'C':
        return RL_C64_SRC_CHAR;
    case 'I':
        return RL_C64_SRC_IO;
    case 'L':
        return RL_C64_SRC_ROML;
    case 'H':
        return RL_C64_SRC_ROMH;
    default:
        return RL_C64_SRC_OPEN;
    }
}

static char write_target(char c, bool ultimax)
{
    if (ultimax)
        return c;
    return (c == 'B' || c == 'K' || c == 'C' || c == 'L' || c == 'H') ? 'r' : c;
}

TEST(c64_cpu_banking_matches_all_32_modes_of_the_memory_configuration_tables)
{
    for (unsigned i = 0; i < 16; i++) {
        const mode_row *row = &modes[i];
        for (unsigned ch = 0; ch < 2; ch++) {
            const char *want = ch ? row->charen1 : row->charen0;
            boot();
            uint8_t lines = (uint8_t)((row->loram ? 1u : 0u) | (row->hiram ? 2u : 0u) | (ch ? 4u : 0u));
            rl_c64_insert_cart(&m, 0, row->exrom, row->game, NULL, 0);
            port(0x07, lines, 10);
            CHECK_EQ(m.port & 7u, lines);
            for (unsigned page = 0; page < 16; page++) {
                uint16_t addr = (uint16_t)(page << 12);
                CHECK_EQ(rl_c64_source_of(&m, addr, false), expect_source(want[page]));
                CHECK_EQ(rl_c64_source_of(&m, (uint16_t)(addr | 0xFFFu), false), expect_source(want[page]));
                CHECK_EQ(rl_c64_source_of(&m, addr, true), expect_source(write_target(want[page], row->ultimax)));
                uint8_t pla = rl_c64_pla(pla_word(row->loram ? 1 : 0, row->hiram ? 1 : 0, ch, row->game, row->exrom, page, false));
                CHECK_EQ(!(pla & RL_C64_PLA_IO), want[page] == 'I');
                CHECK_EQ(!(pla & RL_C64_PLA_ROML), want[page] == 'L');
                CHECK_EQ(!(pla & RL_C64_PLA_ROMH), want[page] == 'H');
                CHECK_EQ(!(pla & RL_C64_PLA_BASIC), want[page] == 'B');
                CHECK_EQ(!(pla & RL_C64_PLA_KERNAL), want[page] == 'K');
                CHECK_EQ(!(pla & RL_C64_PLA_CHAROM), want[page] == 'C');
                CHECK_EQ(!(pla & RL_C64_PLA_CASRAM), want[page] == 'r');
            }
        }
    }
}

TEST(c64_cpu_reads_return_the_rom_ram_or_bus_the_mode_selects)
{
    boot();
    for (unsigned page = 2; page < 16; page++)
        m.ram[(page << 12) + 0x10u] = (uint8_t)(0x40u + page);
    m.ram[0x10] = 0x40;
    CHECK_EQ(rl_c64_read(&m, 0xA010, 5), 0xBA);
    CHECK_EQ(rl_c64_read(&m, 0xE010, 5), 0xE0);
    CHECK_EQ(rl_c64_read(&m, 0xF010, 5), 0xE1);
    CHECK_EQ(rl_c64_read(&m, 0xC010, 5), 0x4C);
    port(0x2F, 0x34, 6);
    CHECK_EQ(rl_c64_read(&m, 0xA010, 7), 0x4A);
    CHECK_EQ(rl_c64_read(&m, 0xE010, 7), 0x4E);
    CHECK_EQ(rl_c64_read(&m, 0xD010, 7), 0x4D);
    port(0x2F, 0x33, 8);
    CHECK_EQ(rl_c64_read(&m, 0xD010, 9), 0xC0);
    CHECK_EQ(rl_c64_read(&m, 0xD110, 9), 0xC1);
    port(0x2F, 0x36, 10);
    CHECK_EQ(rl_c64_read(&m, 0xA010, 11), 0x4A);
    CHECK_EQ(rl_c64_read(&m, 0xE010, 11), 0xE0);
}

TEST(c64_writes_to_rom_areas_land_in_the_ram_beneath)
{
    boot();
    rl_c64_write(&m, 0xA000, 0x11, 1);
    rl_c64_write(&m, 0xE000, 0x22, 2);
    rl_c64_write(&m, 0x8000, 0x33, 3);
    CHECK_EQ(m.ram[0xA000], 0x11);
    CHECK_EQ(m.ram[0xE000], 0x22);
    CHECK_EQ(m.ram[0x8000], 0x33);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 4), 0xBA);
    CHECK_EQ(rl_c64_read(&m, 0xE000, 4), 0xE0);
    port(0x2F, 0x30, 5);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 6), 0x11);
    CHECK_EQ(rl_c64_read(&m, 0xE000, 6), 0x22);
    port(0x2F, 0x33, 7);
    rl_c64_write(&m, 0xD000, 0x44, 8);
    CHECK_EQ(m.ram[0xD000], 0x44);
    CHECK_EQ(rl_c64_read(&m, 0xD000, 9), 0xC0);
    port(0x2F, 0x30, 10);
    CHECK_EQ(rl_c64_read(&m, 0xD000, 11), 0x44);
}

static void check_port_masks_and_fade(rl_c64_cpu_model cpu, uint32_t fade)
{
    boot_cpu(RL_C64_PAL, true, cpu);
    CHECK_EQ(m.fade_cycles, fade);
    CHECK_EQ(rl_c64_read(&m, 0, 1), 0x00);
    CHECK_EQ(rl_c64_read(&m, 1, 1), 0x3F);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 1), 0xBA);
    rl_c64_write(&m, 0, 0x2F, 2);
    rl_c64_write(&m, 1, 0x34, 3);
    CHECK_EQ(rl_c64_read(&m, 0, 4), 0x2F);
    CHECK_EQ(rl_c64_read(&m, 1, 4), 0x34 | 0x10);
    CHECK_EQ(m.ram[0], 0x2F);
    CHECK_EQ(m.ram[1], 0x34);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 5), 0x00);
    rl_c64_write(&m, 0, 0x00, 6);
    CHECK_EQ(rl_c64_read(&m, 1, 7) & 7u, 7u);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 8), 0xBA);
    rl_c64_write(&m, 0, 0xFF, 100);
    rl_c64_write(&m, 1, 0xF7, 101);
    CHECK_EQ(rl_c64_read(&m, 1, 102), 0xF7);
    rl_c64_write(&m, 0, 0x3F, 1000);
    CHECK_EQ(rl_c64_read(&m, 1, 1001) & 0xC0u, 0xC0);
    CHECK_EQ(rl_c64_read(&m, 1, 1000u + fade - 1u) & 0xC0u, 0xC0);
    CHECK_EQ(rl_c64_read(&m, 1, 1000u + fade) & 0xC0u, 0x00);
    rl_c64_write(&m, 0, 0x7F, 2000000);
    rl_c64_write(&m, 0, 0x3F, 2000010);
    CHECK_EQ(rl_c64_read(&m, 1, 2000011) & 0xC0u, 0x40);
    CHECK_EQ(rl_c64_read(&m, 1, 2000010u + fade - 1u) & 0xC0u, 0x40);
    CHECK_EQ(rl_c64_read(&m, 1, 2000010u + fade) & 0xC0u, 0x00);
}

TEST(c64_6510_port_masks_by_ddr_with_pull_ups_and_unconnected_bits_that_fade)
{
    check_port_masks_and_fade(RL_C64_CPU_6510, RL_C64_PORT_FADE_6510);
    CHECK_EQ(RL_C64_PORT_FADE_6510, 350000u);
}

TEST(c64_8500_port_bits_6_and_7_fade_on_the_8500_time)
{
    check_port_masks_and_fade(RL_C64_CPU_8500, RL_C64_PORT_FADE_8500);
    CHECK_EQ(RL_C64_PORT_FADE_8500, 200000u);
    CHECK(RL_C64_PORT_FADE_8500 != RL_C64_PORT_FADE_6510);
}

TEST(c64_a_zeroed_config_is_the_6510_and_the_port_reset_clears_the_charge)
{
    boot();
    CHECK_EQ(m.cfg.cpu, RL_C64_CPU_6510);
    rl_c64_write(&m, 0, 0xFF, 10);
    rl_c64_write(&m, 1, 0xC0, 11);
    rl_c64_write(&m, 0, 0x3F, 12);
    CHECK_EQ(rl_c64_read(&m, 1, 13) & 0xC0u, 0xC0);
    rl_c64_port_reset(&m);
    CHECK_EQ(rl_c64_read(&m, 0, 14), 0x00);
    CHECK_EQ(rl_c64_read(&m, 1, 14), 0x3F);
    CHECK_EQ(rl_c64_source_of(&m, 0xE000, false), RL_C64_SRC_KERNAL);
}

TEST(c64_io_registers_mirror_in_the_documented_strides)
{
    boot();
    rl_c64_write(&m, 0xD020, 0x05, 100);
    CHECK_EQ(rl_c64_read(&m, 0xD020, 101), 0xF5);
    CHECK_EQ(rl_c64_read(&m, 0xD060, 101), 0xF5);
    CHECK_EQ(rl_c64_read(&m, 0xD3E0, 101), 0xF5);
    CHECK_EQ(rl_c64_read(&m, 0xD02F, 101), 0xFF);
    CHECK_EQ(rl_c64_read(&m, 0xD03F, 101), 0xFF);
    rl_c64_write(&m, 0xD400, 0x12, 110);
    CHECK_EQ(rl_c64_read(&m, 0xD420, 112), 0x12);
    CHECK_EQ(rl_c64_read(&m, 0xD7E0, 112), 0x12);
    rl_c64_write(&m, 0xDC02, 0xAB, 120);
    CHECK_EQ(rl_c64_read(&m, 0xDC02, 122), 0xAB);
    CHECK_EQ(rl_c64_read(&m, 0xDC12, 122), 0xAB);
    CHECK_EQ(rl_c64_read(&m, 0xDCF2, 122), 0xAB);
    rl_c64_write(&m, 0xDD83, 0x77, 130);
    CHECK_EQ(rl_c64_read(&m, 0xDD03, 132), 0x77);
    CHECK_EQ(rl_c64_read(&m, 0xDD13, 132), 0x77);
    CHECK(rl_c64_read(&m, 0xDC03, 132) != 0x77);
}

TEST(c64_io1_and_io2_read_the_open_bus_with_no_cartridge)
{
    boot();
    rl_c64_write(&m, 0xC000, 0x5A, 1);
    CHECK_EQ(rl_c64_read(&m, 0xC000, 2), 0x5A);
    CHECK_EQ(rl_c64_read(&m, 0xDE00, 3), 0x5A);
    CHECK_EQ(rl_c64_read(&m, 0xDF80, 4), 0x5A);
}

TEST(c64_color_ram_is_four_bits_and_writes_only_when_io_is_selected)
{
    boot();
    memset(m.ram + 0x2000, 0x96, 0x2000);
    rl_c64_write(&m, 0xD800, 0xAB, 1);
    CHECK_EQ(rl_c64_read(&m, 0xD800, 20), 0x9B);
    CHECK_EQ(rl_c64_peek(&m, 0xD800), 0x9B);
    rl_c64_write(&m, 0xDBFF, 0x3C, 21);
    CHECK_EQ(rl_c64_read(&m, 0xDBFF, 22), 0x9C);
    CHECK_EQ(m.color[0x3FF], 0x0C);
    port(0x2F, 0x33, 25);
    rl_c64_write(&m, 0xD800, 0x01, 26);
    CHECK_EQ(m.color[0], 0x0B);
    CHECK_EQ(m.ram[0xD800], 0x01);
}

TEST(c64_color_ram_upper_nibble_is_the_vic_ii_last_fetch_not_the_cpu_bus)
{
    boot();
    memset(m.ram + 0x2000, 0x5C, 0x2000);
    rl_c64_write(&m, 0xD800, 0x0E, 1);
    rl_c64_write(&m, 0xC000, 0xA7, 2);
    uint8_t v = rl_c64_read(&m, 0xD800, 40);
    CHECK_EQ(v & 0x0Fu, 0x0E);
    CHECK_EQ(v & 0xF0u, rl_vic2_bus(&m.vic) & 0xF0u);
    CHECK_EQ(v & 0xF0u, 0x50);
    memset(m.ram + 0x2000, 0xE3, 0x2000);
    v = rl_c64_read(&m, 0xD800, 120);
    CHECK_EQ(v, (uint8_t)((rl_vic2_bus(&m.vic) & 0xF0u) | 0x0Eu));
    CHECK_EQ(rl_c64_read(&m, 0xDE00, 121), v);
}

TEST(c64_vic_bank_follows_cia2_port_a_inverted)
{
    boot();
    rl_c64_write(&m, 0xDD02, 0x03, 1);
    for (unsigned pa = 0; pa < 4; pa++) {
        unsigned bank = (~pa) & 3u;
        m.ram[bank * 0x4000u + 0x0010u] = (uint8_t)(0x90u + bank);
        rl_c64_write(&m, 0xDD00, (uint8_t)pa, 10 + pa);
        CHECK_EQ(m.vic_bank, bank);
        CHECK_EQ(rl_c64_vic_read(&m, 0x0010), 0x90 + bank);
    }
}

TEST(c64_character_rom_shows_to_the_vic_in_banks_0_and_2_only)
{
    boot();
    rl_c64_write(&m, 0xDD02, 0x03, 1);
    for (unsigned pa = 0; pa < 4; pa++) {
        unsigned bank = (~pa) & 3u;
        rl_c64_write(&m, 0xDD00, (uint8_t)pa, 10 + pa);
        for (unsigned a = 0; a < 0x4000u; a += 0x1000u)
            m.ram[bank * 0x4000u + a + 0x234u] = 0x77;
        bool chars = bank == 0 || bank == 2;
        CHECK_EQ(rl_c64_vic_is_charrom(&m, 0x1234), chars);
        CHECK_EQ(rl_c64_vic_read(&m, 0x1234), chars ? chargen[0x234] : 0x77);
        CHECK_EQ(rl_c64_vic_read(&m, 0x1FFF), chars ? chargen[0xFFF] : 0x00);
        CHECK(!rl_c64_vic_is_charrom(&m, 0x0234));
        CHECK(!rl_c64_vic_is_charrom(&m, 0x2234));
        CHECK(!rl_c64_vic_is_charrom(&m, 0x3234));
        CHECK_EQ(rl_c64_vic_read(&m, 0x0234), 0x77);
        CHECK_EQ(rl_c64_vic_read(&m, 0x2234), 0x77);
        CHECK_EQ(rl_c64_vic_read(&m, 0x3234), 0x77);
    }
}

TEST(c64_vic_sees_the_character_rom_even_when_the_cpu_has_it_banked_out)
{
    boot();
    port(0x2F, 0x30, 1);
    CHECK(rl_c64_vic_is_charrom(&m, 0x1000));
    CHECK_EQ(rl_c64_vic_read(&m, 0x1001), chargen[1]);
}

TEST(c64_cia1_keyboard_scan_finds_one_pressed_key)
{
    boot();
    rl_c64_write(&m, 0xDC02, 0xFF, 1);
    rl_c64_write(&m, 0xDC03, 0x00, 2);
    rl_c64_key(&m, 3, 5, true);
    rl_c64_write(&m, 0xDC00, 0xFF, 3);
    CHECK_EQ(rl_c64_read(&m, 0xDC01, 4), 0xFF);
    uint8_t found = 0xFF;
    unsigned col_found = 8;
    for (unsigned c = 0; c < 8; c++) {
        rl_c64_write(&m, 0xDC00, (uint8_t)~(1u << c), 10 + c);
        uint8_t rows = rl_c64_read(&m, 0xDC01, 20 + c);
        if (rows != 0xFF) {
            found = rows;
            col_found = c;
        }
    }
    CHECK_EQ(col_found, 3);
    CHECK_EQ(found, 0xDF);
    rl_c64_key(&m, 3, 5, false);
    rl_c64_write(&m, 0xDC00, 0xF7, 40);
    CHECK_EQ(rl_c64_read(&m, 0xDC01, 41), 0xFF);
}

TEST(c64_joysticks_pull_the_cia1_ports_low)
{
    boot();
    m.joy[0] = 0x11;
    m.joy[1] = 0x08;
    CHECK_EQ(rl_c64_read(&m, 0xDC01, 1), 0xEE);
    CHECK_EQ(rl_c64_read(&m, 0xDC00, 1), 0xF7);
    m.paddle_buttons = 0x0C;
    CHECK_EQ(rl_c64_read(&m, 0xDC00, 2), 0xF3);
}

TEST(c64_paddle_values_reach_the_sid_through_the_port_select)
{
    boot();
    m.paddle[0] = 0x40;
    m.paddle[1] = 0x41;
    m.paddle[2] = 0x80;
    m.paddle[3] = 0x81;
    rl_c64_write(&m, 0xDC02, 0xFF, 1);
    rl_c64_write(&m, 0xDC00, 0x40, 2);
    CHECK_EQ(rl_c64_read(&m, 0xD419, 3), 0x40);
    CHECK_EQ(rl_c64_read(&m, 0xD41A, 3), 0x41);
    rl_c64_write(&m, 0xDC00, 0x80, 4);
    CHECK_EQ(rl_c64_read(&m, 0xD419, 5), 0x80);
    CHECK_EQ(rl_c64_read(&m, 0xD41A, 5), 0x81);
}

static bool irq_after(uint64_t cycle)
{
    bool v = false;
    for (uint64_t c = cycle; c < cycle + 4; c++)
        v = rl_c64_irq(&m, c);
    return v;
}

static bool nmi_after(uint64_t cycle)
{
    bool v = false;
    for (uint64_t c = cycle; c < cycle + 4; c++)
        v = rl_c64_take_nmi(&m, c) || v;
    return v;
}

static void enable_raster_irq(unsigned line, uint64_t cycle)
{
    rl_c64_write(&m, 0xD012, (uint8_t)line, cycle);
    rl_c64_write(&m, 0xD019, 0x0F, cycle);
    rl_c64_write(&m, 0xD01A, 0x01, cycle);
}

static void start_cia_timer(uint16_t base, uint64_t cycle)
{
    rl_c64_write(&m, (uint16_t)(base + 4), 20, cycle);
    rl_c64_write(&m, (uint16_t)(base + 5), 0, cycle + 2);
    rl_c64_write(&m, (uint16_t)(base + 13), 0x81, cycle + 4);
    rl_c64_write(&m, (uint16_t)(base + 14), 0x19, cycle + 6);
}

TEST(c64_irq_ors_the_vic_and_cia1_and_clears_per_source)
{
    boot();
    CHECK(!rl_c64_irq(&m, 100));
    enable_raster_irq(100, 100);
    start_cia_timer(0xDC00, 101);
    CHECK(irq_after(200));
    CHECK(m.cia1_irq && !m.vic_irq);
    CHECK_EQ(rl_c64_read(&m, 0xDC0D, 210) & 0x81u, 0x81);
    CHECK(!rl_c64_irq(&m, 212));
    CHECK(rl_c64_irq(&m, 9000));
    CHECK(m.vic_irq);
    rl_c64_write(&m, 0xD019, 0x0F, 9001);
    CHECK(!rl_c64_irq(&m, 9002));
}

TEST(c64_cia1_alone_and_vic_alone_each_raise_irq)
{
    boot();
    start_cia_timer(0xDC00, 10);
    CHECK(irq_after(100));
    CHECK(!m.vic_irq);
    boot();
    enable_raster_irq(100, 10);
    CHECK(!rl_c64_irq(&m, 100));
    CHECK(rl_c64_irq(&m, 9000));
    CHECK(!m.cia1_irq);
}

TEST(c64_nmi_comes_from_cia2_and_the_restore_key_not_from_cia1)
{
    boot();
    start_cia_timer(0xDD00, 10);
    CHECK(!rl_c64_take_nmi(&m, 12));
    CHECK(nmi_after(100));
    CHECK(!rl_c64_take_nmi(&m, 110));
    CHECK(!rl_c64_irq(&m, 102));
    boot();
    start_cia_timer(0xDC00, 10);
    CHECK(!nmi_after(200));
    boot();
    m.restore = true;
    rl_c64_update_inputs(&m, 50);
    CHECK(rl_c64_take_nmi(&m, 51));
    CHECK(!rl_c64_take_nmi(&m, 52));
    m.restore = false;
    rl_c64_update_inputs(&m, 60);
    CHECK(!rl_c64_take_nmi(&m, 61));
    m.restore = true;
    rl_c64_update_inputs(&m, 70);
    CHECK(rl_c64_take_nmi(&m, 71));
}

TEST(c64_iec_lines_are_open_collector_and_ored_with_the_device_side)
{
    boot();
    bool atn, clk, data;
    rl_c64_write(&m, 0xDD02, 0x3F, 1);
    rl_c64_write(&m, 0xDD00, 0x00, 2);
    rl_c64_iec_lines(&m, &atn, &clk, &data);
    CHECK(atn && clk && data);
    CHECK_EQ(rl_c64_read(&m, 0xDD00, 3) & 0xC0u, 0xC0);
    rl_c64_write(&m, 0xDD00, 0x10, 4);
    rl_c64_iec_lines(&m, &atn, &clk, &data);
    CHECK(atn && !clk && data);
    CHECK_EQ(rl_c64_read(&m, 0xDD00, 5) & 0xC0u, 0x80);
    rl_c64_iec_set_device(&m, true, true, false, 6);
    CHECK_EQ(rl_c64_read(&m, 0xDD00, 7) & 0xC0u, 0x00);
    rl_c64_write(&m, 0xDD00, 0x08, 8);
    rl_c64_iec_lines(&m, &atn, &clk, &data);
    CHECK(!atn);
}

static bool find_line_start(unsigned line, uint64_t *start)
{
    for (uint64_t c = 2000; c < 200000; c++) {
        rl_vic2_run(&m.vic, c);
        if (rl_vic2_raster(&m.vic) == line && rl_vic2_line_cycle(&m.vic) == 1) {
            *start = c;
            return true;
        }
    }
    return false;
}

TEST(c64_cpu_after_skips_the_cycles_a_bad_line_steals)
{
    boot();
    rl_c64_write(&m, 0xD011, 0x1B, 100);
    rl_c64_write(&m, 0xD015, 0x00, 100);
    unsigned cycles = rl_vic2_cycles_per_line(RL_VIC2_6569);
    unsigned bad_lines = 0;
    for (unsigned line = 0x38; line < 0x48; line++) {
        uint64_t start;
        CHECK(find_line_start(line, &start));
        uint64_t end = rl_c64_cpu_after(&m, start, cycles);
        unsigned stolen = (unsigned)(end - start - cycles);
        CHECK_EQ(rl_c64_cpu_after(&m, start, 0), start);
        if (stolen == 0)
            continue;
        CHECK(stolen >= 40u && stolen <= 43u);
        bad_lines++;
    }
    CHECK_EQ(bad_lines, 2);
}

TEST(c64_8k_generic_cartridge_appears_at_8000_and_its_writes_reach_ram)
{
    boot();
    rl_c64_crt_chip chip = { 0, 0x8000, 0x2000, cart };
    CHECK_EQ(rl_c64_insert_cart(&m, 0, false, true, &chip, 1), RL_C64_CART_OK);
    CHECK_EQ(rl_c64_read(&m, 0x8000, 1), 0xA1);
    CHECK_EQ(rl_c64_read(&m, 0x9FFF, 1), 0xA1);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 1), 0xBA);
    rl_c64_write(&m, 0x8000, 0x66, 2);
    CHECK_EQ(m.ram[0x8000], 0x66);
    CHECK_EQ(rl_c64_read(&m, 0x8000, 3), 0xA1);
    port(0x2F, 0x36, 4);
    CHECK_EQ(rl_c64_read(&m, 0x8000, 5), 0x66);
    rl_c64_eject_cart(&m);
    port(0x2F, 0x37, 6);
    CHECK_EQ(rl_c64_read(&m, 0x8000, 7), 0x66);
}

TEST(c64_16k_generic_cartridge_fills_roml_and_romh)
{
    boot();
    rl_c64_crt_chip chip = { 0, 0x8000, 0x4000, cart };
    CHECK_EQ(rl_c64_insert_cart(&m, 0, false, false, &chip, 1), RL_C64_CART_OK);
    CHECK_EQ(rl_c64_read(&m, 0x8000, 1), 0xA1);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 1), 0xA2);
    CHECK_EQ(rl_c64_read(&m, 0xBFFF, 1), 0xA2);
    CHECK_EQ(rl_c64_read(&m, 0xE000, 1), 0xE0);
}

TEST(c64_ultimax_cartridge_maps_romh_at_e000_and_hides_most_ram)
{
    boot();
    rl_c64_crt_chip chip = { 0, 0xE000, 0x2000, cart + 0x2000 };
    CHECK_EQ(rl_c64_insert_cart(&m, 0, true, false, &chip, 1), RL_C64_CART_OK);
    CHECK_EQ(rl_c64_read(&m, 0xE000, 1), 0xA2);
    CHECK_EQ(rl_c64_read(&m, 0xFFFF, 1), 0xA2);
    m.ram[0x10] = 0x31;
    CHECK_EQ(rl_c64_read(&m, 0x0010, 2), 0x31);
    CHECK_EQ(rl_c64_source_of(&m, 0x1000, false), RL_C64_SRC_OPEN);
    CHECK_EQ(rl_c64_source_of(&m, 0xC000, false), RL_C64_SRC_OPEN);
    rl_c64_write(&m, 0x4000, 0x99, 4);
    CHECK_EQ(m.ram[0x4000], 0x00);
    port(0x2F, 0x30, 5);
    CHECK_EQ(rl_c64_read(&m, 0xE000, 6), 0xA2);
    CHECK_EQ(rl_c64_source_of(&m, 0xD000, false), RL_C64_SRC_IO);
    CHECK_EQ(rl_c64_vic_read(&m, 0x3000), 0xA2);
    CHECK_EQ(rl_c64_vic_read(&m, 0x3FFF), 0xA2);
    CHECK(!rl_c64_vic_is_charrom(&m, 0x1000));
}

TEST(c64_cartridge_types_other_than_0_stop_with_a_clear_message)
{
    boot();
    rl_c64_crt_chip chip = { 0, 0x8000, 0x2000, cart };
    CHECK_EQ(rl_c64_insert_cart(&m, 19, false, true, &chip, 1), RL_C64_CART_UNSUPPORTED);
    CHECK(strcmp(m.cart_error, "unsupported cartridge type 19") == 0);
    CHECK(!m.cart_present);
    CHECK_EQ(rl_c64_read(&m, 0x8000, 1), 0x00);
    rl_c64_crt_chip bad = { 0, 0x4000, 0x2000, cart };
    CHECK_EQ(rl_c64_insert_cart(&m, 0, false, true, &bad, 1), RL_C64_CART_BAD);
    CHECK(m.exrom && m.game);
}

TEST(c64_without_a_kernal_the_range_is_open_bus_and_no_hle_exists)
{
    boot_with(RL_C64_PAL, false);
    CHECK(m.cfg.kernal == NULL);
    CHECK_EQ(rl_c64_read(&m, 0xE000, 1), 0xFF);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 1), 0xFF);
    rl_c64_write(&m, 0xC000, 0x5A, 2);
    CHECK_EQ(rl_c64_read(&m, 0xFFFC, 3), 0x5A);
    CHECK_EQ(rl_c64_peek(&m, 0xE123), 0x5A);
    CHECK_EQ(rl_c64_source_of(&m, 0xE000, false), RL_C64_SRC_KERNAL);
    CHECK_EQ(rl_c64_read(&m, 0xA000, 4), 0xFF);
    rl_c64_write(&m, 0xE000, 0x77, 5);
    CHECK_EQ(m.ram[0xE000], 0x77);
    boot();
    CHECK_EQ(rl_c64_read(&m, 0xE000, 1), 0xE0);
}

TEST(c64_cartridge_irq_and_nmi_pins_join_the_lines)
{
    boot();
    CHECK(!rl_c64_irq(&m, 50));
    rl_c64_cart_irq_w(&m, true, 100);
    CHECK(m.exp_irq);
    CHECK_EQ(m.irq_cycle, 100);
    CHECK(rl_c64_irq(&m, 101));
    CHECK(!m.vic_irq && !m.cia1_irq);
    start_cia_timer(0xDC00, 110);
    CHECK(irq_after(300));
    rl_c64_cart_irq_w(&m, false, 400);
    CHECK(rl_c64_irq(&m, 401));
    CHECK_EQ(rl_c64_read(&m, 0xDC0D, 402) & 0x81u, 0x81);
    CHECK(!rl_c64_irq(&m, 410));
    CHECK(!rl_c64_take_nmi(&m, 404));
    rl_c64_cart_nmi_w(&m, true, 500);
    CHECK(!rl_c64_take_nmi(&m, 499));
    CHECK(rl_c64_take_nmi(&m, 501));
    CHECK_EQ(m.nmi_cycle, 500);
    CHECK(!rl_c64_take_nmi(&m, 502));
    rl_c64_cart_nmi_w(&m, true, 510);
    CHECK(!rl_c64_take_nmi(&m, 511));
    rl_c64_cart_nmi_w(&m, false, 520);
    rl_c64_cart_nmi_w(&m, true, 530);
    CHECK(rl_c64_take_nmi(&m, 531));
    CHECK(!rl_c64_irq(&m, 532));
}

TEST(c64_models_set_the_clock_and_the_video_chip)
{
    boot_with(RL_C64_PAL, true);
    CHECK_EQ(m.clock_hz, 985248);
    CHECK_EQ(m.vic.model, RL_VIC2_6569);
    boot_with(RL_C64_NTSC, true);
    CHECK_EQ(m.clock_hz, 1022727);
    CHECK_EQ(m.vic.model, RL_VIC2_6567);
    boot_with(RL_C64_NTSC_OLD, true);
    CHECK_EQ(m.vic.model, RL_VIC2_6567R56A);
    unsigned w, h;
    CHECK(rl_c64_framebuffer(&m, &w, &h) == m.fb);
    CHECK_EQ(w, RL_VIC2_FB_WIDTH);
    CHECK_EQ(h, RL_VIC2_FB_HEIGHT_NTSC);
    CHECK(rl_c64_palette(&m) == rl_vic2_palette_ntsc_old);
    rl_c64_config bad = { (rl_c64_model)9, RL_CIA_6526, 0, NULL, NULL, NULL, RL_C64_CPU_6510 };
    CHECK(!rl_c64_power_on(&m, &bad));
}

TEST(c64_sid_samples_come_out_of_the_audio_hand_off)
{
    boot();
    rl_c64_write(&m, 0xD418, 0x0F, 1);
    rl_c64_write(&m, 0xD405, 0x00, 2);
    rl_c64_write(&m, 0xD406, 0xF0, 3);
    rl_c64_write(&m, 0xD401, 0x20, 4);
    rl_c64_write(&m, 0xD404, 0x11, 5);
    float out[256];
    size_t n = rl_c64_audio(&m, 100000, out, 256);
    CHECK(n > 100);
}

TEST(c64_next_event_is_never_later_than_any_chip_event)
{
    boot();
    enable_raster_irq(100, 10);
    start_cia_timer(0xDC00, 11);
    rl_c64_write(&m, 0xDD04, 0x80, 20);
    rl_c64_write(&m, 0xDD05, 0x00, 22);
    rl_c64_write(&m, 0xDD0D, 0x81, 24);
    rl_c64_write(&m, 0xDD0E, 0x01, 26);
    for (uint64_t c = 30; c < 4000; c += 97) {
        uint64_t n = rl_c64_next_event(&m, c);
        CHECK(n <= rl_vic2_next_event(&m.vic));
        CHECK(n <= rl_cia_next_event(&m.cia1));
        CHECK(n <= rl_cia_next_event(&m.cia2));
        CHECK(n <= m.tod_next);
    }
}

TEST(c64_next_event_stops_at_the_next_cia_underflow)
{
    boot();
    start_cia_timer(0xDC00, 10);
    uint64_t n = rl_c64_next_event(&m, 12);
    CHECK(n <= 40);
    CHECK(n > 12);
}
