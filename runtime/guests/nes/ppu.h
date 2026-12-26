/**
 * @file ppu.h
 * @brief The 2C02 (NTSC), 2C07 (PAL) and Dendy picture unit: background and
 * sprite rendering into a palette-index frame, the register file with its
 * open bus, the NMI output and the cartridge's view of the PPU address bus.
 *
 * Time is in CPU cycles counted from power. The unit renders one dot at a
 * time and catches up to the CPU when it touches a register: a register
 * access at cycle t first runs the unit through the dots the console has
 * completed by then, which is dots_for(t) = t * cpu_divider / ppu_divider + 1
 * (3 dots per CPU cycle on NTSC and Dendy, 3.2 on PAL). The last dot run has
 * not yet advanced the beam position, as in ares, so a register access sees
 * the position of the dot just run.
 *
 * Pixels are 9-bit values: the 6-bit palette entry with the three emphasis
 * bits above it. The cartridge supplies pattern data and, for nametable
 * addresses it takes over, the nametable bytes; the unit's own 2 KiB of
 * nametable RAM is mapped by a mirroring mode or by a callback so mappers can
 * override it. The Dendy has not been checked against a console model:
 * ares has no Dendy CPU timing, so the Dendy uses the PAL frame size with
 * the vblank flag at line 291 and 3 dots per CPU cycle, from the NESdev wiki.
 *
 * Everything except the cartridge and sink pointers (the last members) is
 * plain data, so a save state is a copy of the structure up to them.
 */
#ifndef RELIFT_NES_PPU_H
#define RELIFT_NES_PPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Which console: selects the frame size and timing. */
typedef enum rl_nes_ppu_region { RL_NES_PPU_NTSC = 0, RL_NES_PPU_PAL = 1, RL_NES_PPU_DENDY = 2 } rl_nes_ppu_region;

/** @brief How the four nametables map onto the unit's two 1 KiB pages. */
typedef enum rl_nes_ppu_mirroring {
    RL_NES_PPU_MIRROR_HORIZONTAL = 0,
    RL_NES_PPU_MIRROR_VERTICAL = 1,
    RL_NES_PPU_MIRROR_SINGLE0 = 2,
    RL_NES_PPU_MIRROR_SINGLE1 = 3,
    /** @brief The cartridge supplies all four through read_chr and write_chr. */
    RL_NES_PPU_MIRROR_EXTERNAL = 4
} rl_nes_ppu_mirroring;

/** @brief Returns a 9-bit pixel frame (256 by 240) at the end of each frame. */
typedef void (*rl_nes_ppu_frame_fn)(void *ctx, const uint16_t *pixels);

/**
 * @brief The cartridge's side of the PPU bus. Any member may be NULL: a NULL
 * read_chr reads 0, a NULL write_chr drops the write.
 */
typedef struct rl_nes_ppu_cart {
    void *ctx;
    /** @brief Reads pattern memory at 0x0000 to 0x1FFF, or an external nametable byte at 0x2000 to 0x3FFF. */
    uint8_t (*read_chr)(void *ctx, uint16_t address);
    void (*write_chr)(void *ctx, uint16_t address, uint8_t value);
    /**
     * @brief Optional: maps nametable nt (0 to 3) to page 0 or 1 of the unit's RAM, or returns a negative
     * value to take the nametable over through read_chr and write_chr. NULL uses the unit's mirroring mode.
     */
    int (*nametable)(void *ctx, unsigned nt);
    /** @brief Told every address the PPU puts on its bus (14 bits), for A12 watchers such as the MMC3 counter. */
    void (*address_bus)(void *ctx, uint16_t address);
} rl_nes_ppu_cart;

/** @brief One of the eight sprite units of the line. */
typedef struct rl_nes_ppu_sprite {
    uint8_t id, y, tile, attr, x, tiledata_lo, tiledata_hi, counting;
} rl_nes_ppu_sprite;

/** @brief The unit's state. */
typedef struct rl_nes_ppu {
    uint8_t ciram[2048];
    uint8_t cgram[32];
    uint8_t oam[256];
    uint8_t soam[32];
    uint16_t frame[256 * 240];

    uint16_t scroll;
    uint8_t scroll_latch, scroll_fine_x, scroll_transfer_delay;
    uint16_t vram;
    uint8_t latch_data, blocking_read;

    uint16_t bus_address;
    uint8_t mdr, field, nmi_hold, nmi_flag, rendering_read;
    uint16_t lx, ly;
    uint8_t vram_increment;
    uint16_t sprite_address, bg_address;
    uint8_t sprite_height, master_select, nmi_enable;
    uint8_t grayscale, bg_edge_enable, sprite_edge_enable, bg_enable, sprite_enable, emphasis;
    uint8_t sprite_zero_hit;

    uint16_t attribute_lo, attribute_hi, tiledata_lo, tiledata_hi;
    uint8_t oam_id[8];
    rl_nes_ppu_sprite sprites[8];

    uint8_t sprite_overflow, oam_address, oam_data, oam_main_overflow, oam_temp_counter, oam_temp_overflow;

    uint32_t fetch_nametable, fetch_tileaddr, fetch_attribute, fetch_lo, fetch_hi;
    uint8_t advance, end_of_line, skip;

    uint8_t region, mirroring;
    uint8_t cpu_divider, ppu_divider;
    uint16_t scanlines, vblank_scanline, canvas_height, eval_start, eval_end;
    uint8_t visible_top, visible_left, visible_right, odd_skip, fixed_backdrop, backdrop_color;

    /** @brief The NMI output line (level). */
    uint8_t nmi_line;
    /** @brief Dots run since power. */
    uint64_t dots;
    /** @brief Frames completed since power. */
    uint64_t frames;

    rl_nes_ppu_cart cart;
    rl_nes_ppu_frame_fn on_frame;
    void *on_frame_ctx;
} rl_nes_ppu;

/** @brief Powers the unit on for region: RAM 0xFF, the console's boot palette, vertical mirroring. */
void rl_nes_ppu_init(rl_nes_ppu *p, rl_nes_ppu_region region);
/** @brief Resets as the console's reset button does: registers and beam cleared, memories kept. */
void rl_nes_ppu_reset(rl_nes_ppu *p);
void rl_nes_ppu_set_cart(rl_nes_ppu *p, const rl_nes_ppu_cart *cart);
void rl_nes_ppu_set_mirroring(rl_nes_ppu *p, rl_nes_ppu_mirroring mirroring);
/** @brief Sets where each finished frame goes (NULL drops frames). */
void rl_nes_ppu_set_frame_sink(rl_nes_ppu *p, rl_nes_ppu_frame_fn fn, void *ctx);
/** @brief The dots the unit has run when the CPU is at cpu_cycle. */
uint64_t rl_nes_ppu_dots_for(const rl_nes_ppu *p, uint64_t cpu_cycle);
/** @brief Runs the unit to where it is when the CPU is at cpu_cycle; a dot already run does nothing. */
void rl_nes_ppu_run_to(rl_nes_ppu *p, uint64_t cpu_cycle);
/** @brief Runs one dot. */
void rl_nes_ppu_dot(rl_nes_ppu *p);
/**
 * @brief Writes register 0x2000 to 0x3FFF (mirrored every 8) at cpu_cycle. cpu_open_bus is the CPU data bus
 * before the write, which the unit samples for the writes that land during the horizontal transfer.
 */
void rl_nes_ppu_write(rl_nes_ppu *p, uint16_t address, uint8_t value, uint8_t cpu_open_bus, uint64_t cpu_cycle);
/** @brief Reads register 0x2000 to 0x3FFF at cpu_cycle; write-only registers return the decaying open bus. */
uint8_t rl_nes_ppu_read(rl_nes_ppu *p, uint16_t address, uint64_t cpu_cycle);
/** @brief Writes the OAM byte at the current OAM address and advances it, as an OAM DMA does ($2004 writes). */
void rl_nes_ppu_oam_dma_write(rl_nes_ppu *p, uint8_t value, uint64_t cpu_cycle);
/** @brief The level of the NMI output. */
bool rl_nes_ppu_nmi_line(const rl_nes_ppu *p);
/** @brief The unit's dot position: scanline and dot of the dot just run. */
void rl_nes_ppu_position(const rl_nes_ppu *p, unsigned *scanline, unsigned *dot);
/** @brief The most recent finished frame is in p->frame; this reads a pixel (9 bits). */
uint16_t rl_nes_ppu_pixel(const rl_nes_ppu *p, unsigned x, unsigned y);

#endif
