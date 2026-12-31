/** @file ps_spans_dcc.h
 * @brief Draw-side CPU resolve for private copies of one validated R_X RGBA8
 * surface: width * height tight pixels and gfx10_dcc_bytes metadata. */
#ifndef RELIFT_ORBIS_PS_SPANS_DCC_H
#define RELIFT_ORBIS_PS_SPANS_DCC_H

#include "pm4.h"

const char *rl_ps_resolve_dcc(const rl_orbis_attachment *image, uint8_t *pixels, uint8_t *keys);

#endif
