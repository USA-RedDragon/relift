/**
 * @file gx2.h
 * @brief The GX2 layer's internals: Latte register offsets, the register
 * shadow, the surface layout (surface.c) and the command records the GPU
 * side executes. Design: .work/design/wiiu-gx2-plan.md (no PM4 stream; each
 * GX2 call writes the registers it would write, by Latte offset, and draws,
 * clears and copies are records read at submit).
 */
#ifndef RELIFT_WIIU_GX2_H
#define RELIFT_WIIU_GX2_H

#include "wiiu.h"
#include "latte_regs.h"

/* ---- Latte registers ---- */

/* Register byte offsets and fields come from gpus/latte's table of AMD's R6xx/R7xx 3D register guide (latte_regs.h,
 * generated). These few are not in the guide: */

/** @brief The program sizes GX2 writes next to SQ_PGM_START_* (Latte only). */
#define LR_SQ_PGM_SIZE_PS 0x28844u
#define LR_SQ_PGM_SIZE_VS 0x2885Cu
#define LR_SQ_PGM_SIZE_FS 0x28898u
/** @brief CB_SHADER_CONTROL (R7xx; the R6xx guide does not list it): the render targets the pixel shader writes. */
#define LR_CB_SHADER_CONTROL 0x287A0u
/** @brief The vertex shader's constant file (SQ_ALU_CONSTANT0_0 element 256: the pixel shader has 0..255). */
#define LR_SQ_ALU_CONSTANT0_256 (LATTE_SQ_ALU_CONSTANT0_0 + 256u * 16u)

/** @brief The first fetch resource of the vertex shader's attribute buffers (SQ_RES_OFFSET VS_ATTRIB_RESOURCE_0), in resources of 7 words. */
#define LR_VS_ATTRIB_RESOURCE_0 0x140u

/** @brief Register words of the shadow: every Latte offset below 0x40000. */
#define RL_GX2_NREGS 0x10000u

/** @brief The value of the Latte register at byte offset off in the live shadow. */
uint32_t rl_wiiu_gx2_reg(uint32_t off);

/* ---- surface layout (surface.c) ---- */

/** @brief What the address library needs to lay out one level of a surface. */
typedef struct rl_wiiu_surf_in {
    /** @brief Width and height in elements (blocks for a compressed format), and slices. */
    uint32_t width, height, slices;
    /** @brief Bits per element, samples, the requested tile mode (0..15), the mip level. */
    uint32_t bpp, samples, tile_mode, level;
    /** @brief Nonzero for a depth surface, a cube map. */
    int depth, cube;
} rl_wiiu_surf_in;

/** @brief One level's layout. */
typedef struct rl_wiiu_surf_info {
    /** @brief The tile mode used (may differ from the one asked for). */
    uint32_t tile_mode;
    /** @brief Padded pitch and height in elements, padded slices, bits per element. */
    uint32_t pitch, height, depth, bpp;
    /** @brief Alignments: base in bytes, pitch and height in elements, depth in slices. */
    uint32_t base_align, pitch_align, height_align, depth_align;
    /** @brief The level's size in bytes. */
    uint64_t size;
} rl_wiiu_surf_info;

/** @brief Lays out a surface level; 0, or -1 for an invalid input. */
int rl_wiiu_surface_info(const rl_wiiu_surf_in *in, rl_wiiu_surf_info *out);
/** @brief The byte offset of element (x, y, slice, sample) in a surface laid out as s. */
uint64_t rl_wiiu_surface_addr(uint32_t x, uint32_t y, uint32_t slice, uint32_t sample, const rl_wiiu_surf_info *s,
                              uint32_t samples, int depth, uint32_t pipe_swizzle, uint32_t bank_swizzle);
/** @brief The pipe and bank swizzle a base address (in 256-byte units) selects. */
void rl_wiiu_surface_swizzles(uint32_t base256b, uint32_t *pipe_swizzle, uint32_t *bank_swizzle);
/** @brief Bits per element of a GX2 surface format, 0 for none; *block is 4 for block-compressed formats, else 1. */
uint32_t rl_wiiu_format_bpp(uint32_t format, uint32_t *block);

#endif
