/**
 * @file ticalc68_mem.h
 * @brief Memory map, protections and flash of the 68000 TI calculators
 * (TI-89, TI-92 Plus, Voyage 200, TI-89 Titanium), everything of the
 * address space except the I/O blocks.
 *
 * Facts: J89hw.txt (Eilert, Armand; see ticalc_model.h), sections HARDWARE
 * PROTECTION OVERVIEW, ADDRESS SPACE, STEALTH I/O and the ports 600001,
 * 700000 to 70000F, 700012 and 70001F; WikiTI 68k:Ports:600001.
 *
 * RAM is 256 KiB at 0 and repeats through 0x1FFFFF (8 times). Port 600001
 * (J89hw.txt): bit 2 write protects the vector table 0x000000 to 0x00011F,
 * and then a write there or to 0xE00000 to 0xFFFFFF is ignored and raises
 * auto-int 7; bit 0 on hardware 1 selects 128 KiB RAM (the RAM then repeats
 * every 128 KiB). WikiTI describes bit 2 as the RAM interleave and bit 0 as
 * the auto-int 7 enable; relift follows J89hw.txt, whose reset value 0x04
 * matches the OS protecting the vectors from the start.
 *
 * Flash is at 0x200000 (0x800000 on the Titanium), 2 or 4 MiB, in 64 KiB
 * sectors. The first sector is the boot code and never reaches the chip.
 * While "the Protection" is enabled (the reset state) writes to flash are
 * filtered, the certificate memory (sector offset 0x10000 to 0x11FFF) and
 * 0x18000 to 0x19FFF read as 0xFF (the value is not documented) and the
 * ports 700000 to 70000F, 700012 and 70001F ignore writes and read 0. The
 * Protection is enabled by a read of 0x1C0000 to 0x1FFFFF and disabled by a
 * write there, only when authorized: on hardware 1 by three consecutive
 * reads from the authorization ranges (flash offsets 0 to 0xFFFF, 0x12000
 * to 0x17FFF, 0x1A000 to 0x1FFFF) just before; on hardware 2 and later by
 * the supervisor fetch sequence of J89hw.txt (nop, nop, nop, move #imm,sr,
 * #$2700, move.w d0,(a0) to disable or move.w (a0),d0 to enable, then any
 * instruction word), all from the authorization ranges, and the very next
 * access the protection access. "Consecutive" is in calls to this device.
 * Hardware 1 crashes on four consecutive accesses to 0x1C0000 to 0x1FFFFF
 * and on three consecutive accesses to a flash sector at or above
 * 0x390000 + limit * 0x10000, the limit being the three bits of the archive
 * stealth ports (0x040000 to 0x0FFFFF: a read clears, a write sets limit
 * bit 0, 1 or 2 by 256 KiB range, only while the Protection is disabled).
 * Reads of 0x180000 to 0x1BFFFF turn the screen power off and writes turn
 * it on.
 *
 * Hardware 2 and later: instruction fetches from a flash sector at or above
 * the limit of port 700012 (sector offset (n + 1) * 0x10000, reset n = 0x18,
 * so 0x390000) or from a RAM 4 KiB page whose bit in 700000 to 700007 is
 * set (reset 0xFFDF FFFF FFFF FFFF: only page 5 may run) crash the
 * calculator; on hardware 2 the shadow RAM 0x040000 to 0x1FFFFF counts as
 * the last page. 700008 to 70000F are ghosts of 700000 to 700007. Port
 * 70001F (reset 0x07) writes need the Protection disabled; its bit 0 effect
 * on execution from the authorization ranges is not modeled.
 *
 * Flash commands (the Sharp LH28F160 command set, a public datasheet, the
 * level the OS uses; relift's reading, J89hw.txt does not list them): 0xFF
 * read array, 0x70 read status, 0x50 clear status, 0x40 or 0x10 program a
 * word (the next write; bits only go 1 to 0, a 0 to 1 change sets status
 * bit 4), 0x20 then 0xD0 erase the 64 KiB sector holding the address (status
 * bit 5 on any other confirm). The status reads 0x80 (ready); operations
 * finish at once. Chip identification and suspend are not modeled. Reads
 * outside RAM, flash and the I/O blocks return 0 (open bus is not documented).
 */
#ifndef RELIFT_TICALC68_MEM_H
#define RELIFT_TICALC68_MEM_H

#include "ticalc_model.h"

/** @brief Why the calculator crashed (the caller resets it). */
enum ticalc68_fault {
    TICALC68_FAULT_NONE = 0,
    TICALC68_FAULT_EXEC_RAM,
    TICALC68_FAULT_EXEC_FLASH,
    TICALC68_FAULT_HW1_PROTECTION_PORT,
    TICALC68_FAULT_HW1_ARCHIVE
};

/** @brief Flash command state. */
enum ticalc68_flash_mode {
    TICALC68_FLASH_READ,
    TICALC68_FLASH_STATUS,
    TICALC68_FLASH_PROGRAM,
    TICALC68_FLASH_ERASE
};

/** @brief Everything a save state holds apart from the two buffers. */
typedef struct ticalc68_mem_state {
    bool protect_on;
    uint8_t ctl;
    uint16_t exec_ram[4];
    uint8_t exec_flash;
    uint8_t misc;
    uint8_t archive_limit;
    bool screen_power;
    uint8_t flash_mode;
    uint8_t flash_status;
    uint8_t run_class;
    uint8_t run_len;
    uint8_t prev_class;
    uint8_t prev_len;
    uint16_t hist[7];
    uint8_t hist_len;
    uint8_t auth;
    bool int7;
    uint8_t fault;
} ticalc68_mem_state;

/** @brief The device. */
typedef struct ticalc68_mem {
    ticalc68_model model;
    unsigned hw;
    uint8_t *flash;
    uint8_t *ram;
    ticalc68_mem_state s;
} ticalc68_mem;

/** @brief Binds the buffers (ram 256 KiB, flash the model's size) and powers on: Protection enabled. */
void ticalc68_mem_init(ticalc68_mem *m, ticalc68_model model, unsigned hw, uint8_t *flash, uint8_t *ram);
/** @brief Whether the address is RAM, flash or a stealth range this device serves. */
bool ticalc68_mem_owns(const ticalc68_mem *m, uint32_t addr);
/** @brief Byte read. */
uint8_t ticalc68_mem_read8(ticalc68_mem *m, uint32_t addr);
/** @brief Word read (addr even). */
uint16_t ticalc68_mem_read16(ticalc68_mem *m, uint32_t addr);
/** @brief Byte write. */
void ticalc68_mem_write8(ticalc68_mem *m, uint32_t addr, uint8_t value);
/** @brief Word write (addr even); flash commands are words. */
void ticalc68_mem_write16(ticalc68_mem *m, uint32_t addr, uint16_t value);
/**
 * @brief Instruction word fetch: applies the execution protections (a failure sets the fault) and feeds the
 * hardware 2 authorization sequence. supervisor is the CPU's S bit.
 */
uint16_t ticalc68_mem_fetch(ticalc68_mem *m, uint32_t addr, bool supervisor);
/** @brief Whether code may run at addr. */
bool ticalc68_mem_can_execute(const ticalc68_mem *m, uint32_t addr);
/** @brief Port 600001 read. */
uint8_t ticalc68_mem_ctl_read(const ticalc68_mem *m);
/** @brief Port 600001 write. */
void ticalc68_mem_ctl_write(ticalc68_mem *m, uint8_t value);
/** @brief Ports 700000 to 70000F, 700012 and 70001F byte read (offset from 0x700000). */
uint8_t ticalc68_mem_port_read(const ticalc68_mem *m, uint32_t off);
/** @brief The same, write. */
void ticalc68_mem_port_write(ticalc68_mem *m, uint32_t off, uint8_t value);
/** @brief True once when auto-int 7 was raised (the caller sets the interrupt). */
bool ticalc68_mem_take_int7(ticalc68_mem *m);
/** @brief Whether the Protection is enabled. */
bool ticalc68_mem_protected(const ticalc68_mem *m);

#endif
