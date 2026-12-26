/**
 * @file machine_test.c
 * @brief The CPU bus: RAM and register mirrors, open bus, the 0x4015 read
 * that leaves it alone, the cartridge seeing every access, and the cycle
 * count and parity. Expected values come from the NESdev wiki's CPU memory
 * map and open bus pages and from ares's CPU::readBus.
 */
#include "machine.h"
#include "runner.h"

static rl_nes_machine m;

static void power(void) { rl_nes_machine_init(&m, RL_NES_NTSC); }

static uint8_t rd(uint16_t a) { return rl_nes_machine_read(&m, a); }
static void wr(uint16_t a, uint8_t v) { rl_nes_machine_write(&m, a, v); }

TEST(work_ram_mirrors_every_2_kib_up_to_0x1fff)
{
    power();
    wr(0x0000, 0x5a);
    wr(0x07ff, 0xa5);
    CHECK_EQ(rd(0x0800), 0x5a);
    CHECK_EQ(rd(0x1000), 0x5a);
    CHECK_EQ(rd(0x1800), 0x5a);
    CHECK_EQ(rd(0x0fff), 0xa5);
    CHECK_EQ(rd(0x1fff), 0xa5);
    wr(0x1234, 0x77);
    CHECK_EQ(rd(0x0234), 0x77);
}

TEST(work_ram_powers_on_as_0xff)
{
    power();
    CHECK_EQ(rl_nes_machine_peek(&m, 0x0123), 0xff);
}

TEST(ppu_registers_mirror_every_8_bytes_up_to_0x3fff)
{
    power();
    wr(0x200b, 5);
    wr(0x3ffc, 0x99);
    wr(0x2003, 5);
    CHECK_EQ(rd(0x2fe4), 0x99);
    wr(0x2d03, 6);
    wr(0x2004, 0x42);
    wr(0x2003, 6);
    CHECK_EQ(rd(0x3ffc), 0x42);
}

TEST(open_bus_holds_the_last_value_on_the_data_bus)
{
    power();
    wr(0x0010, 0xc3);
    CHECK_EQ(rd(0x0010), 0xc3);
    CHECK_EQ(rd(0x4018), 0xc3);
    CHECK_EQ(rd(0x401f), 0xc3);
    CHECK_EQ(rd(0x4000), 0xc3);
    CHECK_EQ(rd(0x6000), 0xc3);
    wr(0x4018, 0x11);
    CHECK_EQ(rd(0x4019), 0x11);
}

TEST(a_read_of_0x4015_does_not_update_open_bus)
{
    power();
    wr(0x0000, 0xab);
    CHECK_EQ(rd(0x0000), 0xab);
    uint8_t s = rd(0x4015);
    CHECK_EQ(s & 0x20, 0x20);
    CHECK_EQ(rd(0x4018), 0xab);
}

TEST(a_read_of_0x4015_takes_bit_5_from_open_bus)
{
    power();
    wr(0x0000, 0x00);
    CHECK_EQ(rd(0x0000), 0x00);
    CHECK_EQ(rd(0x4015) & 0x20, 0);
}

TEST(sound_registers_other_than_4015_read_as_open_bus)
{
    power();
    wr(0x0000, 0x3c);
    CHECK_EQ(rd(0x0000), 0x3c);
    CHECK_EQ(rd(0x4000), 0x3c);
    CHECK_EQ(rd(0x4014), 0x3c);
    CHECK_EQ(rd(0x4013), 0x3c);
}

TEST(each_access_spends_one_cycle_and_flips_the_parity)
{
    power();
    CHECK_EQ(m.cycle, 0u);
    CHECK_EQ(m.odd_cycle, 0);
    rd(0x0000);
    CHECK_EQ(m.cycle, 1u);
    CHECK_EQ(m.odd_cycle, 1);
    wr(0x0000, 1);
    CHECK_EQ(m.cycle, 2u);
    CHECK_EQ(m.odd_cycle, 0);
}

TEST(a_write_to_the_pulse_registers_reaches_the_sound_unit)
{
    power();
    wr(0x4015, 1);
    wr(0x4003, 0x08);
    CHECK(rd(0x4015) & 1);
}

TEST(a_write_to_the_ppu_reaches_the_ppu_at_the_access_cycle)
{
    power();
    wr(0x2000, 0x80);
    CHECK_EQ(m.ppu.nmi_enable, 1);
    CHECK_EQ(m.ppu.dots, rl_nes_ppu_dots_for(&m.ppu, m.cycle - 1));
}

typedef struct probe {
    rl_nes_cart cart;
    uint16_t last_read, last_write;
    uint8_t last_value, last_open;
    unsigned reads, writes, resets, powers;
} probe;

static uint8_t probe_read(rl_nes_cart *c, uint16_t a, uint8_t open)
{
    probe *p = (probe *)c;
    p->last_read = a;
    p->last_open = open;
    p->reads++;
    return a >= 0x4020 ? (uint8_t)(a ^ 0x5a) : open;
}

static void probe_write(rl_nes_cart *c, uint16_t a, uint8_t v)
{
    probe *p = (probe *)c;
    p->last_write = a;
    p->last_value = v;
    p->writes++;
}

static void probe_power(rl_nes_cart *c) { ((probe *)c)->powers++; }
static void probe_reset(rl_nes_cart *c) { ((probe *)c)->resets++; }

static const rl_nes_cart_ops probe_ops = {
    .name = "probe", .read_prg = probe_read, .write_prg = probe_write, .power = probe_power, .reset = probe_reset};

TEST(the_cartridge_sees_every_cpu_access_and_ram_wins_below_0x2000)
{
    static probe p;
    p = (probe){.cart = {.ops = &probe_ops}};
    power();
    rl_nes_machine_set_cart(&m, &p.cart);
    CHECK_EQ(p.powers, 1u);
    wr(0x0042, 0x99);
    CHECK_EQ(p.writes, 1u);
    CHECK_EQ(p.last_write, 0x0042);
    CHECK_EQ(p.last_value, 0x99);
    CHECK_EQ(rd(0x0042), 0x99);
    CHECK_EQ(p.last_read, 0x0042);
    CHECK_EQ(rd(0x8123), (uint8_t)(0x8123 ^ 0x5a));
    CHECK_EQ(rd(0x4020), (uint8_t)(0x4020 ^ 0x5a));
    CHECK_EQ(rd(0x4018), (uint8_t)(0x4020 ^ 0x5a));
    wr(0x4018, 0x07);
    CHECK_EQ(p.last_write, 0x4018);
}

TEST(a_cartridge_that_does_not_drive_the_bus_returns_open_bus)
{
    static probe p;
    p = (probe){.cart = {.ops = &probe_ops}};
    power();
    rl_nes_machine_set_cart(&m, &p.cart);
    wr(0x0000, 0x6e);
    CHECK_EQ(rd(0x0000), 0x6e);
    CHECK_EQ(rd(0x4019), 0x6e);
    CHECK_EQ(p.last_open, 0x6e);
}

TEST(reset_resets_the_board_and_keeps_ram_and_the_cycle_count)
{
    static probe p;
    p = (probe){.cart = {.ops = &probe_ops}};
    power();
    rl_nes_machine_set_cart(&m, &p.cart);
    wr(0x0000, 0x31);
    uint64_t cycle = m.cycle;
    rl_nes_machine_reset(&m);
    CHECK_EQ(p.resets, 1u);
    CHECK_EQ(m.cycle, cycle);
    CHECK_EQ(rl_nes_machine_peek(&m, 0x0000), 0x31);
}

TEST(no_cartridge_reads_open_bus_everywhere_above_0x401f)
{
    power();
    wr(0x0000, 0x21);
    CHECK_EQ(rd(0x0000), 0x21);
    CHECK_EQ(rd(0x8000), 0x21);
    CHECK_EQ(rd(0xfffc), 0x21);
}
