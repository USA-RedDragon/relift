#ifndef RELIFT_ORBIS_COMPUTE_RECIPE_H
#define RELIFT_ORBIS_COMPUTE_RECIPE_H

#include "compute.h"

/** @brief Evaluate a bounded AOT recipe; leave out untouched on failure. */
bool rl_orbis_recipe_eval(const rl_orbis_compute *k, const rl_orbis_pm4 *p, uint32_t out[4]);

#endif
