/**
 * @file cart.h
 * @brief The Intellivision cartridge as relift models it: the LUIGI memory
 * model guests/intv/formats builds every image into (formats::map::Layout).
 * The cartridge owns a 512K-word memory; each 256-word paragraph of the
 * CP1610's map has a mapping (bits 23:8 of a cartridge address, of which
 * the low 19 bits are used) and permissions (READ, WRITE, NARROW, BANKSW);
 * each of the 16 4K-word chapters has up to 16 Mattel pages in the page
 * flipping table (permissions in bits 2:0, PFE in bit 3, bits 15:4 of the
 * page's cartridge address in bits 15:4).
 *
 * The generated rom.c of a program gives the initial tables and the words
 * as an intv_cart_image; the machine keeps the active tables here and resets
 * them from the image, as Locutus does at console reset (LUIGI V1.0, Memory
 * Mapping Table and Permissions Table). The memory's contents persist across
 * reset.
 *
 * Page flips follow LUIGI's Mattel Page Flipping Reference: a write of
 * $xA5y to $xFFF flips chapter x to page y when the target page's PFE is
 * set; chapter 0 ignores flips (the cartridge has no lto_mapper, so chapter
 * 1 takes them), chapter 4 flips only $4800-$4FFF, and a flip copies the
 * page's address bits and its three permission bits to the chapter's
 * paragraphs and clears BANKSW. JLP accelerators are not modelled, so
 * chapters 8 and 9 always take flips.
 *
 * Intellicart bankswitching follows LUIGI's Bankswitch Attribute Lookup
 * and the Intellicart manual: register $40 + r (r 0-31) selects the 2K-word
 * half-page ((r & 0xF) << 1 | (r & 0x10) >> 4); when the active BANKSW bit
 * of its first paragraph is set, the half-page's eight paragraphs map to
 * ((data + i) & 0xFF) << 8, inside the first 64K words.
 */
#ifndef RELIFT_INTV_CART_H
#define RELIFT_INTV_CART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Words of cartridge memory (Locutus: 19 address bits). */
#define INTV_CART_WORDS 0x80000u
/** @brief Permission: readable. */
#define INTV_CART_READ 1u
/** @brief Permission: writable. */
#define INTV_CART_WRITE 2u
/** @brief Permission: writes update only the low 8 bits. */
#define INTV_CART_NARROW 4u
/** @brief Permission: Intellicart bankswitched (read on a half-page's first paragraph). */
#define INTV_CART_BANKSW 8u
/** @brief Page flipping table: page-flip enable. */
#define INTV_CART_PFE 8u

/** @brief A run of words at a cartridge address. */
typedef struct intv_cart_hunk {
    /** @brief The first cartridge address. */
    uint32_t at;
    /** @brief Number of words. */
    uint32_t count;
    /** @brief The words. */
    const uint16_t *words;
} intv_cart_hunk;

/** @brief A program's cartridge as its generated rom.c gives it: the initial tables and the words. */
typedef struct intv_cart_image {
    /** @brief 256 initial mappings, one per paragraph: bits 23:8 of the cartridge address. */
    const uint16_t *mmap;
    /** @brief 256 initial permissions, one per paragraph. */
    const uint8_t *perm;
    /** @brief 256 page flipping table entries, chapter << 4 | page. */
    const uint16_t *flip;
    /** @brief The words, by cartridge address; addresses not given start at 0. */
    const intv_cart_hunk *hunks;
    /** @brief Number of hunks. */
    size_t hunk_count;
} intv_cart_image;

/** @brief The cartridge: its memory and active tables. */
typedef struct intv_cart {
    const intv_cart_image *img;
    /** @brief The cartridge memory, INTV_CART_WORDS words, the caller's buffer. */
    uint16_t *mem;
    /** @brief The active mappings. */
    uint16_t mmap[256];
    /** @brief The active permissions. */
    uint8_t perm[256];
} intv_cart;

/**
 * @brief Loads img into mem (INTV_CART_WORDS words, zeroed first, kept by
 * pointer) and sets the initial tables. Returns 0, or -1 for a NULL table,
 * a NULL buffer or a hunk that runs past the memory.
 */
int intv_cart_init(intv_cart *c, const intv_cart_image *img, uint16_t *mem);
/** @brief Console reset: the active tables become the initial ones again; the memory is kept. */
void intv_cart_reset(intv_cart *c);
/** @brief The cartridge address CP1610 address addr maps to now. */
uint32_t intv_cart_addr(const intv_cart *c, uint16_t addr);
/** @brief Whether the cartridge answers a read of addr now; if so the word is in *out. */
bool intv_cart_read(const intv_cart *c, uint16_t addr, uint16_t *out);
/** @brief Stores value at addr when the paragraph is writable (the low 8 bits only when narrow). Returns whether it stored. */
bool intv_cart_store(intv_cart *c, uint16_t addr, uint16_t value);
/**
 * @brief A Mattel page flip request: when the write of value to addr is
 * one and the target page has PFE, remaps the chapter. Returns the first
 * paragraph it remapped and sets *count to how many (8 or 16), or returns
 * -1 when the write flips nothing.
 */
int intv_cart_flip(intv_cart *c, uint16_t addr, uint16_t value, unsigned *count);
/**
 * @brief A write of data to Intellicart bank register reg (0-31, address
 * $40 + reg). Returns the half-page's first paragraph when it remapped (8
 * paragraphs), or -1 when the half-page is not bankswitched.
 */
int intv_cart_bank(intv_cart *c, unsigned reg, uint16_t data);

#endif
