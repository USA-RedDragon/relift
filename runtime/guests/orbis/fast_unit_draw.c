/** @file fast_unit_draw.c
 * @brief Bind the private raster consumer to the unit launch and slot keys. */
#include "fast_unit_draw_internal.h"
#include "fast_unit_run_internal.h"
#include <string.h>

/** @brief After the physical record and command checks. Recheck the logical
 * limits and the exact strip-to-list order before borrowing binding 2. */
const char *rl_fast_unit_draw_record(const rl_fast_unit_draw_input *unit, const rl_fast_unit_linked_match *linked,
                                     const rl_fast_inputs *in,
                                     const rl_fast_geometry *geometry, rl_fast_words record)
{
    const rl_fast_unit_match *m = unit->match;
    rl_fast_wave wave;
    const char *why = rl_fast_unit_preflight(m, linked, in, &wave);
    if (why)
        return why;
    const rl_fast_unit_group *g = &m->snapshot.group;
    if (geometry->vertices != g->declared[0] || geometry->vertices != g->reserved[0] ||
        geometry->triangles != g->declared[1] || geometry->triangles != g->reserved[1])
        return "FAST unit draw counts";
    if (record.count != (linked ? RL_FAST_UNIT_LINKED_WORDS : 901) || !record.data ||
        memcmp(record.data + 512, g->indices, sizeof g->indices))
        return "FAST unit draw order";
    return NULL;
}
