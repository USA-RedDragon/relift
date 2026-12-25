/**
 * @file machine_test.c
 * @brief The Pokémon Mini machine on synthetic register sequences: the
 * memory map and power-on registers, open bus, the interrupt controller's
 * registers and priority rule, the S1C88 hooks, the general purpose timers
 * in 8- and 16-bit modes from both oscillators, timer 3's pivot, the 256 Hz
 * timer and the second counter, and lazy running against one clock at a
 * time.
 */
#include "pokemini.h"
#include "runner.h"

#include <string.h>

static pokemini m;
static uint8_t mem[POKEMINI_MEM_SIZE];
static uint8_t rom[0x3000];

enum { LOG = 64 };
static struct {
    uint8_t irq;
    uint64_t when;
} raised[LOG];
static unsigned nraised;

static void log_irq(void *opaque, uint8_t irq, uint64_t when)
{
    pokemini *mm = opaque;
    if (nraised < LOG) {
        raised[nraised].irq = irq;
        raised[nraised].when = when;
    }
    nraised++;
    pm_irq_raise(&mm->irq, irq);
}

static void boot(void)
{
    for (size_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u);
    CHECK_EQ(pokemini_init(&m, mem, rom, sizeof rom), 0);
    m.timers.irq = log_irq;
    nraised = 0;
}

static uint64_t first(uint8_t irq, unsigned from)
{
    for (unsigned i = from; i < nraised && i < LOG; i++)
        if (raised[i].irq == irq)
            return raised[i].when;
    return PM_NEVER;
}

TEST(memory_map_and_power_on_registers)
{
    boot();
    CHECK_EQ(mem[0x0000], 0xFF);
    CHECK_EQ(mem[0x0FFF], 0xFF);
    CHECK_EQ(mem[0x2100], rom[0x2100]);
    CHECK_EQ(mem[0x2FFF], rom[0x2FFF]);
    CHECK_EQ(mem[0x3000], 0xFF);
    CHECK_EQ(mem[0x4000], rom[0x0000]);
    CHECK_EQ(mem[0x6100], rom[0x2100]);
    CHECK_EQ(pokemini_io_read(&m, 0x00, 0), 0x7F);
    CHECK_EQ(pokemini_io_read(&m, 0x01, 0), 0x20);
    CHECK_EQ(pokemini_io_read(&m, 0x02, 0), 0x5C);
    CHECK_EQ(pokemini_io_read(&m, 0x08, 0), 0x01);
    CHECK_EQ(pokemini_io_read(&m, 0x21, 0), 0x30);
    CHECK_EQ(pokemini_io_read(&m, 0x22, 0), 0x02);
    CHECK_EQ(pokemini_io_read(&m, 0x24, 0), 0x02);
    CHECK_EQ(pokemini_io_read(&m, 0x32, 0), 0xFF);
    CHECK_EQ(pokemini_io_read(&m, 0x4B, 0), 0xFF);
    CHECK_EQ(pokemini_io_read(&m, 0x52, 0), 0xFF);
    CHECK_EQ(pokemini_init(&m, mem, rom, POKEMINI_MEM_SIZE + 1u), -1);
}

TEST(open_bus_and_later_registers)
{
    boot();
    m.open_bus = 0x5A;
    CHECK_EQ(pokemini_io_class(0x03), POKEMINI_IO_OPEN);
    CHECK_EQ(pokemini_io_read(&m, 0x03, 1), 0x5A);
    CHECK_EQ(pokemini_io_read(&m, 0x1E, 1), 0x5A);
    CHECK_EQ(pokemini_io_read(&m, 0x90, 1), 0x5A);
    CHECK_EQ(pokemini_io_class(0x80), POKEMINI_IO_LATER);
    pokemini_io_write(&m, 0x80, 0x0A, 2);
    CHECK_EQ(pokemini_io_read(&m, 0x80, 3), 0x0A);
    CHECK_EQ(m.unhandled[0x80], 2u);
    pokemini_io_write(&m, 0x03, 0x77, 4);
    CHECK_EQ(pokemini_io_read(&m, 0x03, 5), 0x5A);
}

TEST(irq_register_masks_and_clear_by_writing_one)
{
    boot();
    pokemini_io_write(&m, 0x22, 0xFF, 0);
    pokemini_io_write(&m, 0x24, 0xFF, 0);
    pokemini_io_write(&m, 0x26, 0xFF, 0);
    CHECK_EQ(pokemini_io_read(&m, 0x22, 0), 0x03);
    CHECK_EQ(pokemini_io_read(&m, 0x24, 0), 0x3F);
    CHECK_EQ(pokemini_io_read(&m, 0x26, 0), 0xF7);
    for (uint8_t n = PM_IRQ_FIRST; n <= PM_IRQ_LAST; n++)
        pm_irq_raise(&m.irq, n);
    CHECK_EQ(pokemini_io_read(&m, 0x27, 0), 0xFF);
    CHECK_EQ(pokemini_io_read(&m, 0x28, 0), 0x3F);
    CHECK_EQ(pokemini_io_read(&m, 0x29, 0), 0xFF);
    CHECK_EQ(pokemini_io_read(&m, 0x2A, 0), 0xF7);
    pokemini_io_write(&m, 0x27, 0x81, 0);
    CHECK_EQ(pokemini_io_read(&m, 0x27, 0), 0x7E);
    CHECK(!pm_irq_active(&m.irq, 0x03));
    CHECK(!pm_irq_active(&m.irq, 0x0A));
    CHECK(pm_irq_active(&m.irq, 0x04));
}

TEST(priority_level_first_then_source_number)
{
    boot();
    pokemini_io_write(&m, 0x20, 0x1B, 0);
    pokemini_io_write(&m, 0x23, 0xFF, 0);
    pm_irq_raise(&m.irq, 0x04);
    pm_irq_raise(&m.irq, 0x05);
    pm_irq_raise(&m.irq, 0x0A);
    uint8_t n = 0;
    CHECK_EQ(pm_irq_pending(&m.irq, &n), 3);
    CHECK_EQ(n, 0x0A);
    pokemini_io_write(&m, 0x27, 0x01, 0);
    CHECK_EQ(pm_irq_pending(&m.irq, &n), 1);
    CHECK_EQ(n, 0x05);
    pokemini_io_write(&m, 0x20, 0x50, 0);
    CHECK_EQ(pm_irq_pending(&m.irq, &n), 1);
    CHECK_EQ(n, 0x04);
    pokemini_io_write(&m, 0x20, 0x00, 0);
    CHECK_EQ(pm_irq_pending(&m.irq, &n), 0);
    CHECK_EQ(n, 0);
    pokemini_io_write(&m, 0x20, 0xFF, 0);
    pokemini_io_write(&m, 0x23, 0x00, 0);
    CHECK_EQ(pm_irq_pending(&m.irq, &n), 0);
}

TEST(unknown_irq_bits_store_but_never_ask)
{
    boot();
    pokemini_io_write(&m, 0x21, 0xFF, 0);
    pokemini_io_write(&m, 0x22, 0x03, 0);
    pokemini_io_write(&m, 0x26, 0x30, 0);
    pm_irq_raise(&m.irq, 0x11);
    pm_irq_raise(&m.irq, 0x12);
    CHECK_EQ(pokemini_io_read(&m, 0x2A, 0), 0x30);
    CHECK_EQ(pm_irq_pending(&m.irq, NULL), 0);
    pokemini_io_write(&m, 0x26, 0x01, 0);
    pm_irq_raise(&m.irq, 0x1F);
    uint8_t n = 0;
    CHECK_EQ(pm_irq_pending(&m.irq, &n), 3);
    CHECK_EQ(n, 0x1F);
}

TEST(s1c88_hooks_serve_registers_and_requests)
{
    boot();
    const rl_s1c88_bus *bus = pokemini_bus(&m);
    rl_s1c88_bus_write(bus, POKEMINI_IO_BASE + 0x20, 0x80, 0);
    CHECK_EQ(rl_s1c88_bus_read(bus, POKEMINI_IO_BASE + 0x20, 0), 0x80);
    rl_s1c88_bus_write(bus, POKEMINI_IO_BASE + 0x23, 0x80, 0);
    const rl_s1c88_ints *ints = pokemini_ints(&m);
    uint8_t entry = 0;
    CHECK_EQ(ints->pending(ints->opaque, &entry), 0);
    pokemini_raise(&m, 0x03, 10);
    CHECK_EQ(ints->pending(ints->opaque, &entry), 2);
    CHECK_EQ(entry, 0x03);
}

static void timer8(uint8_t base, uint8_t scale, uint8_t osc, uint8_t pre_l, uint8_t pre_h, uint64_t now)
{
    uint8_t sreg = base == 0x30 ? 0x18 : base == 0x38 ? 0x1A : 0x1C;
    pokemini_io_write(&m, 0x19, (uint8_t)(0x30u | (base == 0x30 ? osc : 0u)), now);
    if (base != 0x30)
        pokemini_io_write(&m, (uint8_t)(sreg + 1u), osc, now);
    pokemini_io_write(&m, sreg, scale, now);
    pokemini_io_write(&m, (uint8_t)(base + 2u), pre_l, now);
    pokemini_io_write(&m, (uint8_t)(base + 3u), pre_h, now);
    pokemini_io_write(&m, base, 0x06, now);
    pokemini_io_write(&m, (uint8_t)(base + 1u), 0x06, now);
}

TEST(timer_8bit_period_is_preset_plus_one_prescaled_ticks)
{
    boot();
    timer8(0x30, 0x98, 0, 3, 1, 100);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 100), 3);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 101), 3);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 102), 2);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 103), 2);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 104), 1);
    pokemini_catch_up(&m, 100u + 8u * 2u * 3u);
    CHECK_EQ(first(0x08, 0), 100u + 8u);
    CHECK_EQ(first(0x07, 0), 100u + 16u);
    CHECK_EQ(pokemini_io_read(&m, 0x27, 160), 0x0C);
    unsigned lows = 0;
    for (unsigned i = 0; i < nraised && i < LOG; i++)
        lows += raised[i].irq == 0x08;
    CHECK_EQ(lows, 7u);
}

TEST(timer_16bit_borrows_and_only_full_underflow_reloads)
{
    boot();
    pokemini_io_write(&m, 0x19, 0x30, 0);
    pokemini_io_write(&m, 0x1A, 0x08, 0);
    pokemini_io_write(&m, 0x3A, 0x01, 0);
    pokemini_io_write(&m, 0x3B, 0x01, 0);
    pokemini_io_write(&m, 0x38, 0x86, 0);
    CHECK_EQ(pokemini_io_read(&m, 0x38, 0), 0x84);
    CHECK_EQ(pokemini_io_read(&m, 0x39, 0), 0x00);
    CHECK_EQ(pokemini_io_read(&m, 0x3E, 3), 0x00);
    CHECK_EQ(pokemini_io_read(&m, 0x3F, 3), 0x01);
    CHECK_EQ(pokemini_io_read(&m, 0x3E, 5), 0xFF);
    CHECK_EQ(pokemini_io_read(&m, 0x3F, 5), 0x00);
    pokemini_catch_up(&m, 2u * 258u + 1u);
    CHECK_EQ(first(0x05, 0), 2u * 258u);
    CHECK_EQ(first(0x06, 0), PM_NEVER);
    CHECK_EQ(pokemini_io_read(&m, 0x3E, 2u * 258u), 0x01);
    CHECK_EQ(pokemini_io_read(&m, 0x3F, 2u * 258u), 0x01);
}

TEST(disabled_oscillator_or_scale_stops_a_timer)
{
    boot();
    timer8(0x30, 0x88, 0, 5, 5, 0);
    pokemini_io_write(&m, 0x19, 0x10, 0);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 1000), 5);
    pokemini_io_write(&m, 0x19, 0x30, 1000);
    pokemini_io_write(&m, 0x18, 0x00, 1000);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 2000), 5);
    CHECK_EQ(pokemini_io_read(&m, 0x37, 2000), 5);
    pokemini_io_write(&m, 0x30, 0x02, 2000);
    pokemini_io_write(&m, 0x18, 0x08, 2000);
    CHECK_EQ(pokemini_io_read(&m, 0x36, 3000), 5);
}

TEST(oscillator_2_counts_32768_hz)
{
    boot();
    timer8(0x30, 0x0F, 0x01, 1, 0, 0);
    pokemini_catch_up(&m, 200000u);
    uint64_t t0 = first(0x08, 0);
    CHECK_EQ(t0, 31250u);
    unsigned k = 0;
    while (k < nraised && raised[k].when != t0)
        k++;
    CHECK_EQ(first(0x08, k + 1u), 62500u);
}

TEST(timer3_pivot_16bit_and_8bit_high_byte)
{
    boot();
    pokemini_io_write(&m, 0x19, 0x30, 0);
    pokemini_io_write(&m, 0x1C, 0x08, 0);
    pokemini_io_write(&m, 0x4A, 0x10, 0);
    pokemini_io_write(&m, 0x4B, 0x00, 0);
    pokemini_io_write(&m, 0x4C, 0x0C, 0);
    pokemini_io_write(&m, 0x4D, 0x00, 0);
    pokemini_io_write(&m, 0x48, 0x86, 0);
    pokemini_catch_up(&m, 40);
    CHECK_EQ(first(0x0A, 0), 2u * 4u);
    CHECK_EQ(first(0x09, 0), 2u * 17u);
    boot();
    pokemini_io_write(&m, 0x19, 0x30, 0);
    pokemini_io_write(&m, 0x1C, 0x88, 0);
    pokemini_io_write(&m, 0x4A, 0x00, 0);
    pokemini_io_write(&m, 0x4B, 0x05, 0);
    pokemini_io_write(&m, 0x4C, 0x00, 0);
    pokemini_io_write(&m, 0x4D, 0x03, 0);
    pokemini_io_write(&m, 0x48, 0x02, 0);
    pokemini_io_write(&m, 0x49, 0x06, 0);
    pokemini_catch_up(&m, 20);
    CHECK_EQ(first(0x0A, 0), 2u * 2u);
    CHECK_EQ(first(0x09, 0), 2u * 6u);
}

TEST(timer_256hz_interrupts_and_reset)
{
    boot();
    pokemini_io_write(&m, 0x40, 0x03, 0);
    pokemini_catch_up(&m, 4000000u);
    CHECK_EQ(first(0x0B, 0), 8u * 15625u);
    CHECK_EQ(first(0x0C, 0), 32u * 15625u);
    CHECK_EQ(first(0x0D, 0), 128u * 15625u);
    CHECK_EQ(first(0x0E, 0), 4000000u);
    CHECK_EQ(pokemini_io_read(&m, 0x41, 4000000u + 15624u), 0);
    CHECK_EQ(pokemini_io_read(&m, 0x41, 4000000u + 15625u), 1);
    pokemini_io_write(&m, 0x40, 0x03, 4000000u + 20000u);
    CHECK_EQ(pokemini_io_read(&m, 0x41, 4000000u + 20000u + 15624u), 0);
    CHECK_EQ(pokemini_io_read(&m, 0x41, 4000000u + 20000u + 15625u), 1);
    pokemini_io_write(&m, 0x40, 0x00, 4100000u);
    CHECK_EQ(pokemini_io_read(&m, 0x41, 9000000u), pokemini_io_read(&m, 0x41, 4100000u));
}

TEST(second_counter_counts_and_resets)
{
    boot();
    CHECK_EQ(pokemini_io_read(&m, 0x09, 3999999u), 0);
    CHECK_EQ(pokemini_io_read(&m, 0x09, 4000000u), 1);
    pokemini_io_write(&m, 0x08, 0x03, 5000000u);
    CHECK_EQ(pokemini_io_read(&m, 0x09, 5000000u), 0);
    CHECK_EQ(pokemini_io_read(&m, 0x09, 8000000u), 1);
    pokemini_io_write(&m, 0x08, 0x00, 8000000u);
    CHECK_EQ(pokemini_io_read(&m, 0x09, 20000000u), 1);
    CHECK_EQ(pokemini_io_read(&m, 0x0A, 20000000u), 0);
    pokemini_io_write(&m, 0x09, 0x55, 20000000u);
    CHECK_EQ(pokemini_io_read(&m, 0x09, 20000000u), 1);
}

TEST(lazy_run_equals_one_clock_at_a_time)
{
    static pokemini a, b;
    static uint8_t mem_b[POKEMINI_MEM_SIZE];
    CHECK_EQ(pokemini_init(&a, mem, rom, sizeof rom), 0);
    CHECK_EQ(pokemini_init(&b, mem_b, rom, sizeof rom), 0);
    static const uint8_t setup[][2] = {
        {0x19, 0x33}, {0x18, 0x9B}, {0x32, 0x21}, {0x33, 0x07}, {0x30, 0x06}, {0x31, 0x06}, {0x1A, 0x0A},
        {0x3A, 0x80}, {0x3B, 0x01}, {0x38, 0x86}, {0x1C, 0xC9}, {0x1D, 0x02}, {0x4A, 0x40}, {0x4B, 0x09},
        {0x4C, 0x20}, {0x4D, 0x04}, {0x48, 0x06}, {0x49, 0x06}, {0x40, 0x03},
    };
    for (size_t i = 0; i < sizeof setup / sizeof setup[0]; i++) {
        pokemini_io_write(&a, setup[i][0], setup[i][1], 0);
        pokemini_io_write(&b, setup[i][0], setup[i][1], 0);
    }
    for (uint64_t t = 1; t <= 300000u; t++)
        pokemini_catch_up(&b, t);
    pokemini_catch_up(&a, 300000u);
    CHECK(!memcmp(a.irq.act, b.irq.act, sizeof a.irq.act));
    static const uint8_t regs[] = {0x36, 0x37, 0x3E, 0x3F, 0x4E, 0x4F, 0x41, 0x09};
    for (size_t i = 0; i < sizeof regs; i++)
        CHECK_EQ(pokemini_io_read(&a, regs[i], 300000u), pokemini_io_read(&b, regs[i], 300000u));
    CHECK(pokemini_next_event(&a) > 300000u);
}
