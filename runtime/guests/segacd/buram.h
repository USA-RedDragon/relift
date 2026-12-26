/**
 * @file buram.h
 * @brief The Mega-CD internal back-up RAM data format, as pure functions over
 * a caller-owned 8 KiB image (the bytes the console keeps at $FE0000, odd
 * bytes only, so the image holds the 8192 data bytes in order). The code is
 * a port of superctr/buram; see buram.c and NOTICE-buram.
 *
 * Layout. The image is 128 blocks of 64 bytes. Block 0 is reserved. File data
 * grows upward from block 1, one file after another, with no gaps. The format
 * block is the last block, at $1FC0:
 *   $00 volume name, 11 bytes ("___________" after a format)
 *   $0B five bytes 00 00 00 00 40
 *   $10 free-block counter, four copies of a big-endian 16-bit value
 *   $18 file counter, four copies of a big-endian 16-bit value
 *   $20 format id, 32 bytes: "SEGA_CD_ROM", 00 01 00 00 00, "RAM_CARTRIDGE___"
 * A counter is read by repeat code: it reads as its value only when every copy
 * agrees; any differing copy makes it read as damaged (0xFFFF).
 *
 * Directory. Below the format block, entries grow downward in 32-byte slots,
 * the first at $1FA0, the next at $1F80, and so on. A slot holds one 16-byte
 * descriptor inside a protected block: two slots share each 64-byte block.
 *   $00 name, 11 bytes
 *   $0B protection flag, $00 plain or $FF protected
 *   $0C first block, big-endian 16-bit
 *   $0E size in blocks, big-endian 16-bit
 * The free-block counter drops by the file's blocks, and by one more each
 * time a new directory block is needed (every second file).
 *
 * Protected mode. A protected block carries 32 data bytes, not 64: the 64
 * stored bytes are 32 data bytes, a CRC-16 CCITT (and its complement), and
 * two interleaved Reed-Solomon codes (6-bit symbols over 6 data bytes, 8-bit
 * symbols over 8) that correct a damaged byte or bit. A protected file of n
 * blocks therefore holds 32 * n bytes; a plain file holds 64 * n.
 */
#ifndef RELIFT_SEGACD_BURAM_H
#define RELIFT_SEGACD_BURAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Bytes of back-up RAM. */
#define SEGACD_BURAM_BYTES 8192u
/** @brief Bytes in a block. */
#define SEGACD_BURAM_BLOCK 64u
/** @brief Blocks in the image. */
#define SEGACD_BURAM_BLOCKS (SEGACD_BURAM_BYTES / SEGACD_BURAM_BLOCK)
/** @brief Byte offset of the format block. */
#define SEGACD_BURAM_FORMAT 0x1FC0u
/** @brief Bytes in a file name. */
#define SEGACD_BURAM_NAME 11u

/** @brief What a call did. */
typedef enum segacd_buram_status {
    SEGACD_BURAM_OK = 0,
    /** @brief The image has no valid format block. */
    SEGACD_BURAM_UNFORMATTED,
    /** @brief No file has that name. */
    SEGACD_BURAM_NOT_FOUND,
    /** @brief Not enough free blocks (write), or more entries than the room given (list). */
    SEGACD_BURAM_FULL,
    /** @brief The output buffer is smaller than the file. */
    SEGACD_BURAM_TOO_SMALL,
    /** @brief A directory entry or protected block is damaged beyond repair. */
    SEGACD_BURAM_CORRUPT,
    /** @brief The file's mode, size or contents differ from the data given (verify). */
    SEGACD_BURAM_MISMATCH,
} segacd_buram_status;

/** @brief One directory entry. */
typedef struct segacd_buram_file {
    uint8_t name[SEGACD_BURAM_NAME];
    bool protect;
    uint16_t start;
    uint16_t blocks;
} segacd_buram_file;

/** @brief Clears the image and writes an empty file system: 125 free blocks, no files. */
void segacd_buram_format(uint8_t *ram);
/** @brief Whether the format id matches and both counters are readable. */
bool segacd_buram_formatted(const uint8_t *ram);
/** @brief Free blocks; 0xFFFF when the counter is damaged. */
uint16_t segacd_buram_free_blocks(const uint8_t *ram);
/** @brief Files; 0xFFFF when the counter is damaged. */
uint16_t segacd_buram_file_count(const uint8_t *ram);
/** @brief Finds a file by its 11-byte name; out may be NULL. */
bool segacd_buram_search(const uint8_t *ram, const uint8_t name[11], segacd_buram_file *out);
/**
 * @brief Reads a file into out, 32 * blocks bytes when protected and
 * 64 * blocks otherwise. info, when not NULL, is filled once the file is found.
 * Returns CORRUPT, with the data still copied, when a protected block could
 * not be corrected.
 */
segacd_buram_status segacd_buram_read(const uint8_t *ram, const uint8_t name[11], uint8_t *out, size_t cap, segacd_buram_file *info);
/**
 * @brief Writes a file of the given blocks from data, replacing a file of the
 * same name. Returns FULL, with the image unchanged, when the blocks do not fit.
 */
segacd_buram_status segacd_buram_write(uint8_t *ram, const uint8_t name[11], bool protect, uint16_t blocks, const uint8_t *data);
/** @brief Deletes a file and packs the files after it down. */
segacd_buram_status segacd_buram_delete(uint8_t *ram, const uint8_t name[11]);
/**
 * @brief Lists entries, newest first. pattern is 11 bytes where '*' matches
 * the rest of the name; skip entries are passed over, then up to room are
 * stored in out and counted in written (may be NULL). Returns FULL when more
 * matches remained.
 */
segacd_buram_status segacd_buram_list(const uint8_t *ram, const uint8_t pattern[11], uint16_t skip, segacd_buram_file *out, uint16_t room,
                                      uint16_t *written);
/** @brief Compares a stored file with data of the same mode and size. */
segacd_buram_status segacd_buram_verify(const uint8_t *ram, const uint8_t name[11], bool protect, uint16_t blocks, const uint8_t *data);

#endif
