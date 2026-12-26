/**
 * @file ticalcce_asic_test.c
 * @brief The CE system ports, protection and device wiring. Expected values from WikiTI
 * 84PCE:Ports:Control, :0000, :0001, :0003, :0005, :0006, :000D, :001D, :0020, :0028, :003A, :003D.
 */
#include "runner.h"
#include "ticalcce_asic.h"

#include <stdlib.h>

static ticalcce_asic a;
static uint8_t *flash, *ram;
enum { PRIV = 0x50, USER = 0x300000 };

static void setup(ticalc_model model, bool serial)
{
    free(flash);
    free(ram);
    flash = calloc(TICALCCE_FLASH_SIZE, 1);
    ram = calloc(TICALCCE_RAM_SIZE, 1);
    ticalcce_asic_init(&a, model, serial, flash, ram);
    ticalcce_asic_out(&a, 0x1D, 0xFF, PRIV);
    ticalcce_asic_out(&a, 0x1E, 0xFF, PRIV);
    ticalcce_asic_out(&a, 0x1F, 0x0F, PRIV);
}

static uint32_t rd32(uint32_t addr)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; i++)
        v |= (uint32_t)ticalcce_asic_read(&a, addr + i, PRIV, NULL) << (8 * i);
    return v;
}

static void wr32(uint32_t addr, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        ticalcce_asic_write(&a, addr + i, (uint8_t)(v >> (8 * i)), PRIV, NULL);
}

TEST(ce_asic_control_port_defaults)
{
    setup(TICALC_84PCE, false);
    static const struct { uint8_t port, value; } d[] = {{0x00, 0x03}, {0x01, 0x03}, {0x05, 0x76}, {0x06, 0x03}, {0x07, 0xB7}, {0x08, 0x7F}, {0x09, 0x37}, {0x0A, 0xFD}, {0x0B, 0xF8}, {0x0C, 0x00}, {0x0D, 0xFF}, {0x0E, 0x0A}, {0x0F, 0x42}, {0x1C, 0x80}};
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++)
        CHECK_EQ(ticalcce_asic_in(&a, d[i].port, PRIV), d[i].value);
}

TEST(ce_asic_default_privileged_limit_and_protected_range)
{
    ticalcce_asic fresh;
    setup(TICALC_84PCE, false);
    ticalcce_asic_init(&fresh, TICALC_84PCE, false, flash, ram);
    CHECK_EQ(ticalcce_asic_in(&fresh, 0x1D, 0), 0xA7);
    CHECK(ticalcce_asic_privileged(&fresh, 0xA7));
    CHECK(!ticalcce_asic_privileged(&fresh, 0xA8));
    CHECK(ticalcce_asic_privileged(&fresh, 0xD1887C));
}

TEST(ce_asic_hardware_id_and_model)
{
    setup(TICALC_84PCE, false);
    CHECK_EQ(ticalcce_asic_in(&a, 0x03, PRIV), 0x00);
    setup(TICALC_83PCE, false);
    CHECK_EQ(ticalcce_asic_in(&a, 0x03, PRIV), 0x01);
    setup(TICALC_84PCE, true);
    CHECK_EQ(ticalcce_asic_in(&a, 0x03, PRIV), 0x10);
    CHECK(ticalc_is_ce(TICALC_83PCE));
    CHECK(!ticalc_is_ce(TICALC_84PSE));
}

TEST(ce_asic_cpu_speed_port)
{
    setup(TICALC_84PCE, false);
    static const uint32_t hz[4] = {6000000, 12000000, 24000000, 48000000};
    for (unsigned v = 0; v < 4; v++) {
        ticalcce_asic_out(&a, 0x01, (uint8_t)v, PRIV);
        CHECK_EQ(ticalcce_asic_cpu_hz(&a), hz[v]);
    }
    ticalcce_asic_out(&a, 0x01, 0xFF, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x01, PRIV), 0x13);
}

TEST(ce_asic_unlisted_ports_read_zero_and_mirror_every_0x100)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x0040, 0x55, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x0040, PRIV), 0);
    ticalcce_asic_out(&a, 0x010E, 0x33, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x000E, PRIV), 0x33);
}

TEST(ce_asic_port_0_bit_6_powers_off_and_bit_4_crashes)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x00, 0x43, PRIV);
    CHECK_EQ(ticalcce_asic_take_events(&a), TICALCCE_EVENT_POWER_OFF);
    ticalcce_asic_out(&a, 0x00, 0x13, PRIV);
    CHECK_EQ(ticalcce_asic_take_events(&a), TICALCCE_EVENT_RESET);
    CHECK_EQ(ticalcce_asic_in(&a, 0x00, PRIV), 0x03);
}

TEST(ce_asic_unprivileged_ports_read_zero_and_writes_raise_an_nmi)
{
    setup(TICALC_84PCE, false);
    CHECK_EQ(ticalcce_asic_in(&a, 0x1C, USER), 0);
    ticalcce_asic_out(&a, 0x0E, 0x77, USER);
    CHECK_EQ(ticalcce_asic_in(&a, 0x0E, PRIV), 0x0A);
    CHECK_EQ(ticalcce_asic_take_events(&a), TICALCCE_EVENT_NMI);
    CHECK_EQ(ticalcce_asic_in(&a, 0x3D, PRIV), 2);
    ticalcce_asic_out(&a, 0x3E, 2, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x3D, PRIV), 0);
}

TEST(ce_asic_protected_range_reads_zero_and_drops_writes_when_unprivileged)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x20, 0x00, PRIV);
    ticalcce_asic_out(&a, 0x21, 0x10, PRIV);
    ticalcce_asic_out(&a, 0x22, 0xD0, PRIV);
    ticalcce_asic_out(&a, 0x23, 0xFF, PRIV);
    ticalcce_asic_out(&a, 0x24, 0x10, PRIV);
    ticalcce_asic_out(&a, 0x25, 0xD0, PRIV);
    ticalcce_asic_write(&a, 0xD01050, 0x99, PRIV, NULL);
    CHECK_EQ(ticalcce_asic_read(&a, 0xD01050, PRIV, NULL), 0x99);
    CHECK_EQ(ticalcce_asic_read(&a, 0xD01050, USER, NULL), 0);
    ticalcce_asic_write(&a, 0xD01050, 0x11, USER, NULL);
    CHECK_EQ(ram[0x1050], 0x99);
    CHECK_EQ(ticalcce_asic_take_events(&a), TICALCCE_EVENT_NMI);
    ticalcce_asic_write(&a, 0xD02000, 0x11, USER, NULL);
    CHECK_EQ(ram[0x2000], 0x11);
    CHECK_EQ(ticalcce_asic_take_events(&a), 0);
}

TEST(ce_asic_empty_protected_range_when_lower_exceeds_upper)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x20, 0x00, PRIV);
    ticalcce_asic_out(&a, 0x21, 0x20, PRIV);
    ticalcce_asic_out(&a, 0x22, 0xD0, PRIV);
    ticalcce_asic_out(&a, 0x23, 0x00, PRIV);
    ticalcce_asic_out(&a, 0x24, 0x10, PRIV);
    ticalcce_asic_out(&a, 0x25, 0xD0, PRIV);
    ticalcce_asic_write(&a, 0xD01050, 0x42, USER, NULL);
    CHECK_EQ(ram[0x1050], 0x42);
}

TEST(ce_asic_stack_protector_write_raises_an_nmi_even_when_privileged)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x3A, 0x81, PRIV);
    ticalcce_asic_out(&a, 0x3B, 0x98, PRIV);
    ticalcce_asic_out(&a, 0x3C, 0xD1, PRIV);
    ticalcce_asic_write(&a, 0xD19881, 0x5A, PRIV, NULL);
    CHECK_EQ(ram[0x19881], 0x5A);
    CHECK_EQ(ticalcce_asic_take_events(&a), TICALCCE_EVENT_NMI);
    CHECK_EQ(ticalcce_asic_in(&a, 0x3D, PRIV) & 1, 1);
}

TEST(ce_asic_flash_unlock_needs_port_6_bit_2_and_the_sequence)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_flash_unlock_seen(&a);
    CHECK(!ticalcce_asic_flash_unlocked(&a));
    ticalcce_asic_out(&a, 0x06, 0x07, PRIV);
    ticalcce_asic_out(&a, 0x28, 0x04, PRIV);
    ticalcce_asic_flash_unlock_seen(&a);
    CHECK(ticalcce_asic_flash_unlocked(&a));
    CHECK_EQ(ticalcce_asic_in(&a, 0x06, PRIV) & 0x10, 0x10);
    CHECK_EQ(ticalcce_asic_in(&a, 0x28, PRIV) & 0x0C, 0x0C);
}

TEST(ce_asic_unprivileged_execution_and_interrupts_relock_the_flash)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x06, 0x07, PRIV);
    ticalcce_asic_out(&a, 0x28, 0x04, PRIV);
    ticalcce_asic_flash_unlock_seen(&a);
    ticalcce_asic_note_exec(&a, PRIV);
    CHECK(ticalcce_asic_flash_unlocked(&a));
    ticalcce_asic_note_exec(&a, USER);
    CHECK(!ticalcce_asic_flash_unlocked(&a));
    ticalcce_asic_flash_unlock_seen(&a);
    CHECK(ticalcce_asic_flash_unlocked(&a));
    ticalcce_asic_interrupt_taken(&a);
    CHECK(!ticalcce_asic_flash_unlocked(&a));
    CHECK_EQ(ticalcce_asic_in(&a, 0x06, PRIV) & 4, 0);
}

TEST(ce_asic_port_28_bit_3_clears_by_writing_zero_and_cannot_be_set_by_a_write)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x28, 0x0C, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x28, PRIV) & 8, 0);
    ticalcce_asic_out(&a, 0x06, 0x07, PRIV);
    ticalcce_asic_flash_unlock_seen(&a);
    CHECK_EQ(ticalcce_asic_in(&a, 0x28, PRIV) & 8, 8);
    ticalcce_asic_out(&a, 0x28, 0x04, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x28, PRIV) & 8, 0);
}

TEST(ce_asic_flash_programs_through_the_memory_map_once_unlocked)
{
    setup(TICALC_84PCE, false);
    memset(flash, 0xFF, TICALCCE_FLASH_SIZE);
    ticalcce_asic_write(&a, 0xAAA, 0xAA, PRIV, NULL);
    ticalcce_asic_write(&a, 0x555, 0x55, PRIV, NULL);
    ticalcce_asic_write(&a, 0xAAA, 0xA0, PRIV, NULL);
    ticalcce_asic_write(&a, 0x1234, 0x00, PRIV, NULL);
    CHECK_EQ(flash[0x1234], 0xFF);
    ticalcce_asic_out(&a, 0x06, 0x07, PRIV);
    ticalcce_asic_out(&a, 0x28, 0x04, PRIV);
    ticalcce_asic_flash_unlock_seen(&a);
    ticalcce_asic_write(&a, 0xAAA, 0xAA, PRIV, NULL);
    ticalcce_asic_write(&a, 0x555, 0x55, PRIV, NULL);
    ticalcce_asic_write(&a, 0xAAA, 0xA0, PRIV, NULL);
    ticalcce_asic_write(&a, 0x1234, 0x0F, PRIV, NULL);
    CHECK_EQ(flash[0x1234], 0x0F);
}

TEST(ce_asic_port_5_gates_the_spi_keypad_write_and_backlight_ranges)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x05, 0x00, PRIV);
    wr32(0xF60020, 0x55);
    CHECK_EQ(rd32(0xF60020), 0);
    ticalcce_asic_out(&a, 0x05, 0x10, PRIV);
    ticalcce_asic_out(&a, 0xB024, 0x80, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0xB024, PRIV), 0x80);
    CHECK_EQ(ticalcce_asic_read(&a, 0xF60024, PRIV, NULL), 0x80);
    ticalcce_asic_out(&a, 0x05, 0x00, PRIV);
    ticalcce_asic_out(&a, 0xA008, 0x07, PRIV);
    ticalcce_asic_out(&a, 0x05, 0x20, PRIV);
    ticalcce_asic_out(&a, 0xA00C, 0x05, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0xA00C, PRIV), 0x05);
    ticalcce_asic_out(&a, 0x05, 0x00, PRIV);
    ticalcce_asic_out(&a, 0xA00C, 0x01, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0xA00C, PRIV), 0x05);
    ticalcce_asic_out(&a, 0x05, 0x04, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0xD060, PRIV), 0x00);
    CHECK_EQ(ticalcce_asic_in(&a, 0xD062, PRIV), 0x01);
}

TEST(ce_asic_port_6_bit_1_gates_the_lcd_controller)
{
    setup(TICALC_84PCE, false);
    CHECK_EQ(rd32(0xE30FE0) & 0xFF, 0x11);
    ticalcce_asic_out(&a, 0x06, 0x01, PRIV);
    CHECK_EQ(rd32(0xE30FE0), 0);
    ticalcce_asic_out(&a, 0x06, 0x03, PRIV);
    CHECK_EQ(rd32(0xE30FE0) & 0xFF, 0x11);
}

TEST(ce_asic_lcd_power_off_resets_the_controller_and_blanks_the_frame)
{
    setup(TICALC_84PCE, false);
    wr32(0xE30010, 0xD40000);
    wr32(0xE30018, 0x92D);
    ram[0x40000] = 0x00;
    ram[0x40001] = 0xF8;
    uint16_t *f = malloc(76800 * sizeof *f);
    ticalcce_asic_frame(&a, f);
    CHECK_EQ(f[0], 0xF800);
    ticalcce_asic_out(&a, 0x0D, 0xFD, PRIV);
    ticalcce_asic_frame(&a, f);
    CHECK_EQ(f[0], 0);
    ticalcce_asic_out(&a, 0x0D, 0xFF, PRIV);
    CHECK_EQ(rd32(0xE30018), 0);
    free(f);
}

TEST(ce_asic_power_port_reads_back_status_in_the_high_nibble)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x0D, 0x05, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x0D, PRIV), 0x55);
}

TEST(ce_asic_sha_needs_port_6_bit_2_privilege_and_unlocked_flash)
{
    setup(TICALC_84PCE, false);
    wr32(0xE10010, 0x11223344);
    CHECK_EQ(rd32(0xE10010), 0);
    ticalcce_asic_out(&a, 0x06, 0x07, PRIV);
    wr32(0xE10010, 0x11223344);
    CHECK_EQ(rd32(0xE10010), 0x11223344);
    ticalcce_asic_write(&a, 0xE10010, 0x99, USER, NULL);
    CHECK_EQ(ticalcce_asic_read(&a, 0xE10010, USER, NULL), 0);
    ticalcce_asic_out(&a, 0x2000, 0x10, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x2060, PRIV), 0);
    ticalcce_asic_out(&a, 0x28, 0x04, PRIV);
    ticalcce_asic_flash_unlock_seen(&a);
    ticalcce_asic_out(&a, 0x2000, 0x10, PRIV);
    CHECK_EQ(ticalcce_asic_in(&a, 0x2060, PRIV), 0x67);
}

TEST(ce_asic_timer_interrupt_reaches_the_controller_line)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x5004, 0x02, PRIV);
    ticalcce_asic_out(&a, 0x7000, 4, PRIV);
    ticalcce_asic_out(&a, 0x7004, 4, PRIV);
    ticalcce_asic_out(&a, 0x7008, 0xFF, PRIV);
    ticalcce_asic_out(&a, 0x7009, 0xFF, PRIV);
    ticalcce_asic_out(&a, 0x700A, 0xFF, PRIV);
    ticalcce_asic_out(&a, 0x700B, 0xFF, PRIV);
    for (unsigned i = 0; i < 4; i++)
        ticalcce_asic_out(&a, 0x700C + i, 0xFF, PRIV);
    ticalcce_asic_out(&a, 0x7030, 0x05, PRIV);
    ticalcce_asic_advance(&a, 3);
    CHECK(!ticalcce_asic_irq_line(&a));
    ticalcce_asic_advance(&a, 1);
    CHECK(ticalcce_asic_irq_line(&a));
    ticalcce_asic_out(&a, 0x7034, 0x04, PRIV);
    ticalcce_asic_advance(&a, 0);
    CHECK(!ticalcce_asic_irq_line(&a));
}

TEST(ce_asic_on_key_sets_interrupt_source_0)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x5004, 0x01, PRIV);
    CHECK(!ticalcce_asic_irq_line(&a));
    ticalcce_asic_set_on(&a, true);
    CHECK(ticalcce_asic_irq_line(&a));
    ticalcce_asic_out(&a, 0x5008, 0x01, PRIV);
    CHECK(!ticalcce_asic_irq_line(&a));
    ticalcce_asic_set_on(&a, false);
    CHECK(!ticalcce_asic_irq_line(&a));
    ticalcce_asic_out(&a, 0x5010, 0x01, PRIV);
    CHECK(ticalcce_asic_irq_line(&a));
    ticalcce_asic_out(&a, 0x5008, 0x01, PRIV);
    CHECK(!ticalcce_asic_irq_line(&a));
    CHECK_EQ(ticalcce_asic_in(&a, 0x5001, PRIV) & 0x80, 0x80);
}

TEST(ce_asic_os_timer_pulses_source_4_at_the_port_0_rate)
{
    static const unsigned div[4] = {74, 154, 218, 314};
    for (unsigned r = 0; r < 4; r++) {
        setup(TICALC_84PCE, false);
        ticalcce_asic_out(&a, 0x00, (uint8_t)r, PRIV);
        ticalcce_asic_out(&a, 0x5004, 0x10, PRIV);
        uint64_t cycles = (uint64_t)div[r] * 48000000 / 32768;
        ticalcce_asic_advance(&a, cycles - 2);
        CHECK(!ticalcce_asic_irq_line(&a));
        ticalcce_asic_advance(&a, 4);
        CHECK(ticalcce_asic_irq_line(&a));
    }
}

TEST(ce_asic_keypad_scan_raises_the_keypad_interrupt)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x05, 0x76, PRIV);
    ticalcce_asic_set_key(&a, TICALCCE_KEY_ENTER, true);
    ticalcce_asic_out(&a, 0xA00C, 0x01, PRIV);
    ticalcce_asic_out(&a, 0xA000, 0x02, PRIV);
    ticalcce_asic_out(&a, 0x5004, 1u << 2, PRIV);
    ticalcce_asic_out(&a, 0x5005, 1u << 2, PRIV);
    ticalcce_asic_advance(&a, 400000);
    CHECK(ticalcce_asic_irq_line(&a));
    CHECK_EQ(ticalcce_asic_in(&a, 0xA01C, PRIV), 0x01);
}

TEST(ce_asic_watchdog_reset_and_flash_crash_become_events)
{
    setup(TICALC_84PCE, false);
    ticalcce_asic_out(&a, 0x6004, 5, PRIV);
    ticalcce_asic_out(&a, 0x6008, 0xB9, PRIV);
    ticalcce_asic_out(&a, 0x600C, 0x03, PRIV);
    ticalcce_asic_advance(&a, 6);
    CHECK_EQ(ticalcce_asic_take_events(&a), TICALCCE_EVENT_RESET);
    ticalcce_asic_out(&a, 0x1000, 0x00, PRIV);
    ticalcce_asic_advance(&a, 1);
    CHECK_EQ(ticalcce_asic_take_events(&a), TICALCCE_EVENT_RESET);
}

TEST(ce_asic_rtc_and_spi_ranges_answer)
{
    setup(TICALC_84PCE, false);
    CHECK_EQ(rd32(0xF3003C), 0x00010500);
    CHECK_EQ(rd32(0xF6003C), 0);
    ticalcce_asic_out(&a, 0x05, 0x76, PRIV);
    CHECK_EQ(rd32(0xF80060), 0x00012100);
    CHECK_EQ(rd32(0xF2003C), 0x00010801);
    CHECK_EQ(rd32(0xF1001C), 0x00010602);
    CHECK_EQ(rd32(0xF00050), 0x00010900);
    CHECK_EQ(rd32(0xE40000), 0);
    CHECK_EQ(rd32(0xFB0000), 0);
    CHECK_EQ(rd32(0xF90000), 0);
}

TEST(ce_asic_memory_access_reports_wait_states)
{
    setup(TICALC_84PCE, false);
    unsigned w;
    ticalcce_asic_read(&a, 0x1000, PRIV, &w);
    CHECK_EQ(w, 5);
    ticalcce_asic_read(&a, 0xD00000, PRIV, &w);
    CHECK_EQ(w, 3);
    ticalcce_asic_write(&a, 0xD00000, 1, PRIV, &w);
    CHECK_EQ(w, 1);
    ticalcce_asic_read(&a, 0xF00000, PRIV, &w);
    CHECK_EQ(w, 2);
    ticalcce_asic_read(&a, 0xE30000, PRIV, &w);
    CHECK_EQ(w, 2);
}
