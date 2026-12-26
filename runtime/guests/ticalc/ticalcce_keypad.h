/**
 * @file ticalcce_keypad.h
 * @brief The keypad scanner of the TI-84 Plus CE (ports A000-A07F,
 * memory-mapped at 0xF50000).
 *
 * Facts: WikiTI 84PCE:Ports:A000. 00 (32 bits): bits 0-1 scan mode (0 idle,
 * 1 indiscriminate key detection, 2 single scan, 3 continuous scan), bits
 * 2-15 APB (6 MHz) cycles to wait before scanning each row (default 0x3C0,
 * so the register holds 0xF00 and the mode can be written to the low byte),
 * bits 16-31 APB cycles between scans (default 0xF00; the page's restore
 * example writes 15 to byte 1, which is the same 0xF00 pattern). 04: bits 0-7 rows to
 * read, bits 8-15 columns to read (later column bits read 0), bits 16-31
 * the row mask of mode 1. 08 interrupt status (bit 0 scan complete, bit 1
 * data changed, bit 2 key pressed in mode 1; write 1 acknowledges), 0C
 * interrupt mask. 10-2F the data, one half-word per row (rows not read keep
 * their old value). 30-3F four 20-bit GPIO registers, role unknown.
 *
 * The key layout is the page's table: row 1 (data 0xF50012) graph, trace,
 * zoom, window, y=, 2nd, mode, del; row 2 sto ... alpha; and so on; the ON
 * key is not in the matrix (the interrupt controller's source 0).
 *
 * Mode 1 sets the data of every row in the mask to the OR of those rows
 * and raises status bit 2 while a key in a masked row is down (the bit
 * cannot be cleared by acknowledge until the key is released). A scan takes
 * rows x (row wait + 1) APB cycles and sets status bit 0; mode 2 then
 * returns to 0; mode 3 starts again after the scan wait. Bit 1 is set when
 * a scan changes a data register.
 *
 * Where the page is silent (relift decisions): the cycle counts convert
 * to CPU clocks as cycles x cpu_hz / 6 MHz with an exact remainder;
 * the rows and columns are 8 and 8 and the row mask 0xFF at power on; the
 * data in mode 1 follows key changes at once; a scan reads every row when
 * it completes.
 */
#ifndef RELIFT_TICALCCE_KEYPAD_H
#define RELIFT_TICALCCE_KEYPAD_H

#include "ticalc_model.h"

/** @brief Keys, code = row << 4 | column (the page's layout). */
enum ticalcce_key {
    TICALCCE_KEY_GRAPH = 0x10, TICALCCE_KEY_TRACE = 0x11, TICALCCE_KEY_ZOOM = 0x12, TICALCCE_KEY_WINDOW = 0x13,
    TICALCCE_KEY_Y_EQUALS = 0x14, TICALCCE_KEY_2ND = 0x15, TICALCCE_KEY_MODE = 0x16, TICALCCE_KEY_DEL = 0x17,
    TICALCCE_KEY_STO = 0x21, TICALCCE_KEY_LN = 0x22, TICALCCE_KEY_LOG = 0x23, TICALCCE_KEY_SQUARE = 0x24,
    TICALCCE_KEY_INVERSE = 0x25, TICALCCE_KEY_MATH = 0x26, TICALCCE_KEY_ALPHA = 0x27,
    TICALCCE_KEY_0 = 0x30, TICALCCE_KEY_1 = 0x31, TICALCCE_KEY_4 = 0x32, TICALCCE_KEY_7 = 0x33,
    TICALCCE_KEY_COMMA = 0x34, TICALCCE_KEY_SIN = 0x35, TICALCCE_KEY_APPS = 0x36, TICALCCE_KEY_XTHETAN = 0x37,
    TICALCCE_KEY_DOT = 0x40, TICALCCE_KEY_2 = 0x41, TICALCCE_KEY_5 = 0x42, TICALCCE_KEY_8 = 0x43,
    TICALCCE_KEY_LPAREN = 0x44, TICALCCE_KEY_COS = 0x45, TICALCCE_KEY_PRGM = 0x46, TICALCCE_KEY_STAT = 0x47,
    TICALCCE_KEY_NEG = 0x50, TICALCCE_KEY_3 = 0x51, TICALCCE_KEY_6 = 0x52, TICALCCE_KEY_9 = 0x53,
    TICALCCE_KEY_RPAREN = 0x54, TICALCCE_KEY_TAN = 0x55, TICALCCE_KEY_VARS = 0x56,
    TICALCCE_KEY_ENTER = 0x60, TICALCCE_KEY_PLUS = 0x61, TICALCCE_KEY_MINUS = 0x62, TICALCCE_KEY_MUL = 0x63,
    TICALCCE_KEY_DIV = 0x64, TICALCCE_KEY_POWER = 0x65, TICALCCE_KEY_CLEAR = 0x66,
    TICALCCE_KEY_DOWN = 0x70, TICALCCE_KEY_LEFT = 0x71, TICALCCE_KEY_RIGHT = 0x72, TICALCCE_KEY_UP = 0x73
};

/** @brief Everything a save state holds. */
typedef struct ticalcce_keypad {
    uint32_t control;
    uint32_t size;
    uint8_t status;
    uint8_t mask;
    uint16_t data[8];
    uint32_t gpio[4];
    uint8_t down[8];
    uint64_t wait;
    uint64_t acc;
    bool scanning;
} ticalcce_keypad;

/** @brief Power on: idle, nothing pressed. */
void ticalcce_keypad_init(ticalcce_keypad *k);
/** @brief A key goes down or up (code = row << 4 | column). */
void ticalcce_keypad_set(ticalcce_keypad *k, uint8_t code, bool pressed);
/** @brief Runs over CPU clocks at cpu_hz. */
void ticalcce_keypad_advance(ticalcce_keypad *k, uint64_t cycles, uint32_t cpu_hz);
/** @brief Byte read of offset 0 to 0x7F. */
uint8_t ticalcce_keypad_read(const ticalcce_keypad *k, unsigned offset);
/** @brief Byte write of offset 0 to 0x7F. */
void ticalcce_keypad_write(ticalcce_keypad *k, unsigned offset, uint8_t value);
/** @brief Whether the interrupt line is high (status and mask). */
bool ticalcce_keypad_line(const ticalcce_keypad *k);

#endif
