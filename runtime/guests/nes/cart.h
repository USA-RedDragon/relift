/**
 * @file cart.h
 * @brief The cartridge interface of the NES and Famicom machine: what a board
 * does on the CPU bus (0x4018 to 0xFFFF, as ares maps the cartridge) and on the
 * PPU bus, and the boards themselves, picked by iNES mapper number.
 *
 * The machine calls read_prg for every CPU read, whatever the address, and
 * write_prg for every CPU write, as the cartridge sees the whole bus on the
 * console; the board answers what it decodes and returns the bus value it is
 * given for the rest. The PPU side is the rl_nes_ppu_cart callbacks of ppu.h,
 * which rl_nes_cart_ppu fills in from the board. Mapper state beyond the
 * common memories lives behind c->mapper, owned by the board.
 *
 * Boards so far: mapper 0 (NROM: 16 or 32 KiB of PRG, CHR ROM or CHR RAM,
 * optional PRG RAM at 0x6000, fixed mirroring, four-screen with 4 KiB of
 * nametable RAM on the board);
 * mappers 1 (MMC1 SxROM), 2, 94 and 180 (UxROM), 3 and 185 (CNROM), 4 (MMC3 TxROM,
 * and the MMC6 with submapper 1) and 7 (AxROM), each in its board_*.c.
 */
#ifndef RELIFT_NES_CART_H
#define RELIFT_NES_CART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ppu.h"

/** @brief The nametable arrangement the header or the board fixes. */
typedef enum rl_nes_cart_mirroring {
    RL_NES_CART_MIRROR_HORIZONTAL = 0,
    RL_NES_CART_MIRROR_VERTICAL = 1,
    RL_NES_CART_MIRROR_FOUR_SCREEN = 2
} rl_nes_cart_mirroring;

/** @brief What a cartridge is made of, as the header of its image says. The ROM pointers are borrowed and must outlive the cartridge. */
typedef struct rl_nes_cart_desc {
    unsigned mapper, submapper;
    const uint8_t *prg_rom;
    size_t prg_rom_size;
    const uint8_t *chr_rom;
    size_t chr_rom_size;
    /** @brief Bytes of PRG RAM at 0x6000 and of CHR RAM; 0 for none. They start as 0xFF, as in ares. */
    size_t prg_ram_size, chr_ram_size;
    rl_nes_cart_mirroring mirroring;
    bool battery;
} rl_nes_cart_desc;

typedef struct rl_nes_cart rl_nes_cart;

/** @brief A board's behavior. Any member but name may be NULL. */
typedef struct rl_nes_cart_ops {
    const char *name;
    /** @brief A CPU read; open_bus is the value on the data bus, what the board returns when it does not drive the address. */
    uint8_t (*read_prg)(rl_nes_cart *c, uint16_t address, uint8_t open_bus);
    void (*write_prg)(rl_nes_cart *c, uint16_t address, uint8_t value);
    /** @brief A PPU read of 0x0000 to 0x1FFF, or of 0x2000 to 0x3FFF when nametable returns a negative value. */
    uint8_t (*read_chr)(rl_nes_cart *c, uint16_t address);
    void (*write_chr)(rl_nes_cart *c, uint16_t address, uint8_t value);
    /** @brief Maps nametable nt (0 to 3) to page 0 or 1 of the console's 2 KiB, or returns a negative value for the board's own memory. */
    int (*nametable)(rl_nes_cart *c, unsigned nt);
    /** @brief Every address the PPU puts on its bus, for A12 watchers. */
    void (*address_bus)(rl_nes_cart *c, uint16_t address);
    /** @brief Runs the board's own clock (IRQ counters, expansion audio) through cpu_cycle CPU cycles since power. */
    void (*run_to)(rl_nes_cart *c, uint64_t cpu_cycle);
    /** @brief The level of the board's IRQ output. */
    bool (*irq)(const rl_nes_cart *c);
    void (*power)(rl_nes_cart *c);
    void (*reset)(rl_nes_cart *c);
    void (*destroy)(rl_nes_cart *c);
} rl_nes_cart_ops;

/** @brief A cartridge: the common memories and the board. */
struct rl_nes_cart {
    const rl_nes_cart_ops *ops;
    rl_nes_cart_desc desc;
    uint8_t *prg_ram;
    uint8_t *chr_ram;
    /** @brief The four-screen board's 4 KiB of nametable RAM, or NULL. */
    uint8_t *vram4;
    /** @brief The machine's picture unit, which a board with a clock reads for the time of its address bus events; NULL when none is attached. */
    const rl_nes_ppu *ppu;
    /** @brief The CPU cycle of the access in progress, set by the machine before every read_prg and write_prg, for boards that ignore writes on consecutive cycles. */
    uint64_t cycle;
    void *mapper;
};

/** @brief Whether a board for this iNES mapper number exists. */
bool rl_nes_cart_supported(unsigned mapper);
/** @brief Builds the cartridge for desc, or returns NULL (unsupported mapper, sizes the board cannot have). The memories are copied or owned; free with rl_nes_cart_free. */
rl_nes_cart *rl_nes_cart_create(const rl_nes_cart_desc *desc);
void rl_nes_cart_free(rl_nes_cart *c);
/** @brief Fills in the PPU's cartridge callbacks for c. */
void rl_nes_cart_ppu(rl_nes_cart *c, rl_nes_ppu_cart *out);
/** @brief The battery-backed memory (the PRG RAM) and its size, or NULL and 0 when the board has none or no battery. */
uint8_t *rl_nes_cart_save_ram(rl_nes_cart *c, size_t *size);
/** @brief Power-on state of the board (not of the RAM, which keeps what it holds). */
void rl_nes_cart_power(rl_nes_cart *c);
/** @brief The console's reset button reaching the board. */
void rl_nes_cart_reset(rl_nes_cart *c);

#endif
