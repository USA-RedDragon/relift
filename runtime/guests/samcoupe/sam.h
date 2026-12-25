/**
 * @file sam.h
 * @brief The SAM Coupe as the Z80B sees it: the ASIC's memory paging
 * (LMPR, HMPR, VMPR; 256K or 512K internal RAM, up to 4 MB external RAM
 * through LEPR and HEPR), the four screen modes with the 16-entry CLUT
 * over 128 colours, border and screen off, line and frame interrupts with
 * the active-low status port, memory and I/O contention, the keyboard
 * matrix with both joysticks, the SAA1099 (runtime/chips/saa1099) and the
 * beeper, MIDI out, and the two VL1772 floppy interfaces wired through
 * runtime/chips/wd and runtime/chips/floppy.
 *
 * Facts from the SAM Coupe Technical Manual 3.0 (MGT, 1990), the Entropy
 * unofficial technical manual (CLUT brightness, mode 3/4 even screen page,
 * screen off), and the timings Dave Laundon measured on a real machine as
 * SimCoupe (GPL-2.0, commit 1f966036, run unmodified as an oracle by
 * check/oracle/simcoupe) reproduces them: contention slots, interrupt
 * position and length, and the HPEN and LPEN counters.
 *
 * Time is the CPU's T-state count since reset at 6 MHz; every access names
 * the T-state it starts at (memory and I/O wait states) or the T-state its
 * value is taken at (IN), non-decreasing. Reset starts a frame. A frame is
 * 312 lines of 384 T-states; on lines 0-191 the first 256 T-states draw the
 * screen (one mode 1, 2 or 4 pixel or two mode 3 pixels per T-state) and
 * the rest is border and blanking; lines 192-311 are border and blanking.
 * The line interrupt for line n is raised at T-state 256 of line n - 1
 * (line 311 for n = 0), the start of the right-hand border, as the manual
 * says; the frame interrupt 68 lines and 128 T-states before the first
 * screen pixel, at T-state 256 of line 243. Each status bit stays low for
 * RL_SAM_INT_T T-states.
 *
 * Internal RAM waits for the next 8 T-state slot from T-state 378 of the
 * line before a screen line to T-state 250 of the screen line, and for the
 * next 4 T-state slot elsewhere; in mode 1 the border also waits for 8
 * T-state slots in alternate 64 T-state blocks. The wait for an access
 * starting at T is mask - ((T + 4) & mask). ASIC ports F8-FF wait
 * 7 - ((T + 5) & 7).
 *
 * The ROM is the user's: init copies up to 32K of ROM bytes, NULL leaves
 * both ROM halves reading FF.
 */
#ifndef RELIFT_SAM_H
#define RELIFT_SAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "saa1099.h"
#include "wd.h"

#define RL_SAM_CPU_HZ 6000000u
#define RL_SAM_FDC_HZ 8000000u
#define RL_SAM_SAA_HZ 8000000u
#define RL_SAM_LINE_T 384u
#define RL_SAM_LINES 312u
#define RL_SAM_FRAME_T (RL_SAM_LINE_T * RL_SAM_LINES)
#define RL_SAM_SCREEN_LINES 192u
#define RL_SAM_SCREEN_T 256u
#define RL_SAM_INT_T 128u
#define RL_SAM_FRAME_INT_AT (243u * RL_SAM_LINE_T + RL_SAM_SCREEN_T)
#define RL_SAM_CONTEND_END 250u
#define RL_SAM_CONTEND_START 378u
#define RL_SAM_CONTEND_PHASE 134u
#define RL_SAM_MIDI_T 1920u
#define RL_SAM_SAMPLE_T 192u
#define RL_SAM_FLASH_FRAMES 16u

#define RL_SAM_ROM_SIZE 0x8000u
#define RL_SAM_PAGE 0x4000u
#define RL_SAM_EXT_MAX 0x400000u

#define RL_SAM_STATUS_LINE 0x01u
#define RL_SAM_STATUS_MOUSE 0x02u
#define RL_SAM_STATUS_MIDIIN 0x04u
#define RL_SAM_STATUS_FRAME 0x08u
#define RL_SAM_STATUS_MIDIOUT 0x10u

#define RL_SAM_LMPR_RAM0 0x20u
#define RL_SAM_LMPR_ROM1 0x40u
#define RL_SAM_LMPR_WPRAM 0x80u
#define RL_SAM_HMPR_MCNTRL 0x80u
#define RL_SAM_BORDER_MIC 0x08u
#define RL_SAM_BORDER_BEEP 0x10u
#define RL_SAM_BORDER_SOFF 0x80u
#define RL_SAM_KEY_EAR 0x40u

/** Full frame drawn by rl_sam_render: the 512x192 screen (modes 1, 2 and
 * 4 pixels doubled) inside 64 pixels of border left and right and 24 lines
 * above and below. */
#define RL_SAM_FRAME_W 640u
#define RL_SAM_FRAME_H 240u
#define RL_SAM_BORDER_X 64u
#define RL_SAM_BORDER_Y 24u

#define RL_SAM_DRIVES 2

/** Keys as row * 8 + bit, rows 0-7 the address lines A8-A15 that select
 * them and row 8 the RDMSEL row (A8-A15 all high); bits 0-4 read on port
 * 254, bits 5-7 on port 249. */
enum {
    RL_SAM_KEY_SHIFT = 0, RL_SAM_KEY_Z, RL_SAM_KEY_X, RL_SAM_KEY_C, RL_SAM_KEY_V, RL_SAM_KEY_F1, RL_SAM_KEY_F2,
    RL_SAM_KEY_F3,
    RL_SAM_KEY_A, RL_SAM_KEY_S, RL_SAM_KEY_D, RL_SAM_KEY_F, RL_SAM_KEY_G, RL_SAM_KEY_F4, RL_SAM_KEY_F5,
    RL_SAM_KEY_F6,
    RL_SAM_KEY_Q, RL_SAM_KEY_W, RL_SAM_KEY_E, RL_SAM_KEY_R, RL_SAM_KEY_T, RL_SAM_KEY_F7, RL_SAM_KEY_F8,
    RL_SAM_KEY_F9,
    RL_SAM_KEY_1, RL_SAM_KEY_2, RL_SAM_KEY_3, RL_SAM_KEY_4, RL_SAM_KEY_5, RL_SAM_KEY_ESC, RL_SAM_KEY_TAB,
    RL_SAM_KEY_CAPS,
    RL_SAM_KEY_0, RL_SAM_KEY_9, RL_SAM_KEY_8, RL_SAM_KEY_7, RL_SAM_KEY_6, RL_SAM_KEY_MINUS, RL_SAM_KEY_PLUS,
    RL_SAM_KEY_DELETE,
    RL_SAM_KEY_P, RL_SAM_KEY_O, RL_SAM_KEY_I, RL_SAM_KEY_U, RL_SAM_KEY_Y, RL_SAM_KEY_EQUALS, RL_SAM_KEY_QUOTE,
    RL_SAM_KEY_F0,
    RL_SAM_KEY_RETURN, RL_SAM_KEY_L, RL_SAM_KEY_K, RL_SAM_KEY_J, RL_SAM_KEY_H, RL_SAM_KEY_SEMICOLON,
    RL_SAM_KEY_COLON, RL_SAM_KEY_EDIT,
    RL_SAM_KEY_SPACE, RL_SAM_KEY_SYMBOL, RL_SAM_KEY_M, RL_SAM_KEY_N, RL_SAM_KEY_B, RL_SAM_KEY_COMMA,
    RL_SAM_KEY_PERIOD, RL_SAM_KEY_INV,
    RL_SAM_KEY_CNTRL, RL_SAM_KEY_DOWN, RL_SAM_KEY_UP, RL_SAM_KEY_LEFT, RL_SAM_KEY_RIGHT,
    RL_SAM_KEY_COUNT = 72,
};

/** Joystick bits for rl_sam_joystick. */
#define RL_SAM_JOY_LEFT 0x01u
#define RL_SAM_JOY_RIGHT 0x02u
#define RL_SAM_JOY_DOWN 0x04u
#define RL_SAM_JOY_UP 0x08u
#define RL_SAM_JOY_FIRE 0x10u

/** Beeper (port 254 bit 4) level 0 or 1 from T-state cycle on. */
typedef void (*rl_sam_beeper_fn)(void *user, uint64_t cycle, int level);
/** SAA1099 output: frames stereo samples at 31250 Hz (one every
 * RL_SAM_SAMPLE_T T-states), the first made at T-state cycle. */
typedef void (*rl_sam_sound_fn)(void *user, uint64_t cycle, const int16_t *lr, size_t frames);
/** A byte sent on MIDI out, finished at T-state cycle. */
typedef void (*rl_sam_midi_fn)(void *user, uint64_t cycle, uint8_t byte);

typedef struct rl_sam {
    uint8_t rom[RL_SAM_ROM_SIZE];
    bool have_rom;
    uint8_t *ram;
    size_t ram_pages;
    uint8_t *ext;
    size_t ext_pages;

    uint8_t lmpr, hmpr, vmpr, lepr, hepr;
    uint8_t border;
    uint8_t line_int;
    uint8_t hpen, lpen, lpen_bcd1;
    uint8_t clut[16];
    uint8_t keys[9];
    uint8_t joy[2];

    uint64_t cycle;
    uint64_t midi_int_from, midi_in_from;
    uint8_t midi_in;
    uint64_t midi_done;
    bool midi_busy;
    uint8_t midi_byte;

    rl_saa1099 saa;
    uint64_t saa_cycle;
    rl_sam_sound_fn sound;
    void *sound_user;
    rl_sam_beeper_fn beeper;
    void *beeper_user;
    rl_sam_midi_fn midi;
    void *midi_user;

    rl_wd *fdc[RL_SAM_DRIVES];
    rl_floppy_drive drives[RL_SAM_DRIVES];
    uint8_t fdc_side[RL_SAM_DRIVES];
} rl_sam;

/**
 * Make a machine. rom (rom_len bytes, at most 32K: ROM0 then ROM1) is
 * copied; NULL leaves the ROM reading FF. ram_size is 256K or 512K;
 * ext_size is 0 or a multiple of 16K up to 4 MB of external RAM. Returns
 * false when out of memory or a size is wrong.
 */
bool rl_sam_init(rl_sam *m, const uint8_t *rom, size_t rom_len, size_t ram_size, size_t ext_size);
void rl_sam_free(rl_sam *m);
/** The reset button at T-state now: the floppy controllers, paging
 * registers (LMPR 0: ROM0 in, ROM1 out), MIDI and border reset; RAM, the
 * CLUT, the SAA1099 and the line interrupt register keep their values; a
 * frame starts. */
void rl_sam_reset(rl_sam *m, uint64_t now);

uint8_t rl_sam_read(rl_sam *m, uint16_t addr, uint64_t now);
void rl_sam_write(rl_sam *m, uint16_t addr, uint8_t value, uint64_t now);
uint8_t rl_sam_in(rl_sam *m, uint16_t port, uint64_t now);
void rl_sam_out(rl_sam *m, uint16_t port, uint8_t value, uint64_t now);
/** A read without side effects. */
uint8_t rl_sam_peek(const rl_sam *m, uint16_t addr);

/** Wait states the ASIC adds to a memory access at addr starting at
 * T-state now (see above; the whole frame counts as border with the screen
 * off in modes 3 and 4); ROM and external RAM do not wait. */
unsigned rl_sam_mem_wait(const rl_sam *m, uint16_t addr, uint64_t now);
/** Wait states for an I/O access starting at T-state now: ASIC ports
 * F8-FF wait for their 8 T-state slot, other ports do not. */
unsigned rl_sam_io_wait(const rl_sam *m, uint16_t port, uint64_t now);

/** Run every device to now. */
void rl_sam_catch_up(rl_sam *m, uint64_t now);
/** The INT line at now (any status interrupt low). */
bool rl_sam_int(rl_sam *m, uint64_t now);
/** The status port's interrupt bits (0-4, active low) at now. */
uint8_t rl_sam_status(rl_sam *m, uint64_t now);
/** The earliest T-state after now at which an input may change. */
uint64_t rl_sam_next_event(rl_sam *m, uint64_t now);
/** Scan line (0-311) and T-state within the line at now. */
void rl_sam_beam(uint64_t now, unsigned *line, unsigned *t);

void rl_sam_key(rl_sam *m, unsigned key, bool down);
/** Joystick 1 overlays keys 6-0 and joystick 2 keys 1-5, Sinclair order
 * (left, right, down, up, fire). */
void rl_sam_joystick(rl_sam *m, unsigned stick, uint8_t bits);

void rl_sam_set_beeper(rl_sam *m, rl_sam_beeper_fn fn, void *user);
void rl_sam_set_sound(rl_sam *m, rl_sam_sound_fn fn, void *user);
void rl_sam_set_midi(rl_sam *m, rl_sam_midi_fn fn, void *user);
/** A byte arrives on MIDI in at T-state now: readable on port 253 and
 * signalled on status bit 2. */
void rl_sam_midi_receive(rl_sam *m, uint8_t byte, uint64_t now);

/** Insert a disk into drive unit (0-1), NULL to eject; not owned. */
void rl_sam_insert_disk(rl_sam *m, unsigned unit, rl_floppy_image *img, uint64_t now);
/** Nanoseconds at T-state cycle and the first T-state at or after ns. */
uint64_t rl_sam_ns(uint64_t cycle);
uint64_t rl_sam_cycle_at(uint64_t ns);

/** RGB888 of a 7-bit SAM colour. */
void rl_sam_colour(uint8_t colour, uint8_t rgb[3]);
/** Draw the frame (RL_SAM_FRAME_W x RL_SAM_FRAME_H) from the current
 * registers and memory as RGB888 rows of stride bytes; false when the
 * buffer is too small. */
bool rl_sam_render(const rl_sam *m, uint8_t *rgb, size_t stride, size_t len);

#endif
