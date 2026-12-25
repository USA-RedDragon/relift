/**
 * @file ep.h
 * @brief The Enterprise 64 and 128 as the Z80A sees them: Dave's memory
 * paging (ports B0-B3 over 256 segments of 16K), its interrupts (1 Hz,
 * 1 kHz, 50 Hz or tone generator, Nick's VINT on INT1 and the serial input
 * on INT2; status and latch reset on port B4), its sound generator (three
 * tone channels with polynomial distortion, high-pass filters and ring
 * modulators, the noise channel with its polynomial counters and filters,
 * 6-bit stereo amplitudes and D/A mode), its wait states (port BF), the
 * keyboard rows (port B5), the joysticks, cassette, printer and serial bits
 * (ports B5-B7); Nick's line parameter table walk and every video mode
 * (ports 80-83, nick.h); the video RAM wait states; and the EXDOS card's
 * WD1770 (ports 10-13) and drive latch (port 18) wired through
 * runtime/chips/wd and runtime/chips/floppy.
 *
 * Facts from Dave's register description (DPC/Dave/1 Issue 5, Intelligent
 * Software 1984), the Nick Chip Programmers Guide, and MAME's BSD-3 ep64,
 * dave, nick and exdos drivers (Curt Coder; see NOTICE) for the port
 * wiring, the B4 status bits and the line parameter table walk.
 *
 * Time is the CPU's T-state count at 4 MHz since reset; every access names
 * the T-state it happens at, non-decreasing. Reset starts everything at
 * T-state 0 relative to the reset time: Dave's sound clock ticks every 16
 * T-states (250 kHz); the 1 kHz, 50 Hz and 1 Hz interrupts come every
 * 4000, 80000 and 4000000 T-states, each toggling its divider bit on port
 * B4 (a square wave at half the interrupt rate) and setting its latch; a
 * tone channel selected as the interrupt source does the same on each of
 * its counter's underflows (250000 / (n + 1) Hz). A Nick scanline is 64 us
 * (256 T-states) of 57 slots; slot k of the frame starts at T-state
 * ceil(k * 256 / 57). Nick reads the line parameter block and draws the
 * line at the start of the line, from the video RAM at that moment.
 *
 * Model of the sound generator (the documents give the wiring, not the
 * gates): a tone channel's 12-bit counter counts the 250 kHz clock and
 * underflows every n + 1 ticks; a pure tone toggles on each underflow, a
 * distorted one takes the selected polynomial counter's output instead.
 * The polynomial counters are maximal-length shift registers (4: x^4+x^3+1,
 * 5: x^5+x^3+1, 7: x^7+x^6+1, 9: x^9+x^5+1, 11: x^11+x^9+1, 15: x^15+x^14+1,
 * 17: x^17+x^14+1) clocked by the 250 kHz clock, except the one feeding
 * the noise channel, which is clocked by the noise clock (31.25 kHz or a
 * tone channel's rising edge). A high-pass filter is a latch of the
 * channel's output taken on the rising edge of its clock channel,
 * exclusive-ored with the output; the noise low-pass filter is a latch
 * taken on the rising edge of tone channel 2; a ring modulator exclusive-ors
 * the other channel's unfiltered output. Each channel adds its 6-bit
 * amplitude to its side while its output is high.
 *
 * ROMs are the user's: init copies the given segments, NULL or none leaves
 * every non-RAM segment reading FF.
 */
#ifndef RELIFT_EP_H
#define RELIFT_EP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nick.h"
#include "wd.h"

#define RL_EP_CPU_HZ 4000000u
#define RL_EP_FDC_HZ 8000000u
#define RL_EP_SEGMENT 0x4000u
#define RL_EP_TICK_T 16u
#define RL_EP_SAMPLE_TICKS 8u
#define RL_EP_SAMPLE_T (RL_EP_TICK_T * RL_EP_SAMPLE_TICKS)
#define RL_EP_KHZ_T 4000u
#define RL_EP_50HZ_T 80000u
#define RL_EP_1HZ_T 4000000u
#define RL_EP_SAMPLE_SCALE 64

#define RL_EP_INT_TIMER 0x01u
#define RL_EP_INT_TIMER_LATCH 0x02u
#define RL_EP_INT_1HZ 0x04u
#define RL_EP_INT_1HZ_LATCH 0x08u
#define RL_EP_INT_INT1 0x10u
#define RL_EP_INT_INT1_LATCH 0x20u
#define RL_EP_INT_INT2 0x40u
#define RL_EP_INT_INT2_LATCH 0x80u
#define RL_EP_INT_LATCHES 0xAAu

#define RL_EP_DRIVES 4

typedef enum {
    RL_EP_64,
    RL_EP_128,
} rl_ep_model;

/** A ROM placed at segment onward: len bytes, a whole number of segments
 * after rounding up (the tail reads FF). */
typedef struct {
    uint8_t segment;
    const uint8_t *bytes;
    size_t len;
} rl_ep_rom;

/** Keys as row * 8 + bit: rows 0-9 select with port B5 bits 0-3 and read
 * active low on port B5. */
enum {
    RL_EP_KEY_N = 0, RL_EP_KEY_BACKSLASH, RL_EP_KEY_B, RL_EP_KEY_C, RL_EP_KEY_V, RL_EP_KEY_X, RL_EP_KEY_Z,
    RL_EP_KEY_LSHIFT,
    RL_EP_KEY_H, RL_EP_KEY_LOCK, RL_EP_KEY_G, RL_EP_KEY_D, RL_EP_KEY_F, RL_EP_KEY_S, RL_EP_KEY_A, RL_EP_KEY_CTRL,
    RL_EP_KEY_U, RL_EP_KEY_Q, RL_EP_KEY_Y, RL_EP_KEY_R, RL_EP_KEY_T, RL_EP_KEY_E, RL_EP_KEY_W, RL_EP_KEY_TAB,
    RL_EP_KEY_7, RL_EP_KEY_1, RL_EP_KEY_6, RL_EP_KEY_4, RL_EP_KEY_5, RL_EP_KEY_3, RL_EP_KEY_2, RL_EP_KEY_ESC,
    RL_EP_KEY_F4, RL_EP_KEY_F8, RL_EP_KEY_F3, RL_EP_KEY_F6, RL_EP_KEY_F5, RL_EP_KEY_F7, RL_EP_KEY_F2, RL_EP_KEY_F1,
    RL_EP_KEY_8, RL_EP_KEY_9 = 42, RL_EP_KEY_MINUS, RL_EP_KEY_0, RL_EP_KEY_CARET, RL_EP_KEY_ERASE,
    RL_EP_KEY_J = 48, RL_EP_KEY_K = 50, RL_EP_KEY_SEMICOLON, RL_EP_KEY_L, RL_EP_KEY_COLON, RL_EP_KEY_RBRACKET,
    RL_EP_KEY_STOP = 56, RL_EP_KEY_JOY_DOWN, RL_EP_KEY_JOY_RIGHT, RL_EP_KEY_JOY_UP, RL_EP_KEY_HOLD,
    RL_EP_KEY_JOY_LEFT, RL_EP_KEY_ENTER, RL_EP_KEY_ALT,
    RL_EP_KEY_M, RL_EP_KEY_DEL, RL_EP_KEY_COMMA, RL_EP_KEY_SLASH, RL_EP_KEY_PERIOD, RL_EP_KEY_RSHIFT,
    RL_EP_KEY_SPACE, RL_EP_KEY_INS,
    RL_EP_KEY_I, RL_EP_KEY_O = 74, RL_EP_KEY_AT, RL_EP_KEY_P, RL_EP_KEY_LBRACKET,
    RL_EP_KEY_COUNT = 80,
};

/** Joystick bits for rl_ep_joystick. */
#define RL_EP_JOY_FIRE 0x01u
#define RL_EP_JOY_UP 0x02u
#define RL_EP_JOY_DOWN 0x04u
#define RL_EP_JOY_LEFT 0x08u
#define RL_EP_JOY_RIGHT 0x10u

/** Dave's output: frames stereo samples at 31250 Hz (one every
 * RL_EP_SAMPLE_T T-states, the mean of its eight 250 kHz ticks times
 * RL_EP_SAMPLE_SCALE), the first made at T-state cycle. */
typedef void (*rl_ep_sound_fn)(void *user, uint64_t cycle, const int16_t *lr, size_t frames);
/** A byte strobed to the printer at T-state cycle. */
typedef void (*rl_ep_printer_fn)(void *user, uint64_t cycle, uint8_t byte);

typedef struct {
    uint16_t count;
    uint8_t out;
    uint8_t raw;
    uint8_t hp;
} rl_ep_tone;

typedef struct rl_ep {
    rl_ep_model model;
    uint8_t *seg[256];
    bool seg_ram[256];
    uint8_t *rom;
    uint8_t *ram;
    size_t ram_size;
    uint8_t *frame;

    uint8_t page[4];
    uint8_t regs[32];
    uint8_t irq_status, irq_enable;
    uint8_t bf;
    uint8_t b5, b6_out, b7;
    uint8_t keys[10];
    uint8_t joy[3];
    bool tape_level, printer_busy, serial_data, serial_status;

    uint64_t epoch;
    uint64_t cycle;
    uint64_t next_tick, next_line, next_timer, next_1hz;

    rl_ep_tone tone[3];
    uint8_t noise_raw, noise_out, noise_hp, noise_lp;
    uint8_t poly4, poly5, poly7;
    uint32_t polyn;
    unsigned noise_div;
    unsigned sample_ticks;
    uint32_t acc[2];
    uint64_t sample_cycle;
    int16_t buf[2 * 128];
    size_t buf_frames;
    rl_ep_sound_fn sound;
    void *sound_user;
    rl_ep_printer_fn printer;
    void *printer_user;

    rl_nick nick;

    rl_wd *fdc;
    rl_floppy_drive drives[RL_EP_DRIVES];
    bool changed[RL_EP_DRIVES];
    int selected;
    uint8_t exdos;
} rl_ep;

/**
 * Make a machine. ram_size is 0 for the model's own RAM (64K, segments
 * FC-FF; 128K, segments F8-FF) or a multiple of 16K, placed from segment FF
 * down, up to 3968K (segments 08-FF). roms (count entries, may be NULL)
 * are copied into their segments; a ROM over RAM is an error. Returns
 * false when out of memory or a size is wrong.
 */
bool rl_ep_init(rl_ep *m, rl_ep_model model, const rl_ep_rom *roms, size_t count, size_t ram_size);
void rl_ep_free(rl_ep *m);
/** Reset at T-state now: Dave's registers clear (all pages segment 0,
 * interrupts off, waits on every access), Nick restarts its line parameter
 * table walk, EXDOS deselects its drives; RAM keeps its contents. */
void rl_ep_reset(rl_ep *m, uint64_t now);

uint8_t rl_ep_read(rl_ep *m, uint16_t addr, uint64_t now);
void rl_ep_write(rl_ep *m, uint16_t addr, uint8_t value, uint64_t now);
uint8_t rl_ep_in(rl_ep *m, uint16_t port, uint64_t now);
void rl_ep_out(rl_ep *m, uint16_t port, uint8_t value, uint64_t now);
/** A read without side effects. */
uint8_t rl_ep_peek(const rl_ep *m, uint16_t addr);
/** The 22-bit address of a CPU address under the current paging. */
uint32_t rl_ep_physical(const rl_ep *m, uint16_t addr);

/** Wait states for a memory access at addr starting at T-state now; m1 for
 * an opcode fetch. Video RAM (segments FC-FF, or every segment from 08 up
 * with port BF bit 0 set) waits for the start of the next Nick slot; other
 * memory takes Dave's one wait state on every access (BF bits 3-2 = 00) or
 * on opcode fetches (01), none for 10 and 11. */
unsigned rl_ep_mem_wait(const rl_ep *m, uint16_t addr, uint64_t now, bool m1);
/** The T-state the Nick slot holding now starts at, and the next one. */
uint64_t rl_ep_slot_start(const rl_ep *m, uint64_t now);
uint64_t rl_ep_next_slot(const rl_ep *m, uint64_t now);

/** Run every device to now. */
void rl_ep_catch_up(rl_ep *m, uint64_t now);
/** Dave's IRQ line at now. */
bool rl_ep_int(rl_ep *m, uint64_t now);
/** The earliest T-state after now at which an input may change. */
uint64_t rl_ep_next_event(rl_ep *m, uint64_t now);

void rl_ep_key(rl_ep *m, unsigned key, bool down);
/** Joystick 0 is the keyboard's own (row 7; fire is the space bar),
 * joysticks 1 and 2 the external ones, read on port B6 bits 0 and 1 with
 * keyboard rows 0-4 selecting fire, up, down, left and right. */
void rl_ep_joystick(rl_ep *m, unsigned stick, uint8_t bits);
/** Cassette input level (port B6 bits 6 and 7 read 1 while it is low). */
void rl_ep_tape_in(rl_ep *m, bool level, uint64_t now);
/** Cassette remote outputs (port B5 bits 6 and 7) and the tape output
 * (the left D/A output non-zero). */
bool rl_ep_tape_motor(const rl_ep *m, unsigned deck);
bool rl_ep_tape_out(rl_ep *m, uint64_t now);
/** Printer busy input (port B6 bit 3) and the serial inputs (bits 4 and 5);
 * the serial data input is also Dave's INT2 pin. */
void rl_ep_printer_busy(rl_ep *m, bool busy);
void rl_ep_serial_in(rl_ep *m, bool data, bool status, uint64_t now);

void rl_ep_set_sound(rl_ep *m, rl_ep_sound_fn fn, void *user);
void rl_ep_set_printer(rl_ep *m, rl_ep_printer_fn fn, void *user);
/** Flush buffered samples to the sound callback. */
void rl_ep_flush_sound(rl_ep *m);
/** The instantaneous left and right amplitude sums (0-252). */
void rl_ep_levels(const rl_ep *m, unsigned *left, unsigned *right);

/** Insert a disk into EXDOS drive unit (0-3), NULL to eject; not owned. */
void rl_ep_insert_disk(rl_ep *m, unsigned unit, rl_floppy_image *img, uint64_t now);
/** Nanoseconds at T-state cycle and the first T-state at or after ns. */
uint64_t rl_ep_ns(uint64_t cycle);
uint64_t rl_ep_cycle_at(uint64_t ns);

/** Draw the frame (RL_NICK_FRAME_W x RL_NICK_FRAME_H) as RGB888 rows of
 * stride bytes; false when the buffer is too small. */
bool rl_ep_render(const rl_ep *m, uint8_t *rgb, size_t stride, size_t len);

#endif
