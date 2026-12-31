#ifndef RELIFT_ORBIS_PS_DESC_IMAGE_H
#define RELIFT_ORBIS_PS_DESC_IMAGE_H

#include "draw.h"
#include "ps_desc.h"
#include <string.h>

/** @brief Immutable owner recipe, retained with the exact pair through the fence.
 * Never place this object or a pointer to it in guest or shader-visible storage. */
typedef struct rl_ps_desc_image {
    rl_ps_desc_pin source;
    rl_orbis_texture texture;
} rl_ps_desc_image;

static inline bool rl_ps_desc_view_matches(rl_ps_desc_op op, const rl_orbis_texture *t)
{
    unsigned dim = rl_ps_desc_dim(op), code = rl_ps_desc_code(op);
    bool compare = code >= 32 && code < 96 && (code & 8u);
    return t->combined && t->line == (dim == 0) && t->volume == (dim == 2) &&
           t->array == (dim == 3 || dim == 5) && !!t->face_stride == (dim == 3) &&
           t->depth_compare == compare;
}

static inline bool rl_ps_desc_prepared(const rl_ps_desc_pin *pin)
{
    if (!pin || !pin->image)
        return false;
    const rl_ps_desc_pin *s = &pin->image->source;
    return s->epoch == pin->epoch && s->attempt == pin->attempt && s->version == pin->version &&
           s->op == pin->op && !memcmp(s->words, pin->words, sizeof s->words);
}

const char *rl_ps_desc_source(const rl_ps_desc_plan *plan, unsigned request, rl_ps_desc_pin *source);

/** @brief Decode one demanded immutable snapshot. Requires ordered GFX10 and
 * frozen targets. Owner must exclude writers and aliases, create the exact
 * resources from texture, copy source into a pin, set its image and pair and
 * revalidate before publication. No live caller. Output must not alias inputs. */
bool rl_ps_desc_prepare(const rl_ps_desc_plan *plan, unsigned request, rl_orbis_pm4 *p,
                        const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d, rl_ps_desc_image *out);

#endif
