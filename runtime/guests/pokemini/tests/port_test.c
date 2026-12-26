/**
 * @file port_test.c
 * @brief The Pokémon Mini keys, shock sensor, battery sensor, I/O port
 * (infrared and rumble pins), the unknown registers, the cartridge
 * interrupts and the 24LC64-class EEPROM driven over the port's two-wire
 * bus as a program drives it: byte and page writes, page wrap, the write
 * cycle with acknowledge polling, random, current-address and sequential
 * reads with the array's wrap, NACKs, and PokeMini's rules.
 */
#include "pokemini.h"
#include "runner.h"

#include <string.h>

static pokemini m;
static uint8_t mem[POKEMINI_MEM_SIZE];
static uint64_t clk;

static void boot(uint8_t eeprom_rules)
{
    CHECK_EQ(pokemini_init(&m, mem, NULL, 0), 0);
    pm_port_reset(&m.port, 0x00, 0x00, 0x00, eeprom_rules);
    clk = 100;
}

static uint8_t scl = 1, sda = 1;

static void lines(void)
{
    clk += 16;
    pokemini_io_write(&m, 0x61, (uint8_t)(scl << 3 | sda << 2), clk);
}

static void drive(uint8_t out)
{
    clk += 16;
    pokemini_io_write(&m, 0x60, (uint8_t)(0x08u | out << 2), clk);
}

static int read_sda(void)
{
    clk += 16;
    return (pokemini_io_read(&m, 0x61, clk) & PM_PORT_SDA) != 0;
}

static void bus_init(void)
{
    scl = 1;
    sda = 1;
    lines();
    drive(1);
}

static void start(void)
{
    drive(1);
    sda = 1;
    lines();
    scl = 1;
    lines();
    sda = 0;
    lines();
    scl = 0;
    lines();
}

static void stop(void)
{
    drive(1);
    scl = 0;
    lines();
    sda = 0;
    lines();
    scl = 1;
    lines();
    sda = 1;
    lines();
}

static void bit(int b)
{
    sda = (uint8_t)(b != 0);
    lines();
    scl = 1;
    lines();
    scl = 0;
    lines();
}

static int send(uint8_t byte)
{
    drive(1);
    for (int i = 7; i >= 0; i--)
        bit((byte >> i) & 1);
    drive(0);
    scl = 1;
    lines();
    int ack = !read_sda();
    scl = 0;
    lines();
    drive(1);
    return ack;
}

static uint8_t recv(int ack)
{
    uint8_t v = 0;
    drive(0);
    for (int i = 0; i < 8; i++) {
        scl = 1;
        lines();
        v = (uint8_t)(v << 1 | read_sda());
        scl = 0;
        lines();
    }
    drive(1);
    bit(!ack);
    return v;
}

static int write_bytes(uint16_t addr, const uint8_t *data, unsigned n)
{
    int ok = 1;
    start();
    ok &= send(0xA0);
    ok &= send((uint8_t)(addr >> 8));
    ok &= send((uint8_t)addr);
    for (unsigned i = 0; i < n; i++)
        ok &= send(data[i]);
    stop();
    return ok;
}

static void read_bytes(uint16_t addr, uint8_t *out, unsigned n)
{
    start();
    CHECK(send(0xA0));
    CHECK(send((uint8_t)(addr >> 8)));
    CHECK(send((uint8_t)addr));
    start();
    CHECK(send(0xA1));
    for (unsigned i = 0; i < n; i++)
        out[i] = recv(i + 1u < n);
    stop();
}

static void wait_cycle(void) { clk += PM_EEPROM_TWC; }

TEST(port_keys_active_low_and_irqs)
{
    boot(0);
    CHECK_EQ(pokemini_io_class(0x52), POKEMINI_IO_INPUT);
    CHECK_EQ(pokemini_io_read(&m, 0x52, 1), 0xFF);
    pokemini_io_write(&m, 0x52, 0x00, 2);
    CHECK_EQ(pokemini_io_read(&m, 0x52, 3), 0xFF);
    pokemini_keys(&m, PM_KEY_A | PM_KEY_POWER, 10);
    CHECK_EQ(pokemini_io_read(&m, 0x52, 11), 0x7E);
    CHECK(pm_irq_active(&m.irq, 0x1C));
    CHECK(pm_irq_active(&m.irq, 0x15));
    CHECK(!pm_irq_active(&m.irq, 0x1B));
    pokemini_io_write(&m, 0x29, 0xFF, 12);
    pokemini_keys(&m, PM_KEY_A, 13);
    CHECK_EQ(pm_irq_read(&m.irq, 0x29), 0);
    pokemini_keys(&m, PM_KEY_A | PM_KEY_RIGHT | PM_KEY_B, 14);
    CHECK_EQ(pm_irq_read(&m.irq, 0x29), 0x42);
    CHECK_EQ(pm_input_key_irq(PM_KEY_UP), 0x19);
    CHECK_EQ(pm_input_key_irq(PM_KEY_C), 0x1A);
    CHECK_EQ(m.input.presses, 4u);
}

TEST(port_key_interrupt_taken)
{
    boot(0);
    pokemini_io_write(&m, 0x21, 0x0C, 1);
    pokemini_io_write(&m, 0x25, 0x10, 1);
    uint8_t irq = 0;
    pokemini_keys(&m, PM_KEY_UP, 5);
    CHECK_EQ(pm_irq_pending(&m.irq, &irq), 0);
    pokemini_keys(&m, PM_KEY_UP | PM_KEY_DOWN, 6);
    CHECK_EQ(pm_irq_pending(&m.irq, &irq), 3);
    CHECK_EQ(irq, 0x18);
}

TEST(port_shock_and_battery)
{
    boot(0);
    pokemini_shock(&m, 1, 5);
    CHECK(pm_irq_active(&m.irq, 0x10));
    pokemini_io_write(&m, 0x2A, 0x40, 6);
    pokemini_shock(&m, 1, 7);
    CHECK(!pm_irq_active(&m.irq, 0x10));
    pokemini_shock(&m, 0, 8);
    CHECK(!pm_irq_active(&m.irq, 0x10));
    pokemini_shock(&m, 1, 9);
    CHECK(pm_irq_active(&m.irq, 0x10));
    CHECK_EQ(m.input.shocks, 2u);
    CHECK_EQ(pokemini_io_read(&m, 0x10, 10), 0x08);
    pokemini_io_write(&m, 0x10, 0xFF, 11);
    CHECK_EQ(pokemini_io_read(&m, 0x10, 12), 0x1F);
    pokemini_battery(&m, 1);
    CHECK_EQ(pokemini_io_read(&m, 0x10, 13), 0x3F);
    pokemini_io_write(&m, 0x10, 0x00, 14);
    CHECK_EQ(pokemini_io_read(&m, 0x10, 15), 0x20);
    pokemini_battery(&m, 0);
    CHECK_EQ(pokemini_io_read(&m, 0x10, 16), 0x00);
}

static int tx_level[8];
static uint64_t tx_when[8];
static unsigned tx_n;

static void on_tx(void *opaque, int level, uint64_t when)
{
    (void)opaque;
    if (tx_n < 8u) {
        tx_level[tx_n] = level;
        tx_when[tx_n] = when;
    }
    tx_n++;
}

TEST(port_direction_data_ir_and_rumble)
{
    boot(0);
    CHECK_EQ(pokemini_io_class(0x61), POKEMINI_IO_PORT);
    pokemini_io_write(&m, 0x60, 0xF3, 1);
    pokemini_io_write(&m, 0x61, 0xFF, 1);
    CHECK_EQ(pokemini_io_read(&m, 0x60, 2), 0xF3);
    CHECK_EQ(pokemini_io_read(&m, 0x61, 2), 0xF7);
    pokemini_io_write(&m, 0x60, 0x00, 3);
    CHECK_EQ(pokemini_io_read(&m, 0x61, 4), 0x04);
    pokemini_io_write(&m, 0x62, 0xFF, 5);
    CHECK_EQ(pokemini_io_read(&m, 0x62, 6), 0xF0);

    tx_n = 0;
    pokemini_ir_tx_hook(&m, on_tx, NULL);
    pokemini_io_write(&m, 0x61, 0x02, 10);
    CHECK_EQ(tx_n, 0u);
    pokemini_io_write(&m, 0x60, 0x02, 20);
    pokemini_io_write(&m, 0x61, 0x00, 30);
    pokemini_io_write(&m, 0x61, 0x02, 40);
    CHECK_EQ(tx_n, 3u);
    CHECK_EQ(tx_level[0], 1);
    CHECK_EQ(tx_when[0], 20u);
    CHECK_EQ(tx_level[1], 0);
    CHECK_EQ(tx_when[2], 40u);

    CHECK(!pokemini_rumble(&m));
    pokemini_io_write(&m, 0x61, 0x10, 50);
    CHECK(!pokemini_rumble(&m));
    pokemini_io_write(&m, 0x60, 0x10, 60);
    CHECK(pokemini_rumble(&m));
    CHECK_EQ(m.port.rumble_since, 60u);
    pokemini_io_write(&m, 0x61, 0x00, 70);
    CHECK(!pokemini_rumble(&m));
    CHECK_EQ(m.port.rumble_changes, 4u);

    pokemini_io_write(&m, 0x60, 0x00, 80);
    pokemini_ir_rx(&m, 1, 90);
    CHECK(pm_irq_active(&m.irq, 0x0F));
    CHECK_EQ(pokemini_io_read(&m, 0x61, 91) & 1u, 1u);
    pokemini_io_write(&m, 0x2A, 0x80, 92);
    pokemini_io_write(&m, 0x60, 0x20, 93);
    pokemini_io_write(&m, 0x61, 0x20, 94);
    CHECK_EQ(pokemini_io_read(&m, 0x61, 95) & 1u, 0u);
    pokemini_ir_rx(&m, 0, 96);
    pokemini_ir_rx(&m, 1, 97);
    CHECK(!pm_irq_active(&m.irq, 0x0F));
    pokemini_io_write(&m, 0x61, 0x00, 98);
    CHECK(pm_irq_active(&m.irq, 0x0F));
}

TEST(port_unknown_registers_and_fallthrough)
{
    static const uint8_t regs[] = {0x44, 0x45, 0x46, 0x47, 0x50, 0x51, 0x53, 0x54, 0x55};
    static const uint8_t keep[] = {0xF7, 0x0F, 0xFF, 0x0F, 0xFF, 0x03, 0x00, 0x77, 0x07};
    boot(0);
    for (unsigned i = 0; i < sizeof regs; i++) {
        CHECK_EQ(pokemini_io_class(regs[i]), POKEMINI_IO_UNKNOWN);
        pokemini_io_write(&m, regs[i], 0xFF, 1);
        CHECK_EQ(pokemini_io_read(&m, regs[i], 2), keep[i]);
        CHECK_EQ(m.unhandled[regs[i]], 0u);
    }
    pokemini_io_write(&m, 0x60, 0x32, 3);
    pokemini_io_write(&m, 0x53, 0x5A, 4);
    CHECK_EQ(pokemini_io_read(&m, 0x60, 5), 0x32);
    m.rules = POKEMINI_PM_FALLTHROUGH;
    pokemini_io_write(&m, 0x53, 0x5A, 6);
    CHECK_EQ(pokemini_io_read(&m, 0x53, 7), 0x00);
    CHECK_EQ(pokemini_io_read(&m, 0x54, 7), 0x52);
    CHECK_EQ(pokemini_io_read(&m, 0x55, 7), 0x02);
    CHECK_EQ(pokemini_io_read(&m, 0x60, 7), 0x5A);
    pokemini_io_write(&m, 0x44, 0x00, 8);
    CHECK_EQ(pokemini_io_read(&m, 0x60, 9), 0x5A);
}

TEST(port_cartridge_interrupts)
{
    boot(0);
    CHECK_EQ(pokemini_io_read(&m, 0x01, 1) & POKEMINI_SYS_CART_IRQ, POKEMINI_SYS_CART_IRQ);
    pokemini_io_write(&m, 0x01, 0x00, 1);
    pokemini_cart_irq(&m, POKEMINI_IRQ_CART, 1);
    CHECK(!pm_irq_active(&m.irq, 0x14));
    pokemini_io_write(&m, 0x01, POKEMINI_SYS_CART_IRQ, 2);
    pokemini_cart_irq(&m, POKEMINI_IRQ_CART, 3);
    CHECK(pm_irq_active(&m.irq, 0x14));
    pokemini_cart_irq(&m, POKEMINI_IRQ_CART_EJECT, 4);
    CHECK(pm_irq_active(&m.irq, 0x13));
    CHECK_EQ(pokemini_io_read(&m, 0x53, 5), 0x40);
}

TEST(port_eeprom_byte_write_ack_polling_and_read)
{
    boot(0);
    bus_init();
    uint8_t v = 0x5A, got[4];
    CHECK(write_bytes(0x0123, &v, 1));
    CHECK(pm_eeprom_busy(&m.port.eeprom, clk));
    CHECK_EQ(m.port.eeprom.cycles, 1u);
    CHECK_EQ(pokemini_eeprom(&m)[0x0123], 0x5A);
    start();
    CHECK(!send(0xA0));
    stop();
    CHECK_EQ(m.port.eeprom.refused, 1u);
    wait_cycle();
    start();
    CHECK(send(0xA0));
    stop();
    read_bytes(0x0122, got, 4);
    CHECK_EQ(got[0], 0xFF);
    CHECK_EQ(got[1], 0x5A);
    CHECK_EQ(got[2], 0xFF);
    CHECK_EQ(m.port.eeprom.addr, 0x0126);
}

TEST(port_eeprom_page_write_wraps_in_page)
{
    uint8_t data[40], got[64];
    for (unsigned i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i * 7u + 1u);
    boot(0);
    bus_init();
    CHECK(write_bytes(0x005C, data, sizeof data));
    wait_cycle();
    read_bytes(0x0040, got, 64);
    for (unsigned i = 0; i < 32; i++) {
        unsigned n = (i + 32u - 0x1Cu) % 32u;
        unsigned last = n + 32u < sizeof data ? n + 32u : n;
        CHECK_EQ(got[i], data[last]);
    }
    for (unsigned i = 32; i < 64; i++)
        CHECK_EQ(got[i], 0xFF);
}

TEST(port_eeprom_sequential_read_wraps_array)
{
    uint8_t a[2] = {0x11, 0x22}, b[2] = {0x33, 0x44}, got[4], next;
    boot(0);
    bus_init();
    CHECK(write_bytes(0x1FFE, a, 2));
    wait_cycle();
    CHECK(write_bytes(0x0000, b, 2));
    wait_cycle();
    read_bytes(0x1FFE, got, 4);
    CHECK_EQ(got[0], 0x11);
    CHECK_EQ(got[1], 0x22);
    CHECK_EQ(got[2], 0x33);
    CHECK_EQ(got[3], 0x44);
    start();
    CHECK(send(0xA1));
    next = recv(0);
    stop();
    CHECK_EQ(next, 0xFF);
    CHECK_EQ(m.port.eeprom.addr, 0x0003);
}

TEST(port_eeprom_nacks_and_abandoned_writes)
{
    uint8_t v = 0x77, got = 0;
    boot(0);
    bus_init();
    start();
    CHECK(!send(0xA2));
    CHECK(!send(0x01));
    stop();
    start();
    CHECK(!send(0x50));
    stop();
    start();
    CHECK(send(0xA0));
    CHECK(send(0x01));
    CHECK(send(0x00));
    CHECK(send(v));
    drive(1);
    bit(1);
    bit(0);
    stop();
    CHECK_EQ(m.port.eeprom.cycles, 0u);
    CHECK_EQ(pokemini_eeprom(&m)[0x0100], 0xFF);
    start();
    CHECK(send(0xA0));
    CHECK(send(0x01));
    CHECK(send(0x00));
    CHECK(send(v));
    start();
    stop();
    CHECK_EQ(m.port.eeprom.cycles, 0u);
    read_bytes(0x0100, &got, 1);
    CHECK_EQ(got, 0xFF);
    CHECK_EQ(m.port.eeprom.state, PM_EEPROM_STANDBY);
}

TEST(port_eeprom_pokemini_rules)
{
    uint8_t data[40], got[8];
    for (unsigned i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(0x80u + i);
    boot(PM_EEPROM_PM_ALL);
    bus_init();
    CHECK(write_bytes(0x005C, data, sizeof data));
    CHECK_EQ(pokemini_eeprom(&m)[0x0083], 0xA7);
    CHECK_EQ(pokemini_eeprom(&m)[0x005C], 0x80);
    CHECK(!pm_eeprom_busy(&m.port.eeprom, clk));
    start();
    CHECK(send(0x50));
    CHECK(send(0xA1));
    got[0] = recv(0);
    got[1] = recv(0);
    stop();
    CHECK_EQ(got[0], 0xFF);
    CHECK_EQ(got[1], 0xFF);
    pm_eeprom_load(&m.port.eeprom, data, 8);
    read_bytes(0x0000, got, 8);
    CHECK(memcmp(got, data, 8) == 0);
}
