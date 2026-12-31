/** @file compute_image_publish.h
 * @brief Isolated publication of an independent R32ui dispatch. */
#ifndef RELIFT_ORBIS_COMPUTE_IMAGE_PUBLISH_H
#define RELIFT_ORBIS_COMPUTE_IMAGE_PUBLISH_H

#include "compute_image_run.h"
#include "ps_refill.h"

/** @brief From lower_for_publication, not inferred from the workgroup size. */
typedef enum { RL_CI_UNPROVED, RL_CI_LOCAL_XY, RL_CI_GROUP_XY } rl_ci_position;

/** @brief Requires one immutable trusted module, matching position proof,
 * launch and complete witness with private snapshots as for rl_ci_run.
 * The isolated owner must exclude other submissions and keep the target
 * backing warm. The sticky cancellation predicate must be safe under the
 * VM lock. NULL commits all changed bytes, any error commits none. */
const char *rl_ci_run_publish(const rl_ci_request *r, rl_ps_ownership mode, rl_ci_position position);

#endif
