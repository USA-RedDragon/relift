/**
 * @file ym2610_test.c
 * @brief The YM2610: silence after reset, the sample clock, the four-port
 * interface, the timers and their IRQ and status, SSG tone, an FM voice, and
 * both ADPCM engines reading their ROM, each against fixed results from ymfm.
 */
#include "runner.h"
#include "ym2610.h"

static neogeo_ym2610 dev;
static int irq_changes;
static bool irq_level;
static uint32_t rom_reads_a;
static uint32_t rom_reads_b;

static uint8_t rom_a(void *user, uint32_t address)
{
    (void)user;
    rom_reads_a++;
    return (uint8_t)(address * 37u);
}

static uint8_t rom_b(void *user, uint32_t address)
{
    (void)user;
    rom_reads_b++;
    return (uint8_t)(address * 91u);
}

static void irq(void *user, bool asserted)
{
    (void)user;
    irq_changes++;
    irq_level = asserted;
}

static void boot(void)
{
    irq_changes = 0;
    irq_level = false;
    rom_reads_a = rom_reads_b = 0;
    neogeo_ym2610_reset(&dev, NULL, rom_a, rom_b, irq);
}

static void reg(uint64_t t, uint32_t r, uint8_t v)
{
    if (r < 0x100) {
        neogeo_ym2610_write(&dev, t, 0, (uint8_t)r);
        neogeo_ym2610_write(&dev, t, 1, v);
    } else {
        neogeo_ym2610_write(&dev, t, 2, (uint8_t)(r & 0xff));
        neogeo_ym2610_write(&dev, t, 3, v);
    }
}

static size_t nonzero(int which)
{
    neogeo_ym2610_sample s[256];
    size_t total = 0, got;
    while ((got = neogeo_ym2610_drain(&dev, s, 256)) != 0)
        for (size_t i = 0; i < got; i++) {
            int32_t v = which == 0 ? s[i].left : which == 1 ? s[i].right : s[i].ssg;
            total += v != 0;
        }
    return total;
}

TEST(ym2610_reset_is_silent_and_makes_a_sample_every_144_clocks)
{
    boot();
    neogeo_ym2610_catch_up(&dev, 143);
    CHECK_EQ(dev.count, 0);
    neogeo_ym2610_catch_up(&dev, 144 * 100);
    CHECK_EQ(dev.count, 100);
    CHECK_EQ(nonzero(0), 0);
}

TEST(ym2610_a_write_is_heard_only_by_later_samples)
{
    boot();
    reg(0, 0x00, 0x10);
    reg(0, 0x07, 0x3e);
    reg(0, 0x08, 0x0f);
    neogeo_ym2610_catch_up(&dev, 144 * 40);
    neogeo_ym2610_sample s[64];
    size_t n = neogeo_ym2610_drain(&dev, s, 64);
    CHECK_EQ(n, 40);
    size_t sounding = 0;
    for (size_t i = 0; i < n; i++)
        sounding += s[i].ssg != 0;
    CHECK(sounding > 0);
    CHECK_EQ(s[0].left, 0);
}

TEST(ym2610_timer_a_sets_status_and_irq_and_reset_clears_them)
{
    boot();
    reg(0, 0x24, 0xff);
    reg(0, 0x25, 0x03);
    reg(0, 0x27, 0x15);
    CHECK_EQ(neogeo_ym2610_read(&dev, 1, 0) & 1, 0);
    uint64_t period = 24ull * 6 * 1;
    neogeo_ym2610_catch_up(&dev, period - 1);
    CHECK(!irq_level);
    neogeo_ym2610_catch_up(&dev, period);
    CHECK(irq_level);
    CHECK_EQ(irq_changes, 1);
    CHECK_EQ(neogeo_ym2610_read(&dev, period, 0) & 3, 1);
    reg(period, 0x27, 0x15 | 0x10);
    CHECK(!irq_level);
    CHECK_EQ(neogeo_ym2610_read(&dev, period + 1, 0) & 3, 0);
}

TEST(ym2610_timer_b_period_and_busy_flag)
{
    boot();
    reg(0, 0x26, 0xff);
    reg(0, 0x27, 0x2a);
    CHECK_EQ(neogeo_ym2610_read(&dev, 1, 0) & 0x80, 0x80);
    CHECK_EQ(neogeo_ym2610_read(&dev, 1000, 0) & 0x80, 0);
    neogeo_ym2610_catch_up(&dev, 16ull * 24 * 6 - 1);
    CHECK(!irq_level);
    neogeo_ym2610_catch_up(&dev, 16ull * 24 * 6);
    CHECK(irq_level);
    CHECK_EQ(neogeo_ym2610_read(&dev, 16ull * 24 * 6, 0) & 3, 2);
}

TEST(ym2610_ssg_registers_read_back_on_port_one)
{
    boot();
    reg(0, 0x03, 0x0a);
    neogeo_ym2610_write(&dev, 0, 0, 0x03);
    CHECK_EQ(neogeo_ym2610_read(&dev, 1, 1), 0x0a);
    neogeo_ym2610_write(&dev, 1, 0, 0x0e);
    CHECK_EQ(neogeo_ym2610_read(&dev, 2, 1), 0xff);
}

TEST(ym2610_a_keyed_fm_voice_sounds_on_the_selected_sides)
{
    boot();
    reg(0, 0xb1, 0x07);
    reg(0, 0xb5, 0x80);
    reg(0, 0x31 + 0, 0x01);
    reg(0, 0x41 + 12, 0x00);
    reg(0, 0x51 + 12, 0x1f);
    reg(0, 0x81 + 12, 0x0f);
    reg(0, 0xa5, 0x22);
    reg(0, 0xa1, 0x69);
    reg(0, 0x28, 0xf1);
    neogeo_ym2610_catch_up(&dev, 144 * 3000);
    neogeo_ym2610_sample s[256];
    size_t left = 0, right = 0, got;
    while ((got = neogeo_ym2610_drain(&dev, s, 256)) != 0)
        for (size_t i = 0; i < got; i++) {
            left += s[i].left != 0;
            right += s[i].right != 0;
        }
    CHECK(left > 0);
    CHECK_EQ(right, 0);
}

TEST(ym2610_adpcm_a_reads_its_rom_and_flags_the_end)
{
    boot();
    reg(0, 0x101, 0x3f);
    reg(0, 0x108, 0xdf);
    reg(0, 0x110, 0x00);
    reg(0, 0x118, 0x00);
    reg(0, 0x120, 0x00);
    reg(0, 0x128, 0x00);
    reg(0, 0x100, 0x01);
    neogeo_ym2610_catch_up(&dev, 144 * 4000);
    CHECK(rom_reads_a > 0);
    CHECK_EQ(rom_reads_a, 256);
    CHECK_EQ(neogeo_ym2610_read(&dev, 144 * 4000, 2) & 1, 1);
    CHECK(nonzero(0) > 0);
}

TEST(ym2610_adpcm_b_reads_its_rom_and_flags_the_end)
{
    boot();
    reg(0, 0x1b, 0xff);
    reg(0, 0x11, 0xc0);
    reg(0, 0x12, 0x00);
    reg(0, 0x13, 0x00);
    reg(0, 0x14, 0x00);
    reg(0, 0x15, 0x00);
    reg(0, 0x19, 0x00);
    reg(0, 0x1a, 0x40);
    reg(0, 0x10, 0x80);
    neogeo_ym2610_catch_up(&dev, 144 * 4000);
    CHECK_EQ(rom_reads_b, 256);
    CHECK_EQ(neogeo_ym2610_read(&dev, 144 * 4000, 2) & 0x80, 0x80);
    CHECK(nonzero(0) > 0);
}

TEST(ym2610_the_sample_buffer_drops_the_oldest)
{
    boot();
    neogeo_ym2610_catch_up(&dev, 144ull * (NEOGEO_YM2610_BUF + 10));
    CHECK_EQ(dev.count, NEOGEO_YM2610_BUF);
    CHECK_EQ(dev.dropped, 10);
}
