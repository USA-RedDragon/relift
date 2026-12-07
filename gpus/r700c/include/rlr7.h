/**
 * @file rlr7.h
 * @brief The R700 shader translator (gpus/r700c, a static library) for the Wii U runtime: one GX2 vertex or pixel
 * program, with what it is linked to, to a SPIR-V module. See gpus/r700/README.md for the interface the module
 * has (descriptor bindings, vertex fetch, locations).
 */
#ifndef RELIFT_RLR7_H
#define RELIFT_RLR7_H

#include <stddef.h>
#include <stdint.h>

#define RLR7_ABI 3u
#define RLR7_VERTEX 0u
#define RLR7_PIXEL 1u

typedef struct rlr7_in {
    /** @brief RLR7_VERTEX or RLR7_PIXEL. */
    uint32_t stage;
    /** @brief The program's words as the GPU reads them (little-endian words of guest memory, in host order). */
    const uint32_t *words;
    uint32_t nwords;
    /** @brief Vertex: the fetch shader's words, or NULL (CALL_FS then reads plain inputs). */
    const uint32_t *fetch;
    uint32_t nfetch;
    /** @brief SQ_PGM_RESOURCES_* NUM_GPRS. */
    uint32_t num_gprs;
    /** @brief Vertex: SQ_VTX_SEMANTIC_k SEMANTIC_ID for k < nvtx (0xff: none). */
    const uint32_t *vtx_semantics;
    uint32_t nvtx;
    /** @brief Vertex: the semantic of each parameter export p (SPI_VS_OUT_ID byte p). */
    const uint32_t *param_semantics;
    uint32_t nparams;
    /** @brief Pixel: SPI_PS_INPUT_CNTL_i for i < ninputs. */
    const uint32_t *ps_input_cntl;
    uint32_t ninputs;
    /** @brief The descriptor set of the stage's constants and fetch resources. */
    uint32_t set;
    /** @brief 256 entries: the interface location of each semantic, or -1 (not linked); NULL: location = semantic. */
    const int16_t *locations;
    /**
     * @brief Pixel: CB_COLORn_INFO of colour targets n < ncolor, whose exports become the target's integer
     * components by the colour block's rule (gpus/r700/src/export.rs; a uvec4 output for a UINT view); a combination
     * the register guide does not define fails the translation with its name. Other targets (and blended ones) export
     * floats.
     */
    const uint32_t *cb_color_info;
    uint32_t ncolor;
    /** @brief Pixel: CB_COLOR_CONTROL (blending, dither, fog and degamma decide whether the rule is defined). */
    uint32_t cb_color_control;
    /**
     * @brief Pixel, diagnostic: nonzero also writes each converted target n's exported bits, before the conversion,
     * to uvec4 location raw_exports + n (a location no target uses).
     */
    uint32_t raw_exports;
} rlr7_in;

/** @brief One target's host blend state (Vulkan VkBlendFactor / VkBlendOp numbers). */
typedef struct rlr7_blend {
    uint32_t enable;
    uint32_t color_src, color_dst, color_op;
    uint32_t alpha_src, alpha_dst, alpha_op;
} rlr7_blend_state;

/**
 * @brief The host blend state of colour target `target` from CB_COLOR_CONTROL, its CB_COLORn_INFO and the blend control
 * register that applies to it (CB_BLEND#_CONTROL with PER_MRT_BLEND, else CB_BLEND_CONTROL), mapped from the register
 * guide (gpus/r700/src/blend.rs). 0 with out->enable 0 when the target does not blend; -1 with the reason in why for a
 * state the host cannot express. A target that blends keeps float pixel exports (rlr7_in skips its integer rule).
 */
int rlr7_blend(uint32_t cb_color_control, uint32_t cb_color_info, uint32_t cb_blend_control, uint32_t target,
               rlr7_blend_state *out, char *why, size_t n);

/** @brief The ABI version (RLR7_ABI). */
uint32_t rlr7_abi(void);
/**
 * @brief Translates in to a SPIR-V module in *out (*nout words; free it with rlr7_free). 0, or -1 with the reason in
 * why (NUL-terminated, cut to n bytes).
 */
int rlr7_translate(const rlr7_in *in, uint32_t **out, uint32_t *nout, char *why, size_t n);
/** @brief Frees a module rlr7_translate made. */
void rlr7_free(uint32_t *words, uint32_t n);

#endif
