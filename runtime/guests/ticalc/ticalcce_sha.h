/**
 * @file ticalcce_sha.h
 * @brief The SHA-256 unit of the TI-84 Plus CE (ports 2000-207F,
 * memory-mapped at 0xE10000).
 *
 * Facts: WikiTI 84PCE:Ports:2000 for the layout: 00 control (8 bits), 0C-0F
 * a read-only mirror of the last state word, 10-4F the 512-bit block (read
 * and write), 60-7F the 256-bit state (read only). The block and the state
 * are split into 32-bit little-endian words and TI does not compensate: a
 * program writes each word of the block as the 32-bit value the SHA-256
 * algorithm (FIPS PUB 180-2, section 6.2) reads as one big-endian word,
 * byte-swapped into memory, and reads the state words the same way. The
 * unit is protected: the asic gates access on port 0006 bit 2 and on the
 * flash being unlocked.
 *
 * Where the page is silent (relift decisions): the control bits are not
 * documented; a write with bit 4 set loads the initial hash value (FIPS
 * 180-2 section 5.3.2) into the state; a write with bit 3 set hashes the
 * block into the state, starting from the initial value first when bit 2
 * is clear (a first block) and from the state when bit 2 is set. The
 * control byte reads back as written. Compression is instant. The block
 * stays as written. The state is all 0 at power on.
 *
 * The compression function is written here from FIPS PUB 180-2 (section
 * 6.2.2); no code is taken from another project.
 */
#ifndef RELIFT_TICALCCE_SHA_H
#define RELIFT_TICALCCE_SHA_H

#include "ticalc_model.h"

/** @brief Control bits. */
enum { TICALCCE_SHA_CONTINUE = 4, TICALCCE_SHA_HASH = 8, TICALCCE_SHA_INIT = 16 };

/** @brief Everything a save state holds. */
typedef struct ticalcce_sha {
    uint8_t control;
    uint8_t block[64];
    uint32_t state[8];
} ticalcce_sha;

/** @brief Power on: state and block 0. */
void ticalcce_sha_init(ticalcce_sha *s);
/** @brief One SHA-256 compression of 16 big-endian words into the 8-word state. */
void ticalcce_sha_compress(uint32_t state[8], const uint32_t block[16]);
/** @brief Byte read of offset 0 to 0x7F. */
uint8_t ticalcce_sha_read(const ticalcce_sha *s, unsigned offset);
/** @brief Byte write of offset 0 to 0x7F; the control bits act only when functional (flash unlocked). */
void ticalcce_sha_write(ticalcce_sha *s, unsigned offset, uint8_t value, bool functional);

#endif
