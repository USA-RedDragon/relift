/**
 * @file mdio_test.c
 * @brief The I/O chip: the version register, unconnected ports, the
 * 3-button pad's two TH halves, the 6-button pad's count, its ID read,
 * its extra buttons and its timeout, and the opposite-direction latch.
 * Expected values follow ares md/controller.
 */
#include "runner.h"
#include "mdio.h"
#include "mdpins.h"

static md_io io;

static void boot(void) { md_io_reset(&io, 53693175u, true, false, true, false); }

static uint8_t th(uint64_t now, unsigned port, bool high)
{
    md_io_write(&io, now, 1 + port, high ? 0x40 : 0x00);
    return md_io_read(&io, now, 1 + port);
}

TEST(md_io_front_de9_pin_six_drives_tl_on_both_ports)
{
    for (unsigned port = 0; port < 2; ++port) {
        boot();
        md_io_drive(&io, port, 1, 1u << (6 - 1), 0);
        CHECK_EQ(md_io_read(&io, 1, 1 + port), 0x6fu);
        CHECK_EQ(md_io_read(&io, 1, 2 - port), 0x7fu);
    }
}

TEST(md_io_rear_de9_pin_five_drives_data_zero_not_tl)
{
    boot();
    md_io_drive(&io, 2, 1, 1u << (5 - 1), 0);
    CHECK_EQ(md_io_read(&io, 1, 3), 0x7eu);
    CHECK_EQ(md_io_read(&io, 1, 1), 0x7fu);
}

TEST(md_io_numbered_de9_contacts_reach_the_bus_with_fixed_supply)
{
    static const uint8_t signal_pin[][7] = {{1, 2, 3, 4, 6, 9, 7}, {5, 4, 3, 2, 9, 6, 8}};
    for (unsigned port = 0; port < 3; ++port) {
        unsigned rear = port == 2;
        uint16_t ground = md_pin_bit(rear ? 7 : 8);
        uint16_t power = md_pin_bit(rear ? 1 : 5);
        for (unsigned line = 0; line < 7; ++line) {
            boot();
            unsigned pin = signal_pin[rear][line];
            uint16_t bit = md_pin_bit(pin);
            md_io_drive(&io, port, 0, (uint16_t)(bit | ground | power), ground);
            CHECK_EQ(md_io_read(&io, 0, 1 + port), 0x7fu ^ (1u << line));
            CHECK_EQ(md_io_socket_levels(&io, port, false), 0x1ffu ^ ground ^ bit);
            md_io_drive(&io, port, 0, 0, 0);
            md_io_write(&io, 0, 4 + port, (uint8_t)(1u << line));
            md_io_write(&io, 0, 1 + port, 0);
            CHECK_EQ(md_io_socket_levels(&io, port, false), 0x1ffu ^ ground ^ bit);
        }
        for (unsigned pin = 1; pin <= 9; ++pin) {
            md_pin_layout layout = rear ? MD_PINS_EXT : MD_PINS_FRONT;
            CHECK_EQ(md_pin_series_ohm(layout, pin), !rear && (pin == 7 || pin == 9) ? 330u : 0u);
        }
    }
    boot();
    io.no_ext_connector = true;
    md_io_drive(&io, 2, 0, md_pin_bit(5), 0);
    CHECK_EQ(md_io_read(&io, 0, 3), 0x7fu);
    CHECK_EQ(md_io_socket_levels(&io, 2, false), 0u);
}

TEST(md_io_saturn_adapter_routes_device_numbered_contacts_in_both_directions)
{
    static const uint8_t console_pin[][7] = {{1, 2, 3, 4, 6, 9, 7}, {5, 4, 3, 2, 9, 6, 8}};
    static const uint8_t saturn_pin[] = {3, 2, 8, 7, 6, 5, 4};
    for (unsigned port = 0; port < 3; ++port) {
        for (unsigned line = 0; line < 7; ++line) {
            boot();
            md_io_connect(&io, port, MD_IO_SATURN_PAD);
            uint16_t rails = port == 2 ? md_pin_bit(1) | md_pin_bit(7) : md_pin_bit(5) | md_pin_bit(8);
            uint16_t signal_mask = (uint16_t)(0x1ffu ^ rails);
            md_io_drive(&io, port, 0, signal_mask, signal_mask ^ md_pin_bit(console_pin[port == 2][line]));
            CHECK_EQ(md_io_socket_levels(&io, port, true), 0x1ffu ^ md_pin_bit(9) ^ md_pin_bit(saturn_pin[line]));
        }
        boot();
        md_io_connect(&io, port, MD_IO_SATURN_PAD);
        md_io_set_buttons(&io, port, MD_PAD_UP | MD_PAD_LEFT | MD_PAD_C | MD_PAD_START);
        md_io_write(&io, 1, 4 + port, 0x60);
        md_io_write(&io, 2, 1 + port, 0x40);
        CHECK_EQ(md_io_read(&io, 2, 1 + port), 0x5au);
        CHECK_EQ(md_io_socket_levels(&io, port, true),
                 0x1ffu ^ md_pin_bit(3) ^ md_pin_bit(5) ^ md_pin_bit(8) ^ md_pin_bit(9));
        md_io_write(&io, 3, 1 + port, 0x20);
        CHECK_EQ(md_io_read(&io, 3, 1 + port), 0x35u);
        CHECK_EQ(md_io_socket_levels(&io, port, true),
                 0x1ffu ^ md_pin_bit(2) ^ md_pin_bit(4) ^ md_pin_bit(7) ^ md_pin_bit(9));
    }
}

TEST(md_io_version_register_reports_region_pal_expansion_and_model)
{
    md_io_reset(&io, 53693175u, true, false, true, false);
    CHECK_EQ(md_io_read(&io, 0, 0), 0xA0);
    md_io_reset(&io, 53203424u, true, true, true, true);
    CHECK_EQ(md_io_read(&io, 0, 0), 0xE1);
    md_io_reset(&io, 53693175u, false, false, false, false);
    CHECK_EQ(md_io_read(&io, 0, 0), 0x00);
}

TEST(md_io_unconnected_port_reads_pulled_up_lines_and_the_latch_where_output)
{
    boot();
    CHECK_EQ(md_io_read(&io, 0, 1), 0x7F);
    md_io_write(&io, 0, 4, 0x40);
    md_io_write(&io, 0, 1, 0x00);
    CHECK_EQ(md_io_read(&io, 0, 1), 0x3F);
    CHECK_EQ(md_io_read(&io, 0, 4), 0x40);
    md_io_write(&io, 0, 1, 0x80);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x80, 0x80);
    CHECK_EQ(md_io_read(&io, 0, 7), 0xFF);
    CHECK_EQ(md_io_read(&io, 0, 8), 0x00);
    md_io_write(&io, 0, 9, 0xFF);
    CHECK_EQ(md_io_read(&io, 0, 9), 0xF8);
}

TEST(md_io_three_button_pad_reads_both_halves_of_th)
{
    boot();
    md_io_connect(&io, 0, MD_IO_PAD3);
    md_io_write(&io, 0, 4, 0x40);
    md_io_set_buttons(&io, 0, MD_PAD_UP | MD_PAD_A | MD_PAD_C);
    CHECK_EQ(th(0, 0, true), 0x40 | 0x1E);
    CHECK_EQ(th(0, 0, false), 0x22);
    md_io_set_buttons(&io, 0, MD_PAD_START | MD_PAD_LEFT | MD_PAD_B);
    CHECK_EQ(th(0, 0, false), 0x13);
    CHECK_EQ(th(0, 0, true), 0x40 | 0x2B);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(th(0, 0, false), 0x13);
        CHECK_EQ(th(0, 0, true), 0x6B);
    }
}

TEST(md_io_six_button_pad_counts_th_rises_and_reports_its_id_and_extra_buttons)
{
    boot();
    md_io_connect(&io, 1, MD_IO_PAD6);
    md_io_write(&io, 0, 5, 0x40);
    md_io_set_buttons(&io, 1, MD_PAD_X | MD_PAD_MODE | MD_PAD_RIGHT | MD_PAD_A);
    uint64_t t = 1000;
    CHECK_EQ(th(t, 1, true), 0x40 | 0x37);
    CHECK_EQ(th(t, 1, false), 0x03 | 0x20);
    CHECK_EQ(th(t, 1, true), 0x77);
    CHECK_EQ(th(t, 1, false), 0x23);
    CHECK_EQ(th(t, 1, true), 0x77);
    CHECK_EQ(th(t, 1, false), 0x20);
    CHECK_EQ(th(t, 1, true), 0x40 | 0x30 | 0x03);
    CHECK_EQ(th(t, 1, false), 0x2F);
    CHECK_EQ(th(t, 1, true), 0x77);
    CHECK_EQ(th(t, 1, false), 0x23);
}

static uint8_t pads_th(unsigned port, uint64_t *clock, bool high)
{
    md_io_write(&io, *clock, 1 + port, high ? 0x40u : 0);
    *clock += 256;
    return md_io_read(&io, *clock, 1 + port) & 63u;
}

static const struct {
    uint16_t button;
    uint8_t high, low, extra, team_dirs, team_buttons, team_extra;
} pad_layout[] = {
    {MD_PAD_UP,    0x3e, 0x32, 0x3f, 0xe, 0xf, 0xf},
    {MD_PAD_DOWN,  0x3d, 0x31, 0x3f, 0xd, 0xf, 0xf},
    {MD_PAD_LEFT,  0x3b, 0x33, 0x3f, 0xb, 0xf, 0xf},
    {MD_PAD_RIGHT, 0x37, 0x33, 0x3f, 0x7, 0xf, 0xf},
    {MD_PAD_A,     0x3f, 0x23, 0x3f, 0xf, 0xb, 0xf},
    {MD_PAD_B,     0x2f, 0x33, 0x2f, 0xf, 0xe, 0xf},
    {MD_PAD_C,     0x1f, 0x33, 0x1f, 0xf, 0xd, 0xf},
    {MD_PAD_START, 0x3f, 0x13, 0x3f, 0xf, 0x7, 0xf},
    {MD_PAD_X,     0x3f, 0x33, 0x3b, 0xf, 0xf, 0xb},
    {MD_PAD_Y,     0x3f, 0x33, 0x3d, 0xf, 0xf, 0xd},
    {MD_PAD_Z,     0x3f, 0x33, 0x3e, 0xf, 0xf, 0xe},
    {MD_PAD_MODE,  0x3f, 0x33, 0x37, 0xf, 0xf, 0x7},
};

static void check_pad_layout(unsigned port, unsigned key, bool six)
{
    uint64_t clock = 0;
    for (unsigned phase = 0; phase < 3; ++phase) {
        CHECK_EQ(pads_th(port, &clock, true), pad_layout[key].high);
        CHECK_EQ(pads_th(port, &clock, false),
                 phase == 2 && six ? pad_layout[key].low & 0x30u : pad_layout[key].low);
    }
    CHECK_EQ(pads_th(port, &clock, true), six ? pad_layout[key].extra : pad_layout[key].high);
}

TEST(md_io_single_buttons_do_not_alias_on_direct_or_ea_pads)
{
    for (unsigned six = 0; six < 2; ++six) {
        md_io_device device = six ? MD_IO_PAD6 : MD_IO_PAD3;
        for (unsigned key = 0; key < sizeof pad_layout / sizeof pad_layout[0]; ++key) {
            for (unsigned port = 0; port < 3; ++port) {
                boot();
                md_io_connect(&io, port, device);
                md_io_write(&io, 0, 4 + port, 0x40);
                md_io_set_buttons(&io, port, pad_layout[key].button);
                check_pad_layout(port, key, six != 0);
            }
            for (unsigned slot = 0; slot < 4; ++slot) {
                boot();
                md_io_connect(&io, 0, MD_IO_EA_TAP);
                io.port[0].tap[slot] = (md_io_slot){.device = device, .buttons = pad_layout[key].button};
                md_io_write(&io, 0, 4, 0x40);
                md_io_write(&io, 0, 5, 0x7f);
                md_io_write(&io, 0, 2, (uint8_t)(0x0cu | slot << 4));
                check_pad_layout(0, key, six != 0);
            }
        }
    }
}

TEST(md_io_single_buttons_do_not_alias_on_team_player_pads)
{
    for (unsigned port = 0; port < 3; ++port) {
        for (unsigned slot = 0; slot < 4; ++slot) {
            for (unsigned six = 0; six < 2; ++six) {
                for (unsigned key = 0; key < sizeof pad_layout / sizeof pad_layout[0]; ++key) {
                    boot();
                    md_io_connect(&io, port, MD_IO_SEGA_TAP);
                    io.port[port].tap[slot] = (md_io_slot){.device = six ? MD_IO_PAD6 : MD_IO_PAD3,
                                                         .buttons = pad_layout[key].button};
                    md_io_write(&io, 0, 4 + port, 0x60);
                    md_io_write(&io, 0, 1 + port, 0x60);
                    CHECK_EQ(md_io_read(&io, 256, 1 + port) & 15u, 3);
                    uint8_t expect[] = {15, 0, 0, 15, 15, 15, 15, pad_layout[key].team_dirs,
                                        pad_layout[key].team_buttons, pad_layout[key].team_extra};
                    expect[3 + slot] = (uint8_t)six;
                    for (unsigned i = 0; i < 9 + six; ++i) {
                        uint8_t tr = i % 2 ? 0 : 0x20;
                        md_io_write(&io, (i + 1) * 512, 1 + port, tr);
                        CHECK_EQ(md_io_read(&io, (i + 1) * 512 + 256, 1 + port) & 31u,
                                 (tr >> 1) | expect[i]);
                    }
                }
            }
        }
    }
}

TEST(md_io_six_button_pad_count_resets_after_its_timeout)
{
    boot();
    md_io_connect(&io, 0, MD_IO_PAD6);
    md_io_write(&io, 0, 4, 0x40);
    md_io_set_buttons(&io, 0, MD_PAD_Z);
    uint64_t t = 0;
    th(t, 0, false);
    th(t, 0, true);
    th(t, 0, false);
    th(t, 0, true);
    CHECK_EQ(io.port[0].counter, 2);
    uint64_t limit = (uint64_t)53693175u * MD_IO_PAD6_TIMEOUT_US / 1000000u;
    CHECK_EQ(th(t + limit - 1, 0, false), 0x30);
    CHECK_EQ(io.port[0].counter, 2);
    CHECK_EQ(md_io_read(&io, limit, 1), 0x33);
    CHECK_EQ(io.port[0].counter, 0);
    CHECK_EQ(th(limit, 0, true), 0x7F);
    CHECK_EQ(io.port[0].counter, 1);
}

TEST(md_io_opposite_directions_swap_once_while_both_held)
{
    boot();
    md_io_connect(&io, 0, MD_IO_PAD3);
    md_io_write(&io, 0, 4, 0x40);
    md_io_set_buttons(&io, 0, MD_PAD_UP);
    CHECK_EQ(th(0, 0, true) & 0x03, 0x02);
    md_io_set_buttons(&io, 0, MD_PAD_UP | MD_PAD_DOWN);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x03, 0x01);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x03, 0x01);
    md_io_set_buttons(&io, 0, 0);
    CHECK_EQ(md_io_read(&io, 0, 1) & 0x03, 0x03);
}

static unsigned peripheral_id(unsigned port)
{
    md_io_write(&io, 0, 4 + port, 0x40);
    uint8_t high = th(0, port, true);
    uint8_t low = th(0, port, false);
    th(0, port, true);
    return (high & 12 ? 8u : 0u) | (high & 3 ? 4u : 0u) |
           (low & 12 ? 2u : 0u) | (low & 3 ? 1u : 0u);
}

TEST(md_io_mouse_reads_one_nibble_per_th_tr_request_on_the_extension_port)
{
    boot();
    md_io_connect(&io, 2, MD_IO_MOUSE);
    CHECK_EQ(peripheral_id(2), 3);
    md_io_write(&io, 0, 6, 0x60);
    md_io_write(&io, 0, 3, 0x60);
    CHECK_EQ(md_io_read(&io, 0, 3) & 15, 0);
    static const uint8_t packet[] = {11, 15, 15, 0, 0, 0, 0, 0, 0};
    for (unsigned i = 0; i < sizeof packet; i++) {
        uint8_t tr = i % 2 ? 0 : 0x20;
        md_io_write(&io, 10000 * (i + 1), 3, tr);
        CHECK_EQ(md_io_read(&io, 10000 * (i + 2) - 1, 3) & 31, (tr >> 1) | packet[i]);
        CHECK_EQ(md_io_read(&io, 10000 * (i + 2) - 1, 3) & 31, (tr >> 1) | packet[i]);
    }
    md_io_write(&io, 100000, 3, 0x60);
    CHECK_EQ(md_io_read(&io, 100000, 3) & 15, 0);
}

TEST(md_io_mouse_latches_signed_motion_and_the_region_button_mask)
{
    boot();
    md_io_connect(&io, 1, MD_IO_MOUSE2);
    md_io_write(&io, 0, 5, 0x60);
    md_io_write(&io, 0, 2, 0x60);
    io.port[1].mouse = (md_io_mouse_input){-17, 64, 15};
    static const uint8_t packet[] = {11, 15, 15, 1, 3, 14, 15, 4, 0};
    uint64_t t = 0;
    for (unsigned i = 0; i < sizeof packet; i++) {
        uint8_t tr = i % 2 ? 0 : 0x20;
        md_io_write(&io, t, 2, tr);
        if (i == 1)
            CHECK_EQ(md_io_read(&io, t, 2) & 31, 0x1B);
        t += 10000;
        CHECK_EQ(md_io_read(&io, t, 2) & 31, (tr >> 1) | packet[i]);
    }
    CHECK_EQ(io.port[1].mouse.dx, 0);
    CHECK_EQ(io.port[1].mouse.dy, 0);
}

TEST(md_io_passive_pad_th_pulls_high_when_the_console_releases_it)
{
    boot();
    md_io_connect(&io, 0, MD_IO_PAD3);
    CHECK_EQ(peripheral_id(0), 13);
    md_io_write(&io, 0, 1, 0);
    CHECK_EQ(md_io_read(&io, 20000, 1), 0x33);
    md_io_write(&io, 20000, 4, 0);
    CHECK_EQ(md_io_read(&io, 40000, 1), 0x7F);
}

TEST(md_io_sega_tap_reports_four_types_then_their_variable_length_packets)
{
    boot();
    md_io_connect(&io, 0, MD_IO_SEGA_TAP);
    CHECK_EQ(peripheral_id(0), 7);
    io.port[0].tap[0] = (md_io_slot){.device = MD_IO_PAD3, .buttons = MD_PAD_UP | MD_PAD_B};
    io.port[0].tap[1] = (md_io_slot){.device = MD_IO_PAD6, .buttons = MD_PAD_START | MD_PAD_X};
    io.port[0].tap[2] = (md_io_slot){.device = MD_IO_MOUSE, .mouse = {-1, 3, 1}};
    const uint8_t expect[] = {15, 0, 0, 0, 1, 2, 15, 14, 14, 15, 7, 11, 1, 1, 15, 15, 0, 3};
    md_io_write(&io, 0, 4, 0x60);
    md_io_write(&io, 0, 1, 0x60);
    CHECK_EQ(md_io_read(&io, 0, 1) & 15, 3);
    for (unsigned i = 0; i < sizeof expect; i++) {
        unsigned tr = i % 2 ? 0 : 0x20;
        md_io_write(&io, i * 10000, 1, (uint8_t)tr);
        CHECK_EQ(md_io_read(&io, i * 10000 + 9999, 1) & 31, (tr >> 1) | expect[i]);
    }
}

TEST(md_io_ten_key_pad_sends_low_nibble_first_and_masks_unwired_bits)
{
    boot();
    md_io_connect(&io, 1, MD_IO_TEN_KEY);
    const uint8_t sample[] = {0x80, 0, 0, 0, 0x15, 0x81, 0x09, 0x04, 0, 0x21};
    for (unsigned i = 0; i < sizeof sample; i++)
        io.port[1].keypad[i] = sample[i];
    io.port[1].keypad[8] = 0xFF;
    md_io_write(&io, 0, 5, 0x60);
    md_io_write(&io, 0, 2, 0x60);
    for (unsigned i = 0; i < sizeof sample; i++) {
        md_io_write(&io, i * 20000, 2, 0x20);
        CHECK_EQ(md_io_read(&io, i * 20000 + 9999, 2) & 15, sample[i] & 15);
        md_io_write(&io, i * 20000 + 10000, 2, 0);
        CHECK_EQ(md_io_read(&io, i * 20000 + 19999, 2) & 15, sample[i] >> 4);
    }
}

static void printer_witness(void *out, uint8_t value)
{
    uint16_t *word = out;
    *word = (uint16_t)((*word & 0xFF00u) + 0x100u + value);
}

TEST(md_io_printer_clocks_eight_bits_then_strobes_exactly_once)
{
    boot();
    md_io_connect(&io, 1, MD_IO_PRINTER);
    CHECK_EQ(peripheral_id(1), 10);
    uint16_t out = 0;
    io.port[1].printer_byte = printer_witness;
    io.port[1].printer_user = &out;
    md_io_write(&io, 0, 2, 0xFF);
    md_io_write(&io, 0, 5, 7);
    CHECK_EQ(md_io_read(&io, 0, 2) & 8, 0);
    for (unsigned i = 0; i < 8; i++) {
        uint8_t data = (uint8_t)((0xA6u >> (7 - i)) & 1u);
        md_io_write(&io, i * 100 + 1, 2, 0xFC | data);
        md_io_write(&io, i * 100 + 2, 2, 0xFE | data);
    }
    CHECK_EQ(out, 0);
    md_io_write(&io, 900, 2, 0xFB);
    md_io_write(&io, 1000, 2, 0xFF);
    CHECK_EQ(out, 0x1A6);
    md_io_write(&io, 1100, 2, 0xFB);
    md_io_write(&io, 1200, 2, 0xFF);
    CHECK_EQ(out, 0x1A6);
}

TEST(md_io_each_uart_multiplexes_tl_without_changing_the_parallel_latch)
{
    boot();
    for (unsigned port = 0; port < 3; port++) {
        unsigned serial = 7 + port * 3;
        md_io_write(&io, 0, 1 + port, 0x10);
        md_io_write(&io, 0, 4 + port, 0x10);
        md_io_write(&io, 0, serial + 2, 0x10);
        md_io_write(&io, 0, serial, 0xA5);
        CHECK_EQ(md_io_read(&io, 0, serial), 0xA5);
        CHECK_EQ(md_io_read(&io, 0, serial + 2), 0x11);
        CHECK_EQ(md_io_read(&io, 0, 1 + port) & 0x10, 0);
        CHECK_EQ(md_io_read(&io, 200000, serial + 2), 0x10);
        CHECK_EQ(md_io_read(&io, 200000, 1 + port) & 0x10, 0x10);
        md_io_write(&io, 200000, serial + 2, 0);
        CHECK_EQ(md_io_read(&io, 200000, 1 + port) & 0x10, 0x10);
    }
}
