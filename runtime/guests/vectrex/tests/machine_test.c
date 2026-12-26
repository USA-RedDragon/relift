/**
 * @file machine_test.c
 * @brief The Vectrex machine on synthetic data. Beam expectations follow
 * MAME's Vectrex analog model (BSD-3-Clause, Mathis Rosenhauer), proven
 * against MAME's own code by check/oracle/vectrex: every analog input and /RAMP
 * and /ZERO act VECTREX_ANALOG_DELAY ticks (12.75 clocks, 8500 ns) after the
 * VIA write, /BLANK acts at once, and one clock of velocity v moves the beam
 * v * 17 units, so a ramp held low for n clocks moves it n steps. Segment times
 * are in quarter clocks. AY expectations
 * follow the AY-3-8912 bus protocol (BDIR+BC1 latch, BDIR write, BC1 read);
 * the comparator, bank and map facts are the console's wiring.
 */
#include "runner.h"
#include "vectrex.h"

#define ORB 0xD000u
#define ORA 0xD001u
#define DDRB 0xD002u
#define DDRA 0xD003u
#define T1CH 0xD005u
#define SR 0xD00Au
#define ACR 0xD00Bu
#define PCR 0xD00Cu
#define IER 0xD00Eu

static vectrex m;
static vectrex_segment segs[512];
static uint8_t sys[VECTREX_SYS_SIZE];
static uint8_t cart[VECTREX_CART_MAX];

static void boot_cart(size_t len)
{
    for (size_t i = 0; i < sizeof sys; i++)
        sys[i] = (uint8_t)(i * 7u + 3u);
    for (size_t i = 0; i < sizeof cart; i++)
        cart[i] = (uint8_t)(i ^ (i >> 8));
    CHECK_EQ(vectrex_init(&m, sys, sizeof sys, cart, len, segs, 512), 0);
}

static void wr(uint16_t a, uint8_t v, uint64_t t) { vectrex_write(&m, a, v, t); }
static uint8_t rd(uint16_t a, uint64_t t) { return vectrex_read(&m, a, t); }

static void boot(void)
{
    boot_cart(0x2000);
    wr(ORB, 0x81, 0);
    wr(DDRB, 0xFF, 0);
    wr(DDRA, 0xFF, 0);
    wr(PCR, 0xEE, 0);
}

static void set_brightness(uint64_t t, uint8_t b)
{
    wr(ORB, 0x84, t);
    wr(ORA, b, t + 1);
    wr(ORB, 0x81, t + 2);
    wr(ORA, 0, t + 3);
}

static void set_vel(uint64_t t, int8_t x, int8_t y)
{
    wr(ORB, 0x80, t);
    wr(ORA, (uint8_t)y, t + 1);
    wr(ORB, 0x81, t + 2);
    wr(ORA, (uint8_t)x, t + 3);
}

static void ramp(uint64_t on, uint64_t off)
{
    wr(ORB, 0x01, on);
    wr(ORB, 0x81, off);
}

static size_t moving(size_t n)
{
    for (size_t i = 0; i < m.beam.count; i++) {
        const vectrex_segment *s = &segs[i];
        if (s->x0 != s->x1 || s->y0 != s->y1) {
            if (n == 0)
                return i;
            n--;
        }
    }
    return (size_t)-1;
}

static size_t moving_count(void)
{
    size_t n = 0;
    for (size_t i = 0; i < m.beam.count; i++)
        if (segs[i].x0 != segs[i].x1 || segs[i].y0 != segs[i].y1)
            n++;
    return n;
}

TEST(horizontal_line_moves_while_the_delayed_ramp_runs)
{
    boot();
    set_brightness(10, 0x40);
    set_vel(20, 16, 0);
    ramp(40, 60);
    vectrex_catch_up(&m, 120);
    CHECK_EQ(moving_count(), 1u);
    const vectrex_segment *s = &segs[moving(0)];
    CHECK_EQ(s->x0, 0);
    CHECK_EQ(s->y0, 0);
    CHECK_EQ(s->x1, 16 * 17 * 20);
    CHECK_EQ(s->y1, 0);
    CHECK_EQ(s->brightness, 0x40u);
    CHECK_EQ(s->start, 40u * 4 + VECTREX_ANALOG_DELAY);
    CHECK_EQ(s->end, 60u * 4 + VECTREX_ANALOG_DELAY);
}

TEST(vertical_line_goes_down_for_negative_y)
{
    boot();
    set_brightness(10, 0x40);
    set_vel(20, 0, -8);
    ramp(40, 60);
    vectrex_catch_up(&m, 120);
    CHECK_EQ(moving_count(), 1u);
    const vectrex_segment *s = &segs[moving(0)];
    CHECK_EQ(s->x1, 0);
    CHECK_EQ(s->y1, -8 * 17 * 20);
}

TEST(diagonal_line_follows_both_velocities)
{
    boot();
    set_brightness(10, 0x40);
    set_vel(20, 16, 8);
    ramp(40, 50);
    vectrex_catch_up(&m, 120);
    CHECK_EQ(moving_count(), 1u);
    const vectrex_segment *s = &segs[moving(0)];
    CHECK_EQ(s->x1, 16 * 17 * 10);
    CHECK_EQ(s->y1, 8 * 17 * 10);
}

TEST(dot_is_one_zero_length_segment_with_its_dwell)
{
    boot();
    set_brightness(10, 0x40);
    vectrex_catch_up(&m, 100);
    CHECK_EQ(m.beam.count, 1u);
    CHECK_EQ(segs[0].x0, segs[0].x1);
    CHECK_EQ(segs[0].y0, segs[0].y1);
    CHECK_EQ(segs[0].start, 11u * 4 + VECTREX_ANALOG_DELAY);
    CHECK_EQ(segs[0].end, 400u);
}

TEST(offset_moves_both_axes_while_the_ramp_runs)
{
    boot();
    set_brightness(10, 0x40);
    wr(ORB, 0x82, 20);
    wr(ORA, 4, 21);
    wr(ORB, 0x81, 22);
    wr(ORA, 0, 23);
    ramp(40, 60);
    vectrex_catch_up(&m, 120);
    CHECK_EQ(moving_count(), 1u);
    const vectrex_segment *s = &segs[moving(0)];
    CHECK_EQ(s->x1, 4 * 17 * 20);
    CHECK_EQ(s->y1, 4 * 17 * 20);
}

TEST(zero_puts_the_beam_at_the_offset_once_and_does_not_hold_it)
{
    boot();
    set_brightness(10, 0x40);
    set_vel(20, 16, 8);
    ramp(40, 50);
    wr(PCR, 0xEC, 60);
    wr(PCR, 0xEE, 65);
    ramp(100, 110);
    vectrex_catch_up(&m, 160);
    CHECK_EQ(moving_count(), 2u);
    const vectrex_segment *a = &segs[moving(0)], *b = &segs[moving(1)];
    CHECK_EQ(a->x1, 16 * 17 * 10);
    CHECK_EQ(b->x0, 0);
    CHECK_EQ(b->y0, 0);
    CHECK_EQ(b->x1, 16 * 17 * 10);
}

TEST(blank_acts_at_once_and_unblank_starts_a_segment_mid_line)
{
    boot();
    wr(PCR, 0xCE, 5);
    set_brightness(10, 0x40);
    set_vel(20, 16, 0);
    wr(ORB, 0x01, 40);
    vectrex_catch_up(&m, 49);
    CHECK_EQ(m.beam.count, 0u);
    wr(PCR, 0xEE, 60);
    wr(ORB, 0x81, 90);
    vectrex_catch_up(&m, 130);
    CHECK_EQ(moving_count(), 1u);
    const vectrex_segment *s = &segs[moving(0)];
    CHECK_EQ(s->start, 60u * 4);
    CHECK_EQ(s->x0, 16 * 17 * 29 / 4);
    CHECK_EQ(s->x1, 16 * 17 * 50);
}

static void corner_pair(uint64_t blank_after_ramp_off, int32_t *gap_x)
{
    boot();
    wr(PCR, 0xCE, 5);
    set_brightness(10, 0x40);
    wr(PCR, 0xEE, 18);
    set_vel(20, 16, 0);
    ramp(40, 60);
    wr(PCR, 0xCE, 60 + blank_after_ramp_off);
    wr(ORB, 0x80, 130);
    wr(ORA, 0, 131);
    wr(ORB, 0x81, 132);
    wr(PCR, 0xEE, 150);
    wr(ORB, 0x80, 151);
    wr(ORA, 0, 152);
    wr(ORB, 0x81, 153);
    wr(ORA, (uint8_t)-16, 154);
    wr(ORB, 0x01, 160);
    wr(ORB, 0x81, 180);
    vectrex_catch_up(&m, 400);
    CHECK_EQ(moving_count(), 2u);
    *gap_x = segs[moving(1)].x0 - segs[moving(0)].x1;
}

TEST(a_line_blanked_before_the_ramp_delay_ends_stops_short_of_the_corner)
{
    int32_t early, late;
    corner_pair(2, &early);
    corner_pair(14, &late);
    CHECK(early > 16 * 17 * 9 && early < 16 * 17 * 11);
    CHECK_EQ(late, 0);
}

TEST(brightness_zero_and_negative_levels_hide_the_beam)
{
    boot();
    set_brightness(10, 0);
    vectrex_catch_up(&m, 30);
    CHECK_EQ(m.beam.count, 0u);
    set_brightness(30, 0x81);
    vectrex_catch_up(&m, 60);
    CHECK_EQ(m.beam.count, 0u);
    set_brightness(60, 0x7F);
    vectrex_catch_up(&m, 90);
    CHECK_EQ(m.beam.count, 1u);
    CHECK_EQ(segs[0].brightness, 0x7Fu);
}

TEST(brightness_follows_the_z_level_per_segment)
{
    boot();
    set_brightness(10, 0x20);
    set_vel(14, 16, 0);
    ramp(30, 40);
    vectrex_catch_up(&m, 80);
    set_brightness(80, 0x60);
    set_vel(84, -16, 0);
    ramp(110, 120);
    vectrex_catch_up(&m, 170);
    CHECK_EQ(moving_count(), 2u);
    CHECK_EQ(segs[moving(0)].brightness, 0x20u);
    CHECK_EQ(segs[moving(1)].brightness, 0x60u);
}

TEST(shift_register_pattern_dashes_the_line)
{
    boot();
    set_brightness(10, 0x40);
    set_vel(20, 4, 0);
    wr(ACR, 0x18, 25);
    wr(ORB, 0x01, 30);
    wr(SR, 0xAA, 50);
    wr(ORB, 0x81, 120);
    vectrex_catch_up(&m, 200);
    size_t lit = moving_count();
    CHECK(lit >= 3);
    for (size_t i = 1; i < lit; i++) {
        const vectrex_segment *a = &segs[moving(i - 1)], *b = &segs[moving(i)];
        CHECK(b->start > a->end);
        CHECK(b->x0 > a->x1);
    }
    const vectrex_segment *last = &segs[moving(lit - 1)];
    CHECK(last->end <= (50 + 20) * 4u);
}

TEST(ay_register_write_and_read_through_bc1_bdir)
{
    boot();
    wr(ORA, 7, 10);
    wr(ORB, 0x99, 11);
    wr(ORB, 0x81, 12);
    wr(ORA, 0x38, 13);
    wr(ORB, 0x91, 14);
    wr(ORB, 0x81, 15);
    wr(ORA, 7, 16);
    wr(ORB, 0x99, 17);
    wr(ORB, 0x81, 18);
    wr(DDRA, 0, 19);
    wr(ORB, 0x89, 20);
    CHECK_EQ(rd(ORA, 21), 0x38u);
    wr(ORB, 0x81, 22);
    wr(DDRA, 0xFF, 23);
    wr(ORA, 1, 24);
    wr(ORB, 0x99, 25);
    wr(ORB, 0x81, 26);
    wr(ORA, 0x0A, 27);
    wr(ORB, 0x91, 28);
    wr(ORB, 0x81, 29);
    wr(ORA, 1, 30);
    wr(ORB, 0x99, 31);
    wr(ORB, 0x81, 32);
    wr(DDRA, 0, 33);
    wr(ORB, 0x89, 34);
    CHECK_EQ(rd(ORA, 35), 0x0Au);
    CHECK_EQ(m.ay.s.psg.reg[1], 0x0Au);
}

TEST(ay_without_bc1_does_not_drive_the_bus)
{
    boot();
    wr(DDRA, 0, 5);
    CHECK_EQ(rd(ORA, 6), 0xFFu);
}

TEST(ay_port_reads_the_eight_buttons_active_low)
{
    boot();
    vectrex_input in = {{0x05, 0x08}, {0, 0}, {0, 0}};
    vectrex_set_input(&m, 5, &in);
    wr(ORA, 14, 10);
    wr(ORB, 0x99, 11);
    wr(ORB, 0x81, 12);
    wr(DDRA, 0, 13);
    wr(ORB, 0x89, 14);
    CHECK_EQ(rd(ORA, 15), (uint8_t)~(0x05u | 0x80u));
    in.buttons[0] = 0;
    in.buttons[1] = 0;
    vectrex_set_input(&m, 20, &in);
    CHECK_EQ(rd(ORA, 21), 0xFFu);
}

TEST(ay_makes_one_sample_per_8_clocks)
{
    boot();
    vectrex_catch_up(&m, 80);
    CHECK_EQ(m.ay.count, 10u);
    CHECK_EQ(vectrex_ay_next(&m.ay), 88u);
}

TEST(joystick_comparator_compares_the_dac_with_the_selected_pot)
{
    boot();
    wr(DDRB, 0xDF, 1);
    vectrex_input in = {{0, 0}, {50, -20}, {-70, 100}};
    vectrex_set_input(&m, 2, &in);
    wr(ORB, 0x80, 3);
    wr(ORA, 40, 4);
    CHECK((rd(ORB, 5) & 0x20u) != 0);
    wr(ORA, 60, 6);
    CHECK((rd(ORB, 7) & 0x20u) == 0);
    wr(ORA, 50, 8);
    CHECK((rd(ORB, 9) & 0x20u) == 0);
    wr(ORB, 0x82, 10);
    wr(ORA, (uint8_t)(int8_t)-80, 11);
    CHECK((rd(ORB, 12) & 0x20u) != 0);
    wr(ORA, (uint8_t)(int8_t)-60, 13);
    CHECK((rd(ORB, 14) & 0x20u) == 0);
    wr(ORB, 0x84, 15);
    wr(ORA, (uint8_t)(int8_t)-30, 16);
    CHECK((rd(ORB, 17) & 0x20u) != 0);
    wr(ORA, (uint8_t)(int8_t)-10, 18);
    CHECK((rd(ORB, 19) & 0x20u) == 0);
    wr(ORB, 0x86, 20);
    wr(ORA, 90, 21);
    CHECK((rd(ORB, 22) & 0x20u) != 0);
    wr(ORA, 110, 23);
    CHECK((rd(ORB, 24) & 0x20u) == 0);
}

TEST(joystick_pot_holds_its_value_while_the_mux_is_off)
{
    boot();
    wr(DDRB, 0xDF, 1);
    vectrex_input in = {{0, 0}, {50, 0}, {0, 0}};
    vectrex_set_input(&m, 2, &in);
    wr(ORB, 0x80, 3);
    wr(ORB, 0x81, 4);
    in.x[0] = -100;
    vectrex_set_input(&m, 5, &in);
    wr(ORA, 40, 6);
    CHECK((rd(ORB, 7) & 0x20u) != 0);
}

TEST(pb6_selects_the_half_of_a_64k_cartridge)
{
    boot_cart(0x10000);
    wr(ORB, 0x01, 0);
    wr(DDRB, 0xFF, 1);
    CHECK_EQ(rd(0x0000, 2), cart[0]);
    CHECK_EQ(rd(0x1234, 2), cart[0x1234]);
    wr(ORB, 0x41, 3);
    CHECK_EQ(rd(0x0000, 4), cart[0x8000]);
    CHECK_EQ(rd(0x1234, 4), cart[0x9234]);
    wr(ORB, 0x01, 5);
    CHECK_EQ(rd(0x1234, 6), cart[0x1234]);
}

TEST(a_small_cartridge_mirrors_and_a_missing_one_reads_open_bus)
{
    boot_cart(0x2000);
    CHECK_EQ(rd(0x2005, 0), cart[5]);
    CHECK_EQ(rd(0x7FFF, 0), cart[0x1FFF]);
    boot_cart(0);
    CHECK_EQ(rd(0x0000, 0), 0xFFu);
}

TEST(ram_is_1k_mirrored_across_c800_to_cfff)
{
    boot();
    wr(0xC800, 0x5A, 0);
    CHECK_EQ(rd(0xCC00, 0), 0x5Au);
    wr(0xCFFF, 0xA5, 0);
    CHECK_EQ(rd(0xCBFF, 0), 0xA5u);
    CHECK_EQ(rd(0xC7FF, 0), 0xFFu);
    CHECK_EQ(rd(0x8000, 0), 0xFFu);
}

TEST(via_registers_mirror_across_d000_to_d7ff)
{
    boot();
    wr(0xD0F3, 0xAA, 1);
    CHECK_EQ(rd(DDRA, 2), 0xAAu);
    CHECK_EQ(rd(0xD7F3, 2), 0xAAu);
    wr(0xD7E2, 0x0F, 3);
    CHECK_EQ(rd(DDRB, 4), 0x0Fu);
}

TEST(d800_selects_ram_and_via_reads_win_writes_go_to_both)
{
    boot();
    wr(0xD803, 0xAA, 1);
    CHECK_EQ(rd(DDRA, 2), 0xAAu);
    CHECK_EQ(rd(0xD803, 2), 0xAAu);
    CHECK_EQ(rd(0xC803, 2), 0xAAu);
    wr(0xCC03, 0x11, 3);
    CHECK_EQ(rd(DDRA, 4), 0xAAu);
}

TEST(system_rom_is_read_only_and_cart_writes_are_ignored)
{
    boot();
    CHECK_EQ(rd(0xE000, 0), sys[0]);
    CHECK_EQ(rd(0xFFFF, 0), sys[0x1FFF]);
    wr(0xE000, 0x77, 0);
    wr(0x0000, 0x77, 0);
    CHECK_EQ(rd(0xE000, 0), sys[0]);
    CHECK_EQ(rd(0x0000, 0), cart[0]);
}

TEST(init_rejects_a_wrong_sized_system_rom_or_long_cartridge)
{
    CHECK_EQ(vectrex_init(&m, sys, 0x1000, cart, 0x2000, segs, 8), -1);
    CHECK_EQ(vectrex_init(&m, sys, VECTREX_SYS_SIZE, cart, 0x10001, segs, 8), -1);
    CHECK_EQ(vectrex_init(&m, sys, VECTREX_SYS_SIZE, NULL, 4, segs, 8), -1);
}

TEST(via_timer_interrupt_raises_the_irq_level)
{
    boot();
    wr(IER, 0xC0, 1);
    wr(0xD004, 10, 2);
    wr(T1CH, 0, 3);
    CHECK(!vectrex_irq(&m));
    vectrex_catch_up(&m, 100);
    CHECK(vectrex_irq(&m));
    CHECK(vectrex_next_event(&m) > 100u);
}
