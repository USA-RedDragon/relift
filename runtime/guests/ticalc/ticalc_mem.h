/**
 * @file ticalc_mem.h
 * @brief Memory map, paging, execution limits and flash of the Z80 TI
 * calculators.
 *
 * Facts: WikiTI 83Plus:Ports:04 (map modes), :05, :06, :07 (paging and the
 * page masks per model), :0E and :0F, :14 (flash lock and protected pages),
 * :16 (83 Plus page exclusion), :21 (flash and RAM size, privileged,
 * immutable and censored pages, RAM execution mask), :22 to :26 (execution
 * limits), :27 and :28 (block remap). The flash command sequences are the
 * AMD ones the OS uses (program byte, sector erase, chip erase,
 * autoselect); the top 64 KiB of the chip is split into 32, 8, 8 and 16 KiB
 * sectors. The sequence tables follow z80e (MIT, see NOTICE). The privileged
 * and immutable page sets of the 512 KiB chip extend the pattern of the
 * larger chips (top 4 pages and the 4 pages 0x14 below). Reads of the
 * censored page while the flash is locked return 0xFF (the value is not
 * documented).
 *
 * The buffers belong to the caller: flash holds flash_pages * 0x4000 bytes,
 * ram holds ram_pages * 0x4000. Address 0 to 0x3FFF is flash page 0; the
 * other banks follow the map mode. Execution checks are separate calls
 * (ticalc_mem_can_execute); a failed check resets the calculator, which the
 * caller does.
 */
#ifndef RELIFT_TICALC_MEM_H
#define RELIFT_TICALC_MEM_H

#include "ticalc_model.h"

/** @brief Everything a save state holds apart from the two buffers. */
typedef struct ticalc_mem_state {
    uint8_t map_mode;
    uint8_t ram_page;
    uint8_t bank_a, bank_b;
    bool bank_a_ram, bank_b_ram;
    uint8_t block_c000, block_8000;
    uint8_t high_a, high_b;
    uint8_t size_code;
    uint8_t flash_lo, flash_hi, flash_high_bits;
    uint8_t ram_lo, ram_hi;
    uint8_t excl_select;
    uint8_t excl[8];
    bool unlocked;
    bool autoselect;
    uint8_t seq_stage;
    uint8_t seq_kind;
} ticalc_mem_state;

/** @brief The device. */
typedef struct ticalc_mem {
    ticalc_model model;
    uint8_t *flash;
    uint8_t *ram;
    ticalc_mem_state s;
} ticalc_mem;

/** @brief Binds the buffers and powers on: map mode 0, flash page 0 in banks A and B, locked. */
void ticalc_mem_init(ticalc_mem *m, ticalc_model model, uint8_t *flash, uint8_t *ram);
/** @brief CPU read of address addr. */
uint8_t ticalc_mem_read(const ticalc_mem *m, uint16_t addr);
/** @brief CPU write of address addr (RAM, or the flash command cycles while unlocked). */
void ticalc_mem_write(ticalc_mem *m, uint16_t addr, uint8_t value);
/** @brief Whether the CPU may run code at addr; false means the calculator resets. */
bool ticalc_mem_can_execute(const ticalc_mem *m, uint16_t addr);
/** @brief Resolves addr to flash or RAM and its page number (after masking and the block remaps). */
void ticalc_mem_resolve(const ticalc_mem *m, uint16_t addr, bool *ram, uint32_t *page);
/** @brief Whether the flash page is privileged (may unlock flash through port 14). */
bool ticalc_mem_page_privileged(const ticalc_mem *m, uint32_t page);
/** @brief Whether the flash page is immutable (never written or erased). */
bool ticalc_mem_page_immutable(const ticalc_mem *m, uint32_t page);
/** @brief Reads one of the paging, limit and flash ports; false when the port is not this device's. */
bool ticalc_mem_port_read(const ticalc_mem *m, uint8_t port, uint8_t *value);
/**
 * @brief Writes one of those ports; pc is the address of the OUT instruction (port 14 needs it in a
 * privileged page). False when the port is not this device's.
 */
bool ticalc_mem_port_write(ticalc_mem *m, uint8_t port, uint8_t value, uint16_t pc);

#endif
