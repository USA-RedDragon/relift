/**
 * @file trs80.h
 * @brief The TRS-80 Model I (with Expansion Interface), Model III and
 * Model 4 as the Z80 sees them: memory map and Model 4 banking, keyboard
 * matrix, video RAM and modes, cassette port, heartbeat interrupt, the
 * Model III/4 interrupt and NMI latches, and the floppy controller wired
 * through runtime/chips/wd and runtime/chips/floppy (FD1771 at 1 MHz on
 * the Model I, FD1793 at 1 MHz on the III and 4).
 *
 * Facts from the Radio Shack technical reference manuals and MAME's TRS-80
 * drivers (src/mame/trs/trs80*.cpp, BSD-3-Clause, see NOTICE).
 *
 * Time is the CPU's T-state count since reset, as the sms layer counts it:
 * every access names the T-state it happens at, non-decreasing. The Model
 * I runs at 10.6445 MHz / 6, the III at 20.2752 MHz / 10 and the 4 at that
 * or twice it (port EC bit 6). The FDC and drives run in nanoseconds; the
 * machine converts.
 *
 * The ROM and the character generator are the user's: init copies the
 * ROM bytes and keeps the chargen pointer. Without a chargen the video
 * draws relift's own font (font.c).
 *
 * Model III/4 FDC wait (port F4 bit 6): the next access after the wait is
 * set and before DRQ or INTRQ rises happens when one of them rises, or
 * when the 1,024 us watchdog ends it (Model III Technical Reference
 * Manual, wait state generation and WAITIMOUT logic; Model 4 manual 4.1.4);
 * the T-states the CPU stood still accumulate in stall, which the caller
 * adds to its count (rl_trs80_take_stall).
 *
 * Heartbeat: the Model I Expansion Interface interrupts every 25 ms from
 * its own 4 MHz oscillator (Expansion Interface Service Manual, real-time
 * clock); the Model III divides the 60 Hz vertical sync by two (Model III
 * manual, line printer and real time clock), and the Model 4 does too at
 * 2 MHz but interrupts on every vertical sync at 4 MHz (Model 4 manual
 * 3.1.9). The drive motor one-shot lasts 3 s on the Model I ("two or three
 * seconds") and 2 s on the III and 4 ("approximately two seconds"); on the
 * III and 4 any selected drive is ready and its head loaded (Model III
 * manual, disk bus selector logic).
 */
#ifndef RELIFT_TRS80_H
#define RELIFT_TRS80_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cassette.h"
#include "wd.h"

typedef enum {
    RL_TRS80_MODEL1 = 1,
    RL_TRS80_MODEL3 = 3,
    RL_TRS80_MODEL4 = 4,
} rl_trs80_model;

#define RL_TRS80_PEND_INT 1u
#define RL_TRS80_PEND_NMI 2u

#define RL_TRS80_DRIVES 4
#define RL_TRS80_ROM_MAX 0x3800u
#define RL_TRS80_RAM_MAX 0x20000u

#define RL_TRS80_M1_IRQ_RTC 0x80u
#define RL_TRS80_M1_IRQ_FDC 0x40u
#define RL_TRS80_IRQ_CASS_RISE 0x01u
#define RL_TRS80_IRQ_CASS_FALL 0x02u
#define RL_TRS80_IRQ_RTC 0x04u
#define RL_TRS80_NMI_FDC 0x80u
#define RL_TRS80_NMI_MOTOR 0x40u

/** Video mode bits (Model III/4, as MAME's trs80m3 m_mode): 32 columns,
 * 80 columns, inverse, alternate characters, video page. */
#define RL_TRS80_MODE_WIDE 0x01u
#define RL_TRS80_MODE_80 0x04u
#define RL_TRS80_MODE_INVERSE 0x08u
#define RL_TRS80_MODE_ALT 0x20u
#define RL_TRS80_MODE_PAGE 0x80u

/** Cassette output and Model 4 sound: level -1, 0 or 1 from T-state
 * cycle on. */
typedef void (*rl_trs80_audio_fn)(void *user, uint64_t cycle, int level);

typedef struct rl_trs80 {
    rl_trs80_model model;
    uint8_t rom[RL_TRS80_ROM_MAX];
    size_t rom_len;
    const uint8_t *chargen;
    size_t chargen_len;
    uint8_t *ram;
    size_t ram_len;
    uint8_t vram[0x800];
    uint8_t keys[8];

    uint64_t clock_num, clock_den;
    uint64_t base_cycle, base_ns;
    uint64_t cycle;
    uint64_t stall;

    uint64_t tick;
    uint8_t irq;
    uint8_t irq_mask;
    uint8_t nmi_mask;
    uint8_t nmi_latch;
    bool nmi_pending;

    uint8_t mode;
    bool m1_wide;
    uint8_t port_ec;
    uint8_t opreg;
    uint8_t crtc_reg;
    uint8_t crtc[18];
    uint16_t start_address;
    uint32_t low32, high32;

    uint8_t printer_status;
    uint8_t printer_data;
    uint8_t cass_unit;

    int cass_out;
    int speaker;
    bool cass_motor;
    rl_trs80_audio_fn audio;
    void *audio_user;
    rl_trs80_tape tape;
    bool tape_loaded;
    uint64_t tape_ns;
    int tape_level;
    uint8_t cass_data;

    rl_wd *fdc;
    rl_floppy_drive drives[RL_TRS80_DRIVES];
    int selected;
    uint64_t motor_off_ns;
    bool motor_on;
    bool wait;
    uint64_t wait_ns;
    bool drq, intrq;
} rl_trs80;

/**
 * Make a machine. rom (rom_len bytes, at most 12K on the Model I and 14K
 * on the III and 4) is copied, NULL leaves the ROM area reading FF;
 * chargen, when not NULL, is the character generator ROM (1K Model I,
 * 2K III/4) and must outlive the machine. ram_size is 4K-48K on the
 * Model I and III, 64K or 128K on the 4 (16K-48K also accepted).
 * Returns false when out of memory.
 */
bool rl_trs80_init(rl_trs80 *m, rl_trs80_model model, const uint8_t *rom, size_t rom_len, const uint8_t *chargen,
                   size_t chargen_len, size_t ram_size);
void rl_trs80_free(rl_trs80 *m);
/** Reset at T-state now: RAM kept, devices and banking to power-on, the
 * clock back to the slow rate, time still counting. */
void rl_trs80_reset(rl_trs80 *m, uint64_t now);

uint8_t rl_trs80_read(rl_trs80 *m, uint16_t addr, uint64_t now);
void rl_trs80_write(rl_trs80 *m, uint16_t addr, uint8_t value, uint64_t now);
uint8_t rl_trs80_in(rl_trs80 *m, uint16_t port, uint64_t now);
void rl_trs80_out(rl_trs80 *m, uint16_t port, uint8_t value, uint64_t now);
/** A read without side effects. */
uint8_t rl_trs80_peek(const rl_trs80 *m, uint16_t addr);

/** Run every device to now. */
void rl_trs80_catch_up(rl_trs80 *m, uint64_t now);
/** The asserted inputs at now as RL_TRS80_PEND_* bits: INT is a level,
 * NMI a latched edge until rl_trs80_ack. */
uint8_t rl_trs80_pending(rl_trs80 *m, uint64_t now);
/** The CPU takes an interrupt (RL_TRS80_PEND_NMI clears the edge). */
void rl_trs80_ack(rl_trs80 *m, uint8_t pend_bit);
/** The earliest T-state after now at which an input may change. */
uint64_t rl_trs80_next_event(rl_trs80 *m, uint64_t now);
/** T-states the FDC wait added since the last call. */
uint64_t rl_trs80_take_stall(rl_trs80 *m);
/** Nanoseconds since reset at T-state cycle, and the first T-state at or
 * after ns. */
uint64_t rl_trs80_ns(const rl_trs80 *m, uint64_t cycle);
uint64_t rl_trs80_cycle_at(const rl_trs80 *m, uint64_t ns);

/** Key at row (0-7, the address line A0-A7 that selects it) and bit. */
void rl_trs80_key(rl_trs80 *m, unsigned row, unsigned bit, bool down);

void rl_trs80_set_audio(rl_trs80 *m, rl_trs80_audio_fn fn, void *user);
/** Insert a CAS image (bytes not owned); level1 picks 250 baud. NULL
 * removes the tape. */
void rl_trs80_insert_tape(rl_trs80 *m, const uint8_t *bytes, size_t len, bool level1, uint64_t now);

/** Insert a disk into drive unit (0-3), NULL to eject. The image is not
 * owned. */
void rl_trs80_insert_disk(rl_trs80 *m, unsigned unit, rl_floppy_image *img, uint64_t now);

/** Size of the frame for the current mode. */
void rl_trs80_screen_size(const rl_trs80 *m, unsigned *width, unsigned *height);
/** Draw the screen as RGB888 rows of stride bytes; returns false when the
 * buffer is too small. */
bool rl_trs80_render(const rl_trs80 *m, uint8_t *rgb, size_t stride, size_t len);

#endif
