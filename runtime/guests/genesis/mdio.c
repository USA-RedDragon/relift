/**
 * @file mdio.c
 * @brief The I/O chip's registers and the pads.
 *
 * Ported from ares (md/cpu/io.cpp, md/controller/port.cpp, port.hpp,
 * control-pad/control-pad.cpp and fighting-pad/fighting-pad.cpp), with the
 * pad's microsecond thread replaced by a deadline on the master clock. It
 * carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "mdio.h"
#include "mdpins.h"

#include <string.h>

static md_pin_layout console_layout(unsigned port)
{
    return port == 2 ? MD_PINS_EXT : MD_PINS_FRONT;
}

static md_pin_layout device_layout(md_pin_layout console, const md_io_port *p)
{
    return p->device == MD_IO_SATURN_PAD || p->device == MD_IO_SATURN_KEYBOARD ? MD_PINS_SATURN : console;
}

static void port_power(md_io_port *p, uint32_t mclk, md_pin_layout layout)
{
    memset(p, 0, sizeof *p);
    p->data_latch = 0x7F;
    p->data_lines = 0x7F;
    p->socket_levels = md_pin_levels(layout, p->data_lines) | md_pin_wire_bit(layout, MD_WIRE_VCC);
    p->select = true;
    rl_mdserial_reset(&p->serial, mclk);
}

void md_io_reset(md_io *io, uint32_t mclk, bool overseas, bool pal, bool no_expansion, bool model)
{
    memset(io, 0, sizeof *io);
    io->mclk = mclk;
    io->overseas = overseas;
    io->pal = pal;
    io->no_expansion = no_expansion;
    io->model = model;
    for (unsigned i = 0; i < 3; i++)
        port_power(&io->port[i], mclk, console_layout(i));
}

void md_io_connect(md_io *io, unsigned port, md_io_device device)
{
    if (port >= 3 || (port == 2 && io->no_ext_connector))
        return;
    md_io_port *p = &io->port[port];
    p->device = (uint8_t)device;
    p->select = true;
    p->counter = 0;
    p->timeout_at = 0;
    p->mouse = (md_io_mouse_input){0};
    p->mouse_packet = (md_io_mouse_input){0};
    p->nibbles = (md_io_nibbles){.tr = true, .tl = true};
    memset(p->tap, 0, sizeof p->tap);
    memset(p->tap_packet, 0, sizeof p->tap_packet);
    p->keyboard = (md_io_keyboard){0};
    memset(p->keypad, 0, sizeof p->keypad);
    p->paddle_position = p->paddle_sample = 128;
    p->paddle_sample_cycle = UINT64_MAX;
    p->printer_pins = 7;
    p->printer_shift = p->printer_bits = 0;
}

void md_io_set_buttons(md_io *io, unsigned port, uint16_t buttons)
{
    if (port < 3)
        io->port[port].buttons = buttons;
}

void md_io_move_paddle(md_io *io, unsigned port, int32_t dx)
{
    if (port >= 3 || io->port[port].device != MD_IO_SMS_PADDLE)
        return;
    md_io_port *p = &io->port[port];
    int64_t position = (int64_t)p->paddle_position + dx;
    p->paddle_position = (uint8_t)(position < 0 ? 0 : position > UINT8_MAX ? UINT8_MAX : position);
}

static void expire(md_io_port *p, uint64_t now)
{
    if (p->timeout_at && now >= p->timeout_at) {
        p->counter = 0;
        p->timeout_at = 0;
    }
}

static void poll(md_io_port *p)
{
    uint16_t b = p->buttons;
    bool up = b & MD_PAD_UP, down = b & MD_PAD_DOWN, left = b & MD_PAD_LEFT, right = b & MD_PAD_RIGHT;
    if (!(up && down)) {
        p->y_hold = false;
        p->up = up;
        p->down = down;
    } else if (!p->y_hold) {
        bool t = p->up;
        p->y_hold = true;
        p->up = p->down;
        p->down = t;
    }
    if (!(left && right)) {
        p->x_hold = false;
        p->left = left;
        p->right = right;
    } else if (!p->x_hold) {
        bool t = p->left;
        p->x_hold = true;
        p->left = p->right;
        p->right = t;
    }
}

static uint8_t pad_data(bool th, unsigned c, uint16_t b, uint8_t directions)
{
    if (c == 0)
        return md_pad3_data(th, b, directions);
    uint8_t d = 0;
    if (!th) {
        if (c == 1 || c == 4)
            d = (uint8_t)((directions & 3u) | 3u << 2);
        else if (c == 2)
            d = 0x0F;
    } else {
        if (c == 3) {
            d = (uint8_t)(((b & MD_PAD_Z) ? 1u : 0u) | ((b & MD_PAD_Y) ? 1u : 0u) << 1 | ((b & MD_PAD_X) ? 1u : 0u) << 2 |
                          ((b & MD_PAD_MODE) ? 1u : 0u) << 3);
        } else {
            d = directions;
        }
    }
    return (uint8_t)(~(d | md_pad_button_lines(th, b)) & 0x3Fu);
}

static void pad_write(md_io *io, md_io_port *p, uint64_t now, uint8_t lines)
{
    bool th = lines & 0x40u;
    if (p->device == MD_IO_PAD6 && !p->select && th) {
        if (p->counter < 4)
            p->counter++;
        p->timeout_at = now + (uint64_t)io->mclk * MD_IO_PAD6_TIMEOUT_US / 1000000u;
    }
    p->select = th;
}

static bool is_mouse(const md_io_port *p)
{
    return p->device == MD_IO_MOUSE || p->device == MD_IO_MOUSE2;
}

static void pack_mouse(uint8_t *d, md_io_mouse_input sample, bool two_buttons)
{
    int32_t x = sample.dx, y = sample.dy;
    d[0] = (uint8_t)((x < 0 ? 1u : 0u) | (y < 0 ? 2u : 0u) |
                     (x < -255 || x > 255 ? 4u : 0u) | (y < -255 || y > 255 ? 8u : 0u));
    d[1] = sample.buttons & (two_buttons ? 3u : 15u);
    d[2] = (uint8_t)x >> 4;
    d[3] = (uint8_t)x & 15u;
    d[4] = (uint8_t)y >> 4;
    d[5] = (uint8_t)y & 15u;
}

static void mouse_packet(md_io_port *p)
{
    p->mouse_packet = p->mouse;
    uint8_t *d = p->nibbles.data;
    d[0] = 11;
    d[1] = d[2] = 15;
    pack_mouse(d + 3, p->mouse_packet, p->device == MD_IO_MOUSE2);
}

static int32_t bounded_motion(int64_t amount)
{
    return amount > INT32_MAX ? INT32_MAX : amount < INT32_MIN ? INT32_MIN : (int32_t)amount;
}

/** @brief Mouse TR/TL handshaking follows Plutiedev mouse and ares's measured 12–14 us response. */
static uint8_t mouse_lines(const md_io *io, md_io_port *p, uint64_t now, uint8_t host)
{
    md_io_nibbles *n = &p->nibbles;
    bool th = (host & 0x40u) != 0;
    bool tr = (host & 0x20u) != 0;
    if (th || p->select) {
        n->index = 0;
        n->data_at = n->ack_at = 0;
        n->tr = tr;
        n->tl = true;
        if (!th)
            mouse_packet(p);
    } else {
        if (n->data_at && now >= n->data_at) {
            if (n->index < 8)
                n->index++;
            n->data_at = 0;
        }
        if (n->ack_at && now >= n->ack_at) {
            n->tl = n->tr;
            n->ack_at = 0;
            if (n->index == 8) {
                p->mouse.dx = bounded_motion((int64_t)p->mouse.dx - p->mouse_packet.dx);
                p->mouse.dy = bounded_motion((int64_t)p->mouse.dy - p->mouse_packet.dy);
                p->mouse_packet.dx = p->mouse_packet.dy = 0;
            }
        }
        if (tr != n->tr) {
            n->tr = tr;
            if (tr == n->tl) {
                n->data_at = n->ack_at = 0;
            } else {
                n->data_at = now + ((uint64_t)io->mclk * 9u + 999999u) / 1000000u;
                n->ack_at = now + ((uint64_t)io->mclk * 14u + 999999u) / 1000000u;
            }
        }
    }
    p->select = th;
    return (uint8_t)((th ? 0 : n->data[n->index]) | (n->tl ? 0x10u : 0));
}

void md_io_add_mouse(md_io *io, unsigned port, int32_t dx, int32_t dy, uint8_t buttons)
{
    if (port >= 3)
        return;
    md_io_mouse_input *m = &io->port[port].mouse;
    m->dx = bounded_motion((int64_t)m->dx + dx);
    m->dy = bounded_motion((int64_t)m->dy + dy);
    m->buttons = buttons;
}

static void tap_packet(md_io_port *p)
{
    md_io_nibbles *n = &p->nibbles;
    n->data[0] = 15;
    n->data[1] = n->data[2] = 0;
    unsigned pos = 7;
    for (unsigned i = 0; i < 4; i++) {
        md_io_slot *s = &p->tap[i];
        unsigned b = s->buttons;
        p->tap_packet[i] = (md_io_mouse_input){0};
        if (s->device == MD_IO_MOUSE || s->device == MD_IO_MOUSE2) {
            n->data[3 + i] = 2;
            p->tap_packet[i] = s->mouse;
            pack_mouse(n->data + pos, s->mouse, s->device == MD_IO_MOUSE2);
            pos += 6;
        } else if (s->device == MD_IO_PAD3 || s->device == MD_IO_PAD6) {
            bool six = s->device == MD_IO_PAD6;
            n->data[3 + i] = (uint8_t)six;
            n->data[pos++] = (uint8_t)(~b & 15u);
            n->data[pos++] = (uint8_t)(15u ^ (((b >> 5) & 3u) | ((b >> 2) & 4u) | ((b >> 4) & 8u)));
            if (six)
                n->data[pos++] = (uint8_t)(15u ^ (((b >> 10) & 1u) | ((b >> 8) & 2u) |
                                                ((b >> 6) & 4u) | ((b >> 8) & 8u)));
        } else {
            n->data[3 + i] = 15;
        }
    }
    n->size = (uint8_t)pos;
}

static uint8_t keypad_lines(md_io_port *p, uint8_t host)
{
    static const uint8_t used[] = {0xC0, 0, 0xA0, 0xD0, 0xFF, 0x83, 9, 6, 0, 0x21};
    md_io_nibbles *n = &p->nibbles;
    bool clock = (host & 0x20u) != 0;
    if (host & 0x40u)
        n->index = 0;
    else if (clock && !n->tr)
        n->index = (uint8_t)((n->index + 1u) % sizeof used);
    n->tr = clock;
    uint8_t keys = p->keypad[n->index] & used[n->index];
    return (uint8_t)(0x60u | (clock ? keys & 15u : keys >> 4));
}

static uint16_t keyboard_pad_button(uint8_t code)
{
    switch (code) {
    case 0x15: return MD_PAD_L;
    case 0x1a: return MD_PAD_A;
    case 0x1b: return MD_PAD_Y;
    case 0x1c: return MD_PAD_R;
    case 0x21: return MD_PAD_C;
    case 0x22: return MD_PAD_B;
    case 0x23: return MD_PAD_Z;
    case 0x24: return MD_PAD_X;
    case 0x76: return MD_PAD_START;
    case 0x86: return MD_PAD_LEFT;
    case 0x89: return MD_PAD_UP;
    case 0x8a: return MD_PAD_DOWN;
    case 0x8d: return MD_PAD_RIGHT;
    default: return 0;
    }
}

static uint8_t keyboard_pad_nibble(uint16_t buttons, uint16_t low, uint16_t second, uint16_t third, uint16_t high)
{
    return (uint8_t)(15u ^ ((buttons & low ? 1u : 0u) | (buttons & second ? 2u : 0u) |
                            (buttons & third ? 4u : 0u) | (buttons & high ? 8u : 0u)));
}

/** @brief Emulator reference only: Beetle Saturn 112ef336bffb, smpc_iodevice.c lines 1449–1488 and 1858–1919. */
enum {
    MD_KB_PS2_FIRST_MS = 400,
    MD_KB_PS2_REPEAT_HZ = 30,
    MD_KB_JAPANESE_FIRST_REPORTS = 30,
    MD_KB_JAPANESE_REPEAT_REPORTS = 6,
};

static void keyboard_packet(md_io_port *p, uint64_t now, uint32_t mclk)
{
    md_io_keyboard *k = &p->keyboard;
    uint8_t *d = p->nibbles.data;
    static const uint8_t idle[] = {1, 3, 4, 15, 15, 15, 8, 0, 6, 0, 0, 0, 1};
    memcpy(d, idle, sizeof idle);
    k->report_pad = k->pad;
    k->report_locks = k->locks;
    k->report_repeat_key = k->repeat_key;
    k->report_repeat_at = k->repeat_at;
    k->report_repeat_reads = k->repeat_reads;
    k->latched = k->count != 0;
    md_io_key_event event = {0};
    if (k->latched) {
        event = k->event[k->head];
        uint16_t button = keyboard_pad_button(event.code);
        uint16_t opposite = button == MD_PAD_UP || button == MD_PAD_DOWN ? (MD_PAD_UP | MD_PAD_DOWN) :
                            button == MD_PAD_LEFT || button == MD_PAD_RIGHT ? (MD_PAD_LEFT | MD_PAD_RIGHT) : 0;
        if (event.down) {
            k->report_pad = (uint16_t)((k->pad & ~opposite) | button);
            k->report_repeat_key = event.code;
            k->report_repeat_reads = MD_KB_JAPANESE_FIRST_REPORTS;
            k->report_repeat_at = now + (uint64_t)mclk * MD_KB_PS2_FIRST_MS / 1000u;
            if (k->japanese && (event.code == 0x58 || event.code == 0x7e))
                k->report_locks ^= event.code == 0x58 ? 4u : 1u;
        } else {
            k->report_pad &= (uint16_t)~button;
            if (event.code == k->repeat_key)
                k->report_repeat_key = 0;
        }
    } else if (k->repeat_key) {
        bool repeat = k->japanese ? k->repeat_reads && --k->report_repeat_reads == 0 : now >= k->repeat_at;
        if (repeat) {
            event = (md_io_key_event){.code = k->repeat_key, .down = true};
            k->report_repeat_reads = MD_KB_JAPANESE_REPEAT_REPORTS;
            k->report_repeat_at = now + mclk / MD_KB_PS2_REPEAT_HZ;
        }
    }
    d[3] = keyboard_pad_nibble(k->report_pad, MD_PAD_UP, MD_PAD_DOWN, MD_PAD_LEFT, MD_PAD_RIGHT);
    d[4] = keyboard_pad_nibble(k->report_pad, MD_PAD_B, MD_PAD_C, MD_PAD_A, MD_PAD_START);
    d[5] = keyboard_pad_nibble(k->report_pad, MD_PAD_Z, MD_PAD_Y, MD_PAD_X, MD_PAD_R);
    d[6] = k->report_pad & MD_PAD_L ? 0 : 8;
    d[7] = k->report_locks & 7u;
    if (event.code) {
        d[8] = event.down ? 14 : 7;
        d[9] = event.code >> 4;
        d[10] = event.code & 15u;
    }
    p->nibbles.size = (uint8_t)sizeof idle;
}

static void keyboard_commit_packet(md_io_keyboard *k)
{
    k->pad = k->report_pad;
    if (k->japanese)
        k->locks = k->report_locks;
    k->repeat_key = k->report_repeat_key;
    k->repeat_reads = k->report_repeat_reads;
    k->repeat_at = k->report_repeat_at;
    if (k->latched) {
        k->head = (uint8_t)((k->head + 1u) % MD_IO_KEYS);
        k->count--;
        k->latched = false;
    }
}

static uint8_t packet_lines(const md_io *io, md_io_port *p, uint64_t now, uint8_t host)
{
    md_io_nibbles *n = &p->nibbles;
    bool tap = p->device == MD_IO_SEGA_TAP;
    bool keyboard = p->device == MD_IO_SATURN_KEYBOARD;
    bool th = (host & 0x40u) != 0;
    bool tr = (host & 0x20u) != 0;
    if (th) {
        n->index = 0;
    } else if (p->select) {
        if (tap)
            tap_packet(p);
        else
            keyboard_packet(p, now, io->mclk);
    } else if (tr != n->tr && n->index + 1u < n->size) {
        n->index++;
        if (tap && n->index + 1u == n->size) {
            for (unsigned i = 0; i < 4; i++) {
                md_io_mouse_input *m = &p->tap[i].mouse;
                m->dx = bounded_motion((int64_t)m->dx - p->tap_packet[i].dx);
                m->dy = bounded_motion((int64_t)m->dy - p->tap_packet[i].dy);
            }
        } else if (keyboard && n->index + 1u == n->size) {
            keyboard_commit_packet(&p->keyboard);
        }
    }
    n->tr = tr;
    p->select = th;
    uint8_t idle = (uint8_t)(tap ? 3u : 1u);
    return (uint8_t)((tr ? 0x10u : 0u) | (th ? idle : n->data[n->index]));
}

/** @brief Plutiedev's two-port adapter clocks all TH lines; port 2 selects the observed pad. */
static uint8_t ea_lines(const md_io *io, md_io_port *p, uint64_t now, uint8_t host)
{
    bool th = (host & 0x40u) != 0;
    for (unsigned i = 0; i < 4; i++) {
        md_io_slot *s = &p->tap[i];
        if (s->timeout_at && now >= s->timeout_at) {
            s->counter = 0;
            s->timeout_at = 0;
        }
        if (!p->select && th && s->device == MD_IO_PAD6) {
            if (s->counter < 4)
                s->counter++;
            s->timeout_at = now + (uint64_t)io->mclk * MD_IO_PAD6_TIMEOUT_US / 1000000u;
        }
    }
    p->select = th;
    uint8_t select = md_pin_signals(MD_PINS_FRONT, io->port[1].socket_levels);
    if (select == 0x7C)
        return 0x7C;
    if (select >= 0x40u || (select & 15u) != 0x0Cu)
        return 0x7F;
    const md_io_slot *s = &p->tap[select >> 4];
    if (s->device != MD_IO_PAD3 && s->device != MD_IO_PAD6)
        return 0x7F;
    return pad_data(th, s->counter, s->buttons, (uint8_t)(s->buttons & 15u)) | 0x40u;
}

/** @brief Host shift clock D1 and byte strobe D2 from Plutiedev printer. */
static uint8_t printer_lines(md_io_port *p, uint8_t host)
{
    if ((p->control & 0x7Fu) != 7u) {
        p->printer_bits = 0;
        p->printer_pins = 7;
        return 0x78;
    }
    if (p->printer_busy && p->printer_busy(p->printer_user)) {
        p->printer_bits = 0;
        p->printer_pins = host;
        return 0x7f;
    }
    uint8_t rising = (uint8_t)(host & ~p->printer_pins);
    if ((rising & 2u) && (host & p->printer_pins & 4u)) {
        p->printer_shift = (uint8_t)((unsigned)p->printer_shift << 1 | (host & 1u));
        if (p->printer_bits < 8)
            p->printer_bits++;
    }
    if (rising & 4u) {
        if (p->printer_bits == 8 && p->printer_byte)
            p->printer_byte(p->printer_user, p->printer_shift);
        p->printer_bits = 0;
    }
    p->printer_pins = host;
    return p->printer_busy && p->printer_busy(p->printer_user) ? 0x7f : 0x77;
}

static uint8_t saturn_pad_lines(uint16_t buttons, uint8_t host)
{
    static const uint16_t pages[][4] = {
        {MD_PAD_Z, MD_PAD_Y, MD_PAD_X, MD_PAD_R},
        {MD_PAD_B, MD_PAD_C, MD_PAD_A, MD_PAD_START},
        {MD_PAD_UP, MD_PAD_DOWN, MD_PAD_LEFT, MD_PAD_RIGHT},
    };
    const unsigned page = (host >> 5) & 3u;
    if (page == 3)
        return (buttons & MD_PAD_L) ? 0x74 : 0x7c;
    uint8_t lines = 0x7f;
    for (unsigned bit = 0; bit < 4; bit++)
        if (buttons & pages[page][bit])
            lines &= (uint8_t)~(1u << bit);
    return lines;
}

static uint8_t sms_paddle_lines(const md_io *io, md_io_port *p, uint64_t now)
{
    const uint64_t edges_per_second = 16000;
    uint64_t clock = io->mclk ? io->mclk : 1;
    uint64_t edge = now / clock * edges_per_second + now % clock * edges_per_second / clock;
    uint64_t cycle = edge >> 1;
    if (cycle != p->paddle_sample_cycle) {
        p->paddle_sample_cycle = cycle;
        p->paddle_sample = p->paddle_position;
    }
    bool high = (edge & 1u) != 0;
    uint8_t nibble = high ? p->paddle_sample >> 4 : p->paddle_sample & 15u;
    return (uint8_t)(0x40u | (high ? 0x20u : 0u) | (p->buttons & MD_PAD_B ? 0u : 0x10u) | nibble);
}

static uint8_t sports_pad_lines(md_io_port *p, uint8_t host)
{
    bool th = (host & 0x40u) != 0;
    md_io_nibbles *n = &p->nibbles;
    if (th != p->select) {
        if (!th && (n->index == 0 || n->index == 4)) {
            uint8_t x = (uint8_t)p->mouse.dx, y = (uint8_t)p->mouse.dy;
            n->data[0] = x >> 4;
            n->data[1] = x & 15u;
            n->data[2] = y >> 4;
            n->data[3] = y & 15u;
            p->mouse.dx = p->mouse.dy = 0;
            n->index = 1;
        } else if (n->index && n->index < 4) {
            n->index++;
        }
        p->select = th;
    }
    uint8_t lines = (uint8_t)(0x40u | (p->buttons & MD_PAD_B ? 0u : 0x10u) |
                              (p->buttons & MD_PAD_C ? 0u : 0x20u));
    return (uint8_t)(lines | (n->index ? n->data[n->index - 1u] : 0u));
}

static uint16_t saturn_device_pins(md_io *io, md_io_port *p, uint64_t now, uint16_t host)
{
    const uint16_t d0 = md_pin_bit(3), d1 = md_pin_bit(2), d2 = md_pin_bit(8), d3 = md_pin_bit(7);
    const uint16_t tl = md_pin_bit(6), tr = md_pin_bit(5), th = md_pin_bit(4);
    uint8_t select = (uint8_t)((host & th ? 0x40u : 0u) | (host & tr ? 0x20u : 0u));
    uint8_t lines = p->device == MD_IO_SATURN_PAD ? saturn_pad_lines(p->buttons, select) :
                    packet_lines(io, p, now, select) | 0x60u;
    return (uint16_t)((lines & 1u ? d0 : 0u) | (lines & 2u ? d1 : 0u) | (lines & 4u ? d2 : 0u) |
                      (lines & 8u ? d3 : 0u) | (lines & 0x10u ? tl : 0u) | (lines & 0x20u ? tr : 0u) |
                      (lines & 0x40u ? th : 0u));
}

static uint8_t device_lines(md_io *io, md_io_port *p, uint64_t now, uint8_t host)
{
    uint8_t in = 0x7F;
    if (p->device == MD_IO_PAD3 || p->device == MD_IO_PAD6) {
        pad_write(io, p, now, host);
        uint8_t dirs = (uint8_t)(p->up | p->down << 1 | p->left << 2 | p->right << 3);
        in = pad_data(p->select, p->device == MD_IO_PAD6 ? p->counter : 0u, p->buttons, dirs) | 0x40u;
    } else if (p->device == MD_IO_SMS_PAD) {
        in = pad_data(true, 0, p->buttons, (uint8_t)(p->buttons & 0x0fu)) | 0x40u;
    } else if (p->device == MD_IO_SMS_PADDLE) {
        in = sms_paddle_lines(io, p, now);
    } else if (p->device == MD_IO_SPORTS_PAD_RELATIVE) {
        in = sports_pad_lines(p, host);
    } else if (p->device == MD_IO_EA_TAP && p == &io->port[0]) {
        in = ea_lines(io, p, now, host);
    } else if (is_mouse(p)) {
        in = mouse_lines(io, p, now, host) | 0x60u;
    } else if (p->device == MD_IO_TEN_KEY) {
        in = keypad_lines(p, host);
    } else if (p->device == MD_IO_SEGA_TAP) {
        in = packet_lines(io, p, now, host) | 0x60u;
    } else if (p->device == MD_IO_PRINTER) {
        in = printer_lines(p, host);
    }
    return in;
}

static void update(md_io *io, md_io_port *p, uint64_t now)
{
    unsigned port = (unsigned)(p - io->port);
    md_pin_layout console = console_layout(port);
    md_pin_layout device = device_layout(console, p);
    uint8_t out_mask = (uint8_t)(0x80u | p->control);
    uint8_t latch = p->data_latch;
    if (p->serial.control & 0x20u)
        out_mask &= (uint8_t)~0x20u;
    if (p->serial.control & 0x10u) {
        out_mask |= 0x10u;
        latch = (uint8_t)((latch & ~0x10u) | (rl_mdserial_tx(&p->serial) ? 0x10u : 0u));
    }
    uint16_t outputs = md_pin_levels(console, out_mask);
    uint16_t pulled = (uint16_t)((p->external_value | ~p->external_mask) & md_pin_levels(console, 0x7Fu));
    uint16_t supply = md_pin_wire_bit(console, MD_WIRE_VCC);
    uint16_t host = (uint16_t)((md_pin_levels(console, latch) & outputs) | (pulled & ~outputs) | supply);
    uint16_t dev_host = md_pin_remap(console, device, host);
    uint16_t dev_pins = device == MD_PINS_SATURN ? saturn_device_pins(io, p, now, dev_host) :
                        md_pin_levels(device, device_lines(io, p, now, md_pin_signals(device, dev_host)));
    uint16_t pins = md_pin_remap(device, console, dev_pins);
    pins = (uint16_t)((pins & ~p->external_mask) | (pulled & p->external_mask));
    pins = (uint16_t)((pins & ~outputs) | (host & outputs));
    p->data_lines = (uint8_t)(md_pin_signals(console, pins) | (latch & 0x80u));
    p->socket_levels = port == 2 && io->no_ext_connector ? 0 : pins | supply;
}

uint16_t md_io_socket_levels(const md_io *io, unsigned port, bool device_side)
{
    if (port >= 3 || (port == 2 && io->no_ext_connector))
        return 0;
    const md_io_port *p = &io->port[port];
    md_pin_layout layout = console_layout(port);
    return device_side ? md_pin_remap(layout, device_layout(layout, p), p->socket_levels) : p->socket_levels;
}

void md_io_drive(md_io *io, unsigned port, uint64_t now, uint16_t mask, uint16_t levels)
{
    if (port >= 3 || (port == 2 && io->no_ext_connector))
        return;
    md_io_port *p = &io->port[port];
    md_pin_layout layout = console_layout(port);
    uint8_t old = p->data_lines;
    p->external_mask = mask & md_pin_levels(layout, 0x7Fu);
    p->external_value = levels & p->external_mask;
    rl_mdserial_rx(&p->serial, ((levels | ~mask) & md_pin_wire_bit(layout, MD_WIRE_TR)) != 0, now);
    update(io, p, now);
    if ((p->control & 0xC0u) == 0x80u && (old & 0x40u) && !(p->data_lines & 0x40u))
        p->external_irq = true;
}

bool md_io_irq_at(md_io *io, uint64_t now)
{
    bool pending = false;
    for (unsigned i = 0; i < 3; i++) {
        md_io_port *p = &io->port[i];
        rl_mdserial_advance(&p->serial, now);
        pending |= p->external_irq || rl_mdserial_irq(&p->serial);
    }
    return pending;
}

void md_io_ack_external(md_io *io)
{
    for (unsigned i = 0; i < 3; i++)
        io->port[i].external_irq = false;
}

static uint8_t version(const md_io *io)
{
    return (uint8_t)((io->model ? 1u : 0u) | (io->no_expansion ? 0x20u : 0u) | (io->pal ? 0x40u : 0u) |
                     (io->overseas ? 0x80u : 0u));
}

uint8_t md_io_read(md_io *io, uint64_t now, unsigned reg)
{
    reg &= 15u;
    if (reg == 0)
        return version(io);
    if (reg <= 3) {
        md_io_port *p = &io->port[reg - 1];
        expire(p, now);
        rl_mdserial_advance(&p->serial, now);
        if (p->device == MD_IO_PAD3 || p->device == MD_IO_PAD6)
            poll(p);
        update(io, p, now);
        return p->data_lines;
    }
    if (reg <= 6)
        return io->port[reg - 4].control;
    return rl_mdserial_read(&io->port[(reg - 7) / 3].serial, (reg - 7) % 3, now);
}

void md_io_write(md_io *io, uint64_t now, unsigned reg, uint8_t data)
{
    reg &= 15u;
    if (reg == 0)
        return;
    if (reg <= 6) {
        md_io_port *p = &io->port[(reg - 1) % 3];
        expire(p, now);
        rl_mdserial_advance(&p->serial, now);
        if (reg <= 3)
            p->data_latch = data;
        else
            p->control = data;
        update(io, p, now);
        return;
    }
    md_io_port *p = &io->port[(reg - 7) / 3];
    rl_mdserial_write(&p->serial, (reg - 7) % 3, data, now);
}
