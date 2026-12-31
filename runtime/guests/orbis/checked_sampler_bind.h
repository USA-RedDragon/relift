#ifndef RELIFT_ORBIS_CHECKED_SAMPLER_BIND_H
#define RELIFT_ORBIS_CHECKED_SAMPLER_BIND_H

#include "ps_batch.h"
#include "ps_desc_image.h"
#include "vkdev.h"

typedef bool (*rl_ps_sampler_eval)(const void *, bool (*)(const void *, uint32_t, uint32_t *), uint32_t[4]);

typedef struct rl_ps_sampler_recipe {
    uint32_t node, binding;
    rl_ps_desc_op op;
    rl_ps_desc_slice image;
    rl_ps_sampler_eval eval;
} rl_ps_sampler_recipe;

/** @brief Pin one immutable program per epoch, including exact projected code,
 * launch, module, callback and checked site order. Index recipes by descriptor
 * ordinal, never by sampler register. A callback replaces the sampler slice. */
typedef struct rl_ps_sampler_program {
    const rl_ps_site *sites;
    unsigned site_count;
    const rl_ps_math *math;
    const rl_ps_sampler_recipe *recipes;
    unsigned count;
} rl_ps_sampler_program;

/** @brief Next private attempt, with current revalidated v2 host answers. Keep
 * the original issue stamps and hold all input and view leases through fence.
 * Capacity is the remaining device/layout budget, in image slots. */
typedef struct rl_ps_sampler_frame {
    const rl_ps_sampler_program *program;
    const rl_ps_answer *answers;
    rl_ps_site_set answered;
    uint64_t epoch;
    uint32_t attempt, version, capacity;
} rl_ps_sampler_frame;

typedef struct rl_ps_sampler_slot {
    rl_ps_desc_pin source;
    const rl_ps_desc_image *image;
    uint32_t demand;
    rlvk_handle sampler;
} rl_ps_sampler_slot;

typedef struct rl_ps_sampler_table {
    const rl_ps_sampler_program *program;
    const rlvk_dev *device;
    uint64_t epoch;
    uint32_t attempt, version, created;
    rl_ps_sampler_slot slots[RL_PS_DESC_LIMIT];
} rl_ps_sampler_table;

/** @brief Zero-initialize one private owner table. Only process fenced,
 * terminal-clean, group-validated demands. Repeat prepare for every resident
 * slot each attempt. On any error discard the attempt and all private targets.
 * Output must not alias inputs. Never use in an ordinary draw. */
const char *rl_ps_sampler_prepare(rl_ps_sampler_table *table, const rl_ps_sampler_frame *frame, unsigned slot,
                                  const rl_ps_request *demand, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                  const rl_orbis_pm4_draw *d, rl_ps_desc_image *out);

/** @brief Supply a freshly pinned view of exactly the prepared image, with
 * pair.sampler unset. Update the idle private set and return its binding 136
 * row. No publication authority. Fence before reuse or destruction. */
const char *rl_ps_sampler_bind(rl_ps_sampler_table *table, const rl_ps_sampler_frame *frame, unsigned slot,
                               const rl_ps_desc_pin *pin, const rlvk_dev *device, rlvk_handle set, rl_ps_desc_row *out);
void rl_ps_sampler_end(rl_ps_sampler_table *table);

#endif
