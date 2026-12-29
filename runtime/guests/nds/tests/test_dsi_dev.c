/**
 * @file test_dsi_dev.c
 * @brief The DSi's ARM7 control devices: the I2C bus byte by byte with the BPTWL behind it (and the absent devices),
 * the power and volume buttons, the touch screen controller's DSi mode and its switch to the NDS mode, the microphone
 * FIFO with its interrupt and NDMA start, SNDEXCNT, GPIO edges, and the console ID with the gates of SCFG_EXT7 bits 20
 * to 23 and SCFG_ROM bit 10. The DS mode must stay as it was.
 */
#include "ndst.h"

#include "nds_int.h"

#define I2C 0x04004500u
#define MIC_CNT 0x04004600u
#define MIC_DATA 0x04004604u
#define SNDEXCNT 0x04004700u
#define GPIO 0x04004C00u
#define GPIO_WIFI 0x04004C04u
#define CONSOLE_ID 0x04004D00u
#define CONSOLE_FLAG 0x04004D08u
#define IF2 0x0400021Cu
#define IE2 0x04000218u
#define SCFG_ROM 0x04004000u
#define SPICNT 0x040001C0u
#define SPIDATA 0x040001C2u
#define EXTKEYIN 0x04000136u
#define NDMA7(r) (0x04004104u + 0x1Cu * 0 + 4u * (r))

enum { START = 0x02, STOP = 0x01, READ = 0x20, IRQ = 0x40, GO = 0x80, ACK = 0x10 };

static ndst *ds(void)
{
    ndst *t = ndst_new();
    ndst_to(t, RL_NDS_ARM9, 1ull << 40);
    return t;
}

static ndst *dsi(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    ndst_to(t, RL_NDS_ARM9, 1ull << 40);
    return t;
}

static void advance(ndst *t, uint64_t ticks) { ndst_to(t, RL_NDS_ARM7, rl_sched_now(t->k[RL_NDS_ARM7]) + ticks); }

/** @brief One byte on the I2C bus with the CNT bits cnt; the byte time passes; returns I2C_DATA in the low byte and I2C_CNT above. */
static uint32_t i2c(ndst *t, uint8_t cnt, uint8_t data)
{
    w7(t, I2C, 2, (uint32_t)data | (uint32_t)(cnt | GO) << 8);
    advance(t, 1600);
    return r7(t, I2C, 2);
}

/** @brief Writes BPTWL register reg: the address byte with a start, the index, the data with a stop. */
static void bptwl_write(ndst *t, uint8_t reg, uint8_t v)
{
    CHECK(i2c(t, START, 0x4A) & ACK << 8);
    CHECK(i2c(t, 0, reg) & ACK << 8);
    CHECK(i2c(t, STOP, v) & ACK << 8);
}

/** @brief Reads BPTWL register reg: write the index, then a start in the read direction and one byte with the last-byte ack and a stop. */
static uint8_t bptwl_read(ndst *t, uint8_t reg)
{
    i2c(t, START, 0x4A);
    i2c(t, 0, reg);
    i2c(t, START, 0x4B);
    return (uint8_t)i2c(t, READ | STOP, 0);
}

TEST(i2c_bptwl_wire_address_and_repeated_start)
{
    ndst *t = dsi();
    static const uint8_t absent[] = {0x40, 0x41, 0x94, 0x95, 0xA0, 0xA1, 0xE0, 0xE1};
    for (unsigned i = 0; i < sizeof absent; ++i) {
        CHECK(!(i2c(t, START, absent[i]) & ACK << 8));
        i2c(t, STOP, 0);
    }
    CHECK(i2c(t, START, 0x4A) & ACK << 8);
    CHECK(i2c(t, 0, 0x02) & ACK << 8);
    CHECK(i2c(t, START, 0x4B) & ACK << 8);
    CHECK_EQ(i2c(t, READ | STOP, 0) & 0xFF, 0x50);
}

TEST(i2c_reads_the_bptwl_version_byte_by_byte)
{
    ndst *t = dsi();
    CHECK_EQ(r7(t, I2C, 2), 0);
    w7(t, I2C, 2, 0x4Au | (START | GO) << 8);
    CHECK(r7(t, I2C, 2) & GO << 8);
    advance(t, 1000);
    CHECK(r7(t, I2C, 2) & GO << 8);
    advance(t, 600);
    uint32_t v = r7(t, I2C, 2);
    CHECK(!(v & GO << 8));
    CHECK(v & ACK << 8);
    CHECK(i2c(t, 0, 0x00) & ACK << 8);
    CHECK(i2c(t, START, 0x4B) & ACK << 8);
    v = i2c(t, READ | STOP, 0);
    CHECK_EQ(v & 0xFF, 0x33);
    CHECK(!(v & GO << 8));
}

TEST(i2c_transmit_ack_stays_visible_until_the_byte_finishes)
{
    ndst *t = dsi();
    CHECK_EQ(i2c(t, START, 0x4A) >> 8, 0x12);
    static const struct {
        uint8_t tx, command, first, settled;
    } phases[] = {
        {0x4A, 0x82, 0x92, 0x12},
        {0x00, 0x80, 0x90, 0x10},
        {0x4B, 0x82, 0x92, 0x12},
        {0x00, 0xA0, 0xA0, 0x20},
        {0x4B, 0x82, 0x82, 0x12},
        {0x00, 0xB0, 0xB0, 0x30},
        {0x40, 0x82, 0x92, 0x02},
        {0x4A, 0x92, 0x82, 0x12},
    };
    for (unsigned i = 0; i < sizeof phases / sizeof phases[0]; ++i) {
        w7(t, I2C, 1, phases[i].tx);
        w7(t, I2C + 1, 1, phases[i].command);
        CHECK_EQ(r7(t, I2C + 1, 1), phases[i].first);
        advance(t, 1600);
        CHECK_EQ(r7(t, I2C + 1, 1), phases[i].settled);
    }
}

TEST(i2c_reads_step_the_index_and_reserved_registers_read_5a)
{
    ndst *t = dsi();
    CHECK(i2c(t, START, 0x4A) & ACK << 8);
    CHECK(i2c(t, 0, 0x01) & ACK << 8);
    CHECK(i2c(t, START, 0x4B) & ACK << 8);
    CHECK_EQ(i2c(t, READ | ACK, 0) & 0xFF, 0x00);
    CHECK_EQ(i2c(t, READ | ACK, 0) & 0xFF, 0x50);
    CHECK_EQ(i2c(t, READ | ACK, 0) & 0xFF, 0x5A);
    CHECK_EQ(i2c(t, READ | STOP, 0) & 0xFF, 0x5A);
}

TEST(i2c_does_not_acknowledge_absent_devices_and_cameras)
{
    ndst *t = dsi();
    static const uint8_t dev[] = {0x78, 0x7A, 0xA0, 0xE0, 0x40, 0x90, 0x12};
    for (unsigned i = 0; i < sizeof dev; i++) {
        uint32_t v = i2c(t, START, (uint8_t)(dev[i] | 0));
        CHECK(!(v & ACK << 8));
        v = i2c(t, STOP, 0x00);
        CHECK(!(v & ACK << 8));
    }
    CHECK(i2c(t, START, 0x4A) & ACK << 8);
    CHECK(i2c(t, STOP, 0x00) & ACK << 8);
}

TEST(i2c_byte_interrupt_sets_if2_bit_13_when_enabled)
{
    ndst *t = dsi();
    i2c(t, START, 0x4A);
    CHECK_EQ(r7(t, IF2, 4) & 0x2000, 0);
    i2c(t, STOP | IRQ, 0x00);
    CHECK_EQ(r7(t, IF2, 4) & 0x2000, 0x2000);
}

TEST(bptwl_volume_and_backlight_levels_are_cropped)
{
    ndst *t = dsi();
    CHECK_EQ(bptwl_read(t, 0x40), 0x0F);
    CHECK_EQ(bptwl_read(t, 0x41), 0x02);
    bptwl_write(t, 0x40, 0xFF);
    CHECK_EQ(bptwl_read(t, 0x40), 0x1F);
    bptwl_write(t, 0x41, 0x09);
    CHECK_EQ(bptwl_read(t, 0x41), 0x04);
    bptwl_write(t, 0x40, 0x05);
    CHECK_EQ(bptwl_read(t, 0x40), 0x05);
    bptwl_write(t, 0x31, 0x02);
    CHECK_EQ(bptwl_read(t, 0x31), 0x02);
    bptwl_write(t, 0x00, 0x77);
    CHECK_EQ(bptwl_read(t, 0x00), 0x33);
    bptwl_write(t, 0x70, 0xFF);
    CHECK_EQ(bptwl_read(t, 0x70), 0x01);
}

TEST(bptwl_register_controls_preserve_values_and_limit_levels)
{
    static const struct {
        uint8_t reg, written, expected;
    } cases[] = {
        {0x30, 0x13, 0x13}, {0x30, 0x02, 0x02}, {0x31, 0x02, 0x02}, {0x31, 0x00, 0x00},
        {0x40, 0x00, 0x00}, {0x40, 0x1E, 0x1E}, {0x40, 0x20, 0x1F}, {0x40, 0x3E, 0x1F},
        {0x41, 0x00, 0x00}, {0x41, 0x03, 0x03}, {0x41, 0x05, 0x04}, {0x41, 0xFF, 0x04},
        {0x63, 0x01, 0x01}, {0x63, 0x03, 0x03}, {0x63, 0x00, 0x00}, {0x70, 0x01, 0x01},
        {0x70, 0x00, 0x00}, {0x11, 0x00, 0x00}, {0x11, 0x01, 0x00},
    };
    ndst *t = dsi();
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        bptwl_write(t, cases[i].reg, cases[i].written);
        CHECK_EQ(bptwl_read(t, cases[i].reg), cases[i].expected);
    }
    CHECK(rl_nds_dsi_reset_requested(t->m));
}

TEST(bptwl_battery_reads_full_and_calibration_as_not_done)
{
    ndst *t = dsi();
    CHECK_EQ(bptwl_read(t, 0x20), 0x0F);
    CHECK_EQ(bptwl_read(t, 0x61), 0xE0);
    CHECK_EQ(bptwl_read(t, 0x62), 0x50);
    CHECK_EQ(bptwl_read(t, 0x80), 0x10);
    CHECK_EQ(bptwl_read(t, 0x81), 0x64);
}

TEST(bptwl_reset_register_latches_a_request)
{
    ndst *t = dsi();
    CHECK(!rl_nds_dsi_reset_requested(t->m));
    bptwl_write(t, 0x11, 0x01);
    CHECK(rl_nds_dsi_reset_requested(t->m));
}

TEST(power_button_press_pulses_gpio_irq_and_sets_status_then_hold_powers_off)
{
    ndst *t = dsi();
    bptwl_write(t, 0x12, 0x01);
    bptwl_write(t, 0x81, 0x01);
    w7(t, GPIO, 4, 0x40000000u);
    rl_nds_input in = {.power = true};
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(r7(t, IF2, 4) & 0x40, 0x40);
    CHECK_EQ(bptwl_read(t, 0x10), 0x03);
    CHECK_EQ(bptwl_read(t, 0x10), 0x02);
    CHECK(!rl_nds_powered_off(t->m));
    advance(t, 700000);
    (void)r7(t, IF2, 4);
    CHECK(rl_nds_powered_off(t->m));
    CHECK_EQ(bptwl_read(t, 0x10), 0x0A);
}

TEST(power_button_tap_does_not_power_off_and_without_irq_mode_gives_no_pulse)
{
    ndst *t = dsi();
    bptwl_write(t, 0x81, 0x02);
    w7(t, GPIO, 4, 0x40000000u);
    rl_nds_input in = {.power = true};
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(r7(t, IF2, 4) & 0x40, 0);
    advance(t, 600000);
    in.power = false;
    rl_nds_set_input(t->m, &in);
    advance(t, 3000000);
    (void)r7(t, IF2, 4);
    CHECK(!rl_nds_powered_off(t->m));
    CHECK_EQ(bptwl_read(t, 0x10), 0x01);
}

TEST(dsi_short_power_tap_requests_warmboot_only_in_automatic_mode)
{
    for (unsigned irq = 0; irq < 2; irq++) {
        ndst *t = dsi();
        bptwl_write(t, 0x12, (uint8_t)irq);
        rl_nds_input in = {.power = true};
        rl_nds_set_input(t->m, &in);
        advance(t, RL_NDS_TICK_HZ / 4);
        in.power = false;
        rl_nds_set_input(t->m, &in);
        CHECK_EQ(rl_nds_dsi_reset_requested(t->m), !irq);
        CHECK_EQ(bptwl_read(t, 0x70), !irq);
        if (irq) {
            advance(t, 5ull * RL_NDS_TICK_HZ);
            (void)r7(t, IF2, 4);
            CHECK(rl_nds_powered_off(t->m));
        }
    }
}

TEST(dsi_headphone_jack_drives_both_gpio_edges)
{
    ndst *t = dsi();
    w7(t, GPIO, 4, 0x20200000u);
    nds_gpio_ext(t->m, 5, true, nds_now(t->m, RL_NDS_ARM7));
    CHECK_EQ(r7(t, GPIO, 1) & 0x20, 0x20);
    CHECK_EQ(r7(t, IF2, 4) & 0x20, 0x20);
    w7(t, IF2, 4, 0x20);
    w7(t, GPIO + 2, 1, 0);
    nds_gpio_ext(t->m, 5, false, nds_now(t->m, RL_NDS_ARM7));
    CHECK_EQ(r7(t, GPIO, 1) & 0x20, 0);
    CHECK_EQ(r7(t, IF2, 4) & 0x20, 0x20);
}

TEST(volume_buttons_step_the_volume_register)
{
    ndst *t = dsi();
    rl_nds_input in = {.vol_up = true};
    rl_nds_set_input(t->m, &in);
    in.vol_up = false;
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(bptwl_read(t, 0x40), 0x10);
    in.vol_down = true;
    rl_nds_set_input(t->m, &in);
    in.vol_down = false;
    rl_nds_set_input(t->m, &in);
    in.vol_down = true;
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(bptwl_read(t, 0x40), 0x0E);
}

TEST(i2c_registers_close_with_scfg_ext7_bit_22_and_in_ds_mode)
{
    ndst *t = dsi();
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(1u << 22));
    w7(t, I2C, 2, 0x4Au | (START | GO) << 8);
    advance(t, 2000);
    CHECK_EQ(r7(t, I2C, 2), 0);
    t = ds();
    w7(t, I2C, 2, 0x4Au | (START | GO) << 8);
    CHECK_EQ(r7(t, I2C, 2), 0);
}

/** @brief One byte to the touch screen controller on the SPI bus. */
static uint32_t tsc(ndst *t, bool hold, uint8_t v)
{
    w7(t, SPICNT, 2, (uint16_t)(0x8000 | NDS_SPI_TOUCH << 8 | (hold ? 0x800 : 0)));
    w7(t, SPIDATA, 2, v);
    advance(t, 140);
    return r7(t, SPIDATA, 2);
}

static uint8_t spi_pm(ndst *t, uint8_t cmd, uint8_t value)
{
    w7(t, SPICNT, 2, 0x8800);
    w7(t, SPIDATA, 1, cmd);
    advance(t, 140);
    w7(t, SPICNT, 2, 0x8000);
    w7(t, SPIDATA, 1, value);
    advance(t, 140);
    return (uint8_t)r7(t, SPIDATA, 1);
}

TEST(dsi_spi_powerman_registers_follow_twl_decode)
{
    static const struct {
        uint8_t reg, write, expected;
    } cases[] = {
        {0, 0x00, 0x01}, {0, 0x0E, 0x0F}, {2, 0x00, 0xFF}, {3, 0x00, 0xFF},
        {4, 0x0F, 0x43}, {8, 0x0C, 0x00}, {0x18, 0x0C, 0x00},
        {0x10, 0x08, 0x08}, {0, 0x05, 0x05},
    };
    ndst *t = dsi();
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        spi_pm(t, cases[i].reg, cases[i].write);
        CHECK_EQ(spi_pm(t, cases[i].reg | 0x80, 0), cases[i].expected);
    }
    CHECK_EQ(spi_pm(t, 0x90, 0) & 0x0C, 0x04);
    CHECK_EQ(spi_pm(t, 0x82, 0), 0xFF);
    CHECK(!rl_nds_dsi_reset_requested(t->m));
    spi_pm(t, 0x10, 0x07);
    CHECK_EQ(spi_pm(t, 0x90, 0), 0x06);
    CHECK(rl_nds_dsi_reset_requested(t->m));
}

TEST(tsc_compatibility_returns_full_scale_on_unwired_channels)
{
    ndst *t = dsi();
    rl_nds_input in = {.touch = true, .touch_x = 40, .touch_y = 90};
    rl_nds_set_input(t->m, &in);
    static const uint8_t channels[] = {0, 2, 3, 4, 7};
    for (unsigned i = 0; i < sizeof channels; i++) {
        uint8_t cmd = (uint8_t)(0x80 | channels[i] << 4);
        tsc(t, true, cmd);
        CHECK_EQ(tsc(t, true, 0), 0x7F);
        CHECK_EQ(tsc(t, false, 0), 0xF8);
        tsc(t, true, cmd | 8);
        CHECK_EQ(tsc(t, true, 0), 0x7F);
        CHECK_EQ(tsc(t, false, 0), 0x80);
    }
}

TEST(dsi_spi_extended_clock_needs_ext7_and_stops_above_selector_four)
{
    ndst *t = dsi();
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u);
    w7(t, SPICNT, 2, 0xC204);
    uint64_t start = rl_sched_now(t->k[RL_NDS_ARM7]);
    w7(t, SPIDATA, 2, 0xD0);
    ndst_to(t, RL_NDS_ARM7, start + 64);
    CHECK_EQ(r7(t, SPICNT, 2), 0xC284);
    ndst_to(t, RL_NDS_ARM7, start + 68);
    CHECK_EQ(r7(t, SPICNT, 2), 0xC204);
    CHECK(r7(t, 0x04000214u, 4) & RL_NDS_IRQ_SPI);
    w7(t, 0x04000214u, 4, RL_NDS_IRQ_SPI);
    for (unsigned baud = 5; baud <= 7; baud++) {
        w7(t, SPICNT, 2, 0xC200 | baud);
        w7(t, SPIDATA, 2, 0xD0);
        advance(t, 1200);
        CHECK_EQ(r7(t, 0x04000214u, 4) & RL_NDS_IRQ_SPI, 0);
    }
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(1u << 9));
    CHECK_EQ(r7(t, SPICNT, 2) & 4, 0);
    w7(t, SPICNT, 2, 0x8204);
    CHECK_EQ(r7(t, SPICNT, 2), 0x8200);
}

static void tsc_page(ndst *t, uint8_t page)
{
    tsc(t, true, 0x00);
    tsc(t, false, page);
}

static uint8_t tsc_read1(ndst *t, uint8_t page, uint8_t i)
{
    tsc_page(t, page);
    tsc(t, true, (uint8_t)(i << 1 | 1));
    return (uint8_t)tsc(t, false, 0);
}

static void tsc_write1(ndst *t, uint8_t page, uint8_t i, uint8_t value)
{
    tsc_page(t, page);
    tsc(t, true, (uint8_t)(i << 1));
    tsc(t, false, value);
}

TEST(tsc_codec_beep_busy_uses_the_full_sample_count)
{
    static const struct {
        uint32_t length;
        unsigned samples;
        bool busy;
    } cases[] = {{0x000100, 128, true}, {0x000100, 260, false}, {0x010100, 260, true}};
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    w7(t, SNDEXCNT, 2, 0x8008);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        uint32_t count = cases[i].length;
        tsc_write1(t, 0, 1, 1);
        tsc_write1(t, 0, 0x3C, 25);
        tsc_write1(t, 0, 0x3F, 0xD4);
        tsc_write1(t, 0, 0x40, 0);
        tsc_write1(t, 0, 0x49, (uint8_t)(count >> 16));
        tsc_write1(t, 0, 0x4A, (uint8_t)(count >> 8));
        tsc_write1(t, 0, 0x4B, (uint8_t)count);
        tsc_write1(t, 0, 0x47, 0x83);
        CHECK_EQ(tsc_read1(t, 0, 0x47), 0x83);
        advance(t, (uint64_t)cases[i].samples * RL_NDS_AUDIO_TICKS);
        CHECK_EQ(tsc_read1(t, 0, 0x47), cases[i].busy ? 0x83 : 0x03);
    }
    tsc_write1(t, 0, 1, 1);
    CHECK_EQ(tsc_read1(t, 0, 0x47), 0);
    CHECK_EQ(tsc_read1(t, 0, 0x4B), 0xEE);
}

TEST(tsc_codec_beep_renders_signed_stereo_at_independent_levels)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    w7(t, SNDEXCNT, 2, 0x8008);
    tsc_write1(t, 0, 0x3C, 25);
    tsc_write1(t, 0, 0x3F, 0xD4);
    tsc_write1(t, 0, 0x40, 0);
    tsc_write1(t, 0, 0x48, 8);
    tsc_write1(t, 0, 0x4B, 16);
    for (unsigned i = 0; i < 4; ++i)
        tsc_write1(t, 0, (uint8_t)(0x4C + i), i & 1 ? 0x82 : 0x5A);
    int16_t pcm[64];
    while (rl_nds_audio_take(t->m, pcm, 32) == 32) {}
    tsc_write1(t, 0, 0x47, 0x82);
    advance(t, 20 * RL_NDS_AUDIO_TICKS);
    (void)tsc_read1(t, 0, 0x47);
    unsigned n = rl_nds_audio_take(t->m, pcm, 32);
    CHECK(n >= 20);
    int16_t peak_l = 0, peak_r = 0, low_l = 0;
    for (unsigned k = 0; k < n; ++k) {
        if (pcm[2 * k] > peak_l) peak_l = pcm[2 * k];
        if (pcm[2 * k + 1] > peak_r) peak_r = pcm[2 * k + 1];
        if (pcm[2 * k] < low_l) low_l = pcm[2 * k];
    }
    CHECK(peak_l > 1000 && low_l < -1000);
    CHECK(peak_r > 0 && peak_r * 19 < peak_l * 10 && peak_r * 21 > peak_l * 10);
    CHECK_EQ(pcm[2 * (n - 1)], 0);
    CHECK_EQ(pcm[2 * (n - 1) + 1], 0);
}

TEST(tsc_codec_beep_mixes_with_dsp_stereo)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    w9(t, 0x04004004, 4, 0x10006);
    w7(t, SNDEXCNT, 2, 0x8000);
    tsc_write1(t, 0, 0x3C, 25);
    tsc_write1(t, 0, 0x3F, 0xD4);
    tsc_write1(t, 0, 0x48, 14);
    tsc_write1(t, 0, 0x4B, 16);
    for (unsigned i = 0; i < 4; ++i)
        tsc_write1(t, 0, (uint8_t)(0x4C + i), i & 1 ? 0x82 : 0x5A);
    tsc_write1(t, 0, 0x47, 0x8E);
    int16_t pcm[32];
    while (rl_nds_audio_take(t->m, pcm, 16) == 16) {}
    rl_teak_btdmp *tx = &t->m->dd.dsp.cpu.btdmp[0];
    CHECK(rl_teak_btdmp_write(tx, 0x22, 0x1004));
    CHECK(rl_teak_btdmp_write(tx, 0x3E, 0x8000));
    for (unsigned i = 0; i < 8; ++i) {
        CHECK(rl_teak_btdmp_write(tx, 0x46, 0x0800));
        CHECK(rl_teak_btdmp_write(tx, 0x46, 0xF000));
    }
    static const rl_teak_image image = {0};
    t->m->dd.dsp.image = &image;
    nds_snd_run(t->m, t->m->snd.at + 6 * RL_NDS_AUDIO_TICKS);
    t->m->dd.dsp.image = NULL;
    CHECK_EQ(rl_nds_audio_take(t->m, pcm, 16), 6);
    CHECK_EQ(tx->count, 4);
    bool together = false;
    for (unsigned i = 0; i < 6; ++i) {
        CHECK_EQ(pcm[2 * i] - pcm[2 * i + 1], 0x1800);
        together |= pcm[2 * i] > 0x1000;
    }
    CHECK(together);
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(tsc_codec_register_access)
{
    static const struct {
        uint8_t page, reg, reset, write, expected;
    } cases[] = {
        {0, 0x04, 0x00, 0xA7, 0x07}, {0, 0x06, 0x04, 0xC8, 0x08},
        {0, 0x10, 0x08, 0xF4, 0x04}, {0, 0x1B, 0x00, 0x32, 0x30},
        {0, 0x1D, 0x00, 0xC4, 0x04}, {0, 0x20, 0x00, 0x11, 0x01},
        {0, 0x25, 0x00, 0xFF, 0x00}, {0, 0x27, 0x00, 0xFF, 0x00},
        {0, 0x32, 0x00, 0x58, 0x40}, {0, 0x34, 0x00, 0xCE, 0x0C},
        {0, 0x35, 0x12, 0xE4, 0x04}, {0, 0x3F, 0x14, 0x15, 0x15},
        {0, 0x40, 0x0C, 0xF0, 0x00}, {0, 0x49, 0x00, 0x12, 0x12},
        {0, 0x4B, 0xEE, 0x34, 0x34}, {0, 0x53, 0x00, 0x8C, 0x0C},
        {0, 0x56, 0x00, 0x9F, 0x90}, {0, 0x5B, 0x00, 0xE8, 0x08},
        {0, 0x68, 0x00, 0x80, 0x00}, {1, 0x1F, 0x04, 0x05, 0x04},
        {1, 0x20, 0x06, 0x86, 0x86}, {1, 0x24, 0x7F, 0xA3, 0xA3},
        {1, 0x28, 0x02, 0x17, 0x16}, {1, 0x2E, 0x00, 0x73, 0x03},
        {1, 0x2F, 0x80, 0x23, 0x23},
    };
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        CHECK_EQ(tsc_read1(t, cases[i].page, cases[i].reg), cases[i].reset);
        tsc_write1(t, cases[i].page, cases[i].reg, cases[i].write);
        CHECK_EQ(tsc_read1(t, cases[i].page, cases[i].reg), cases[i].expected);
    }
    tsc_write1(t, 0, 1, 1);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i)
        CHECK_EQ(tsc_read1(t, cases[i].page, cases[i].reg), cases[i].reset);
}

TEST(tsc_dsi_mode_pages_store_and_read_back)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    tsc_page(t, 1);
    tsc(t, true, 0x2E << 1);
    tsc(t, false, 0x03);
    CHECK_EQ(tsc_read1(t, 1, 0x2E), 0x03);
    CHECK_EQ(tsc_read1(t, 0, 0x05), 0x11);
    CHECK_EQ(tsc_read1(t, 0, 0x00), 0x00);
    tsc_page(t, 4);
    tsc(t, true, 0x08 << 1);
    tsc(t, true, 0x7F);
    tsc(t, false, 0xE1);
    tsc(t, true, 0x08 << 1 | 1);
    CHECK_EQ(tsc(t, true, 0), 0x7F);
    CHECK_EQ(tsc(t, false, 0), 0xE1);
    tsc_page(t, 0);
    tsc(t, true, 0x01 << 1);
    tsc(t, false, 0x01);
    CHECK_EQ(tsc_read1(t, 1, 0x2E), 0x00);
}

TEST(tsc_buffer_reports_a_pen_edge_until_read)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    CHECK_EQ(tsc_read1(t, 0xFC, 1), 0x70);
    rl_nds_input in = {.touch = true, .touch_x = 68, .touch_y = 80};
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(tsc_read1(t, 3, 0x09) & 0x40, 0);
    in.touch = false;
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(tsc_read1(t, 3, 0x09) & 0x40, 0x40);
    CHECK_EQ(tsc_read1(t, 0xFC, 1), 0xF0);
    CHECK_EQ(tsc_read1(t, 0xFC, 1), 0x70);
    tsc_write1(t, 3, 0x12, 0x60);
    in.touch = true;
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(tsc_read1(t, 0xFC, 1), 0x70);
    tsc_write1(t, 3, 0x12, 0);
    CHECK_EQ(tsc_read1(t, 0xFC, 1), 0x84);
    CHECK_EQ(tsc_read1(t, 0xFC, 1), 0x04);
}

TEST(tsc_dsi_mode_pen_down_test_and_touch_registers)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    CHECK_EQ(tsc_read1(t, 3, 0x09) & 0x40, 0x40);
    CHECK_EQ(tsc_read1(t, 3, 0x0E) & 3, 3);
    rl_nds_input in = {.touch = true, .touch_x = 100, .touch_y = 80};
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(tsc_read1(t, 3, 0x09) & 0x40, 0);
    CHECK_EQ(tsc_read1(t, 3, 0x09) & 0x80, 0x80);
    CHECK_EQ(tsc_read1(t, 3, 0x0E) & 3, 0);
    tsc_page(t, 3);
    tsc(t, true, 0x2A << 1 | 1);
    CHECK_EQ(tsc(t, true, 0), 0x06);
    CHECK_EQ(tsc(t, true, 0), 0x40);
    CHECK_EQ(tsc(t, true, 0), 0x05);
    CHECK_EQ(tsc(t, false, 0), 0x00);
    CHECK_EQ(tsc_read1(t, 3, 0x2E), 0x04);
    CHECK_EQ(tsc_read1(t, 3, 0x30), 0x08);
    tsc_page(t, 3);
    tsc(t, true, 0x2A << 1);
    tsc(t, false, 0x55);
    CHECK_EQ(tsc_read1(t, 3, 0x2A), 0x06);
}

TEST(tsc_dsi_mode_buffer_page_gives_five_samples_with_state_and_change_bit)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    rl_nds_input in = {.touch = true, .touch_x = 100, .touch_y = 80};
    rl_nds_set_input(t->m, &in);
    uint8_t b[21];
    for (unsigned round = 0; round < 3; round++) {
        tsc_page(t, 0xFC);
        tsc(t, true, 1 << 1 | 1);
        for (unsigned i = 1; i <= 20; i++)
            b[i] = (uint8_t)tsc(t, i < 20, 0);
        if (round == 0) {
            CHECK_EQ(b[1], 0x86);
            CHECK_EQ(b[2], 0x40);
            CHECK_EQ(b[11], 0x05);
            CHECK_EQ(b[12], 0x00);
        } else {
            CHECK_EQ(b[1], 0x06);
        }
        CHECK_EQ(b[3], 0x06);
        CHECK_EQ(b[9], 0x06);
        CHECK_EQ(b[19], 0x05);
    }
    in.touch = false;
    rl_nds_set_input(t->m, &in);
    tsc_page(t, 0xFC);
    tsc(t, true, 1 << 1 | 1);
    for (unsigned i = 1; i <= 20; i++)
        b[i] = (uint8_t)tsc(t, i < 20, 0);
    CHECK_EQ(b[1], 0xF0);
    CHECK_EQ(b[2], 0x00);
    CHECK_EQ(b[3], 0x70);
    CHECK_EQ(b[11], 0x70);
}

TEST(tsc_buffer_spi_word_survives_a_pen_move_between_bytes)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    rl_nds_input in = {.touch = true, .touch_x = 68, .touch_y = 80};
    rl_nds_set_input(t->m, &in);
    tsc_page(t, 0xFC);
    tsc(t, true, 3);
    unsigned hi = tsc(t, true, 0);
    CHECK_EQ(hi, 0x84);
    in.touch_x = 201;
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(tsc(t, true, 0), 0x40);
    CHECK_EQ(tsc(t, true, 0), 0x0C);
    CHECK_EQ(tsc(t, false, 0), 0x90);
    tsc(t, true, 3);
    CHECK_EQ(tsc(t, false, 0), 0x0C);
    in.touch_x = 68;
    rl_nds_set_input(t->m, &in);
    CHECK_EQ(tsc_read1(t, 0xFC, 2), 0x40);
}

TEST(tsc_software_hold_retains_buffered_samples)
{
    static const struct {
        uint8_t control, x;
        uint16_t expected;
    } cases[] = {
        {0x00, 11, 0x0B0}, {0x20, 27, 0x1B0}, {0x60, 42, 0x1B0},
        {0x60, 43, 0x1B0}, {0x40, 46, 0x2E0}, {0x00, 50, 0x320},
    };
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    rl_nds_input in = {.touch = true, .touch_y = 80};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        tsc_write1(t, 3, 0x12, cases[i].control);
        in.touch_x = cases[i].x;
        rl_nds_set_input(t->m, &in);
        tsc_page(t, 0xFC);
        tsc(t, true, 3);
        unsigned msb = tsc(t, true, 0);
        unsigned lsb = tsc(t, false, 0);
        CHECK_EQ(((msb << 8) | lsb) & 0x0FFF, cases[i].expected);
    }
}

TEST(tsc_page_ff_index_5_switches_to_the_nds_compatibility_mode)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    CHECK_EQ(r7(t, EXTKEYIN, 2) & 0x40, 0);
    tsc_page(t, 0xFF);
    tsc(t, true, 5 << 1);
    tsc(t, false, 0x00);
    CHECK_EQ(r7(t, EXTKEYIN, 2) & 0x40, 0x40);
    tsc(t, true, 0xD0);
    uint32_t hi = tsc(t, true, 0), lo = tsc(t, false, 0);
    CHECK_EQ(hi, 0);
    CHECK_EQ(lo, 0);
}

TEST(tsc_nds_mode_in_dsi_machine_answers_as_the_ds_does)
{
    ndst *t = ds();
    rl_nds_input in = {.touch = true, .touch_x = 100, .touch_y = 80};
    rl_nds_set_input(t->m, &in);
    tsc(t, true, 0xD0);
    uint32_t ds_hi = tsc(t, true, 0), ds_lo = tsc(t, false, 0);
    uint32_t ds_key = r7(t, EXTKEYIN, 2);
    t = dsi();
    rl_nds_set_input(t->m, &in);
    tsc(t, true, 0xD0);
    CHECK_EQ(tsc(t, true, 0), ds_hi);
    CHECK_EQ(tsc(t, false, 0), ds_lo);
    CHECK_EQ(r7(t, EXTKEYIN, 2), ds_key);
}

static void mic_start(ndst *t, uint16_t cnt)
{
    w7(t, SNDEXCNT, 2, 0x8000);
    w7(t, MIC_CNT, 2, cnt);
}

TEST(sndexcnt_bit_13_writes_only_while_disabled_and_ratio_reads_back)
{
    ndst *t = dsi();
    w7(t, SNDEXCNT, 2, 0xFFFF);
    CHECK_EQ(r7(t, SNDEXCNT, 2), 0xE00F);
    w7(t, SNDEXCNT, 2, 0);
    w7(t, SNDEXCNT, 2, 0xA004);
    CHECK_EQ(r7(t, SNDEXCNT, 2), 0xA004);
    w7(t, SNDEXCNT, 2, 0x4004);
    CHECK_EQ(r7(t, SNDEXCNT, 2), 0x6004);
}

typedef struct test_mic_source {
    unsigned samples;
    uint32_t rate;
} test_mic_source;

static int16_t mic_pattern(void *user, uint32_t rate)
{
    test_mic_source *s = user;
    s->rate = rate;
    return s->samples++ & 1 ? 0x2468 : -0x1234;
}

TEST(mic_sample_clock_is_independent_of_sndex_mix_controls)
{
    static const struct {
        uint16_t sndex, next, format;
        unsigned ticks, rate, words;
    } cases[] = {
        {0x8008, 0xC008, 0, 2048, 32728, 1},
        {0xA008, 0xA004, 0, 1408, 47605, 1},
        {0x8008, 0x8000, 2 | (3 << 2), 8192, 8182, 2},
    };
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    tsc_write1(t, 1, 0x2E, 3);
    tsc_write1(t, 0, 0x51, 0x80);
    tsc_write1(t, 0, 0x52, 0);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        test_mic_source source = {0};
        rl_nds_dsi_set_mic_source(t->m, mic_pattern, &source);
        w7(t, SNDEXCNT, 2, 0);
        w7(t, MIC_CNT, 2, 0);
        w7(t, MIC_CNT, 2, 0x1000);
        w7(t, SNDEXCNT, 2, cases[i].sndex);
        w7(t, MIC_CNT, 2, 0x8000 | cases[i].format);
        advance(t, cases[i].ticks / 2);
        w7(t, SNDEXCNT, 2, cases[i].next);
        CHECK_EQ(r7(t, SNDEXCNT, 2), cases[i].next);
        CHECK_EQ(source.samples, 0);
        advance(t, cases[i].ticks / 2);
        const uint32_t status = r7(t, MIC_CNT, 2);
        CHECK_EQ(source.samples, 1);
        CHECK_EQ(source.rate, cases[i].rate);
        CHECK_EQ(status & 0x100, cases[i].words == 2 ? 0x100 : 0);
        if (cases[i].words == 2)
            advance(t, cases[i].ticks);
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0x100, 0);
        CHECK_EQ(r7(t, MIC_DATA, 4), cases[i].words == 2 ? 0x2468EDCCu : 0xEDCCEDCCu);
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0x100, 0x100);
        rl_nds_dsi_set_mic_source(t->m, NULL, NULL);
    }
}

TEST(mic_fifo_packs_signed_capture_only_when_codec_is_enabled_and_unmuted)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    test_mic_source source = {0};
    rl_nds_dsi_set_mic_source(t->m, mic_pattern, &source);
    mic_start(t, 0x8000 | 2);
    advance(t, 4096);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0);
    CHECK_EQ(source.samples, 0);
    tsc_write1(t, 1, 0x2E, 3);
    tsc_write1(t, 0, 0x51, 0x80);
    tsc_write1(t, 0, 0x52, 0);
    advance(t, 4096);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0x2468EDCCu);
    CHECK_EQ(source.samples, 2);
    CHECK_EQ(source.rate, 32728);
    w7(t, SNDEXCNT, 2, 0xC000);
    w7(t, MIC_CNT, 2, 0);
    w7(t, MIC_CNT, 2, 0x8000);
    advance(t, 2048);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0xEDCCEDCCu);
    CHECK_EQ(source.samples, 3);
    tsc_write1(t, 0, 0x52, 0x80);
    advance(t, 2048);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0);
    CHECK_EQ(source.samples, 3);
}

static int16_t mic_gain_pattern(void *user, uint32_t rate)
{
    (void)rate;
    unsigned *samples = user;
    return (*samples)++ & 1 ? -4096 : 4096;
}

TEST(tsc_adc_coarse_gain_is_signed_and_does_not_wrap_on_overload)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    unsigned samples = 0;
    rl_nds_dsi_set_mic_source(t->m, mic_gain_pattern, &samples);
    tsc_write1(t, 1, 0x2E, 3);
    tsc_write1(t, 0, 0x51, 0x80);
    tsc_write1(t, 0, 0x52, 0);
    tsc_write1(t, 0, 0x53, 0x0C);
    mic_start(t, 0x8000 | 2);
    advance(t, 4096);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0xE0131FEDu);
    tsc_write1(t, 0, 0x53, 0x74);
    advance(t, 4096);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0xF7FB0805u);
    tsc_write1(t, 0, 0x53, 0x28);
    advance(t, 4096);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0x80007FFFu);
    w7(t, MIC_CNT, 2, 0);
    tsc_write1(t, 0, 0x53, 0);
    tsc_write1(t, 0, 0x52, 0x40);
    w7(t, MIC_CNT, 2, 0x8000 | 2);
    advance(t, 4096);
    CHECK_EQ(r7(t, MIC_DATA, 4), 0xF0B80F48u);
}

TEST(mic_fifo_fills_at_the_sample_rate_with_half_full_irq_and_overrun)
{
    ndst *t = dsi();
    w7(t, IE2, 4, 0x4000);
    mic_start(t, 0x8000 | 2 | 3u << 13);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0x100);
    advance(t, 2048 * 15);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0);
    CHECK_EQ(r7(t, IF2, 4) & 0x4000, 0);
    advance(t, 2048);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0x200);
    CHECK_EQ(r7(t, IF2, 4) & 0x4000, 0x4000);
    advance(t, 2048 * 16);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0x600);
    advance(t, 2048 * 4);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0xE00);
    advance(t, 2048 * 40);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0xE00);
    for (unsigned i = 0; i < 16; i++)
        CHECK_EQ(r7(t, MIC_DATA, 4), 0);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0x900);
    advance(t, 2048 * 40);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0x900);
    w7(t, MIC_CNT, 2, 0x8000 | 0x1000);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0x900);
    w7(t, MIC_CNT, 2, 0);
    w7(t, MIC_CNT, 2, 0x1000);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00, 0x100);
}

static int16_t mic_fifo_ramp(void *user, uint32_t rate)
{
    (void)rate;
    unsigned n = (*(unsigned *)user)++;
    int16_t sample = (int16_t)(0x1200u + n);
    return n & 1 ? (int16_t)-sample : sample;
}

TEST(mic_fifo_retains_order_and_signed_samples_after_overrun)
{
    static const struct { unsigned format, samples_per_word; } cases[] = {{0, 1}, {2, 2}};
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    tsc_write1(t, 1, 0x2E, 3);
    tsc_write1(t, 0, 0x51, 0x80);
    tsc_write1(t, 0, 0x52, 0);
    unsigned n = 0;
    rl_nds_dsi_set_mic_source(t->m, mic_fifo_ramp, &n);
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; ++c) {
        unsigned stride = cases[c].samples_per_word;
        w7(t, MIC_CNT, 2, 0);
        w7(t, MIC_CNT, 2, 0x1000);
        n = 0;
        mic_start(t, (uint16_t)(0x8000u | cases[c].format));
        advance(t, 16 * stride * 2048);
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00u, 0x600u);
        advance(t, stride * 2048);
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00u, 0xE00u);
        for (unsigned word = 0; word < 16; ++word) {
            unsigned i = word * stride;
            uint32_t magnitude = 0x1200u + i;
            uint32_t lo = i & 1 ? (0u - magnitude) & 0xFFFFu : magnitude;
            uint32_t hi = stride == 1 ? lo : (0u - magnitude - 1u) & 0xFFFFu;
            CHECK_EQ(r7(t, MIC_DATA, 4), lo | hi << 16);
            if (word == 7 || word == 8)
                CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00u, word == 7 ? 0xA00u : 0x800u);
        }
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00u, 0x900u);
        advance(t, 4 * stride * 2048);
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0xF00u, 0x900u);
        w7(t, MIC_CNT, 2, (uint16_t)(0x9000u | cases[c].format));
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0x1F00u, 0x900u);
        w7(t, MIC_CNT, 2, 0);
        w7(t, MIC_CNT, 2, (uint16_t)(0x9000u | cases[c].format));
        CHECK_EQ(r7(t, MIC_CNT, 2) & 0x1F00u, 0x100u);
        n = 0;
        advance(t, stride * 2048);
        CHECK_EQ(r7(t, MIC_DATA, 4), stride == 1 ? 0x12001200u : 0xEDFF1200u);
    }
}

TEST(mic_rate_divider_i2s_frequency_and_stereo_format_set_the_fill_speed)
{
    ndst *t = dsi();
    mic_start(t, 0x8000 | 0);
    advance(t, 2048 * 8);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0x200, 0x200);
    w7(t, MIC_CNT, 2, 0);
    w7(t, MIC_CNT, 2, 0x1000);
    w7(t, SNDEXCNT, 2, 0);
    w7(t, SNDEXCNT, 2, 0x2000);
    w7(t, SNDEXCNT, 2, 0xA000);
    w7(t, MIC_CNT, 2, 0x8000 | 2);
    advance(t, 1408 * 15);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0x200, 0);
    advance(t, 1408);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0x200, 0x200);
    w7(t, MIC_CNT, 2, 0);
    w7(t, MIC_CNT, 2, 0x1000);
    w7(t, MIC_CNT, 2, 0x8000 | 2 | 3 << 2);
    advance(t, 1408 * 4 * 15);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0x200, 0);
    advance(t, 1408 * 4);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0x200, 0x200);
}

TEST(dsi_mic_rate_divider_scales_both_i2s_clocks)
{
    static const uint16_t ticks[2][4] = {{2048, 4096, 6144, 8192}, {1408, 2816, 4224, 5632}};
    ndst *t = dsi();
    for (unsigned clock = 0; clock < 2; ++clock) {
        for (unsigned divider = 0; divider < 4; ++divider) {
            w7(t, SNDEXCNT, 2, 0);
            w7(t, MIC_CNT, 2, 0);
            w7(t, MIC_CNT, 2, 0x1000);
            w7(t, SNDEXCNT, 2, 0x8000u | clock << 13);
            w7(t, MIC_CNT, 2, 0x8000u | divider << 2);
            CHECK_EQ(r7(t, MIC_CNT, 2) & 0x010Cu, 0x0100u | divider << 2);
            advance(t, ticks[clock][divider] - 2u);
            CHECK_EQ(r7(t, MIC_CNT, 2) & 0x0100u, 0x0100u);
            advance(t, 2);
            CHECK_EQ(r7(t, MIC_CNT, 2) & 0x0100u, 0);
            CHECK_EQ(r7(t, MIC_DATA, 4), 0);
        }
    }
}

TEST(mic_stops_while_sndexcnt_is_disabled_or_the_format_is_none)
{
    ndst *t = dsi();
    w7(t, MIC_CNT, 2, 0x8000 | 2);
    advance(t, 2048 * 40);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0x100, 0x100);
    w7(t, SNDEXCNT, 2, 0x8000);
    w7(t, MIC_CNT, 2, 0x8000 | 3);
    advance(t, 2048 * 40);
    CHECK_EQ(r7(t, MIC_CNT, 2) & 0x100, 0x100);
}

TEST(mic_half_full_starts_an_ndma_block_of_eight_words)
{
    ndst *t = dsi();
    for (unsigned i = 0; i < 8; i++)
        w7(t, 0x03800200u + 4 * i, 4, 0xFFFFFFFFu);
    w7(t, NDMA7(0), 4, MIC_DATA);
    w7(t, NDMA7(1), 4, 0x03800200u);
    w7(t, NDMA7(2), 4, 8);
    w7(t, NDMA7(3), 4, 8);
    w7(t, NDMA7(6), 4, 0x80000000u | 0xCu << 24 | 2u << 13 | 3u << 16);
    mic_start(t, 0x8000 | 2);
    advance(t, 2048 * 40);
    CHECK_EQ(r7(t, NDMA7(6), 4) & 0x80000000u, 0);
    for (unsigned i = 0; i < 8; i++)
        CHECK_EQ(r7(t, 0x03800200u + 4 * i, 4), 0);
}

TEST(mic_ndma_copies_successive_signed_eight_word_blocks)
{
    ndst *t = dsi();
    rl_nds_dsi_set_tsc_mode(t->m, true);
    tsc_write1(t, 1, 0x2E, 3);
    tsc_write1(t, 0, 0x51, 0x80);
    tsc_write1(t, 0, 0x52, 0);
    unsigned n = 0;
    rl_nds_dsi_set_mic_source(t->m, mic_fifo_ramp, &n);
    const uint32_t destination = 0x03800200u;
    const uint32_t control = 0x80000000u | 0xCu << 24 | 2u << 13 | 3u << 16;
    for (unsigned i = 0; i < 17; ++i)
        w7(t, destination + i * 4, 4, 0xDEADBEEFu);
    w7(t, NDMA7(0), 4, MIC_DATA);
    w7(t, NDMA7(1), 4, destination);
    w7(t, NDMA7(2), 4, 16);
    w7(t, NDMA7(3), 4, 8);
    w7(t, NDMA7(6), 4, control);
    mic_start(t, 0x8002);
    for (unsigned block = 0; block < 2; ++block) {
        advance(t, (block ? 14 : 15) * 2048);
        unsigned first = 8 * block;
        CHECK_EQ(r7(t, destination + first * 4, 4), 0xDEADBEEFu);
        CHECK_EQ(r7(t, NDMA7(6), 4) & 0x80000000u, 0x80000000u);
        advance(t, 2 * 2048);
        const uint32_t busy = r7(t, NDMA7(6), 4) & 0x80000000u;
        CHECK_EQ(n, 17 + 16 * block);
        for (unsigned i = first; i < first + 8; ++i) {
            uint32_t lo = 0x1200u + 2 * i;
            uint32_t hi = (0u - lo - 1u) & 0xFFFFu;
            CHECK_EQ(r7(t, destination + i * 4, 4), lo | hi << 16);
        }
        CHECK_EQ(r7(t, destination + (first + 8) * 4, 4), 0xDEADBEEFu);
        CHECK_EQ(busy, block ? 0 : 0x80000000u);
    }
    CHECK(!rl_nds_stop_reason(t->m));
}

TEST(gpio_reads_the_pins_and_a_falling_edge_raises_if2)
{
    ndst *t = dsi();
    CHECK_EQ(r7(t, GPIO, 4), 0x000000D7u);
    w7(t, GPIO, 4, 0x10000000u);
    CHECK_EQ(r7(t, IF2, 4) & 0x10, 0);
    w7(t, GPIO, 4, 0x10000000u | 0x10u << 8);
    CHECK_EQ(r7(t, GPIO, 4), 0x10001000u | 0xC7u);
    CHECK_EQ(r7(t, IF2, 4) & 0x10, 0x10);
}

TEST(gpio_rising_edge_select_and_enable_gate_the_interrupt)
{
    ndst *t = dsi();
    w7(t, GPIO, 4, 0x10u << 8 | 0x10u << 16 | 0x10u << 24);
    CHECK_EQ(r7(t, IF2, 4) & 0x10, 0);
    w7(t, GPIO, 4, 0x10u << 8 | 0x10u << 16 | 0x10u << 24 | 0x10u);
    CHECK_EQ(r7(t, IF2, 4) & 0x10, 0x10);
    w7(t, IF2, 4, 0x10);
    w7(t, GPIO, 4, 0x10u << 8 | 0x10u << 16);
    w7(t, GPIO, 4, 0x10u << 8 | 0x10u << 16 | 0x10u);
    CHECK_EQ(r7(t, IF2, 4) & 0x10, 0);
}

TEST(gpio_wifi_register_and_the_scfg_ext7_gate)
{
    ndst *t = dsi();
    w7(t, GPIO_WIFI, 2, 0xFFFF);
    CHECK_EQ(r7(t, GPIO_WIFI, 2), 0x0101);
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(1u << 23));
    CHECK_EQ(r7(t, GPIO, 4), 0);
    CHECK_EQ(r7(t, GPIO_WIFI, 2), 0);
    w7(t, GPIO_WIFI, 2, 0);
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u);
    CHECK_EQ(r7(t, GPIO_WIFI, 2), 0x0101);
}

TEST(microphone_and_sndexcnt_registers_close_with_scfg_ext7_bits_20_and_21)
{
    ndst *t = dsi();
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(1u << 20));
    w7(t, SNDEXCNT, 2, 0x8004);
    w7(t, MIC_CNT, 2, 0x8000);
    CHECK_EQ(r7(t, MIC_CNT, 2), 0);
    CHECK_EQ(r7(t, SNDEXCNT, 2), 0x8004);
    rl_nds_dsi_set_ext(t->m, 0x8307F100u, 0x93FFFB06u & ~(1u << 21));
    CHECK_EQ(r7(t, SNDEXCNT, 2), 0);
}

TEST(console_id_is_relifts_own_value_gated_by_scfg_rom_bit_10_and_arm7_only)
{
    ndst *t = dsi();
    CHECK_EQ(r7(t, CONSOLE_ID, 4), 0x494C4552u);
    CHECK_EQ(r7(t, CONSOLE_ID + 4, 4), 0x00005446u);
    CHECK_EQ(r7(t, CONSOLE_FLAG, 4), 0);
    CHECK_EQ(r9(t, CONSOLE_ID, 4), 0);
    w7(t, CONSOLE_ID, 4, 0x12345678u);
    CHECK_EQ(r7(t, CONSOLE_ID, 4), 0x494C4552u);
    rl_nds_dsi_set_console_id(t->m, 0x0102030405060708ull);
    CHECK_EQ(r7(t, CONSOLE_ID, 4), 0x05060708u);
    w7(t, SCFG_ROM, 4, 0x400);
    CHECK_EQ(r7(t, CONSOLE_ID, 4), 0);
    CHECK_EQ(r7(t, CONSOLE_ID + 4, 4), 0);
    CHECK_EQ(r7(t, CONSOLE_FLAG, 4), 0);
}

TEST(ds_mode_answers_zero_to_all_of_them_and_ignores_writes)
{
    ndst *t = ds();
    w7(t, I2C, 2, 0x4Au | (START | GO) << 8);
    w7(t, MIC_CNT, 2, 0x8000);
    w7(t, SNDEXCNT, 2, 0x8000);
    w7(t, GPIO, 4, 0xFFFFFFFFu);
    CHECK_EQ(r7(t, I2C, 2), 0);
    CHECK_EQ(r7(t, MIC_CNT, 2), 0);
    CHECK_EQ(r7(t, SNDEXCNT, 2), 0);
    CHECK_EQ(r7(t, GPIO, 4), 0);
    CHECK_EQ(r7(t, CONSOLE_ID, 4), 0);
}

TEST(i2c_idle_control_preserves_transmit_ack_and_does_not_start_a_byte)
{
    static const struct {
        uint8_t device, start_control, before, write, after;
    } cases[] = {
        {0x4A, STOP | 4, STOP | 4 | ACK, IRQ, IRQ | ACK},
        {0x4A, STOP | 4, STOP | 4 | ACK, 0, ACK},
        {0x94, START, START, IRQ | ACK, IRQ},
        {0x94, START, START, ACK, 0},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ndst *t = dsi();
        const uint8_t command = cases[i].start_control;
        if (command != START)
            CHECK(i2c(t, START, cases[i].device) & ACK << 8);
        const uint32_t v = i2c(t, command, cases[i].device);
        CHECK_EQ(v >> 8, cases[i].before);
        w7(t, I2C + 1, 1, cases[i].write);
        CHECK_EQ(r7(t, I2C, 2), (v & 255u) | ((uint32_t)cases[i].after << 8));
        advance(t, 1600);
        CHECK_EQ(r7(t, I2C, 2), (v & 255u) | ((uint32_t)cases[i].after << 8));
        CHECK_EQ(r7(t, IF2, 4) & 0x2000, 0);
    }
}
