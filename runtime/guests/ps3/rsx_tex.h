/**
 * @file rsx_tex.h
 * @brief RSX fragment texture units as the NV4097 registers describe them, and their texels in host order (rsx_tex.c).
 *
 * The draw path (rsx_vk.c) reads one unit's registers with rl_ps3_tex_read, which validates every field and names
 * what it does not model, then converts the texels the unit's span covers to RGBA8 rows (rl_ps3_tex_to_rgba) or, for
 * the DXT formats, hands the 4x4 blocks to the host as BC1 to BC3 unchanged.
 */
#ifndef RELIFT_PS3_RSX_TEX_H
#define RELIFT_PS3_RSX_TEX_H

#include <stddef.h>
#include <stdint.h>

/** @brief The base formats of the FORMAT register's format byte without the LN, UN and high flags (gcm_sys.h). */
enum {
    RL_PS3_TEX_B8 = 0x01,
    RL_PS3_TEX_A1R5G5B5 = 0x02,
    RL_PS3_TEX_A4R4G4B4 = 0x03,
    RL_PS3_TEX_R5G6B5 = 0x04,
    RL_PS3_TEX_A8R8G8B8 = 0x05,
    RL_PS3_TEX_DXT1 = 0x06,
    RL_PS3_TEX_DXT23 = 0x07,
    RL_PS3_TEX_DXT45 = 0x08,
};

/** @brief The wrap modes and filters this layer models. */
enum {
    RL_PS3_TEX_REPEAT = 1,
    RL_PS3_TEX_MIRRORED_REPEAT = 2,
    RL_PS3_TEX_CLAMP_TO_EDGE = 3,
    RL_PS3_TEX_NEAREST = 1,
    RL_PS3_TEX_LINEAR = 2,
};

/**
 * @brief One 2D texture unit: location (0 local, 1 main), offset, base format, linear (LN) or swizzled, size, pitch
 * (linear only), CONTROL1's remap word, the wrap modes of s and t (REPEAT, MIRRORED_REPEAT or CLAMP_TO_EDGE) and the
 * minification and magnification filters (NEAREST or LINEAR) after mapping the single-level mipmap filters.
 */
typedef struct rl_ps3_tex {
    uint32_t loc, offset, format, linear;
    uint32_t width, height, pitch;
    uint32_t remap;
    uint32_t wrap_s, wrap_t, min, mag;
} rl_ps3_tex;

/**
 * @brief Reads fragment texture unit u (0 to 15) out of the NV4097 register file reg (indexed by method / 4); 0, or -1
 * with the named reason in why for a disabled unit or any field this layer does not model.
 */
int rl_ps3_tex_read(const uint32_t *reg, uint32_t u, rl_ps3_tex *t, char *why, size_t n);
/** @brief The bytes of a 4x4 block of a DXT format (8 or 16), or 0 for an uncompressed one. */
uint32_t rl_ps3_tex_block_bytes(uint32_t format);
/** @brief The bytes of guest memory from the unit's offset that its texels cover. */
uint64_t rl_ps3_tex_span(const rl_ps3_tex *t);
/** @brief The byte offset of texel (x, y) in a swizzled w by h texture of power-of-two sides, in elements. */
uint32_t rl_ps3_tex_swizzle(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
/**
 * @brief Converts an uncompressed unit's texels at src (rl_ps3_tex_span bytes) to width by height RGBA8 rows at out:
 * R, G, B and A of the source's components, before CONTROL1's remap (the host applies that when it samples).
 */
void rl_ps3_tex_to_rgba(const rl_ps3_tex *t, const uint8_t *src, uint8_t *out);
/**
 * @brief Which source component output component c (0 R, 1 G, 2 B, 3 A) takes under remap: 0 to 3 for R, G, B, A
 * of the RGBA8 texel, 4 for zero, 5 for one.
 */
uint32_t rl_ps3_tex_remap(uint32_t remap, uint32_t c);

#endif
