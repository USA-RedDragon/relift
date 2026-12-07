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

/* ---- Latte register byte offsets (AMD R6xx/R7xx register reference) ---- */

#define LR_VGT_PRIMITIVE_TYPE 0x08958u
#define LR_VGT_INDEX_TYPE 0x0895Cu
#define LR_VGT_NUM_INDICES 0x08970u
#define LR_DB_DEPTH_SIZE 0x28000u
#define LR_DB_DEPTH_VIEW 0x28004u
#define LR_DB_DEPTH_BASE 0x2800Cu
#define LR_DB_DEPTH_INFO 0x28010u
#define LR_DB_HTILE_DATA_BASE 0x28014u
#define LR_DB_STENCIL_CLEAR 0x28028u
#define LR_DB_DEPTH_CLEAR 0x2802Cu
#define LR_CB_COLOR0_BASE 0x28040u
#define LR_CB_COLOR0_SIZE 0x28060u
#define LR_CB_COLOR0_VIEW 0x28080u
#define LR_CB_COLOR0_INFO 0x280A0u
#define LR_CB_COLOR0_TILE 0x280C0u
#define LR_CB_COLOR0_FRAG 0x280E0u
#define LR_CB_COLOR0_MASK 0x28100u
#define LR_CB_SHADER_MASK 0x2823Cu
#define LR_PA_SC_GENERIC_SCISSOR_TL 0x28240u
#define LR_PA_SC_GENERIC_SCISSOR_BR 0x28244u
#define LR_PA_SC_VPORT_ZMIN_0 0x282D0u
#define LR_PA_SC_VPORT_ZMAX_0 0x282D4u
#define LR_SQ_VTX_SEMANTIC_0 0x28380u
#define LR_PA_CL_VPORT_XSCALE_0 0x2843Cu
#define LR_PA_CL_VPORT_XOFFSET_0 0x28440u
#define LR_PA_CL_VPORT_YSCALE_0 0x28444u
#define LR_PA_CL_VPORT_YOFFSET_0 0x28448u
#define LR_PA_CL_VPORT_ZSCALE_0 0x2844Cu
#define LR_PA_CL_VPORT_ZOFFSET_0 0x28450u
#define LR_SPI_VS_OUT_ID_0 0x28614u
#define LR_SPI_PS_INPUT_CNTL_0 0x28644u
#define LR_SPI_VS_OUT_CONFIG 0x286C4u
#define LR_SPI_PS_IN_CONTROL_0 0x286CCu
#define LR_SPI_PS_IN_CONTROL_1 0x286D0u
#define LR_SPI_INPUT_Z 0x286D8u
#define LR_CB_SHADER_CONTROL 0x287A0u
#define LR_DB_DEPTH_CONTROL 0x28800u
#define LR_DB_SHADER_CONTROL 0x2880Cu
#define LR_PA_CL_VS_OUT_CNTL 0x2881Cu
#define LR_SQ_PGM_START_PS 0x28840u
#define LR_SQ_PGM_SIZE_PS 0x28844u
#define LR_SQ_PGM_RESOURCES_PS 0x28850u
#define LR_SQ_PGM_EXPORTS_PS 0x28854u
#define LR_SQ_PGM_START_VS 0x28858u
#define LR_SQ_PGM_SIZE_VS 0x2885Cu
#define LR_SQ_PGM_RESOURCES_VS 0x28868u
#define LR_SQ_PGM_START_FS 0x28894u
#define LR_SQ_PGM_SIZE_FS 0x28898u
#define LR_SQ_PGM_RESOURCES_FS 0x288A4u
#define LR_SQ_VTX_SEMANTIC_CLEAR 0x288E0u
#define LR_VGT_HOS_REUSE_DEPTH 0x28A20u
#define LR_VGT_PRIMITIVEID_EN 0x28A84u
#define LR_VGT_DMA_NUM_INSTANCES 0x28A88u
#define LR_VGT_INSTANCE_STEP_RATE_0 0x28AA0u
#define LR_VGT_INSTANCE_STEP_RATE_1 0x28AA4u
#define LR_VGT_STRMOUT_BUFFER_EN 0x28B20u
#define LR_VGT_VERTEX_REUSE_BLOCK_CNTL 0x28C58u
#define LR_DB_HTILE_SURFACE 0x28D24u
#define LR_DB_PRELOAD_CONTROL 0x28D30u
#define LR_DB_PREFETCH_LIMIT 0x28D34u
#define LR_PA_SU_POLY_OFFSET_DB_FMT_CNTL 0x28DF8u
#define LR_SQ_ALU_CONSTANT0_0 0x30000u
#define LR_SQ_ALU_CONSTANT0_256 0x31000u
#define LR_SQ_RESOURCE_WORD0_0 0x38000u
#define LR_SQ_TEX_SAMPLER_WORD0_0 0x3C000u
#define LR_SQ_VTX_BASE_VTX_LOC 0x3CFF0u
#define LR_SQ_VTX_START_INST_LOC 0x3CFF4u
#define LR_SQ_LOOP_CONST_0 0x3E200u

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
