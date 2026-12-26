/**
 * @file ticalcce_flash.h
 * @brief The flash controller and the flash chip command sets of the
 * TI-84 Plus CE (ports 1000-1FFF, memory-mapped at 0xE00000).
 *
 * Facts: WikiTI 84PCE:Ports:1000, :1002, :1005, 84PCE:Wait_States,
 * 84PCE:OS:Serial_Flash_Commands and 83Plus:OS:Raw_Flash_Commands (the
 * page says the eZ80 parallel chips take the same AMD command set).
 *
 * Parallel controller (offsets from 0xE00000): 00 default 0x01 (bit 0
 * reset crashes), 01 latches, 02 flash chip size (bits 0-2: 6 is 4 MiB,
 * 7 maps 8 MiB with the 4 MiB mirrored twice, smaller values map 64 KiB
 * shifted left by the value; bit 3 forces 64 KiB; default 6), 03, 04, 06,
 * 07 (default 0xFF), 08 (bit 0) and 09-0F latch, 05 the added flash wait
 * states over 5 (default 0; the OS writes 4). A read of mapped flash costs
 * 5 + that many wait states; unmapped flash space costs 257 on a parallel
 * unit. Commands (flash unlocked, address low 12 bits): AA at xxxAAA, 55 at
 * xxx555, then A0 and a byte (program: the cell takes the AND of old and new
 * bit values), or 80 AA 55 then 30 at a sector (sector erase) or 10 at xxxAAA
 * (chip erase), F0 resets; a read of flash while a sequence is open aborts
 * it. Relift decisions: sectors are 64 KiB (the page says only that the
 * eZ80 chips have smaller sectors than the Z80 ones); commands finish at
 * once and never report a busy status byte.
 *
 * Serial controller (revision M and later, relift sets it per unit):
 * registers at 0x800-0x8FF and the data port at 0x900. 800 the extra bytes
 * (address), 804 count of those bytes, 806 dummy bytes, 807 flags (bit 0
 * always set), 808 the data length, 80C-80F the command word, the command
 * byte at 80F (writing it starts the command), 818 status (bit 0 bytes may
 * be written, bit 1 bytes may be read), 824 bit 0 command finished (write
 * 1 to clear), 82C-82F address mask (default 0xFFC00000), 830 unknown, 810
 * and 1010-1017 latch, 900 data. Commands (the page's list, Winbond
 * W25Q32JV): 06 write enable, 20 and D8 erase a 4 KiB sector or a 64 KiB
 * block, 32 program up to the page end (256 byte pages, bytes through 900,
 * AND), 05 35 15 status registers 1 to 3, 4B the unique ID (8 bytes), 94
 * the device ID (EF 15). Status register 1 reads bit 1 write-enable.
 * Reads of mapped flash go through an 8 KiB 2-way cache of 32-byte lines,
 * 128 sets chosen by address bits 5-11: the same line as the last read
 * costs 1 wait state, another cached line 2, a miss 197 (the page says
 * 194-200). Mirrors reach 0xBFFFFF; 0xC00000 up is unmapped (1 wait state).
 * Relift decisions: 20 is the standard 4 KiB sector erase (the page lists
 * only D8); a read command finishes when its last byte is read.
 */
#ifndef RELIFT_TICALCCE_FLASH_H
#define RELIFT_TICALCCE_FLASH_H

#include "ticalc_model.h"

enum { TICALCCE_FLASH_SIZE = 0x400000, TICALCCE_FLASH_SECTOR = 0x10000 };

/** @brief Everything a save state holds apart from the flash bytes. */
typedef struct ticalcce_flash {
    bool serial;
    uint8_t par[16];
    uint8_t ser_latch[0x20];
    uint32_t addr, length, mask, unknown;
    uint8_t addr_bytes, dummy, flags, word_c;
    uint16_t word_d;
    uint8_t command;
    uint8_t status;
    uint8_t done;
    bool write_enable;
    unsigned prog_left;
    uint32_t prog_addr;
    uint8_t out[8];
    unsigned out_len, out_pos;
    uint8_t uid[8];
    unsigned seq_stage;
    unsigned seq_kind;
    uint32_t tags[128][2];
    uint8_t lru[128];
    uint32_t last_line;
    bool crashed;
} ticalcce_flash;

/** @brief Power on a parallel (serial = false) or serial flash unit. */
void ticalcce_flash_init(ticalcce_flash *f, bool serial);
/** @brief Bytes of flash mapped at 0 by port 1002 (parallel) or the address mask (serial). */
uint32_t ticalcce_flash_mapped_size(const ticalcce_flash *f);
/** @brief Offset into the 4 MiB chip for a CPU address below 0xC00000, or -1 where nothing is mapped. */
int32_t ticalcce_flash_map(const ticalcce_flash *f, uint32_t addr);
/** @brief Wait states of a read of addr (updates the serial cache); 257 or 1 where unmapped. */
unsigned ticalcce_flash_read_waits(ticalcce_flash *f, uint32_t addr);
/** @brief A read of flash happened: an open parallel command sequence is aborted. */
void ticalcce_flash_note_read(ticalcce_flash *f);
/** @brief Memory-mapped write into the flash address space (a parallel command cycle); false when ignored. */
bool ticalcce_flash_cycle(ticalcce_flash *f, uint8_t *data, uint32_t addr, uint8_t value, bool unlocked);
/** @brief Byte read of controller offset 0 to 0xFFF. */
uint8_t ticalcce_flash_read(ticalcce_flash *f, unsigned offset);
/** @brief Byte write of controller offset 0 to 0xFFF; serial writes need unlocked flash. */
void ticalcce_flash_write(ticalcce_flash *f, uint8_t *data, unsigned offset, uint8_t value, bool unlocked);
/** @brief Whether a write to port 1000 bit 0 reset asked for a crash since the last call (and clears it). */
bool ticalcce_flash_take_crash(ticalcce_flash *f);

#endif
