/**
 * @file machine.h
 * @brief The Watara Supervision machine around its 65SC02: the memory map,
 * the cartridge bank window, the LCD controller with its scroll and size
 * registers and its VRAM to LCD DMA, the IRQ timer, the frame NMI, the sound
 * unit (sound.h), the joypad and the link port.
 *
 * Relift's own code from two public reverse engineering sources, facts
 * only: Kevin Horton's notes (Supervision_Tech.txt V4.00, 2011; preserved
 * under the Unlicense at github.com/GrenderG/supervision_reveng_notes) and
 * Osman Celimli's notes (EQU_WATARA.asm, tailchao.com/Wataroo/EQU_WATARA.asm),
 * which win where the two differ. Time is in CPU clocks (4 MHz, one per
 * 65SC02 cycle) from power on. The machine is lazy: sv_catch_up runs the LCD
 * scan and the sound to a clock and sv_next_event gives the first clock at
 * which an interrupt input may change on its own.
 *
 * The CPU window (64 KiB at mem): work RAM 0x0000-0x1FFF, the I/O
 * registers 0x2000-0x202F, VRAM 0x4000-0x5FFF, the selected 16 KiB bank at
 * 0x8000-0xBFFF and the last bank at 0xC000-0xFFFF. RAM, VRAM and ROM are
 * plain bytes there; the guest crate's I/O map sends every access to
 * 0x2000-0x3FFF and 0x6000-0x7FFF, every VRAM write and every write to
 * 0x8000-0xFFFF to sv_read / sv_write. Reads of unmapped addresses return
 * the last byte on the bus.
 *
 * LCD: a slot is 6 clocks, a line (LCD_X_Size / 4) + 1 slots, a field
 * LCD_Y_Size lines and a frame two fields; the scan never restarts. At the
 * start of each field START = (Y_Scroll * 0x30 + X_Scroll / 4) & 0x1FFF
 * (taken & 0x1F from 0x1FE0); each line walks (LCD_X_Size / 4) + 1 bytes
 * from START, wrapping at 0x2000, and a fetch pointer reaching 0x1FE0 jumps
 * 0x40 further and marks the line; the next START is START + 0x30 (0x70 from
 * LCD_X_Size 0xC4), plus 0x40 after a marked line, or else & 0x1F from
 * 0x1FB0 + LCD_X_Size / 4. The first slot of a line reads its first byte,
 * each later one the next byte and sends 4 pixels shifted by X_Scroll's low
 * two bits (taken per line). The first field sends bits 0, 2, 4, 6 of each
 * byte (weight 1) and the second bits 1, 3, 5, 7 (weight 2). Columns and
 * rows the sizes do not reach keep what they last showed. 0x2026 bit 3 is
 * taken at the start of each frame: off, the scan keeps its timing with no
 * VRAM reads and sends blank pixels. Any write to 0x2026 blanks the panel
 * until the next frame.
 *
 * LCD DMA: 0x200B bit 14 (or a CBUS address from 0x8000) copies CBUS to
 * VRAM, else VRAM to CBUS; the VRAM cursor is 13 bits and wraps; both
 * addresses advance and the length counts down. One byte per clock with the
 * display off; with it on the clock that starts each LCD slot is the
 * display's, so 5 bytes per 6 clocks. The CPU stalls for those clocks, so
 * IRQs and NMIs wait for the end.
 *
 * Timer: a free running prescaler counts every clock; the timer counts down
 * on each rising edge of its bit 7 (or bit 13 with 0x2026 bit 4) and sets
 * the timer flag when it is 0 while that bit is low, once per write of
 * 0x2023; a change of 0x2026 bit 4 that raises the tapped bit is an edge.
 *
 * Interrupts: the NMI is an edge every 65536 clocks while 0x2026 bit 0 is
 * set; the IRQ is a level, the timer flag while 0x2026 bit 1 is set or the
 * audio DMA flag while bit 2 is set; the flags in 0x2027 ignore the masks
 * and clear on a read or write of 0x2024 or 0x2025.
 */
#ifndef RELIFT_SV_MACHINE_H
#define RELIFT_SV_MACHINE_H

#include <relift/ports.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sound.h"

/** @brief LCD pixels. */
#define SV_LCD_W 160u
#define SV_LCD_H 160u
/** @brief Bytes of work RAM and of VRAM. */
#define SV_RAM_SIZE 0x2000u
#define SV_VRAM_SIZE 0x2000u
/** @brief Where VRAM shows in the CPU window. */
#define SV_VRAM_BASE 0x4000u
/** @brief A cartridge bank. */
#define SV_BANK_SIZE 0x4000u
/** @brief Clocks between NMIs. */
#define SV_NMI_PERIOD 65536u
/** @brief Clocks per LCD slot. */
#define SV_SLOT_CLOCKS 6u
/** @brief Joypad bits of 0x2020 (a pressed button reads 0). */
#define SV_PAD_RIGHT 0x01u
#define SV_PAD_LEFT 0x02u
#define SV_PAD_DOWN 0x04u
#define SV_PAD_UP 0x08u
#define SV_PAD_B 0x10u
#define SV_PAD_A 0x20u
#define SV_PAD_SELECT 0x40u
#define SV_PAD_START 0x80u
/** @brief 0x2026 bits. */
#define SV_SYS_NMI 0x01u
#define SV_SYS_IRQ 0x02u
#define SV_SYS_ADMA_IRQ 0x04u
#define SV_SYS_DISPLAY 0x08u
#define SV_SYS_SLOW_TIMER 0x10u
/** @brief 0x2027 bits. */
#define SV_IRQ_TIMER 0x01u
#define SV_IRQ_DMA 0x02u

/** @brief The LCD scan. */
typedef struct sv_lcd {
    uint8_t x_size, y_size, x_scroll, y_scroll;
    /** @brief The clock of the next slot, the field (0 or 1), line and slot in it. */
    uint64_t next;
    uint8_t field;
    uint32_t line, slot;
    uint16_t vstart, vtemp;
    uint8_t old;
    /** @brief The fine X scroll of the line, whether the line hit 0x1FE0, the display enable of the frame and the blank after a 0x2026 write. */
    uint8_t fine;
    bool quirk, on, blank;
    /** @brief Bit planes: plane[f][y][x] is what field f last sent to pixel (x, y). */
    uint8_t plane[2][SV_LCD_H][SV_LCD_W];
    /** @brief Tone codes of the last completed pair, independent of the live scan. */
    uint8_t picture[SV_LCD_H][SV_LCD_W];
    /** @brief Frames (field pairs) completed. */
    uint64_t frames;
} sv_lcd;

/** @brief Host-only history of full-width CPU passes over an unscrolled display. */
typedef struct sv_raster {
    uint64_t start, last, wipe, paint, row[SV_LCD_H];
    uint16_t next, origin, count, top, end, ink;
    bool empty, repeat, complete;
    uint8_t pending[SV_VRAM_SIZE], saved[SV_VRAM_SIZE], overlay[SV_VRAM_SIZE];
} sv_raster;

/** @brief Host-only LCD state, never part of the guest's view or frame hashes. */
typedef struct sv_panel {
    uint8_t scan[SV_LCD_H][SV_LCD_W], adjusted[SV_LCD_H][SV_LCD_W], shown[SV_LCD_H][SV_LCD_W];
    uint8_t earlier[SV_LCD_H];
    bool stable[SV_LCD_H];
    uint8_t old, erased[SV_VRAM_SIZE];
    uint64_t until[SV_VRAM_SIZE], restored[SV_VRAM_SIZE], last, trained, start;
    uint16_t pending[256], previous;
    uint8_t before[256];
    uint32_t run, adjacent, repeats, redrawn, changed, lit;
    /** @brief First overlapping wipe: original bytes, coverage and redraw progress. */
    uint16_t first[SV_VRAM_SIZE];
    uint64_t first_until;
    bool columns[0x30];
    uint32_t width, covered, overlap, painted, progress;
    bool discard;
    sv_raster raster;
    uint8_t scatter[SV_VRAM_SIZE];
    uint64_t scatter_start, scatter_last, sparse_until;
    unsigned removed, filled;
    bool scattered;
} sv_panel;

/** @brief The machine. */
typedef struct sv_machine {
    /** @brief The CPU window: RAM, VRAM and the two banks are the bytes here. */
    uint8_t *mem;
    const uint8_t *rom;
    size_t rom_len;
    uint32_t banks;
    uint8_t sys;
    uint8_t bus;
    sv_lcd lcd;
    sv_panel *panel;
    uint8_t dma_src_lo, dma_src_hi, dma_dst_lo, dma_dst_hi, dma_len;
    uint64_t dma_bytes, dma_faults;
    /** @brief The timer count, whether it may still set the flag, and the clock its state is at. */
    uint8_t timer;
    bool timer_armed;
    uint64_t timer_at;
    uint8_t irq_status;
    /** @brief The next NMI edge not yet latched, and the latch. */
    uint64_t nmi_next;
    bool nmi;
    uint64_t nmi_cycle;
    uint8_t pad;
    /** @brief The link port: 0x2022 direction (1 input), 0x2021 output latch, the input pins. */
    uint8_t link_ddr, link_out, link_in;
    uint8_t regs[0x30];
    sv_sound snd;
    uint64_t now;
} sv_machine;

/** @brief Powers on with rom (a whole number of 16 KiB banks or less, at most 128 KiB) and mem (64 KiB). Returns 0 or -1. */
int sv_init(sv_machine *m, uint8_t *mem, const uint8_t *rom, size_t rom_len, uint32_t audio_rate);
/** @brief Runs the LCD scan, the timer, the NMI divider and the audio DMA to clock now. */
void sv_catch_up(sv_machine *m, uint64_t now);
/** @brief A CPU read at clock now. */
uint8_t sv_read(sv_machine *m, uint16_t addr, uint64_t now);
/** @brief A CPU read with no side effect. */
uint8_t sv_peek(const sv_machine *m, uint16_t addr);
/** @brief A CPU write at clock now; returns the clocks the CPU is stalled for (the LCD DMA). */
uint32_t sv_write(sv_machine *m, uint16_t addr, uint8_t v, uint64_t now);
/** @brief The first clock after now at which the NMI or IRQ may change, or UINT64_MAX. */
uint64_t sv_next_event(const sv_machine *m, uint64_t now);
/** @brief The IRQ level at the last catch-up. */
bool sv_irq(const sv_machine *m);
/** @brief The 16 KiB bank shown at 0x8000 by system control bits b, as an index into the ROM's banks. */
uint32_t sv_bank_index(const sv_machine *m, uint8_t b);
/** @brief The code source of 0xC000-0xFFFF (the last bank as the fixed region shows it), apart from that bank in the window. */
#define SV_SRC_FIXED 0xFEu
/** @brief The code source of addresses below 0x8000. */
#define SV_SRC_RAM 0xFFu
/** @brief The CPU address addr seen as (source, offset) for dispatch: the window's bank for 0x8000-0xBFFF, SV_SRC_FIXED from 0xC000, SV_SRC_RAM below. */
uint32_t sv_code_source(const sv_machine *m, uint16_t addr, uint32_t *off);
/** @brief The clocks of one field at the current sizes. */
uint64_t sv_field_clocks(const sv_machine *m);
/** @brief The 2-bit level of pixel (x, y) from the last completed pair of fields. */
uint8_t sv_pixel(const sv_machine *m, uint32_t x, uint32_t y);
/** @brief The RGB of a 2-bit level (0 lightest). */
uint32_t sv_rgb(uint8_t level);
/** @brief Writes the 160x160 picture as 0x00RRGGBB with pitch pixels per row. */
void sv_render(const sv_machine *m, uint32_t *out, uint32_t pitch);
/** @brief Start a fresh display history on a host-owned panel. */
void sv_attach_panel(sv_machine *m, sv_panel *panel);
/** @brief Convert the last completed panel scan to packed RGB, without changing the raw picture. */
void sv_present_rgb(const sv_machine *m, uint8_t *rgb);
/** @brief Sets the joypad (SV_PAD_* bits of buttons held). */
void sv_set_pad(sv_machine *m, uint8_t held);
/** @brief Reads the "pad" port through relift's input layer into the joypad. */
void sv_poll_ports(sv_machine *m);
/** @brief Catches up to now and takes up to max stereo frames; returns how many. */
size_t sv_audio_take(sv_machine *m, uint64_t now, int16_t *out, size_t max);

/** @brief The native port: the joypad; declare it with rl_ports_declare. */
extern const rl_port_decl sv_ports[];
extern const uint32_t sv_ports_count;

#endif
