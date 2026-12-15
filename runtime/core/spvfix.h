/**
 * @file spvfix.h
 * @brief Load-time repairs of SPIR-V modules that a lifted library hands to vkCreateShaderModule. Each is a pure
 * word-to-word rewrite with no Vulkan dependency, so the forwarding layer applies the ones its device needs and the
 * tests run them on small modules written in the tree:
 *
 * - rl_spv_drop_dead_ssbos: unreferenced storage buffers (a pipeline layout that lacks their slot crashes NVIDIA
 *   615.78 pipeline creation when the module declares VariablePointers).
 * - rl_spv_drop_opaque_stores: function-storage variables of image, sampler or sampled image type that are only ever
 *   stored to (the specification forbids the store; FSR 4's pre-pass has two such temporaries).
 * - rl_spv_fix_coop_convert: OpFConvert of an FP8 E4M3 cooperative matrix of use A or B to an accumulator, which
 *   the specification forbids (the result must have the operand's use), expanded through workgroup memory.
 * - rl_spv_pad_e4m3_k: FP8 E4M3 operand matrices widened from K 16 to the K the device advertises (32 on RTX 50),
 *   with zero fill, f32 accumulators and memory footprints unchanged.
 *
 * The two matrix rewrites handle one shape only: a 32x1x1 workgroup (one subgroup of 32) with 16x16 E4M3
 * operands, and they leave any module that is not that shape unchanged. Every rewrite keeps a valid module valid
 * (the tests run spirv-val where it is on the path); none claims numerical equivalence on a device that lacks the
 * feature, which only a run on that device shows.
 */
#ifndef RELIFT_CORE_SPVFIX_H
#define RELIFT_CORE_SPVFIX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief VkComponentTypeKHR and VkScopeKHR values the device query compares. */
enum {
    RL_SPVFIX_F16 = 0,
    RL_SPVFIX_F32 = 1,
    RL_SPVFIX_E4M3 = 1000491002,
    RL_SPVFIX_SUBGROUP = 3,
};

/** @brief One cooperative matrix shape a device advertises (VkCooperativeMatrixPropertiesKHR without the chain). */
typedef struct rl_spvfix_shape {
    uint32_t m, n, k, a, b, c, result, scope;
} rl_spvfix_shape;

/**
 * @brief The K to pad FP8 E4M3 operands to for a device that advertises the n shapes: 0 when it has a subgroup
 * 16x16x16 E4M3 shape with f32 accumulation (nothing to pad), else the smallest larger K it advertises for 16x16
 * E4M3 with f32 accumulation (32 on RTX 50), else 0.
 */
uint32_t rl_spvfix_e4m3_k(const rl_spvfix_shape *shapes, size_t n);

/** @brief What a device needs repaired, as the forwarding layer found it. */
typedef struct rl_spvfix_policy {
    /** @brief Drop unreferenced storage buffers. */
    bool strip_dead_ssbos;
    /**
     * @brief Asked for each unreferenced storage buffer with its set and binding: true when the selected pipeline
     * layout surely lacks the slot. NULL drops every unreferenced one, which is always safe (nothing reads it).
     */
    bool (*missing)(void *ctx, uint32_t set, uint32_t binding);
    /** @brief Argument of missing. */
    void *ctx;
    /** @brief Drop write-only function variables of opaque type and their stores (illegal SPIR-V on any device). */
    bool drop_opaque_stores;
    /** @brief Rewrite OpFConvert from an FP8 operand matrix to an accumulator. */
    bool fix_coop_convert;
    /**
     * @brief The K the device advertises for FP8 E4M3 operand matrices of 16 rows and columns, when it lacks 16
     * (VK_KHR_cooperative_matrix properties; 32 on RTX 50). 0 or 16: no padding.
     */
    uint32_t e4m3_k;
} rl_spvfix_policy;

/**
 * @brief Removes from the n words at p (in place) every OpVariable of storage class StorageBuffer that nothing
 * references, directly decorated with a set and binding that missing() reports absent (every one when missing is
 * NULL), in a module that declares VariablePointers or VariablePointersStorageBuffer. A coincident literal keeps a
 * variable. Returns the new word count; n when nothing changed or the module is malformed.
 */
size_t rl_spv_drop_dead_ssbos(uint32_t *p, size_t n, bool (*missing)(void *, uint32_t, uint32_t), void *ctx);

/**
 * @brief Removes from the n words at p (in place) every Function-storage OpVariable whose pointee is an OpTypeImage,
 * OpTypeSampler or OpTypeSampledImage and whose only uses are OpStore destinations, with those stores and its names
 * and decorations. A variable that is loaded, chained or passed on stays. Returns the new word count; n when nothing
 * changed or the module is malformed.
 */
size_t rl_spv_drop_opaque_stores(uint32_t *p, size_t n);

/**
 * @brief Rewrites each OpFConvert whose operand is a 16x16 FP8 E4M3 matrix of use A or B and whose result is a
 * 16x16 f32 accumulator: the operand is stored row-major to workgroup memory, expanded to f32 by integer
 * arithmetic (subnormals, NaN at 0x7f and signs exact) and loaded as the accumulator. Returns a malloc'd module
 * and its word count in *out_n, or NULL when the module has no such conversion or is not a 32x1x1 workgroup.
 */
uint32_t *rl_spv_fix_coop_convert(const uint32_t *in, size_t n, size_t *out_n);

/**
 * @brief Widens every 16x16 FP8 E4M3 operand matrix type to K = k (only 32 is supported) and rewrites its loads,
 * stores and accumulator conversions to move the original 16-wide tile through workgroup memory with zero fill:
 * A gets zero columns, B zero rows. Returns a malloc'd module and its word count in *out_n, or NULL when nothing
 * applies, k is not 32 or the module is not a 32x1x1 workgroup.
 */
uint32_t *rl_spv_pad_e4m3_k(const uint32_t *in, size_t n, uint32_t k, size_t *out_n);

/**
 * @brief Applies the repairs the policy asks for, in order (dead SSBOs, conversions, K padding). Returns a malloc'd
 * module and its word count in *out_n, or NULL when nothing changed (the caller keeps using in).
 */
uint32_t *rl_spvfix_apply(const uint32_t *in, size_t n, const rl_spvfix_policy *pol, size_t *out_n);

#endif
