/**
 * @file st.h
 * @brief The Atari ST and STE as the 68000 sees them: the MMU's RAM banks
 * (128 KiB, 512 KiB or 2 MiB per bank, set by $FF8001), the ROM windows at
 * $E00000 and $FC0000, the cartridge port at $FA0000, the I/O area
 * $FF8000-$FFFFFF, the GLUE's line and frame timing with the HBL (IPL 2) and
 * VBL (IPL 4) interrupts and the MMU's video address counter, interrupt
 * priority with the MFP at IPL 6, the MC68901 MFP (runtime/chips/mfp68901)
 * with its GPIP wiring, the keyboard and MIDI ACIAs (runtime/chips/acia6850)
 * with the IKBD in front of the keyboard one, the YM2149, and the DMA chip
 * with the WD1772 and two 3.5" drives (runtime/chips/wd, runtime/chips/floppy).
 * The Shifter (shifter.h) draws each line at its end from the words at the
 * line's video counter, with every palette write placed at its pixel.
 *
 * Time. Every call that touches a device takes the time in nanoseconds since
 * reset, monotonic; the CPU's clock is the crystal over 4 (8021247 Hz PAL,
 * 8010600 Hz NTSC) and rl_st_ns and rl_st_cycle convert (the conversion is
 * exact in integers: rl_st_cycle(rl_st_ns(c)) == c). The GLUE counts CPU
 * clocks. Devices run in event order: each access first runs everything due
 * by its time, pin changes between devices (the ACIAs' IRQ and the FDC's
 * INTRQ into GPIP4 and GPIP5, display enable into timer B's input) are
 * applied to the MFP in time order, and rl_st_next_event bounds a run of
 * lifted code: nothing the CPU can see changes before it unless the machine
 * acts.
 *
 * Bus. rl_st_read and rl_st_write take a 24-bit address, a size of 1, 2 or 4
 * and the privilege of the access, and return RL_ST_OK, RL_ST_BUS_ERROR or
 * RL_ST_ADDRESS_ERROR (a word or long at an odd address). The first 8 bytes
 * read as the ROM's; $000000-$0007FF and all of $FF8000-$FFFFFF are
 * supervisor only; RAM above the configured size, $400000-$DFFFFF,
 * $F00000-$F9FFFF, $FF0000-$FF7FFF and writes to ROM or the cartridge bus
 * error; so does any I/O address no chip decodes. A byte lane no register
 * sits on reads $FF and ignores writes. The 68000 gets its bus slot from the
 * MMU in 4-clock steps: rl_st_wait is the clocks an access starting at a
 * CPU clock count waits.
 *
 * Measured against Hatari 2.6.1 (unmodified, our own synthetic programs,
 * runtime/guests/atarist/tests/replay_test.c): CPU clock 0 is line 0 clock 0
 * of frame 0; the sync register resets to 60 Hz, so frame 0 has 263 lines;
 * a line's length is latched at its start and a frame's line count at its
 * start; no VBL in frame 0, then VBL at line 0 clock 64 and HBL at the end of
 * every line; display lines 63-262 (50 Hz), 34-233 (60 Hz), 34-433 (71 Hz),
 * cut at 3 lines before the end of a short frame; the video counter read at
 * bus start t on a display line is the line's start value plus 2 bytes per 4
 * clocks after the first 60, 56 or 4 clocks (mono), held at 160 or 80 bytes;
 * it reloads from the base at line 310 or 260 clock 56 (mono: line 0); timer
 * B's event follows the display end by 24 clocks. Not yet checked: the
 * 4-clock MMU slot (rl_st_wait), sync switching inside a line and the IKBD
 * reset delay.
 */
#ifndef RELIFT_ATARIST_ST_H
#define RELIFT_ATARIST_ST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "acia6850.h"
#include "ay8910.h"
#include "floppy.h"
#include "ikbd.h"
#include "mfp68901.h"
#include "shifter.h"
#include "ser.h"
#include "wd.h"

#define RL_ST_CPU_HZ_PAL 8021247u
#define RL_ST_CPU_HZ_NTSC 8010600u
#define RL_ST_MFP_HZ 2457600u
#define RL_ST_YM_HZ 2000000u
#define RL_ST_ACIA_HZ 500000u
#define RL_ST_FDC_HZ 8000000u
#define RL_ST_DRIVES 2

#define RL_ST_ADDR_MASK 0xFFFFFFu
#define RL_ST_ROM_E00000 0xE00000u
#define RL_ST_ROM_FC0000 0xFC0000u
#define RL_ST_ROM_MAX 0x100000u
#define RL_ST_CART_BASE 0xFA0000u
#define RL_ST_CART_MAX 0x20000u
#define RL_ST_RAM_MAX 0x400000u

#define RL_ST_AUTOVECTOR 0x100u

#define RL_ST_GPIP_PRINTER_BUSY 0
#define RL_ST_GPIP_ACIA 4
#define RL_ST_GPIP_FDC 5
#define RL_ST_GPIP_MONO 7


typedef enum rl_st_status {
    RL_ST_OK = 0,
    RL_ST_BUS_ERROR = 1,
    RL_ST_ADDRESS_ERROR = 2,
} rl_st_status;

typedef enum rl_st_model {
    RL_ST_MODEL_ST = 0,
    RL_ST_MODEL_STE = 1,
} rl_st_model;

/** ram_kib is the installed RAM: 256, 512, 640, 1024, 1152, 2048, 2560 or 4096. */
typedef struct rl_st_config {
    rl_st_model model;
    bool ntsc;
    bool mono;
    unsigned ram_kib;
} rl_st_config;

/**
 * Machine outputs, every member optional. irq gets the interrupt priority
 * level the 68000's IPL pins show (0 to 7) when it changes; midi_out each
 * byte the MIDI ACIA starts to send; ym_port the pins of YM port 0 (A) or 1
 * (B) when they change.
 */
typedef struct rl_st_hooks {
    void *user;
    void (*irq)(void *user, unsigned level, uint64_t ns);
    void (*midi_out)(void *user, uint64_t ns, uint8_t byte);
    void (*ym_port)(void *user, uint64_t ns, unsigned port, uint8_t pins);
} rl_st_hooks;

typedef struct rl_st_pin {
    uint64_t ns;
    uint8_t kind;
    uint8_t pin;
    bool level;
} rl_st_pin;

typedef struct rl_st_glue {
    uint64_t line_start;
    uint32_t line;
    uint8_t stage;
    uint16_t line_cycles, de_start, de_end, tb_at;
    uint16_t lines, de_first, de_lines, reload_line;
    bool de;
    uint32_t counter;
    uint64_t frames;
} rl_st_glue;

typedef struct rl_st_dma {
    uint32_t addr;
    uint16_t count;
    uint16_t mode;
    bool error;
    uint8_t fifo[16];
    uint8_t fifo_n, fifo_pos;
    uint16_t sector_bytes;
    bool drq;
} rl_st_dma;

typedef struct rl_st {
    rl_st_config cfg;
    uint32_t cpu_hz;
    uint8_t *ram;
    uint32_t ram_size;
    uint32_t phys[2];
    uint8_t memcfg;
    uint32_t logical[2];
    uint8_t *rom;
    uint32_t rom_len;
    uint32_t rom_base;
    uint8_t *cart;
    uint32_t cart_len;
    uint64_t now;
    rl_st_hooks hooks;

    rl_st_glue glue;
    uint32_t video_base;
    uint8_t line_offset, hscroll, sync, shift_mode;
    uint16_t palette[16];
    uint8_t ste_io[3][0x40];

    bool hbl_pend, vbl_pend, mfp_irq, kbd_irq, midi_irq, fdc_intrq;
    uint8_t ipl;
    uint8_t gpip_pins;

    rl_mfp *mfp;
    rl_acia *kbd, *midi;
    rl_ikbd ikbd;
    rl_ay ym;
    uint8_t ym_pins[2];
    rl_wd *wd;
    rl_floppy_drive drives[RL_ST_DRIVES];
    rl_floppy_image *disks[RL_ST_DRIVES];
    int drive_sel;
    unsigned side;
    rl_st_dma dma;

    rl_st_pin pins[64];
    unsigned pin_n;

    rl_shifter shifter;
} rl_st;

/** Builds a machine in reset. False when out of memory or the config is not an ST's. */
bool rl_st_init(rl_st *m, const rl_st_config *cfg);
void rl_st_free(rl_st *m);
void rl_st_set_hooks(rl_st *m, const rl_st_hooks *hooks);
/** The reset line at ns: every chip resets, RAM and the MMU configuration stay. */
void rl_st_reset(rl_st *m, uint64_t ns);

/** The ROM image (copied): at $E00000 for up to 1 MiB, or $FC0000 for up to 192 KiB. NULL len 0 removes it. */
bool rl_st_load_rom(rl_st *m, const uint8_t *data, uint32_t len, uint32_t base);
/** The cartridge at $FA0000 (copied), up to 128 KiB. */
bool rl_st_load_cart(rl_st *m, const uint8_t *data, uint32_t len);
/** Disk image into drive unit 0 or 1, NULL to eject; not owned. */
void rl_st_insert_disk(rl_st *m, unsigned unit, rl_floppy_image *img, uint64_t ns);

uint64_t rl_st_ns(const rl_st *m, uint64_t cycle);
uint64_t rl_st_cycle(const rl_st *m, uint64_t ns);
/** Clocks an access starting at CPU clock count cycle waits for its 4-clock MMU slot. */
unsigned rl_st_wait(uint64_t cycle);

rl_st_status rl_st_read(rl_st *m, uint32_t addr, unsigned size, bool supervisor, uint64_t ns, uint32_t *value);
rl_st_status rl_st_write(rl_st *m, uint32_t addr, unsigned size, bool supervisor, uint64_t ns, uint32_t value);
/** A byte of the address space without side effects (RAM, ROM, cartridge), or -1 where none. */
int rl_st_peek(const rl_st *m, uint32_t addr);

/** Runs every device to ns. */
void rl_st_run(rl_st *m, uint64_t ns);
/** The earliest time after ns at which a device changes what the CPU can see, UINT64_MAX when idle. */
uint64_t rl_st_next_event(rl_st *m, uint64_t ns);
/** The interrupt priority level the 68000 sees. */
unsigned rl_st_ipl(const rl_st *m);
/** The interrupt acknowledge cycle of level (1-7): the vector, or RL_ST_AUTOVECTOR. Clears the acknowledged request. */
uint32_t rl_st_iack(rl_st *m, unsigned level, uint64_t ns);

/** The GLUE's position at ns: line of the frame (0 is the VBL line) and CPU clock in the line. */
void rl_st_beam(rl_st *m, uint64_t ns, unsigned *line, unsigned *cycle);
/** Display enable at ns. */
bool rl_st_display_enable(rl_st *m, uint64_t ns);
/** The MMU's video address counter at ns. */
uint32_t rl_st_video_counter(rl_st *m, uint64_t ns);
/**
 * The last finished video frame (rl_shifter levels 0x0RGB, see shifter.h)
 * with its size, NULL before the first frame ends.
 */
const uint16_t *rl_st_frame(const rl_st *m, unsigned *width, unsigned *height);
/** The CPU clocks of the current line and frame. */
unsigned rl_st_line_cycles(const rl_st *m);
unsigned rl_st_frame_lines(const rl_st *m);

/** An input pin of the MFP's GPIP that the machine does not own (0 printer busy, 1, 2, 3, 6). */
void rl_st_gpip_input(rl_st *m, uint64_t ns, unsigned pin, bool level);

void rl_st_key(rl_st *m, uint64_t ns, uint8_t scancode, bool down);
void rl_st_mouse_move(rl_st *m, uint64_t ns, int dx, int dy);
void rl_st_mouse_buttons(rl_st *m, uint64_t ns, uint8_t buttons);
void rl_st_joystick(rl_st *m, uint64_t ns, unsigned port, uint8_t bits);
/** A byte arrives on the MIDI input at ns. */
void rl_st_midi_in(rl_st *m, uint64_t ns, uint8_t byte);

/** Drains up to max YM2149 samples (runtime/chips/ay8910, 4000 ns apart). */
size_t rl_st_audio_drain(rl_st *m, rl_ay_sample *out, size_t max);

size_t rl_st_state_size(const rl_st *m);
/** Writes the state to out (rl_st_state_size bytes); returns the length written, 0 when out is short. */
size_t rl_st_save(const rl_st *m, uint8_t *out, size_t len);
/** Restores a state saved from a machine of the same configuration with the same disks inserted. */
bool rl_st_load(rl_st *m, const uint8_t *in, size_t len);

uint16_t rl_st_dma_status(const rl_st *m);
void rl_st_dma_reset(rl_st *m);
uint16_t rl_st_dma_read16(rl_st *m, uint64_t ns, uint32_t reg);
void rl_st_dma_write16(rl_st *m, uint64_t ns, uint32_t reg, uint16_t value);
uint8_t rl_st_dma_addr_read(const rl_st *m, unsigned idx);
void rl_st_dma_addr_write(rl_st *m, unsigned idx, uint8_t value);
/** Runs the WD1772 to ns event by event, moving DMA bytes at each DRQ. */
void rl_st_fdc_run(rl_st *m, uint64_t ns);
/** Applies YM port A (side and drive select) to the floppy wiring. */
void rl_st_floppy_select(rl_st *m, uint64_t ns, uint8_t porta);
uint8_t *rl_st_ram_ptr(rl_st *m, uint32_t addr);
void rl_st_pin_event(rl_st *m, uint64_t ns, unsigned kind, unsigned pin, bool level);

#endif
