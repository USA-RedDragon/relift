/**
 * @file ay8910_test.c
 * @brief The AY-3-8910 around emu2149: silence after reset, catch-up timing,
 * register read-back, tone period, mixer gating, the I/O ports, the sample
 * buffer and save states.
 */
#include "ay8910.h"
#include "runner.h"

static sms_ay dev;
static unsigned port_writes;
static uint8_t last_port_value;
static unsigned last_port;
static uint8_t input_value;

static uint8_t rd_port(void *user, unsigned port)
{
    (void)user;
    (void)port;
    return input_value;
}

static void wr_port(void *user, unsigned port, uint8_t data)
{
    (void)user;
    port_writes++;
    last_port = port;
    last_port_value = data;
}

static void reg(uint64_t t, uint8_t r, uint8_t v)
{
    sms_ay_write_addr(&dev, t, r);
    sms_ay_write_data(&dev, t, v);
}

static void fresh(void)
{
    sms_ay_reset(&dev);
    sms_ay_set_ports(&dev, rd_port, wr_port, NULL);
    port_writes = 0;
    input_value = 0xFF;
}

TEST(ay_reset_is_silent_and_makes_a_sample_every_16_clocks)
{
    fresh();
    CHECK_EQ(sms_ay_next(&dev), 16);
    sms_ay_catch_up(&dev, 15);
    CHECK_EQ(dev.count, 0);
    sms_ay_catch_up(&dev, 16 * 100);
    CHECK_EQ(dev.count, 100);
    sms_ay_sample s[100];
    CHECK_EQ(sms_ay_drain(&dev, s, 100), 100);
    for (int i = 0; i < 100; i++)
        CHECK_EQ(s[i].mix, 0);
}

TEST(ay_registers_read_back_with_their_masks)
{
    fresh();
    reg(0, 0, 0x12);
    reg(0, 1, 0xFA);
    sms_ay_write_addr(&dev, 0, 0);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x12);
    sms_ay_write_addr(&dev, 0, 1);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x0A);
    reg(0, 6, 0xFF);
    sms_ay_write_addr(&dev, 0, 6);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x1F);
    reg(0, 8, 0xFF);
    sms_ay_write_addr(&dev, 0, 8);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x1F);
    reg(0, 11, 0x34);
    reg(0, 12, 0x56);
    sms_ay_write_addr(&dev, 0, 12);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x56);
    reg(0, 13, 0xFF);
    sms_ay_write_addr(&dev, 0, 13);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x0F);
}

TEST(ay_register_7_keeps_the_port_direction_bits)
{
    fresh();
    reg(0, 7, 0xC1);
    sms_ay_write_addr(&dev, 0, 7);
    CHECK_EQ(sms_ay_read(&dev, 0), 0xC1);
}

TEST(ay_the_register_select_keeps_the_low_four_bits)
{
    fresh();
    reg(0, 3, 0x07);
    sms_ay_write_addr(&dev, 0, 0xF3);
    CHECK_EQ(dev.s.reg, 3);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x07);
}

TEST(ay_a_tone_channel_toggles_with_its_period)
{
    fresh();
    reg(0, 7, 0xF8);
    reg(0, 8, 0x0F);
    reg(0, 0, 4);
    sms_ay_catch_up(&dev, 16 * 64);
    sms_ay_sample s[64];
    size_t n = sms_ay_drain(&dev, s, 64);
    CHECK_EQ(n, 64);
    unsigned edges = 0;
    for (size_t i = 1; i < n; i++)
        edges += (s[i].ch[0] != 0) != (s[i - 1].ch[0] != 0);
    CHECK(edges >= 10 && edges <= 20);
    CHECK_EQ(s[10].ch[1], 0);
}

TEST(ay_the_mixer_gates_a_channel_off)
{
    fresh();
    reg(0, 8, 0x0F);
    reg(0, 0, 4);
    reg(0, 7, 0xFF);
    sms_ay_catch_up(&dev, 16 * 200);
    sms_ay_sample s[200];
    sms_ay_drain(&dev, s, 200);
    unsigned nonzero = 0;
    for (int i = 0; i < 200; i++)
        nonzero += s[i].ch[0] != 0;
    CHECK(nonzero > 0);
}

TEST(ay_a_write_is_heard_only_by_later_samples)
{
    fresh();
    reg(0, 7, 0xF8);
    reg(0, 8, 0x0F);
    reg(0, 0, 1);
    sms_ay_catch_up(&dev, 16 * 10);
    sms_ay_sample s[20];
    sms_ay_drain(&dev, s, 20);
    reg(16 * 10 + 8, 8, 0);
    sms_ay_catch_up(&dev, 16 * 20);
    CHECK_EQ(sms_ay_drain(&dev, s, 20), 10);
    for (int i = 0; i < 10; i++)
        CHECK_EQ(s[i].ch[0], 0);
    CHECK_EQ(dev.s.samples, 20);
}

TEST(ay_port_a_reads_the_callback_and_port_b_reads_what_was_written)
{
    fresh();
    input_value = 0xA5;
    sms_ay_write_addr(&dev, 0, 14);
    CHECK_EQ(sms_ay_read(&dev, 0), 0xA5);
    sms_ay_write_addr(&dev, 0, 15);
    sms_ay_write_data(&dev, 0, 0x6C);
    CHECK_EQ(port_writes, 1);
    CHECK_EQ(last_port, 1);
    CHECK_EQ(last_port_value, 0x6C);
    CHECK_EQ(sms_ay_read(&dev, 0), 0x6C);
}

TEST(ay_port_writes_reach_the_callback_with_the_port_number)
{
    fresh();
    reg(0, 14, 0x11);
    CHECK_EQ(last_port, 0);
    CHECK_EQ(last_port_value, 0x11);
    reg(0, 15, 0x22);
    CHECK_EQ(last_port, 1);
    CHECK_EQ(port_writes, 2);
}

TEST(ay_ports_without_callbacks_read_ff)
{
    sms_ay_reset(&dev);
    sms_ay_set_ports(&dev, NULL, NULL, NULL);
    sms_ay_write_addr(&dev, 0, 14);
    CHECK_EQ(sms_ay_read(&dev, 0), 0xFF);
    reg(0, 14, 1);
}

TEST(ay_a_full_buffer_drops_the_oldest)
{
    fresh();
    sms_ay_catch_up(&dev, 16ull * (SMS_AY_BUF + 5));
    CHECK_EQ(dev.count, SMS_AY_BUF);
    CHECK_EQ(dev.dropped, 5);
}

TEST(ay_save_and_restore_continue_identically)
{
    fresh();
    reg(0, 7, 0xF0);
    reg(0, 8, 0x0F);
    reg(0, 9, 0x0C);
    reg(0, 0, 9);
    reg(0, 2, 13);
    reg(0, 6, 5);
    sms_ay_catch_up(&dev, 16 * 300);
    sms_ay_state saved;
    sms_ay_save(&dev, &saved);
    sms_ay_sample a[200], b[200], skip[300];
    sms_ay_drain(&dev, skip, 300);
    sms_ay_catch_up(&dev, 16 * 500);
    CHECK_EQ(sms_ay_drain(&dev, a, 200), 200);
    sms_ay_restore(&dev, &saved);
    CHECK_EQ(dev.count, 0);
    sms_ay_catch_up(&dev, 16 * 500);
    CHECK_EQ(sms_ay_drain(&dev, b, 200), 200);
    for (int i = 0; i < 200; i++)
        CHECK(a[i].ch[0] == b[i].ch[0] && a[i].ch[1] == b[i].ch[1] && a[i].mix == b[i].mix);
}

TEST(ay_the_fixed_script_hashes_to_the_recorded_value)
{
    fresh();
    reg(0, 7, 0xB8);
    reg(0, 8, 0x0D);
    reg(0, 9, 0x0A);
    reg(0, 10, 0x0F);
    reg(0, 0, 0x1C);
    reg(0, 2, 0x2D);
    reg(0, 4, 0x07);
    reg(0, 6, 0x0A);
    reg(1000, 7, 0xB0);
    reg(5000, 7, 0xA8);
    uint32_t h = 2166136261u;
    sms_ay_catch_up(&dev, 16 * 2000);
    sms_ay_sample s[256];
    size_t n, total = 0;
    while ((n = sms_ay_drain(&dev, s, 256)) != 0) {
        for (size_t i = 0; i < n; i++)
            for (int k = 0; k < 3; k++)
                h = (h ^ s[i].ch[k]) * 16777619u;
        total += n;
    }
    CHECK_EQ(total, 2000);
    CHECK_EQ(h, 0x70ce0b55u);
}
