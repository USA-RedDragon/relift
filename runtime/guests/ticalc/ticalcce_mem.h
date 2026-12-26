/**
 * @file ticalcce_mem.h
 * @brief The memory map of the TI-84 Plus CE: flash, RAM, video RAM and
 * the memory-mapped I/O blocks, with the wait states of each.
 *
 * Facts: WikiTI 84PCE:Wait_States (the address ranges and their wait
 * states), 84PCE:Ports:1002 (flash mapping), 84PCE:Ports:4000 (the LCD DMA
 * address range) and the port pages for the I/O blocks.
 *
 * 000000-3FFFFF 4 MiB flash (read 5 + the controller's wait states on a
 * parallel unit, 1-200 on a serial unit through its cache); 400000-7FFFFF
 * flash mirror (serial; parallel when port 1002 is 7) or unmapped (257);
 * 800000-BFFFFF serial flash mirrors, parallel unmapped (257);
 * C00000-CFFFFF unmapped (parallel 257, serial 1); D00000-D3FFFF RAM
 * (3 read, 1 write); D40000-D657FF video RAM (the 320 x 240 x 16-bit
 * frame, 153600 bytes); D65800-D7FFFF unmapped (reads 0, relift decision
 * for "garbage"); D80000-DFFFFF mirror of D00000-D7FFFF; E00000-FFFFFF the
 * I/O blocks.
 *
 * I/O blocks (the memory-mapped address of each port range and how often it
 * mirrors, from the Wait_States table): E00000 flash controller, E10000
 * SHA-256, E20000 USB, E30000 LCD, F00000 interrupt controller, F10000
 * watchdog, F20000 timers, F30000 RTC, F40000 range 9000, F50000 keypad,
 * F60000 range B000, F70000 range C000, F80000 SPI, F90000 range E000, FA0000
 * range F000. E4-EF and FB-FF are unmapped and read 0. Relift decision: the
 * flash controller block mirrors every 0x1000 bytes (the page's 0x100 would
 * hide the serial registers at 0x800 and 0x900).
 *
 * The buffers belong to the caller: flash is TICALCCE_FLASH_SIZE bytes, ram
 * is TICALCCE_RAM_SIZE bytes (RAM and video RAM together).
 */
#ifndef RELIFT_TICALCCE_MEM_H
#define RELIFT_TICALCCE_MEM_H

#include "ticalcce_flash.h"

enum { TICALCCE_RAM_SIZE = 0x65800, TICALCCE_VRAM_BASE = 0xD40000 };

/** @brief What an address is. */
typedef enum ticalcce_region {
    TICALCCE_REGION_FLASH,
    TICALCCE_REGION_FLASH_UNMAPPED,
    TICALCCE_REGION_RAM,
    TICALCCE_REGION_RAM_UNMAPPED,
    TICALCCE_REGION_IO,
    TICALCCE_REGION_IO_UNMAPPED
} ticalcce_region;

/** @brief The device. */
typedef struct ticalcce_mem {
    uint8_t *flash;
    uint8_t *ram;
    ticalcce_flash *ctl;
} ticalcce_mem;

/** @brief Binds the buffers and the flash controller; flash is not changed, RAM is cleared. */
void ticalcce_mem_init(ticalcce_mem *m, uint8_t *flash, uint8_t *ram, ticalcce_flash *ctl);
/** @brief The region addr (24 bits) belongs to. */
ticalcce_region ticalcce_mem_region(const ticalcce_mem *m, uint32_t addr);
/** @brief Read of a flash or RAM address (0 for the unmapped ones); wait receives the wait states (may be NULL). */
uint8_t ticalcce_mem_read(ticalcce_mem *m, uint32_t addr, unsigned *wait);
/** @brief Write of a flash (a command cycle when unlocked) or RAM address; wait receives the wait states. */
void ticalcce_mem_write(ticalcce_mem *m, uint32_t addr, uint8_t value, bool flash_unlocked, unsigned *wait);
/** @brief The port (0x1000 to 0xFFFF) an I/O address reaches, mirrors applied, or -1. */
int32_t ticalcce_io_port(uint32_t addr);
/** @brief Wait states of an I/O address (the page's base figures). */
unsigned ticalcce_io_wait(uint32_t addr);
/** @brief Port 16-bit port-space address folded with the block's mirror period (0x1000 to 0xFFFF kept, 0 to 0xFFF folded to 0xFF). */
uint16_t ticalcce_port_fold(uint16_t port);

#endif
