/**
 * @file mdio.h
 * @brief The Mega Drive's I/O chip: the version register, the two
 * controller ports and the extension port (data, control and serial
 * registers), and the pads on them: the 3-button pad and the 6-button pad
 * with its TH count and timeout.
 *
 * Registers are numbered as the bus gives them, reg r at $A10001 + 2r:
 * 0 the version, 1 to 3 the port data, 4 to 6 the port control, 7 to 15
 * the serial registers (transmit, receive, control per port). Time is the
 * master clock. The pads read the buttons the machine last set with
 * md_io_set_buttons.
 */
#ifndef RELIFT_GENESIS_MDIO_H
#define RELIFT_GENESIS_MDIO_H

#include "mdpad.h"
#include "mdserial.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief What a port has plugged in. */
typedef enum md_io_device {
    MD_IO_NONE = 0,
    MD_IO_PAD3 = 1,
    MD_IO_PAD6 = 2,
    MD_IO_MOUSE = 3,
    MD_IO_MOUSE2 = 4,
    MD_IO_PRINTER = 5,
    MD_IO_TEN_KEY = 6,
    MD_IO_SEGA_TAP = 7,
    MD_IO_EA_TAP = 8,
    MD_IO_SATURN_KEYBOARD = 9,
    MD_IO_SMS_PAD = 10,
    MD_IO_SATURN_PAD = 11,
    MD_IO_SMS_PADDLE = 12,
    MD_IO_SPORTS_PAD_RELATIVE = 13,
} md_io_device;

/** @brief Motion to send in the next mouse packet, positive right and up; buttons are Start, middle, right and left (bits 3–0). */
typedef struct md_io_mouse_input {
    int32_t dx, dy;
    uint8_t buttons;
} md_io_mouse_input;

/** @brief A peripheral connected to one port of a multitap. */
typedef struct md_io_slot {
    md_io_device device;
    uint16_t buttons;
    md_io_mouse_input mouse;
    uint64_t timeout_at;
    uint8_t counter;
} md_io_slot;

/** @brief A queued Saturn keyboard make or break event. */
typedef struct md_io_key_event {
    uint8_t code;
    bool down;
} md_io_key_event;

#define MD_IO_KEYS 32u

typedef struct md_io_keyboard {
    md_io_key_event event[MD_IO_KEYS];
    uint16_t pad, report_pad;
    uint64_t repeat_at, report_repeat_at;
    uint8_t head, count, locks, report_locks;
    uint8_t repeat_key, repeat_reads, report_repeat_key, report_repeat_reads;
    bool latched, japanese;
} md_io_keyboard;

/** @brief The 6-button pad's count resets this many microseconds after the last TH rise. */
#define MD_IO_PAD6_TIMEOUT_US 1600u

/** @brief Nibble link packet, clock input TR and acknowledgement TL. */
typedef struct md_io_nibbles {
    uint8_t data[31];
    uint8_t index, size;
    bool tr, tl;
    uint64_t data_at, ack_at;
} md_io_nibbles;

/** @brief One port and its device. */
typedef struct md_io_port {
    uint8_t device;
    uint8_t control;
    uint8_t data_latch;
    uint8_t data_lines;
    mdserial serial;
    uint16_t socket_levels, external_value, external_mask;
    bool external_irq;
    /** @brief The device's TH input, the 6-button count (0 to 4) and the master clock its count resets at. */
    bool select;
    uint8_t counter;
    uint64_t timeout_at;
    uint16_t buttons;
    bool y_hold, x_hold;
    bool up, down, left, right;
    md_io_mouse_input mouse;
    md_io_mouse_input mouse_packet;
    md_io_nibbles nibbles;
    md_io_slot tap[4];
    md_io_mouse_input tap_packet[4];
    md_io_keyboard keyboard;
    uint8_t keypad[10];
    uint8_t printer_pins, printer_shift, printer_bits;
    uint8_t paddle_position, paddle_sample;
    uint64_t paddle_sample_cycle;
    void (*printer_byte)(void *, uint8_t);
    bool (*printer_busy)(const void *);
    void *printer_user;
} md_io_port;

/** @brief The chip. */
typedef struct md_io {
    md_io_port port[3];
    /** @brief The version register's inputs: overseas (not Japan), PAL, no expansion unit, and the model bit (1 with TMSS). */
    bool overseas;
    bool pal;
    bool no_expansion;
    bool no_ext_connector;
    bool model;
    /** @brief The master clock rate, for the pad's timeout. */
    uint32_t mclk;
} md_io;

/** @brief Power on with the version register's inputs; nothing plugged in. */
void md_io_reset(md_io *io, uint32_t mclk, bool overseas, bool pal, bool no_expansion, bool model);
/** @brief Plugs device into port (0, 1, or 2 for the extension port). */
void md_io_connect(md_io *io, unsigned port, md_io_device device);
/** @brief The buttons held on port's pad. */
void md_io_set_buttons(md_io *io, unsigned port, uint16_t buttons);
void md_io_move_paddle(md_io *io, unsigned port, int32_t dx);
/** @brief Add mouse motion (positive right and up), replacing the held buttons. */
void md_io_add_mouse(md_io *io, unsigned port, int32_t dx, int32_t dy, uint8_t buttons);
/** @brief Update externally driven pins of the numbered console socket; bit zero denotes pin 1. */
void md_io_drive(md_io *io, unsigned port, uint64_t now, uint16_t mask, uint16_t levels);
/** @brief Sample the numbered console or device-side socket, including the fixed power pin. */
uint16_t md_io_socket_levels(const md_io *io, unsigned port, bool device_side);
/** @brief External interrupt request before the VDP mask. */
bool md_io_irq_at(md_io *io, uint64_t now);
/** @brief Acknowledge latched TH changes; the receive request follows the UART's data-ready flag. */
void md_io_ack_external(md_io *io);
/** @brief A read of register reg at master clock now. */
uint8_t md_io_read(md_io *io, uint64_t now, unsigned reg);
/** @brief A write of register reg at master clock now. */
void md_io_write(md_io *io, uint64_t now, unsigned reg, uint8_t data);

#endif
