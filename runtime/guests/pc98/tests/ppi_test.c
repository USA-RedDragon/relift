/**
 * @file ppi_test.c
 * @brief The system i8255: DIP switches, port B configuration byte, port C
 * writes, bit set/reset, mode set and the buzzer bit.
 */
#include "ppi.h"
#include "runner.h"

static rl_pc98_ppi ppi;
static unsigned calls;
static uint8_t last_value, last_old;
static uint64_t last_ns;

static void on_c(void *u, uint8_t v, uint8_t old, uint64_t ns)
{
    (void)u;
    calls++;
    last_value = v;
    last_old = old;
    last_ns = ns;
}

static void fresh(bool eight)
{
    rl_pc98_ppi_bus bus = { NULL, on_c };
    calls = 0;
    rl_pc98_ppi_reset(&ppi, eight, 0xE3, &bus);
}

static uint8_t rd(uint16_t port, bool cdat)
{
    uint8_t v = 0xFF;
    rl_pc98_ppi_read(&ppi, port, cdat, &v);
    return v;
}

TEST(ppi_port_a_reads_the_profile_dip_switch)
{
    fresh(true);
    CHECK_EQ(rd(0x31, false), 0xE3);
}

TEST(ppi_system_byte_reflects_clock_lineage)
{
    fresh(true);
    CHECK_EQ(rd(0x42, false), 0xA0);
    fresh(false);
    CHECK_EQ(rd(0x42, false), 0x80);
}

TEST(ppi_v30_and_graphics_extension_bits)
{
    fresh(true);
    rl_pc98_ppi_set_v30(&ppi, true);
    CHECK_EQ(rd(0x42, false) & 0x02, 0x02);
    rl_pc98_ppi_set_v30(&ppi, false);
    CHECK_EQ(rd(0x42, false) & 0x02, 0);
    rl_pc98_ppi_set_graphics_ext(&ppi, true);
    CHECK_EQ(rd(0x42, false) & 0x08, 0);
    rl_pc98_ppi_set_graphics_ext(&ppi, false);
    CHECK_EQ(rd(0x42, false) & 0x08, 0x08);
}

TEST(ppi_port_b_status_carries_cdat_in_bit_0)
{
    fresh(true);
    CHECK_EQ(rd(0x33, false), 0xE8);
    CHECK_EQ(rd(0x33, true), 0xE9);
}

TEST(ppi_port_c_resets_with_the_buzzer_stopped)
{
    fresh(true);
    CHECK_EQ(rd(0x35, false), 0xF9);
    CHECK(!rl_pc98_ppi_buzzer_on(&ppi));
}

TEST(ppi_port_c_write_reports_old_and_new)
{
    fresh(true);
    CHECK(rl_pc98_ppi_write(&ppi, 0x35, 0x00, 77));
    CHECK_EQ(calls, 1);
    CHECK_EQ(last_value, 0x00);
    CHECK_EQ(last_old, 0xF9);
    CHECK_EQ(last_ns, 77);
    CHECK(rl_pc98_ppi_buzzer_on(&ppi));
}

TEST(ppi_bit_set_reset_touches_one_bit)
{
    fresh(true);
    rl_pc98_ppi_write(&ppi, 0x37, 0x06, 1);
    CHECK_EQ(rd(0x35, false), 0xF1);
    CHECK(rl_pc98_ppi_buzzer_on(&ppi));
    rl_pc98_ppi_write(&ppi, 0x37, 0x07, 2);
    CHECK_EQ(rd(0x35, false), 0xF9);
    rl_pc98_ppi_write(&ppi, 0x37, 0x0E, 3);
    CHECK_EQ(rd(0x35, false), 0x79);
    rl_pc98_ppi_write(&ppi, 0x37, 0x0F, 4);
    CHECK_EQ(rd(0x35, false), 0xF9);
}

TEST(ppi_mode_set_clears_port_c)
{
    fresh(true);
    rl_pc98_ppi_write(&ppi, 0x37, 0x98, 5);
    CHECK_EQ(rd(0x35, false), 0x00);
    CHECK(rl_pc98_ppi_buzzer_on(&ppi));
}

TEST(ppi_unknown_ports_are_not_claimed)
{
    fresh(true);
    uint8_t v;
    CHECK(!rl_pc98_ppi_read(&ppi, 0x30, false, &v));
    CHECK(!rl_pc98_ppi_write(&ppi, 0x31, 1, 0));
}
