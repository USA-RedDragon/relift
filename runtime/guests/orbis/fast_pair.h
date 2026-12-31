/** @file fast_pair.h
 * @brief Detached, private one-point raster fixture. Not guest admission. */
#ifndef RL_ORBIS_FAST_PAIR_H
#define RL_ORBIS_FAST_PAIR_H

#include "fast_match.h"
#include "orbis.h"

#define RL_FAST_PAIR_VERSION 2

enum { RL_FAST_PS_CATALOG = 1, RL_FAST_PS_AUTHORED = 2 };

/** @brief One immutable compiler binding from fast_aot::PixelBinding, with the
 * exact ordinary row and its module. The header is pre-relocation. All spans
 * have explicit word counts. Never collapse equal executables across originals. */
typedef struct {
    const rl_orbis_graphics *pixel;
    rl_fast_words header, payload, reachable;
} rl_fast_ps_pin;

/** @brief Sealed, same-packet, normalized ordinary draw evidence, version 2.
 * CATALOG: pins is the complete bounded candidate set. header is the creation
 * header; original is the entire independently witnessed bound payload. Both
 * require verified correspondence to that creation, not just a shared PC.
 * complete=1 requires every effective field witnessed, including zeroes; any
 * other state, unsupported extension or effect must set unknown. The producer
 * independently pins both compiled modules, selected row, source and match.
 * AUTHORED is native SPIR-V test input, never a substitute for a catalog PS.
 * Bitmap input_written covers the declared SPI_PS_INPUT_CNTL range exactly.
 * clip is the exact POS1 clip mask (0, 1 or 15), with no cull or misc outputs.
 * clip_distance witnesses enabled shaderClipDistance; max_clip and max_combined
 * are maxClipDistances and maxCombinedClipAndCullDistances on that device.
 * Private target is single-layer linear RGBA8 UNORM, origin zero, full extent.
 * No guest reads or addresses. No process may mutate the pins through retirement. */
typedef struct {
    const rl_fast_match *match;
    const rl_fast_candidate *candidate;
    const rl_fast_variant *variant;
    const rl_orbis_graphics *pixel;
    rl_fast_words reader, fragment, original, header;
    const rl_fast_ps_pin *pins;
    size_t pin_count;
    uint32_t version, complete, unknown, profile, pixel_count;
    uint32_t rsrc1, rsrc2, input_addr, input_ena, baryc, input_count, input_written, controls[32];
    uint32_t topology, reversed, restart, base_vertex, first_index, first_instance, primitive_id;
    uint32_t samples, sample_mask, sample_shading, alpha_to_coverage, effects, queries, streamout, predication;
    uint32_t viewport_index, clip, vrs, depth, stencil, depth_format, width, height;
    uint32_t colors, color_format, target_mask, shader_mask, unorm8, blend, srgb, swap_rb, logic_op, layer;
    rl_orbis_raster raster;
    uint32_t max_outputs, max_inputs, int64, fragment_atomics, private_abi;
    uint32_t clip_distance, max_clip, max_combined;
} rl_fast_pair_input;

/** @brief Borrowed proof for private triangle lists only. Use validated published
 * indices unchanged. Reader set 0 binding 2; CATALOG PS set 1 bindings 0/1
 * require independent cleared private ABI (36 words) and dummy memory (1 word),
 * specialization 0x554E=1 and post-fence ABI fault word 33 zero before use. */
typedef struct {
    const rl_fast_candidate *candidate;
    const rl_fast_variant *variant;
    const rl_orbis_graphics *pixel;
    rl_fast_words reader, fragment;
    uint32_t count, profile, width, height;
    const rl_fast_ps_pin *pin;
} rl_fast_pair;

/** @brief Vulkan Shader Input and Output Locations, as in reader_for_device.
 * Validated dense vec4 declarations (0..32), Position and mask 0, 1 or 15. */
static inline uint32_t rl_fast_vertex_components(uint32_t inputs, uint32_t clip)
{
    return 4 + 4 * inputs + (clip == 15 ? 4 : clip);
}

/** @brief NULL on success. No reservation, selection fallback or publication. */
const char *rl_orbis_fast_pair(const rl_fast_match *match, const rl_fast_pair_input *draw, rl_fast_pair *out);

/** @brief After separate ownership, fence, visibility and worker success checks:
 * compare the private binding 2 header. No index or draw authorization. */
const char *rl_orbis_fast_pair_record(const rl_fast_pair *pair, rl_fast_words record);

#endif
