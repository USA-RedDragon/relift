/**
 * @file flash.h
 * @brief One Neo Geo Pocket cartridge flash chip: the AMD-style command set
 * (reset, ID read, byte program, sector erase, chip erase, block protect)
 * over the chip's bytes, which live in the guest's memory window so lifted
 * code reads them as plain memory.
 *
 * Reads of a programmed or erased byte need no hook. Only the ID mode
 * changes what a read returns: while it lasts the four ID bytes are laid
 * over the chip's first four bytes and the original bytes come back on the
 * way out. The Acknowledge state ares enters after an erase ends at once,
 * since the erased bytes read 0xFF either way.
 */
#ifndef RELIFT_NGP_FLASH_H
#define RELIFT_NGP_FLASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The largest chip: 16 Mbit. */
#define NGP_FLASH_MAX 0x200000u
/** @brief The most blocks a chip has: 31 of 64 KiB and the four boot blocks. */
#define NGP_FLASH_BLOCKS 35u

/** @brief The command state. */
typedef enum ngp_flash_mode {
    NGP_FLASH_READ = 0,
    NGP_FLASH_INDEX = 1,
    NGP_FLASH_READ_ID = 2,
    NGP_FLASH_WRITE = 3,
} ngp_flash_mode;

/** @brief One erase and protect block. */
typedef struct ngp_flash_block {
    uint32_t offset;
    uint32_t length;
    bool writable;
    /** @brief A program, erase or protect changed it since the last save. */
    bool dirty;
} ngp_flash_sector;

/** @brief A chip. */
typedef struct ngp_flash {
    /** @brief The chip's bytes (size of them), in the guest's memory window; NULL when the chip is absent. */
    uint8_t *rom;
    uint32_t size;
    uint8_t vendor;
    uint8_t device;
    ngp_flash_mode mode;
    uint8_t index;
    uint8_t count;
    ngp_flash_sector blocks[NGP_FLASH_BLOCKS];
    /** @brief The chip bytes the ID overlay covers, while it is on. */
    uint8_t saved[4];
    bool overlay;
    /** @brief Any block is dirty. */
    bool modified;
    /** @brief Commands that changed bytes since reset: programs, erases, protects. */
    uint32_t programs;
    uint32_t erases;
} ngp_flash;

/**
 * @brief Sets up a chip over rom: the size is the smallest of 4, 8 and 16 Mbit
 * that holds len bytes (0 makes the chip absent), with Toshiba's vendor id
 * and the size's device id, and the block map of ares. The bytes past len
 * in the chip are set to 0xFF. Returns the size.
 */
uint32_t ngp_flash_init(ngp_flash *f, uint8_t *rom, size_t len);
/** @brief Power on: the read state. */
void ngp_flash_reset(ngp_flash *f);
/** @brief A byte write at chip offset addr: a command step or, in the program state, a byte program. */
void ngp_flash_write(ngp_flash *f, uint32_t addr, uint8_t data);
/** @brief The byte a read at chip offset addr returns: the ID bytes in the ID state, else the chip's byte. */
uint8_t ngp_flash_read(const ngp_flash *f, uint32_t addr);
/** @brief The block that holds chip offset addr, or -1. */
int ngp_flash_block(const ngp_flash *f, uint32_t addr);
/** @brief Programs one byte as the chip does (the new byte is old AND data) when its block is writable; true when done. */
bool ngp_flash_program(ngp_flash *f, uint32_t addr, uint8_t data);
/** @brief Erases block b to 0xFF when it is writable; true when done. */
bool ngp_flash_erase(ngp_flash *f, unsigned b);
/** @brief Protects block b for good; true when it was writable. */
bool ngp_flash_protect(ngp_flash *f, unsigned b);

#endif
