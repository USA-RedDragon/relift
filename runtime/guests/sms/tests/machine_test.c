/**
 * @file machine_test.c
 * @brief The machine: the Sega, Codemasters and Korean mappers, cartridge
 * RAM, the memory control port, the controller ports and the Game Gear
 * start button, the pause NMI, the TH latch of the H counter, and the
 * CPU-to-VDP timeline.
 */
#include "runner.h"
#include "sms.h"

#include <stdlib.h>
#if !defined(_WIN32)
#include <dirent.h>
#include <unistd.h>
#endif

static sms m;
static uint8_t rom[0x80000];

static void boot(sms_system system, sms_mapper mapper, size_t len)
{
    for (size_t b = 0; b < len / 0x4000; b++)
        for (size_t o = 0; o < 0x4000; o++)
            rom[b * 0x4000 + o] = (uint8_t)(b ^ (o & 0xF0));
    sms_config cfg = {.system = system, .region = SMS_REGION_NTSC_U, .mapper = mapper};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, len), 0);
}

static uint8_t bank_byte(unsigned b) { return (uint8_t)b; }

static void boot_detection_machine(sms_system system, sms_region region)
{
    static const uint8_t cart[0x4000];
    const sms_config cfg = {.system = system, .region = region};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, cart, sizeof cart), 0);
}

TEST(machine_sms_region_detector_reads_high_and_low_th)
{
    static const sms_region regions[] = {SMS_REGION_NTSC_J, SMS_REGION_NTSC_U, SMS_REGION_PAL};
    for (unsigned i = 0; i < sizeof regions / sizeof *regions; ++i) {
        boot_detection_machine(SMS_SYSTEM_MS, regions[i]);
        sms_out(&m, 0x3f, 0xf5, 0);
        uint8_t high = sms_in(&m, 0xdd, 32) & 0xc0u;
        sms_out(&m, 0x3f, 0x55, 64);
        uint8_t low = sms_in(&m, 0xdd, 96) & 0xc0u;
        CHECK_EQ(high, i == 0 ? 0u : 0xc0u);
        CHECK_EQ(low, 0);
        sms_out(&m, 0x3f, 0xff, 128);
        CHECK_EQ(sms_in(&m, 0xdd, 160) & 0xc0u, 0xc0u);
    }
}

TEST(machine_game_gear_region_bit_is_independent_of_start)
{
    static const sms_region regions[] = {SMS_REGION_NTSC_J, SMS_REGION_NTSC_U};
    for (unsigned i = 0; i < sizeof regions / sizeof *regions; ++i) {
        boot_detection_machine(SMS_SYSTEM_GG, regions[i]);
        CHECK_EQ(sms_in(&m, 0, 0) & 0xc0u, i ? 0xc0u : 0x80u);
        m.buttons = SMS_BUTTON_START;
        CHECK_EQ(sms_in(&m, 0, 32) & 0xc0u, i ? 0x40u : 0);
        m.buttons = 0;
        CHECK_EQ(sms_in(&m, 0, 64) & 0xc0u, i ? 0xc0u : 0x80u);
    }
}

static void detection_video(void)
{
    sms_out(&m, 0xbf, 4, 0);
    sms_out(&m, 0xbf, 0x80, 16);
    sms_out(&m, 0xbf, 0x60, 32);
    sms_out(&m, 0xbf, 0x81, 48);
}

TEST(machine_vdp_counter_advances_at_228_cpu_cycles_per_line)
{
    static const sms_region regions[] = {SMS_REGION_NTSC_U, SMS_REGION_PAL};
    for (unsigned i = 0; i < sizeof regions / sizeof *regions; ++i) {
        boot_detection_machine(SMS_SYSTEM_MS, regions[i]);
        detection_video();
        for (unsigned line = 1; line <= 8; ++line) {
            uint64_t edge = line * 228u;
            CHECK_EQ(sms_in(&m, 0x7e, edge - 1), line - 1);
            CHECK_EQ(sms_in(&m, 0x7e, edge), line);
        }
    }
}

TEST(machine_tv_detector_counts_changes_until_the_scanline_counter_wraps)
{
    for (unsigned pal = 0; pal < 2; ++pal) {
        boot_detection_machine(SMS_SYSTEM_MS, pal ? SMS_REGION_PAL : SMS_REGION_NTSC_U);
        detection_video();
        unsigned lines = 0, jumps = 0, wraps = 0;
        uint8_t previous = sms_in(&m, 0x7e, 64);
        for (uint64_t tick = 96; tick < 150000 && wraps < 2; tick += 32) {
            uint8_t next = sms_in(&m, 0x7e, tick);
            if (next == previous)
                continue;
            if (wraps) {
                ++lines;
                if (next != (uint8_t)(previous + 1u)) {
                    CHECK_EQ(previous, pal ? 0xf2u : 0xdau);
                    CHECK_EQ(next, pal ? 0xbau : 0xd5u);
                    ++jumps;
                }
            }
            if (!next)
                ++wraps;
            previous = next;
        }
        CHECK_EQ(wraps, 2);
        CHECK_EQ(jumps, 1);
        CHECK_EQ(lines, pal ? 313u : 262u);
    }
}

TEST(machine_tv_detector_times_a_full_frame_after_fresh_or_stale_status)
{
    for (unsigned pal = 0; pal < 2; ++pal) {
        for (unsigned stale = 0; stale < 2; ++stale) {
            boot_detection_machine(SMS_SYSTEM_MS, pal ? SMS_REGION_PAL : SMS_REGION_NTSC_U);
            detection_video();
            uint64_t tick = stale ? 58000 : 64;
            CHECK_EQ(sms_in(&m, 0xbf, tick) & 0x80u, stale ? 0x80u : 0u);
            for (unsigned edge = 0; edge < 2; ++edge) {
                unsigned polls = 0;
                while (++polls < 5000) {
                    tick += 31;
                    if (sms_in(&m, 0xbf, tick) & 0x80u)
                        break;
                }
                CHECK(polls < 5000);
                if (edge == 1) {
                    CHECK(pal ? polls >= 2302 && polls <= 2303 : polls >= 1926 && polls <= 1927);
                    CHECK_EQ(polls >= 2048, pal != 0);
                }
            }
        }
    }
}

TEST(machine_genesis_slot_reads_two_independent_three_button_pads)
{
    static const uint8_t cart[0x4000];
    const sms_config cfg = {.system = SMS_SYSTEM_MS, .region = SMS_REGION_NTSC_U, .genesis_slot = true};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, cart, sizeof cart), 0);
    m.buttons = SMS_BUTTON_UP | SMS_BUTTON_1 | (1u << 16) |
                ((SMS_BUTTON_DOWN | SMS_BUTTON_2 | (1u << 7)) << 8);
    CHECK_EQ(sms_in(&m, 0xDC, 0), 0x6E);
    CHECK_EQ(sms_in(&m, 0xDD, 0), 0xF7);

    static const struct {
        uint8_t control, dc, dd;
    } cases[] = {
        {0x0D, 0x62, 0xB7}, {0x07, 0x6E, 0x74}, {0x05, 0x62, 0x34},
        {0xA5, 0x6E, 0xF7}, {0x0F, 0x6E, 0xF7}, {0xE0, 0x4E, 0xFF},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        sms_out(&m, 0x3F, cases[i].control, i + 1);
        CHECK_EQ(sms_in(&m, 0xDC, i + 1), cases[i].dc);
        CHECK_EQ(sms_in(&m, 0xDD, i + 1), cases[i].dd);
    }
}

TEST(machine_controller_aliases_read_pads_and_ext_without_writing_them)
{
    static const uint8_t cart[0x4000];
    const sms_config cfg = {.system = SMS_SYSTEM_MS, .region = SMS_REGION_NTSC_U, .genesis_slot = true};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, cart, sizeof cart), 0);
    m.buttons = SMS_BUTTON_UP | SMS_BUTTON_1 | (1u << 16) |
                ((SMS_BUTTON_DOWN | SMS_BUTTON_2 | (1u << 7)) << 8);
    CHECK_EQ(sms_in(&m, 0xc0, 0), 0x6e);
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0x6e);
    CHECK_EQ(sms_in(&m, 0xc1, 0), 0xf7);
    CHECK_EQ(sms_in(&m, 0xdd, 0), 0xf7);
    m.reset_value = true;
    sms_out(&m, 0x3f, 0x05, 1);
    CHECK_EQ(sms_in(&m, 0xc0, 1), 0x62);
    CHECK_EQ(sms_in(&m, 0xdc, 1), 0x62);
    CHECK_EQ(sms_in(&m, 0xc1, 1), 0x24);
    CHECK_EQ(sms_in(&m, 0xdd, 1), 0x24);
    sms_out(&m, 0xc0, 0, 1);
    sms_out(&m, 0xc1, 0xff, 1);
    CHECK_EQ(sms_in(&m, 0xc0, 1), 0x62);
    CHECK_EQ(sms_in(&m, 0xc1, 1), 0x24);

    boot(SMS_SYSTEM_GG, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0x02, 0, 0);
    m.buttons = SMS_BUTTON_UP | SMS_BUTTON_1;
    sms_out(&m, 0x01, 0x55, 0);
    CHECK_EQ(sms_in(&m, 0xc0, 0), 0x6e);
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0x6e);
    CHECK_EQ(sms_in(&m, 0xc1, 0), 0xf5);
    CHECK_EQ(sms_in(&m, 0xdd, 0), 0xf5);
    m.buttons = SMS_BUTTON_RIGHT | SMS_BUTTON_2;
    sms_out(&m, 0x01, 0x2a, 1);
    sms_out(&m, 0xc0, 0, 1);
    sms_out(&m, 0xc1, 0xff, 1);
    CHECK_EQ(sms_in(&m, 0xc0, 1), 0x97);
    CHECK_EQ(sms_in(&m, 0xdc, 1), 0x97);
    CHECK_EQ(sms_in(&m, 0xc1, 1), 0x7a);
    CHECK_EQ(sms_in(&m, 0xdd, 1), 0x7a);
}

TEST(machine_sega_mapper_switches_the_three_slots_but_not_the_first_kilobyte)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x40000);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(2));
    sms_write(&m, 0xFFFF, 5, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(5));
    CHECK_EQ(sms_slot_bank(&m, 2), 5);
    sms_write(&m, 0xFFFD, 7, 0);
    CHECK_EQ(sms_read(&m, 0x0000, 0), bank_byte(0));
    CHECK_EQ(sms_read(&m, 0x0400, 0), bank_byte(7));
    sms_write(&m, 0xFFFE, 17, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), bank_byte(1));
    CHECK_EQ(sms_slot_bank(&m, 1), 1);
    CHECK_EQ(m.ram[0x1FFE], 17);
}

TEST(machine_sega_mapper_ignores_writes_to_rom_with_the_write_enable_set)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x40000);
    sms_write(&m, 0xFFFC, 0x80, 0);
    sms_write(&m, 0x0001, 0x5A, 0);
    sms_write(&m, 0x4001, 0x5A, 0);
    sms_write(&m, 0x8001, 0x5A, 0);
    CHECK_EQ(sms_read(&m, 0x0001, 0), bank_byte(0));
    CHECK_EQ(sms_read(&m, 0x4001, 0), bank_byte(1));
    CHECK_EQ(sms_read(&m, 0x8001, 0), bank_byte(2));
}

TEST(machine_slot_bank_names_the_mirrored_bank_of_a_short_rom)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x6C000);
    sms_write(&m, 0xFFFF, 31, 0);
    CHECK_EQ(sms_slot_bank(&m, 2), 26);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(26));
    sms_write(&m, 0xFFFF, 20, 0);
    CHECK_EQ(sms_slot_bank(&m, 2), 20);
}

TEST(machine_sega_mapper_maps_cartridge_ram_at_0x8000)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x40000);
    sms_write(&m, 0xFFFC, 0x08, 0);
    sms_write(&m, 0x8123, 0x5A, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0x5A);
    CHECK_EQ(sms_slot_bank(&m, 2), -1);
    sms_write(&m, 0xFFFC, 0x0C, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0);
    sms_write(&m, 0xFFFC, 0x00, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), (uint8_t)(2 ^ 0x20));
}

TEST(machine_cart_ram_banks_reset_and_power_cycle)
{
#if !defined(_WIN32)
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "sms-machine.XXXXXX"));
    CHECK_EQ(chdir(dir), 0);
#endif
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x40000);
    sms_write(&m, 0xC123, 0xA6, 0);
    sms_write(&m, 0xFFFC, 0x08, 0);
    CHECK(!m.cart_ram_dirty);
    sms_write(&m, 0x8123, 0x51, 0);
    CHECK(m.cart_ram_dirty);
    sms_write(&m, 0xFFFC, 0x0C, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0);
    sms_write(&m, 0x8123, 0x92, 0);
    sms_write(&m, 0xFFFC, 0x08, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0x51);
    CHECK_EQ(sms_read(&m, 0xC123, 0), 0xA6);
    m.buttons = SMS_BUTTON_RESET;
    sms_catch_up(&m, sms_cycle_of(&m, 240u * SMS_VDP_LINE));
    CHECK_EQ(sms_in(&m, 0xDD, 0) & 0x10, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0x51);
    sms_write(&m, 0xFFFC, 0x0C, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0x92);
    CHECK_EQ(sms_read(&m, 0xC123, 0), 0xA6);
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x40000);
    sms_write(&m, 0xFFFC, 0x08, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0);
    sms_write(&m, 0xFFFC, 0x0C, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0);
    CHECK_EQ(sms_read(&m, 0xC123, 0), 0);
    CHECK(!m.cart_ram_dirty);
#if !defined(_WIN32)
    DIR *d = opendir(".");
    CHECK(d != NULL);
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        CHECK(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."));
    CHECK_EQ(closedir(d), 0);
    CHECK_EQ(chdir(".."), 0);
    CHECK_EQ(rmdir(dir), 0);
#endif
}

TEST(machine_sega_cartridge_ram_can_replace_disabled_work_ram_independently)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x40000);
    sms_write(&m, 0xc123, 0x39, 0);
    sms_write(&m, 0xfffc, 0x0c, 0);
    sms_write(&m, 0x8123, 0xa6, 0);
    CHECK_EQ(sms_read(&m, 0xe123, 0), 0x39);

    sms_out(&m, 0x3e, 0x10, 0);
    CHECK_EQ(sms_read(&m, 0xc123, 0), 0xff);
    sms_write(&m, 0xfffc, 0x1c, 0);
    sms_write(&m, 0xc123, 0x57, 0);
    sms_write(&m, 0xe123, 0x81, 0);
    CHECK_EQ(sms_read(&m, 0xc123, 0), 0x57);
    CHECK_EQ(sms_read(&m, 0xe123, 0), 0x81);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0xa6);
    sms_write(&m, 0xfffc, 0x18, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0x57);
    CHECK_EQ(sms_read(&m, 0xa123, 0), 0x81);
    CHECK_EQ(sms_read(&m, 0xc123, 0), 0x57);
    sms_write(&m, 0xfffc, 0x10, 0);
    CHECK_EQ(sms_read(&m, 0x8123, 0), 0x22);
    CHECK_EQ(sms_read(&m, 0xc123, 0), 0x57);
    sms_write(&m, 0xfffc, 0, 0);
    CHECK_EQ(sms_read(&m, 0xc123, 0), 0xff);
    sms_out(&m, 0x3e, 0, 0);
    CHECK_EQ(sms_read(&m, 0xc123, 0), 0x39);
    CHECK_EQ(sms_read(&m, 0xe123, 0), 0x39);
}

TEST(machine_codemasters_ram_has_two_edges_and_keeps_its_bytes_when_hidden)
{
    boot(SMS_SYSTEM_GG, SMS_MAPPER_CODEMASTERS, 0x40000);
    sms_write(&m, 0x8000, 6, 0);
    sms_write(&m, 0xc000, 0x2c, 0);
    sms_write(&m, 0x4000, 0x83, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), 3);
    CHECK_EQ(sms_read(&m, 0x9fff, 0), 0xf6);
    sms_write(&m, 0xa000, 0x63, 0);
    sms_write(&m, 0xbfff, 0xd9, 0);
    CHECK_EQ(sms_read(&m, 0xa000, 0), 0x63);
    CHECK_EQ(sms_read(&m, 0xbfff, 0), 0xd9);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 6);
    CHECK_EQ(sms_read(&m, 0xc000, 0), 0x2c);
    sms_write(&m, 0x4000, 3, 0);
    CHECK_EQ(sms_read(&m, 0xa000, 0), 6);
    CHECK_EQ(sms_read(&m, 0xbfff, 0), 0xf6);
    sms_write(&m, 0x4000, 0x83, 0);
    CHECK_EQ(sms_read(&m, 0xa000, 0), 0x63);
    CHECK_EQ(sms_read(&m, 0xbfff, 0), 0xd9);
}

TEST(machine_codemasters_mapper_banks_on_writes_to_each_slot)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_CODEMASTERS, 0x40000);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(0));
    sms_write(&m, 0x8000, 9, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(9));
    sms_write(&m, 0x4000, 3, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), bank_byte(3));
    sms_write(&m, 0x0000, 4, 0);
    CHECK_EQ(sms_read(&m, 0x0000, 0), bank_byte(4));
    sms_write(&m, 0x4000, 0x83, 0);
    sms_write(&m, 0xA010, 0x77, 0);
    CHECK_EQ(sms_read(&m, 0xA010, 0), 0x77);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(9));
}

TEST(machine_korean_mapper_banks_slot_2_from_0xa000)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_KOREA, 0x40000);
    sms_write(&m, 0xA000, 6, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(6));
    CHECK_EQ(sms_read(&m, 0x4000, 0), bank_byte(1));
}

static void boot_korea8(sms_mapper mapper)
{
    for (unsigned page = 0; page < 16; ++page) {
        rom[page * 0x2000] = (uint8_t)(0x30 + page);
        rom[page * 0x2000 + 0x1fff] = (uint8_t)(0xa0 + page);
    }
    static const sms_config cfg = {.system = SMS_SYSTEM_MS, .region = SMS_REGION_NTSC_U};
    sms_config selected = cfg;
    selected.mapper = mapper;
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &selected, rom, 0x20000), 0);
}

TEST(machine_korean_msx_mapper_has_four_independent_8k_selectors)
{
    boot_korea8(SMS_MAPPER_KOREA_MSX);
    const uint16_t slots[] = {0x8000, 0xa000, 0x4000, 0x6000};
    const uint8_t initial[] = {4, 5, 2, 3};
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0x30);
    CHECK_EQ(sms_read(&m, 0x3fff, 0), 0xa1);
    for (unsigned i = 0; i < 4; ++i)
        CHECK_EQ(sms_read(&m, slots[i], 0), 0x30u + initial[i]);
    for (unsigned i = 0; i < 4; ++i) {
        sms_write(&m, (uint16_t)i, (uint8_t)(0x18 + i), 0);
        for (unsigned j = 0; j < 4; ++j) {
            unsigned expected = j <= i ? 8 + j : initial[j];
            CHECK_EQ(sms_read(&m, slots[j], 0), 0x30u + expected);
            CHECK_EQ(sms_read(&m, (uint16_t)(slots[j] + 0x1fff), 0), 0xa0u + expected);
        }
    }
    sms_write(&m, 0x0004, 0xff, 0);
    sms_write(&m, 0x8000, 0x00, 0);
    sms_write(&m, 0xfffd, 0x55, 0);
    CHECK_EQ(sms_read(&m, 0xdffd, 0), 0x55);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0x38);
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0x30);
    CHECK_EQ(sms_read(&m, 0x3fff, 0), 0xa1);
}

TEST(machine_nemesis_mapper_fixes_the_last_8k_page_at_reset_vectors)
{
    boot_korea8(SMS_MAPPER_NEMESIS);
    CHECK_EQ(sms_read(&m, 0x0000, 0), 0x3f);
    CHECK_EQ(sms_read(&m, 0x1fff, 0), 0xaf);
    CHECK_EQ(sms_read(&m, 0x2000, 0), 0x31);
    CHECK_EQ(sms_read(&m, 0x3fff, 0), 0xa1);
    sms_write(&m, 0, 6, 0);
    sms_write(&m, 1, 7, 0);
    sms_write(&m, 2, 8, 0);
    sms_write(&m, 3, 9, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), 0x38);
    CHECK_EQ(sms_read(&m, 0x6000, 0), 0x39);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0x36);
    CHECK_EQ(sms_read(&m, 0xa000, 0), 0x37);
    CHECK_EQ(sms_read(&m, 0, 0), 0x3f);
    CHECK_EQ(sms_read(&m, 0x2000, 0), 0x31);
}

TEST(machine_work_ram_mirrors_and_the_memory_control_port_disables_it)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    sms_write(&m, 0xC010, 0x11, 0);
    CHECK_EQ(sms_read(&m, 0xE010, 0), 0x11);
    sms_out(&m, 0x3E, 0x10, 0);
    CHECK_EQ(sms_read(&m, 0xC010, 0), 0xFF);
    sms_out(&m, 0x3E, 0x00, 0);
    CHECK_EQ(sms_read(&m, 0xC010, 0), 0x11);
}

TEST(machine_sms_ram_mirrors_every_address_without_hiding_mapper_writes)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x20000);
    for (unsigned offset = 0; offset < 0x2000; ++offset) {
        uint8_t tag = (uint8_t)(offset ^ (offset >> 8));
        sms_write(&m, (uint16_t)(0xc000 + offset), tag, 0);
    }
    for (unsigned offset = 0; offset < 0x2000; ++offset) {
        uint8_t tag = (uint8_t)(offset ^ (offset >> 8));
        CHECK_EQ(sms_read(&m, (uint16_t)(0xe000 + offset), 0), tag);
    }
    CHECK_EQ(sms_slot_bank(&m, 0), 0);
    sms_write(&m, 0xdffd, 0x06, 0);
    CHECK_EQ(sms_read(&m, 0xfffd, 0), 0x06);
    CHECK_EQ(sms_slot_bank(&m, 0), 0);
    sms_write(&m, 0xfffd, 0x07, 0);
    CHECK_EQ(sms_read(&m, 0xdffd, 0), 0x07);
    CHECK_EQ(sms_slot_bank(&m, 0), 7);
    sms_write(&m, 0xe000, 0x78, 0);
    CHECK_EQ(sms_read(&m, 0xc000, 0), 0x78);
    sms_write(&m, 0xffff, 0x03, 0);
    CHECK_EQ(sms_read(&m, 0xdfff, 0), 0x03);
    CHECK_EQ(sms_slot_bank(&m, 2), 3);
    sms_out(&m, 0x3e, 0x10, 0);
    CHECK_EQ(sms_read(&m, 0xe000, 0), 0xff);
    CHECK_EQ(sms_read(&m, 0xffff, 0), 0xff);
    sms_write(&m, 0xe000, 0xa5, 0);
    sms_out(&m, 0x3e, 0x00, 0);
    CHECK_EQ(sms_read(&m, 0xc000, 0), 0x78);
    CHECK_EQ(sms_read(&m, 0xdfff, 0), 0x03);
}

TEST(machine_controller_port_reads_the_buttons_active_low)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    m.buttons = SMS_BUTTON_UP | SMS_BUTTON_1;
    CHECK_EQ(sms_in(&m, 0xDC, 0), 0xEE);
    m.buttons = SMS_BUTTON_UP | SMS_BUTTON_DOWN;
    CHECK_EQ(sms_in(&m, 0xDC, 0) & 3, 1);
    CHECK_EQ(sms_in(&m, 0xDD, 0), 0xFF);
}

TEST(machine_player_one_joypad_keeps_each_active_low_pin_independent)
{
    const sms_system systems[] = {SMS_SYSTEM_MS, SMS_SYSTEM_GG, SMS_SYSTEM_GG_MS};
    const uint32_t masks[] = {SMS_BUTTON_UP, SMS_BUTTON_DOWN, SMS_BUTTON_LEFT, SMS_BUTTON_RIGHT,
                              SMS_BUTTON_1, SMS_BUTTON_2};
    for (unsigned system = 0; system < sizeof systems / sizeof *systems; ++system) {
        boot(systems[system], SMS_MAPPER_SEGA, 0x8000);
        CHECK_EQ(sms_in(&m, 0xdc, 0), 0xff);
        for (unsigned pin = 0; pin < sizeof masks / sizeof *masks; ++pin) {
            m.buttons = masks[pin];
            uint8_t want = (uint8_t)(0xffu ^ (1u << pin));
            CHECK_EQ(sms_in(&m, 0xdc, 0), want);
            CHECK_EQ(sms_in(&m, 0xc0, 0), want);
            CHECK_EQ(sms_in(&m, 0xfe, 0), system == 0 ? want : 0xff);
            m.buttons = 0;
            CHECK_EQ(sms_in(&m, 0xdc, 0), 0xff);
        }
        m.buttons = SMS_BUTTON_DOWN | SMS_BUTTON_LEFT | SMS_BUTTON_1 | SMS_BUTTON_2;
        CHECK_EQ(sms_in(&m, 0xdc, 0), 0xc9);
    }
}

TEST(machine_sms_controller_tr_direction_can_override_the_second_button)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    m.buttons = SMS_BUTTON_2;
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0xdf);
    sms_out(&m, 0x3f, 0xfe, 0);
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0xff);
    m.buttons = 0;
    sms_out(&m, 0x3f, 0xee, 0);
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0xdf);
    sms_out(&m, 0x3f, 0xff, 0);
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0xff);
}

TEST(machine_game_gear_start_reads_through_port_0)
{
    boot(SMS_SYSTEM_GG, SMS_MAPPER_SEGA, 0x8000);
    CHECK_EQ(sms_in(&m, 0x00, 0), 0xC0);
    m.buttons = SMS_BUTTON_START;
    CHECK_EQ(sms_in(&m, 0x00, 0), 0x40);
    m.buttons = SMS_BUTTON_2;
    CHECK_EQ(sms_in(&m, 0xDC, 0), 0xDF);
}

TEST(machine_pause_raises_the_nmi_at_the_frame_edge_it_is_first_held)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    static const uint32_t inputs[3] = {0, SMS_BUTTON_START, SMS_BUTTON_START};
    m.inputs = inputs;
    m.input_count = 3;
    uint64_t frame = sms_cycle_of(&m, 240u * SMS_VDP_LINE);
    sms_catch_up(&m, frame);
    CHECK_EQ(m.frames, 1);
    CHECK(!m.nmi);
    CHECK_EQ(m.buttons, SMS_BUTTON_START);
    uint64_t next = sms_cycle_of(&m, (240u + 262u) * SMS_VDP_LINE);
    sms_catch_up(&m, next);
    CHECK(m.nmi);
    m.nmi = false;
    sms_catch_up(&m, sms_cycle_of(&m, (240u + 2 * 262u) * SMS_VDP_LINE));
    CHECK(!m.nmi);
}

static void psg_noise_expect_stream(unsigned spacing, uint32_t asserted, unsigned start)
{
    for (unsigned tick = 0; tick < 32u * spacing; ++tick) {
        sms_psg_sample s;
        sms_psg_catch_up(&m.psg, (uint64_t)(start + tick + 1u) * SMS_PSG_DIV);
        CHECK_EQ(sms_psg_drain(&m.psg, &s, 1), 1);
        CHECK_EQ(s.att[3], (asserted & (UINT32_C(1) << (tick / spacing))) ? 2 : 15);
        CHECK_EQ(s.att[0] & s.att[1] & s.att[2], 15);
    }
}

TEST(machine_psg_noise_ports_follow_all_control_modes_and_rates)
{
    static const uint32_t asserted[2][2] = {
        {UINT32_C(0x80008000), UINT32_C(0x90008000)},
        {UINT32_C(0x20004000), UINT32_C(0x30004000)},
    };
    static const unsigned spacing[] = {32, 64, 128, 74};
    for (unsigned profile = 0; profile < 3; ++profile) {
        bool ti = profile == 2;
        for (unsigned control = 0; control < 8; ++control) {
            boot(profile == 1 ? SMS_SYSTEM_GG : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
            if (ti)
                sms_psg_reset_variant(&m.psg, false, SMS_PSG_TI);
            sms_out(&m, 0x7f, 0xf2, 0);
            sms_out(&m, 0x7f, 0xc5, 0);
            sms_out(&m, 0x7f, 0x02, 0);
            sms_out(&m, 0x7f, (uint8_t)(0xe0u | control), 0);
            unsigned period = spacing[control & 3u];
            uint32_t bits = asserted[ti][control >> 2];
            psg_noise_expect_stream(period, bits, 0);
            unsigned repeat = 33u * period;
            sms_psg_sample phase[128];
            sms_psg_catch_up(&m.psg, (uint64_t)repeat * SMS_PSG_DIV);
            CHECK_EQ(sms_psg_drain(&m.psg, phase, 128), period);
            uint16_t seed = ti ? 0x4000 : 0x8000;
            CHECK(m.psg.s.noise.lfsr != seed);
            sms_out(&m, 0x7f, (uint8_t)(0x68u | control), (uint64_t)repeat * SMS_PSG_DIV);
            CHECK_EQ(m.psg.s.noise.lfsr, seed);
            psg_noise_expect_stream(period, bits, repeat);
        }
    }
}

TEST(machine_psg_noise_rate_three_tracks_a_second_tone2_pitch)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0x7f, 0xf2, 0);
    sms_out(&m, 0x7f, 0xc7, 0);
    sms_out(&m, 0x7f, 0x03, 0);
    sms_out(&m, 0x7f, 0xe7, 0);
    psg_noise_expect_stream(110, UINT32_C(0x90008000), 0);
}

static void psg_set_slow_tones_and_periodic_noise(void)
{
    for (unsigned ch = 0; ch < 3; ++ch) {
        sms_out(&m, 0x7f, (uint8_t)(0x8fu | (ch << 5)), 0);
        sms_out(&m, 0x7f, 0x3f, 0);
    }
    sms_out(&m, 0x7f, 0xe0, 0);
}

TEST(machine_psg_attenuation_matches_voltage_ladder_on_every_channel)
{
    static const double ratio[] = {1.0, 0.794328, 0.630957, 0.501187, 0.398107, 0.316228,
                                   0.251189, 0.199526, 0.158489, 0.125893, 0.100000, 0.079433,
                                   0.063096, 0.050119, 0.039811, 0.0};
    for (unsigned profile = 0; profile < 2; ++profile) {
        for (unsigned channel = 0; channel < 4; ++channel) {
            boot(profile ? SMS_SYSTEM_GG : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
            psg_set_slow_tones_and_periodic_noise();
            sms_psg_catch_up(&m.psg, 480u * SMS_PSG_DIV);
            sms_psg_sample history[480];
            CHECK_EQ(sms_psg_drain(&m.psg, history, 480), 480);
            for (unsigned a = 0; a < 16; ++a) {
                uint64_t when = (480u + a) * SMS_PSG_DIV;
                sms_out(&m, 0x7f, (uint8_t)(0x90u | (channel << 5) | a), when);
                sms_psg_catch_up(&m.psg, when + SMS_PSG_DIV);
                sms_psg_sample s;
                CHECK_EQ(sms_psg_drain(&m.psg, &s, 1), 1);
                for (unsigned ch = 0; ch < 4; ++ch)
                    CHECK_EQ(s.att[ch], ch == channel ? a : 15);
                if (a == 15) {
                    CHECK(s.left == 0.0 && s.right == 0.0);
                } else {
                    double ideal = ratio[a] / 4.0;
                    CHECK(s.left >= ideal * 0.988 && s.left <= ideal * 1.012);
                    CHECK(s.right >= ideal * 0.988 && s.right <= ideal * 1.012);
                }
            }
        }
    }
}

TEST(machine_psg_raw_mix_sums_four_independent_attenuations)
{
    static const unsigned levels[] = {0, 3, 6, 9};
    for (unsigned profile = 0; profile < 2; ++profile) {
        boot(profile ? SMS_SYSTEM_GG : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
        psg_set_slow_tones_and_periodic_noise();
        for (unsigned ch = 0; ch < 4; ++ch)
            sms_out(&m, 0x7f, (uint8_t)(0x90u | (ch << 5) | levels[ch]), 0);
        sms_psg_catch_up(&m.psg, 481u * SMS_PSG_DIV);
        sms_psg_sample s[481];
        CHECK_EQ(sms_psg_drain(&m.psg, s, 481), 481);
        for (unsigned ch = 0; ch < 4; ++ch)
            CHECK_EQ(s[480].att[ch], levels[ch]);
        CHECK(s[480].left > 0.464 && s[480].left < 0.476);
        CHECK(s[480].right > 0.464 && s[480].right < 0.476);
    }
}

TEST(machine_sms_rgb_only_boosts_the_first_blue_level_on_original_vdp)
{
    static const uint8_t levels[] = {0, 0x55, 0xaa, 0xff};
    for (unsigned rev = 2; rev >= 1; --rev) {
        boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
        if (rev == 1)
            sms_vdp_reset(&m.vdp, SMS_VDP_MS, 1, false);
        for (unsigned c = 0; c < 64; ++c) {
            uint8_t rgb[3];
            sms_rgb(&m, (uint16_t)c, rgb);
            CHECK_EQ(rgb[0], levels[c & 3u]);
            CHECK_EQ(rgb[1], levels[(c >> 2) & 3u]);
            unsigned blue = c >> 4;
            CHECK_EQ(rgb[2], rev == 1 && blue == 1 ? 0x68 : levels[blue]);
        }
    }
}

static void palette_control_at(uint8_t low, uint8_t high, uint64_t at)
{
    sms_out(&m, 0xbf, low, at);
    sms_out(&m, 0xbf, high, at);
}

static void palette_control(uint8_t low, uint8_t high)
{
    palette_control_at(low, high, 0);
}

static uint64_t palette_tick(unsigned line, unsigned x)
{
    return sms_cycle_of(&m, (uint64_t)line * SMS_VDP_LINE + (uint64_t)x * 2u);
}

static void palette_cram(uint8_t addr, uint8_t color, uint64_t at)
{
    palette_control_at(addr, 0xc0, at);
    sms_out(&m, 0xbe, color, at);
}

TEST(machine_palette_sms_writes_update_the_current_mode4_span_and_survive_legacy)
{
    static const uint16_t before[] = {0x12, 0x50a};
    static const uint16_t after[] = {0x23, 0xa0f};
    for (unsigned profile = 0; profile < 2; ++profile) {
        boot(profile ? SMS_SYSTEM_GG_MS : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
        palette_control(4, 0x80);
        palette_control(4, 0x87);
        palette_cram(20, 0x12, 0);
        palette_cram(20, 0x23, palette_tick(1, 64));
        sms_catch_up(&m, palette_tick(2, 0));
        CHECK_EQ(m.vdp.pixels[SMS_VDP_W + 32], before[profile]);
        CHECK_EQ(m.vdp.pixels[SMS_VDP_W + 96], after[profile]);
        if (!profile) {
            palette_control_at(0, 0x80, palette_tick(2, 8));
            palette_cram(20, 0x3f, palette_tick(2, 64));
            palette_control_at(4, 0x80, palette_tick(3, 8));
            sms_catch_up(&m, palette_tick(4, 0));
            CHECK_EQ(m.vdp.pixels[2 * SMS_VDP_W + 32], 0x10);
            CHECK_EQ(m.vdp.pixels[2 * SMS_VDP_W + 96], 0x10);
            CHECK_EQ(m.vdp.pixels[3 * SMS_VDP_W + 32], 0x3f);
        }
    }
}

TEST(machine_palette_gg_only_commits_a_pair_on_the_odd_address_write)
{
    boot(SMS_SYSTEM_GG, SMS_MAPPER_SEGA, 0x8000);
    palette_control(4, 0x80);
    palette_control(4, 0x87);
    palette_cram(0x26, 0x56, 0);
    palette_cram(0x27, 0, 0);
    palette_cram(0x28, 0x34, 0);
    palette_cram(0x29, 0x02, 0);
    palette_cram(0x28, 0x79, palette_tick(1, 48));
    palette_cram(0x26, 0xa5, palette_tick(1, 96));
    palette_cram(0x29, 0x0b, palette_tick(1, 128));
    palette_control_at(3, 0x87, palette_tick(1, 192));
    sms_catch_up(&m, palette_tick(2, 0));
    CHECK_EQ(m.vdp.pixels[SMS_VDP_W + 32], 0x234);
    CHECK_EQ(m.vdp.pixels[SMS_VDP_W + 72], 0x234);
    CHECK_EQ(m.vdp.pixels[SMS_VDP_W + 112], 0x234);
    CHECK_EQ(m.vdp.pixels[SMS_VDP_W + 160], 0xba5);
    CHECK_EQ(m.vdp.pixels[SMS_VDP_W + 224], 0x056);
}

static void palette_vram(uint16_t addr)
{
    palette_control((uint8_t)addr, (uint8_t)(0x40u | (addr >> 8)));
}

TEST(machine_gg_crops_pixels_after_offscreen_sprites_count_toward_limit)
{
    static uint16_t lcd[160 * 144];
    for (unsigned outside = 7; outside <= 8; ++outside) {
        boot(SMS_SYSTEM_GG, SMS_MAPPER_SEGA, 0x8000);
        palette_control(4, 0x80);
        palette_control(0x40, 0x81);
        palette_control(0x7e, 0x85);
        palette_vram(32);
        for (unsigned i = 0; i < 8; ++i) {
            sms_out(&m, 0xbe, 0xff, 0);
            for (unsigned plane = 1; plane < 4; ++plane)
                sms_out(&m, 0xbe, 0, 0);
        }
        palette_cram(0x22, 0x0f, 0);
        palette_cram(0x23, 0x00, 0);
        palette_vram(0x3f00);
        for (unsigned i = 0; i < outside + 1; ++i)
            sms_out(&m, 0xbe, 23, 0);
        sms_out(&m, 0xbe, 166, 0);
        sms_out(&m, 0xbe, 0xd0, 0);
        palette_vram(0x3f80);
        for (unsigned i = 0; i < outside + 1; ++i) {
            sms_out(&m, 0xbe, i < outside ? (uint8_t)(i * 4) : 48, 0);
            sms_out(&m, 0xbe, 1, 0);
        }
        sms_out(&m, 0xbe, 200, 0);
        sms_out(&m, 0xbe, 1, 0);
        CHECK_EQ(sms_in(&m, 0xbf, palette_tick(26, 0)) & 0x40u, outside == 8 ? 0x40u : 0u);
        sms_catch_up(&m, palette_tick(241, 0));
        uint32_t w, h;
        sms_screen(&m, &w, &h);
        CHECK_EQ(w, 160u);
        CHECK_EQ(h, 144u);
        sms_picture(&m, lcd);
        CHECK_EQ(lcd[0], outside == 8 ? 0u : 0x00fu);
        CHECK_EQ(lcd[7], outside == 8 ? 0u : 0x00fu);
        CHECK_EQ(lcd[8], 0u);
        CHECK_EQ(lcd[7 * w], outside == 8 ? 0u : 0x00fu);
        CHECK_EQ(lcd[8 * w], 0u);
        CHECK_EQ(lcd[(h - 2) * w + w - 1], 0u);
        CHECK_EQ(lcd[h * w - 1], 0x00fu);
        CHECK_EQ(lcd[h * w - 8], 0x00fu);
        CHECK_EQ(lcd[h * w - 9], 0u);
    }
}

static void check_legacy_palette(bool split)
{
    static const uint8_t tms[16][3] = {
        {0x00, 0x00, 0x00}, {0x00, 0x00, 0x00}, {0x21, 0xc8, 0x42}, {0x5e, 0xdc, 0x78},
        {0x54, 0x55, 0xed}, {0x7d, 0x76, 0xfc}, {0xd4, 0x52, 0x4d}, {0x42, 0xeb, 0xf5},
        {0xfc, 0x55, 0x54}, {0xff, 0x79, 0x78}, {0xd4, 0xc1, 0x54}, {0xe6, 0xce, 0x80},
        {0x21, 0xb0, 0x3b}, {0xc9, 0x5b, 0xba}, {0xcc, 0xcc, 0xcc}, {0xff, 0xff, 0xff},
    };
    static const uint8_t sms_codes[] = {0, 0, 0x08, 0x0c, 0x10, 0x30, 0x01, 0x3c,
                                        0x02, 0x03, 0x05, 0x0f, 0x04, 0x33, 0x15, 0x3f};
    for (unsigned profile = 0; profile < 3; ++profile) {
        bool sg = profile == 0;
        boot(sg ? SMS_SYSTEM_SG : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
        if (profile == 2)
            sms_vdp_reset(&m.vdp, SMS_VDP_MS, 1, false);
        palette_control(0xc0, 0x81);
        palette_control(2, 0x82);
        palette_control(0x40, 0x83);
        palette_control(0x18, 0x85);
        palette_control(7, 0x87);
        palette_vram(0x0c00);
        sms_out(&m, 0xbe, 0xd0, 0);
        palette_vram(0x0800);
        for (unsigned i = 0; i < 16; ++i)
            sms_out(&m, 0xbe, (uint8_t)(i * 8u), 0);
        palette_vram(0x1000);
        for (unsigned i = 0; i < 16; ++i)
            sms_out(&m, 0xbe, (uint8_t)((i << 4) | 1u), 0);
        for (unsigned i = 0; i < 16; ++i) {
            palette_vram((uint16_t)(i * 64u + 1u));
            sms_out(&m, 0xbe, 0xc0, 0);
        }
        if (split)
            sms_catch_up(&m, palette_tick(1, 3));
        sms_catch_up(&m, palette_tick(2, 0));
        for (unsigned i = 0; i < 16; ++i) {
            unsigned index = i ? i : 7;
            if (sg) {
                CHECK_EQ(m.tms.pixels[SMS_TMS_W + i * 8u], index);
                CHECK_EQ(m.tms.pixels[SMS_TMS_W + i * 8u + 2u], 1);
                uint8_t rgb[3];
                sms_rgb(&m, m.tms.pixels[SMS_TMS_W + i * 8u], rgb);
                for (unsigned c = 0; c < 3; ++c)
                    CHECK_EQ(rgb[c], tms[index][c]);
            } else {
                CHECK_EQ(m.vdp.pixels[SMS_VDP_W + i * 8u], sms_codes[index]);
                CHECK_EQ(m.vdp.pixels[SMS_VDP_W + i * 8u + 2u], 0);
            }
        }
    }
}

TEST(machine_sg_and_sms_legacy_palettes_render_all_indices)
{
    check_legacy_palette(false);
}

TEST(machine_legacy_transparency_matches_dots_and_spans)
{
    check_legacy_palette(true);
}

TEST(machine_th_rising_latches_the_h_counter)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0x3F, 0x55, 0);
    sms_out(&m, 0x3F, 0xF5, 100);
    CHECK_EQ(m.vdp.latch_hcounter, (uint32_t)(sms_vdp_count(&m, 100) + 1) % SMS_VDP_LINE);
}

TEST(machine_counter_port_aliases_read_vdp_and_write_psg_on_sms_and_gg)
{
    for (unsigned variant = 0; variant < 4; ++variant) {
        sms_system system = variant & 2u ? SMS_SYSTEM_GG : SMS_SYSTEM_MS;
        uint8_t tone_latch = variant & 1u ? 0x40 : 0x7e;
        uint8_t tone_data = variant & 1u ? 0x41 : 0x7f;
        boot(system, SMS_MAPPER_SEGA, 0x8000);
        sms_out(&m, tone_latch, 0x85, 0);
        CHECK_EQ(m.psg.s.tone[0].pitch, 5);
        sms_out(&m, tone_data, 0x12, 0);
        CHECK_EQ(m.psg.s.tone[0].pitch, 0x125);
        if (system == SMS_SYSTEM_MS) {
            sms_out(&m, 0x3f, 0x55, 0);
            sms_out(&m, 0x3f, 0xf5, 100);
            uint64_t h = (sms_vdp_count(&m, 100) + 1) % SMS_VDP_LINE;
            CHECK(h >= 4 && h < 592);
            CHECK_EQ(sms_in(&m, 0x41, 120), h >> 2);
            CHECK_EQ(sms_in(&m, 0x7f, 150), h >> 2);
        }
        uint64_t line218 = sms_cycle_of(&m, 218u * SMS_VDP_LINE);
        CHECK_EQ(sms_in(&m, 0x40, line218), 218);
        CHECK_EQ(sms_in(&m, 0x7e, line218), 218);
        uint64_t line219 = sms_cycle_of(&m, 219u * SMS_VDP_LINE);
        CHECK_EQ(sms_in(&m, 0x40, line219), 213);
        CHECK_EQ(sms_in(&m, 0x7e, line219), 213);
    }
}

TEST(machine_psg_tone_and_noise_latches_preserve_sibling_registers)
{
    static const uint8_t tone_data[] = {0xa5, 0x52, 0xa9, 0x67, 0x45};
    static const uint16_t pitch[] = {0x005, 0x125, 0x129, 0x279, 0x059};
    static const uint8_t noise_data[] = {0xed, 0x7a, 0x7f};
    static const uint8_t noise_control[] = {5, 2, 7};
    for (unsigned profile = 0; profile < 2; ++profile) {
        boot(profile ? SMS_SYSTEM_GG : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
        for (unsigned i = 0; i < sizeof tone_data; ++i) {
            sms_out(&m, 0x7f, tone_data[i], 0);
            CHECK_EQ(m.psg.s.tone[1].pitch, pitch[i]);
            CHECK_EQ(m.psg.s.tone[0].pitch, 0);
            CHECK_EQ(m.psg.s.tone[2].pitch, 0);
            CHECK_EQ(m.psg.s.noise.pitch, 0);
            CHECK_EQ(m.psg.s.tone[1].volume, 15);
        }
        for (unsigned i = 0; i < sizeof noise_data; ++i) {
            sms_out(&m, 0x7f, noise_data[i], 0);
            CHECK_EQ(m.psg.s.noise.rate | ((unsigned)m.psg.s.noise.enable << 2), noise_control[i]);
            CHECK_EQ(m.psg.s.noise.volume, 15);
            CHECK_EQ(m.psg.s.tone[1].pitch, 0x059);
        }
    }
}

TEST(machine_psg_data_bytes_address_the_latched_volume_register)
{
    for (unsigned profile = 0; profile < 2; ++profile) {
        boot(profile ? SMS_SYSTEM_GG : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
        for (unsigned channel = 0; channel < 4; ++channel) {
            uint8_t latch = (uint8_t)(0x97u | (channel << 5));
            uint8_t *volume = channel == 3 ? &m.psg.s.noise.volume : &m.psg.s.tone[channel].volume;
            sms_out(&m, 0x7f, latch, 0);
            CHECK_EQ(*volume, 7);
            sms_out(&m, 0x7f, 0x33, 0);
            CHECK_EQ(*volume, 3);
            sms_out(&m, 0x7f, 0x2f, 0);
            CHECK_EQ(*volume, 15);
            for (unsigned tone = 0; tone < 3; ++tone)
                CHECK_EQ(m.psg.s.tone[tone].pitch, 0);
            CHECK_EQ(m.psg.s.noise.rate, 0);
        }
    }
}

typedef struct vcounter_span {
    unsigned first, last;
} vcounter_span;

static void check_extended_vcounter(sms_region region, unsigned lines, const vcounter_span *spans, size_t count)
{
    static const uint8_t cart[0x8000];
    const sms_config cfg = {.system = SMS_SYSTEM_MS, .region = region, .mapper = SMS_MAPPER_SEGA};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, cart, sizeof cart), 0);
    sms_out(&m, 0xbf, 6, 0);
    sms_out(&m, 0xbf, 0x80, 0);
    sms_out(&m, 0xbf, lines == 224 ? 0x50 : 0x48, 0);
    sms_out(&m, 0xbf, 0x81, 0);
    CHECK_EQ(sms_vdp_vlines(&m.vdp), lines);
    unsigned line = 0;
    for (size_t i = 0; i < count; ++i) {
        for (unsigned expected = spans[i].first; expected <= spans[i].last; ++expected, ++line) {
            uint64_t time = sms_cycle_of(&m, (uint64_t)line * SMS_VDP_LINE);
            CHECK_EQ(sms_in(&m, 0x7e, time), expected);
            uint64_t late = sms_cycle_of(&m, (uint64_t)line * SMS_VDP_LINE + 600u);
            CHECK_EQ(sms_in(&m, 0x7e, late), expected);
        }
    }
    CHECK_EQ(sms_in(&m, 0x7e, sms_cycle_of(&m, (uint64_t)line * SMS_VDP_LINE)), 0);
    CHECK_EQ(sms_in(&m, 0x7e, sms_cycle_of(&m, (uint64_t)(line + 1u) * SMS_VDP_LINE)), 1);
}

TEST(machine_vcounter_ntsc_224_reads_every_line_and_wraps)
{
    static const vcounter_span spans[] = {{0, 0xea}, {0xe5, 0xff}};
    check_extended_vcounter(SMS_REGION_NTSC_U, 224, spans, sizeof spans / sizeof spans[0]);
}

TEST(machine_vcounter_ntsc_240_includes_06_before_wrapping)
{
    static const vcounter_span spans[] = {{0, 0xff}, {0, 6}};
    check_extended_vcounter(SMS_REGION_NTSC_U, 240, spans, sizeof spans / sizeof spans[0]);
}

TEST(machine_vcounter_pal_224_reads_every_line_and_wraps)
{
    static const vcounter_span spans[] = {{0, 0xff}, {0, 2}, {0xca, 0xff}};
    check_extended_vcounter(SMS_REGION_PAL, 224, spans, sizeof spans / sizeof spans[0]);
}

TEST(machine_vcounter_pal_240_jumps_from_0a_to_d2)
{
    static const vcounter_span spans[] = {{0, 0xff}, {0, 0x0a}, {0xd2, 0xff}};
    check_extended_vcounter(SMS_REGION_PAL, 240, spans, sizeof spans / sizeof spans[0]);
}

TEST(machine_vcounter_leaves_ntsc_240_on_the_extra_line)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0xbf, 6, 0);
    sms_out(&m, 0xbf, 0x80, 0);
    sms_out(&m, 0xbf, 0x48, 0);
    sms_out(&m, 0xbf, 0x81, 0);
    uint64_t extra = sms_cycle_of(&m, UINT64_C(262) * SMS_VDP_LINE);
    CHECK_EQ(sms_in(&m, 0x7e, extra), 6);
    sms_out(&m, 0xbf, 0x40, extra);
    sms_out(&m, 0xbf, 0x81, extra);
    CHECK_EQ(sms_vdp_vlines(&m.vdp), 192);
    CHECK_EQ(sms_vdp_frame_edge(&m.vdp), UINT64_C(503) * SMS_VDP_LINE);
    CHECK_EQ(sms_in(&m, 0x7e, sms_cycle_of(&m, UINT64_C(263) * SMS_VDP_LINE)), 0);
    CHECK_EQ(sms_in(&m, 0x7e, sms_cycle_of(&m, UINT64_C(264) * SMS_VDP_LINE)), 1);
}

TEST(machine_vdp_counts_and_cpu_cycles_round_trip)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    for (uint64_t p = 0; p < 5000000; p += 997) {
        uint64_t t = sms_cycle_of(&m, p);
        CHECK(sms_vdp_count(&m, t) >= p);
        CHECK(t == 0 || sms_vdp_count(&m, t - 1) < p);
    }
    uint64_t second = sms_vdp_count(&m, 3579545);
    CHECK(second >= 10738634 && second <= 10738638);
}

static void check_frame_cycle_hash(sms_region region, uint64_t expected)
{
    sms_config cfg = {.system = SMS_SYSTEM_MS, .region = region, .mapper = SMS_MAPPER_SEGA};
    CHECK_EQ(sms_init(&m, &cfg, rom, sizeof rom), 0);
    uint64_t hash = 0xcbf29ce484222325ull;
    for (unsigned frame = 0; frame < 3600; frame++) {
        uint64_t edge = sms_cycle_of(&m, m.frame_pos);
        sms_catch_up(&m, edge);
        CHECK_EQ(m.frames, frame + 1u);
        /* FNV-1a of the exact T-state of each edge, little-endian. */
        for (unsigned byte = 0; byte < 8; byte++)
            hash = (hash ^ (uint8_t)(edge >> (8u * byte))) * 0x100000001b3ull;
    }
    sms_free(&m);
    CHECK_EQ(hash, expected);
}

/* These hashes are from the guest scheduler before changing wall/audio rates. */
TEST(machine_ntsc_frame_cycle_hash_is_stable) { check_frame_cycle_hash(SMS_REGION_NTSC_U, 0x2a6ab311077e5b44ull); }
TEST(machine_pal_frame_cycle_hash_is_stable) { check_frame_cycle_hash(SMS_REGION_PAL, 0x42a3e6aac0d7b637ull); }

TEST(machine_fm_unit_is_on_japanese_master_systems_only)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    CHECK(!m.fm);
    sms_config cfg = {.system = SMS_SYSTEM_MS, .region = SMS_REGION_NTSC_J, .mapper = SMS_MAPPER_SEGA};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, 0x8000), 0);
    CHECK(m.fm);
    CHECK_EQ(sms_in(&m, 0xF2, 0) & 3, 0);
    sms_out(&m, 0xF2, 0x03, 0);
    CHECK_EQ(sms_in(&m, 0xF2, 0) & 0x1F, 3);
    sms_out(&m, 0xF0, 0x30, 10);
    sms_out(&m, 0xF1, 0x15, 20);
    CHECK_EQ(m.fm_chip.s.voice[0].tone, 1);
    CHECK_EQ(m.fm_chip.s.voice[0].level, 5);
}

TEST(machine_sg1000_maps_a_linear_cartridge_and_1_kib_of_ram)
{
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x8000);
    CHECK_EQ(sms_read(&m, 0x4000, 0), bank_byte(1));
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xFF);
    CHECK_EQ(sms_read(&m, 0xC123, 0), 0xFF);
    sms_write(&m, 0xC123, 0x42, 0);
    CHECK_EQ(sms_read(&m, 0xC523, 0), 0x42);
    sms_write(&m, 0xFFFF, 5, 0);
    CHECK_EQ(sms_read(&m, 0x4000, 0), bank_byte(1));
    CHECK_EQ(sms_slot_bank(&m, 1), 1);
    CHECK_EQ(sms_slot_bank(&m, 2), -1);
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x4000);
    CHECK_EQ(sms_slot_bank(&m, 1), 0);
}

TEST(machine_sg1000_work_ram_mirrors_each_kib_and_never_switches_a_bank)
{
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x8000);
    const uint8_t banks[] = {m.bank[0], m.bank[1], m.bank[2]};
    for (unsigned page = 0; page < 16; ++page) {
        uint16_t base = (uint16_t)(0xc000 + 0x400 * page);
        sms_write(&m, base, (uint8_t)(0x10 + page), 0);
        sms_write(&m, (uint16_t)(base + 0x3ff), (uint8_t)(0x40 + page), 0);
        for (unsigned mirror = 0; mirror < 16; ++mirror) {
            uint16_t address = (uint16_t)(0xc000 + 0x400 * mirror);
            CHECK_EQ(sms_read(&m, address, 0), 0x10 + page);
            CHECK_EQ(sms_read(&m, (uint16_t)(address + 0x3ff), 0), 0x40 + page);
        }
    }
    CHECK_EQ(sms_slot_bank(&m, 0), 0);
    CHECK_EQ(sms_slot_bank(&m, 1), 1);
    CHECK_EQ(sms_slot_bank(&m, 2), -1);
    for (unsigned i = 0; i < sizeof banks; ++i)
        CHECK_EQ(m.bank[i], banks[i]);
    sms_write(&m, 0xbfff, 0x8e, 0);
    CHECK_EQ(sms_read(&m, 0xbfff, 0), 0xff);
    CHECK_EQ(sms_read(&m, 0xffff, 0), 0x4f);
}

TEST(machine_sg1000_ports_reach_the_tms9918_and_the_pad)
{
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0xBF, 0x20, 0);
    sms_out(&m, 0xBF, 0x81, 0);
    CHECK(m.tms.frame_enable);
    uint64_t edge = sms_cycle_of(&m, 192u * SMS_TMS_LINE);
    CHECK(!sms_int_line(&m, edge - 1));
    CHECK(sms_int_line(&m, edge));
    CHECK_EQ(sms_in(&m, 0xBF, edge) & 0x80, 0x80);
    CHECK(!sms_int_line(&m, edge));
    m.buttons = SMS_BUTTON_2 | SMS_BUTTON_LEFT;
    CHECK_EQ(sms_in(&m, 0xDC, edge), 0xDB);
    CHECK_EQ(sms_in(&m, 0xDD, edge), 0xFF);
    CHECK_EQ(sms_in(&m, 0x7E, edge), 0xFF);
}

TEST(machine_sg1000_dc_splits_six_p1_bits_and_two_p2_bits)
{
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x8000);
    static const uint32_t masks[] = {SMS_BUTTON_UP, SMS_BUTTON_DOWN, SMS_BUTTON_LEFT, SMS_BUTTON_RIGHT,
                                     SMS_BUTTON_1, SMS_BUTTON_2, SMS_BUTTON_UP << 8, SMS_BUTTON_DOWN << 8};
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0xff);
    for (unsigned bit = 0; bit < sizeof masks / sizeof masks[0]; ++bit) {
        m.buttons = masks[bit];
        CHECK_EQ(sms_in(&m, 0xdc, 0), (uint8_t)(0xffu ^ (1u << bit)));
        CHECK_EQ(sms_in(&m, 0xdd, 0), 0xff);
    }
    m.buttons = SMS_BUTTON_LEFT | (SMS_BUTTON_DOWN << 8);
    sms_out(&m, 0xdc, 0, 0);
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0x7b);
}

TEST(machine_sg1000_dd_reads_four_p2_bits_with_stock_upper_lines)
{
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x8000);
    static const uint32_t masks[] = {SMS_BUTTON_LEFT, SMS_BUTTON_RIGHT, SMS_BUTTON_1, SMS_BUTTON_2};
    CHECK_EQ(sms_in(&m, 0xdd, 0), 0xff);
    for (unsigned bit = 0; bit < sizeof masks / sizeof masks[0]; ++bit) {
        m.buttons = SMS_BUTTON_RIGHT | (masks[bit] << 8);
        CHECK_EQ(sms_in(&m, 0xdc, 0), 0xf7);
        CHECK_EQ(sms_in(&m, 0xdd, 0), (uint8_t)(0xffu ^ (1u << bit)));
    }
    m.buttons = SMS_BUTTON_1 | ((SMS_BUTTON_1 | SMS_BUTTON_2) << 8);
    sms_out(&m, 0xdd, 0, 0);
    CHECK_EQ(sms_in(&m, 0xdd, 0), 0xf3);
    CHECK_EQ(sms_in(&m, 0xdc, 0), 0xef);
}

TEST(machine_sms_vdp_data_alias_wraps_and_writes_game_gear_cram_pairs)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0x81, 0xff, 0);
    sms_out(&m, 0xbf, 0x7f, 0);
    sms_out(&m, 0x80, 0x35, 0);
    sms_out(&m, 0xbe, 0xa6, 0);
    sms_out(&m, 0xbf, 0xff, 0);
    sms_out(&m, 0x81, 0x3f, 0);
    CHECK_EQ(sms_in(&m, 0x80, 0), 0x35);
    CHECK_EQ(sms_in(&m, 0xbe, 0), 0xa6);
    sms_out(&m, 0x81, 0x00, 0);
    sms_out(&m, 0xbf, 0x00, 0);
    CHECK_EQ(sms_in(&m, 0x80, 0), 0xa6);
    boot(SMS_SYSTEM_GG, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0x81, 0x0a, 0);
    sms_out(&m, 0xbf, 0xc0, 0);
    sms_out(&m, 0xbe, 0x34, 0);
    CHECK_EQ(m.vdp.cram[5], 0);
    sms_out(&m, 0x80, 0xf2, 0);
    CHECK_EQ(m.vdp.cram[5], 0x234);
}

TEST(machine_sg_vdp_data_alias_reads_wrap_and_abort_the_command)
{
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0x81, 0xff, 0);
    sms_out(&m, 0xbf, 0x7f, 0);
    sms_out(&m, 0x80, 0x35, 0);
    sms_out(&m, 0xbe, 0xa6, 0);
    sms_out(&m, 0xbf, 0xff, 0);
    sms_out(&m, 0x81, 0x3f, 0);
    CHECK_EQ(sms_in(&m, 0xbe, 0), 0x35);
    CHECK_EQ(sms_in(&m, 0x80, 0), 0xa6);
    sms_out(&m, 0xbf, 0x00, 0);
    sms_out(&m, 0x81, 0x00, 0);
    CHECK_EQ(sms_in(&m, 0xbe, 0), 0xa6);
    sms_out(&m, 0xbf, 0x03, 0);
    (void)sms_in(&m, 0xbe, 0);
    sms_out(&m, 0x81, 0x07, 0);
    sms_out(&m, 0xbf, 0x87, 0);
    CHECK_EQ(m.tms.background, 7);
}

TEST(machine_sg_vdp_data_alias_reads_the_last_write_before_fetching)
{
    boot(SMS_SYSTEM_SG, SMS_MAPPER_SEGA, 0x8000);
    sms_out(&m, 0x81, 0x00, 0);
    sms_out(&m, 0xbf, 0x40, 0);
    sms_out(&m, 0xbe, 0xa6, 0);
    CHECK_EQ(sms_in(&m, 0xbe, 0), 0xa6);
    CHECK_EQ(sms_in(&m, 0x80, 0), 0);
}

TEST(machine_vdp_control_aliases_share_the_irq_status_and_clear_the_pending_command)
{
    for (unsigned variant = 0; variant < 4; ++variant) {
        bool sg = (variant & 2u) != 0;
        uint8_t first = variant & 1u ? 0x81 : 0xbf;
        uint8_t second = variant & 1u ? 0xbf : 0x81;
        boot(sg ? SMS_SYSTEM_SG : SMS_SYSTEM_MS, SMS_MAPPER_SEGA, 0x8000);
        sms_out(&m, first, 0x00, 0);
        sms_out(&m, second, 0x40, 0);
        sms_out(&m, 0xbe, 0xd0, 0);
        sms_out(&m, second, 0x20, 0);
        sms_out(&m, first, 0x81, 0);
        uint64_t edge = sms_cycle_of(&m, sg ? 192u * SMS_TMS_LINE : 193u * SMS_VDP_LINE);
        CHECK(!sms_int_line(&m, edge - 1));
        CHECK(sms_int_line(&m, edge));
        sms_out(&m, second, 0x03, edge);
        CHECK_EQ(sms_in(&m, first, edge) & 0xe0, 0x80);
        CHECK(!sms_int_line(&m, edge));
        sms_out(&m, first, 0x07, edge);
        sms_out(&m, second, 0x87, edge);
        CHECK_EQ(sg ? m.tms.background : m.vdp.backdrop, 7);
        CHECK_EQ(sms_in(&m, second, edge) & 0xe0, 0);
    }
}

TEST(machine_bios_image_is_banked_and_unmapped_by_the_memory_control_port)
{
    boot(SMS_SYSTEM_MS, SMS_MAPPER_BIOS, 0x20000);
    CHECK_EQ(sms_read(&m, 0x4000, 0), bank_byte(1));
    sms_write(&m, 0xFFFF, 5, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(5));
    CHECK_EQ(sms_slot_bank(&m, 2), 5);
    sms_write(&m, 0xFFFD, 3, 0);
    CHECK_EQ(sms_read(&m, 0x0000, 0), bank_byte(0));
    CHECK_EQ(sms_read(&m, 0x0400, 0), bank_byte(3));
    sms_out(&m, 0x3E, 0x08, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), 0xFF);
    CHECK_EQ(sms_slot_bank(&m, 2), -1);
    sms_out(&m, 0x3E, 0x00, 0);
    CHECK_EQ(sms_read(&m, 0x8000, 0), bank_byte(5));
}

TEST(pal_sg_frame_period)
{
    sms_config cfg = {.system = SMS_SYSTEM_SG, .region = SMS_REGION_PAL, .mapper = SMS_MAPPER_SEGA};
    sms_free(&m);
    CHECK_EQ(sms_init(&m, &cfg, rom, 0x4000), 0);
    uint64_t first = m.frame_pos;
    sms_catch_up(&m, sms_cycle_of(&m, first));
    CHECK_EQ(m.frames, 1);
    CHECK_EQ(m.frame_pos - first, 313u * SMS_TMS_LINE);
    sms_free(&m);
}
