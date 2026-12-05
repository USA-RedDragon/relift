/**
 * @file gorder.h
 * @brief The guest's byte order for every number the Linux layer reads from
 * or writes to guest memory. A structure is copied as bytes and then put in
 * order by its layout, a string of field widths; a single number goes
 * through the scalar accessors. On a little-endian guest every conversion is
 * the identity, so arm64, i386 and x86-64 copy as before; a big-endian
 * guest (PowerPC, later the 360, PS3 and Wii U) gets every field swapped.
 *
 * A layout is a sequence of fields, each an optional decimal count and a
 * letter: `b` one byte (never swapped, so raw bytes and strings), `h` 16
 * bits, `w` 32 bits, `q` 64 bits. "q2w4b" is one 64-bit word, two 32-bit
 * words and four bytes, 20 bytes in all, with no padding implied.
 */
#ifndef RL_LINUX_GORDER_H
#define RL_LINUX_GORDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Whether this architecture's guests are big-endian (each arch_*.c defines it). */
extern const bool lx_arch_big;

/** @brief Whether the guest being served is big-endian: lx_arch_big from lx_start on. */
extern bool lx_guest_big;

/** @brief A 16-bit value between host and guest order (the conversion is its own inverse). */
uint16_t lx_g16(uint16_t v);
/** @brief A 32-bit value between host and guest order. */
uint32_t lx_g32(uint32_t v);
/** @brief A 64-bit value between host and guest order. */
uint64_t lx_g64(uint64_t v);

/** @brief Reads the guest's 16-bit number at a; false when unreadable. */
bool lx_get_u16(uint64_t a, uint16_t *v);
/** @brief Reads the guest's 32-bit number at a. */
bool lx_get_u32(uint64_t a, uint32_t *v);
/** @brief Reads the guest's 64-bit number at a. */
bool lx_get_u64(uint64_t a, uint64_t *v);
/** @brief Writes v as the guest's 16-bit number at a; false when unwritable. */
bool lx_put_u16(uint64_t a, uint16_t v);
/** @brief Writes v as the guest's 32-bit number at a. */
bool lx_put_u32(uint64_t a, uint32_t v);
/** @brief Writes v as the guest's 64-bit number at a. */
bool lx_put_u64(uint64_t a, uint64_t v);

/** @brief Reads n 32-bit numbers at a into v. */
bool lx_get_u32s(uint64_t a, uint32_t *v, size_t n);
/** @brief Writes n 32-bit numbers from v to a. */
bool lx_put_u32s(uint64_t a, const uint32_t *v, size_t n);
/** @brief Reads n 64-bit numbers at a into v. */
bool lx_get_u64s(uint64_t a, uint64_t *v, size_t n);
/** @brief Writes n 64-bit numbers from v to a. */
bool lx_put_u64s(uint64_t a, const uint64_t *v, size_t n);

/** @brief Bytes the layout covers; 0 for a malformed one. */
size_t lx_layout_bytes(const char *layout);
/** @brief Converts the structure at buf between host and guest order by layout, in place. */
void lx_order(void *buf, const char *layout);
/** @brief Converts n consecutive structures of one layout in place. */
void lx_order_n(void *buf, const char *layout, size_t n);
/** @brief Reads the structure of layout at a into dst, in host order. */
bool lx_get_as(void *dst, uint64_t a, const char *layout);
/** @brief Writes the host-order structure src of layout at a, in the guest's order. */
bool lx_put_as(uint64_t a, const void *src, const char *layout);

#endif
