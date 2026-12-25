/**
 * @file pcm_test.c
 * @brief The RF5C164: registers, wave RAM banking, step accumulation, the loop
 * marker, the pan and envelope mix, the clamp, catch-up timing, the sample
 * buffer, save states, and one fixed script checked against a by-hand model.
 */
#include "pcm.h"
#include "runner.h"

static segacd_pcm dev;

static void w(unsigned reg, uint8_t v)
{
    segacd_pcm_write(&dev, 0xFF0001u + 2u * reg, v);
}

static uint8_t r(unsigned reg)
{
    return segacd_pcm_read(&dev, 0xFF0001u + 2u * reg);
}

static void ram_set(unsigned idx, uint8_t v)
{
    w(7, 0x80u | (idx >> 12));
    segacd_pcm_write(&dev, 0xFF2001u + 2u * (idx & 0xFFFu), v);
}

static void select_channel(unsigned c)
{
    w(7, 0xC0u | c);
}

static void setup(unsigned c, uint8_t env, uint8_t pan, uint16_t step)
{
    select_channel(c);
    w(0, env);
    w(1, pan);
    w(2, step & 0xFFu);
    w(3, step >> 8);
    w(4, 0);
    w(5, 0);
    w(6, 0);
}

static void on(uint8_t mask_off)
{
    w(8, mask_off);
}

static segacd_pcm_sample take(void)
{
    segacd_pcm_sample s = {-9.0, -9.0};
    segacd_pcm_drain(&dev, &s, 1);
    return s;
}

static int lv(double x)
{
    return (int)(x * 32768.0 + (x < 0 ? -0.5 : 0.5));
}

static void run(unsigned n)
{
    segacd_pcm_catch_up(&dev, (dev.s.samples + n) * SEGACD_PCM_DIV);
}

TEST(reset_is_silent_and_defaults_pan)
{
    segacd_pcm_reset(&dev);
    CHECK_EQ(dev.s.enable, 0);
    for (unsigned i = 0; i < 8; i++) {
        CHECK_EQ(dev.s.ch[i].pan, 0xFF);
        CHECK_EQ(dev.s.ch[i].enable, 0);
    }
    segacd_pcm_catch_up(&dev, 383);
    CHECK_EQ(dev.count, 0);
    segacd_pcm_catch_up(&dev, 384);
    CHECK_EQ(dev.count, 1);
    segacd_pcm_sample s = take();
    CHECK(s.left == 0.0 && s.right == 0.0);
}

TEST(register_writes_land_in_the_selected_channel)
{
    segacd_pcm_reset(&dev);
    select_channel(3);
    CHECK_EQ(dev.s.channel, 3);
    CHECK_EQ(dev.s.enable, 1);
    w(0, 0x21);
    w(1, 0x5A);
    w(2, 0x34);
    w(3, 0x12);
    w(4, 0x78);
    w(5, 0x56);
    w(6, 0x9C);
    CHECK_EQ(dev.s.ch[3].envelope, 0x21);
    CHECK_EQ(dev.s.ch[3].pan, 0x5A);
    CHECK_EQ(dev.s.ch[3].step, 0x1234);
    CHECK_EQ(dev.s.ch[3].loop, 0x5678);
    CHECK_EQ(dev.s.ch[3].start, 0x9C);
    CHECK_EQ(dev.s.ch[3].address, 0x9Cu << 19);
    CHECK_EQ(dev.s.ch[0].envelope, 0);
    CHECK_EQ(dev.s.ch[0].pan, 0xFF);
    w(7, 0x05);
    CHECK_EQ(dev.s.bank, 5);
    CHECK_EQ(dev.s.channel, 3);
    CHECK_EQ(dev.s.enable, 0);
}

TEST(even_bytes_and_unmapped_registers_read_ff)
{
    segacd_pcm_reset(&dev);
    select_channel(0);
    segacd_pcm_write(&dev, 0xFF0000u, 0x55);
    CHECK_EQ(dev.s.ch[0].envelope, 0);
    CHECK_EQ(segacd_pcm_read(&dev, 0xFF0000u), 0xFF);
    CHECK_EQ(r(0), 0xFF);
    CHECK_EQ(r(9), 0xFF);
    CHECK_EQ(r(0x20), 0xFF);
}

TEST(wave_ram_window_is_bank_selected)
{
    segacd_pcm_reset(&dev);
    ram_set(0x0005, 0x11);
    ram_set(0x1005, 0x22);
    ram_set(0xF005, 0x33);
    CHECK_EQ(dev.s.ram[0x0005], 0x11);
    CHECK_EQ(dev.s.ram[0x1005], 0x22);
    CHECK_EQ(dev.s.ram[0xF005], 0x33);
    w(7, 0x01);
    CHECK_EQ(segacd_pcm_read(&dev, 0xFF2001u + 10u), 0x22);
    w(7, 0x0F);
    CHECK_EQ(segacd_pcm_read(&dev, 0xFF2001u + 10u), 0x33);
    w(7, 0x00);
    CHECK_EQ(segacd_pcm_read(&dev, 0xFF2001u + 10u), 0x11);
    CHECK_EQ(segacd_pcm_read(&dev, 0xFF2000u + 10u), 0xFF);
}

TEST(sign_magnitude_samples_mix_with_env_and_pan)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0xC0);
    ram_set(1, 0x05);
    setup(0, 0x20, 0xFF, 0x0800);
    on(0xFE);
    run(1);
    CHECK_EQ(dev.count, 1);
    segacd_pcm_sample a = take();
    CHECK_EQ(lv(a.left), 240);
    CHECK_EQ(lv(a.right), 240);
    run(1);
    segacd_pcm_sample b = take();
    CHECK_EQ(lv(b.left), -32);
    CHECK_EQ(lv(b.right), -32);
}

TEST(chip_enable_gates_the_output)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0xC0);
    setup(0, 0x20, 0xFF, 0);
    on(0xFE);
    w(7, 0x00);
    run(2);
    segacd_pcm_sample g[2];
    CHECK_EQ(segacd_pcm_drain(&dev, g, 2), 2);
    CHECK(g[0].left == 0.0 && g[1].right == 0.0);
    w(7, 0x80);
    run(1);
    segacd_pcm_sample a = take();
    CHECK_EQ(lv(a.left), 240);
    CHECK_EQ(lv(a.right), 240);
}

TEST(pan_nibbles_set_left_and_right)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0xC0);
    setup(0, 0x20, 0x80, 0);
    on(0xFE);
    run(1);
    segacd_pcm_sample a = take();
    CHECK_EQ(lv(a.left), 0);
    CHECK_EQ(lv(a.right), 128);
    select_channel(0);
    w(1, 0x0F);
    run(1);
    a = take();
    CHECK_EQ(lv(a.left), 240);
    CHECK_EQ(lv(a.right), 0);
}

TEST(step_accumulates_in_eleven_bit_fractions)
{
    segacd_pcm_reset(&dev);
    for (unsigned i = 0; i < 4; i++) {
        ram_set(i, (uint8_t)(0x80u | (i * 0x10u + 0x10u)));
    }
    setup(0, 0xFF, 0xFF, 0x0400);
    on(0xFE);
    run(1);
    CHECK_EQ(r(0x10), 0);
    CHECK_EQ(dev.s.ch[0].address, 0x400u);
    run(1);
    CHECK_EQ(dev.s.ch[0].address, 0x800u);
    CHECK_EQ(r(0x10), 1);
    run(6);
    CHECK_EQ(dev.s.ch[0].address, 0x2000u);
    CHECK_EQ(r(0x10), 4);
    CHECK_EQ(r(0x11), 0);
    segacd_pcm_sample s[8];
    CHECK_EQ(segacd_pcm_drain(&dev, s, 8), 8);
    double v[4] = {0x10, 0x20, 0x30, 0x40};
    for (unsigned n = 0; n < 6; n++) {
        int expect = (((int)(v[n >> 1] * 255 * 15) >> 5) >> 2 & ~15);
        CHECK_EQ(lv(s[n].left), expect);
    }
}

TEST(loop_marker_jumps_to_the_loop_start)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0x90);
    ram_set(1, 0xA0);
    ram_set(2, 0xFF);
    setup(0, 0x20, 0xFF, 0x0800);
    select_channel(0);
    w(4, 1);
    on(0xFE);
    run(6);
    segacd_pcm_sample s[6];
    CHECK_EQ(segacd_pcm_drain(&dev, s, 6), 6);
    CHECK_EQ(lv(s[0].left), 48);
    for (unsigned i = 1; i < 6; i++) {
        CHECK_EQ(lv(s[i].left), 112);
    }
}

TEST(loop_onto_a_marker_is_silent)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0xFF);
    setup(0, 0xFF, 0xFF, 0x0800);
    on(0xFE);
    run(3);
    segacd_pcm_sample s[3];
    CHECK_EQ(segacd_pcm_drain(&dev, s, 3), 3);
    for (unsigned i = 0; i < 3; i++) {
        CHECK(s[i].left == 0.0 && s[i].right == 0.0);
    }
}

TEST(start_address_loads_only_while_the_channel_is_off)
{
    segacd_pcm_reset(&dev);
    select_channel(1);
    w(6, 0x02);
    CHECK_EQ(dev.s.ch[1].address, 0x100000u);
    CHECK_EQ(r(0x12), 0x00);
    CHECK_EQ(r(0x13), 0x02);
    on(0xFD);
    w(6, 0x07);
    CHECK_EQ(dev.s.ch[1].address, 0x100000u);
    on(0xFF);
    CHECK_EQ(dev.s.ch[1].address, 0x380000u);
    CHECK_EQ(dev.s.ch[1].enable, 0);
}

TEST(channels_sum_and_the_sum_clamps)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0xFE);
    for (unsigned c = 0; c < 3; c++) {
        setup(c, 0xFF, 0xFF, 0);
    }
    on(0xF8);
    run(1);
    segacd_pcm_sample s = take();
    CHECK_EQ(lv(s.left), 8176);
    CHECK_EQ(lv(s.right), 8176);
    on(0xFC);
    run(1);
    s = take();
    CHECK_EQ(lv(s.left), 7520);
    ram_set(0, 0xFE);
    for (unsigned c = 3; c < 8; c++) {
        setup(c, 0xFF, 0xFF, 0);
    }
    on(0x00);
    run(1);
    s = take();
    CHECK_EQ(lv(s.left), 8176);
}

TEST(negative_sums_clamp_at_the_low_end)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0x7E);
    for (unsigned c = 0; c < 8; c++) {
        setup(c, 0xFF, 0xFF, 0);
    }
    on(0x00);
    on(0xFE);
    run(1);
    segacd_pcm_sample s = take();
    CHECK_EQ(lv(s.left), -3776);
    on(0x00);
    run(1);
    s = take();
    CHECK_EQ(lv(s.left), -8192);
}

TEST(catch_up_makes_samples_at_the_clock_and_the_buffer_drops_oldest)
{
    segacd_pcm_reset(&dev);
    segacd_pcm_catch_up(&dev, 384 * 10 + 383);
    CHECK_EQ(dev.count, 10);
    CHECK_EQ(dev.s.samples, 10);
    segacd_pcm_catch_up(&dev, 384 * (SEGACD_PCM_BUF + 5));
    CHECK_EQ(dev.count, SEGACD_PCM_BUF);
    CHECK_EQ(dev.dropped, 5);
    segacd_pcm_sample s[SEGACD_PCM_BUF + 1];
    CHECK_EQ(segacd_pcm_drain(&dev, s, SEGACD_PCM_BUF + 1), SEGACD_PCM_BUF);
    CHECK_EQ(dev.count, 0);
}

TEST(save_and_restore_continue_identically)
{
    segacd_pcm_reset(&dev);
    ram_set(0, 0xC0);
    ram_set(1, 0x83);
    ram_set(2, 0x0A);
    setup(0, 0x40, 0xA5, 0x0A00);
    on(0xFE);
    run(3);
    static segacd_pcm_state st;
    segacd_pcm_save(&dev, &st);
    run(5);
    segacd_pcm_sample a[8];
    CHECK_EQ(segacd_pcm_drain(&dev, a, 8), 8);
    segacd_pcm_restore(&dev, &st);
    CHECK_EQ(dev.count, 0);
    run(5);
    segacd_pcm_sample b[5];
    CHECK_EQ(segacd_pcm_drain(&dev, b, 5), 5);
    for (unsigned i = 0; i < 5; i++) {
        CHECK(a[3 + i].left == b[i].left && a[3 + i].right == b[i].right);
    }
}

TEST(a_fixed_script_matches_the_by_hand_model)
{
    segacd_pcm_reset(&dev);
    uint8_t wave[16] = {0x80, 0x95, 0xAA, 0xBF, 0xD4, 0xE9, 0x14, 0x29,
                        0x3E, 0xFF, 0x00, 0x7F, 0x81, 0xFF, 0xC8, 0x64};
    for (unsigned i = 0; i < 16; i++) {
        ram_set(i, wave[i]);
    }
    setup(0, 0x37, 0xC3, 0x0C00);
    select_channel(0);
    w(4, 4);
    on(0xFE);
    run(64);
    segacd_pcm_sample s[64];
    CHECK_EQ(segacd_pcm_drain(&dev, s, 64), 64);
    unsigned pos = 0;
    for (unsigned n = 0; n < 64; n++) {
        unsigned idx = pos >> 1;
        int d = wave[idx];
        if (d == 0xFF) {
            pos = 4 * 2;
            d = wave[4];
        } else {
            pos += 3;
        }
        int m = (d & 0x80) ? (d & 0x7F) : -(d & 0x7F);
        int l = ((m * 0x37 * 3) >> 5 >> 2) & ~15;
        int rr = ((m * 0x37 * 12) >> 5 >> 2) & ~15;
        CHECK_EQ(lv(s[n].left), l);
        CHECK_EQ(lv(s[n].right), rr);
    }
}
