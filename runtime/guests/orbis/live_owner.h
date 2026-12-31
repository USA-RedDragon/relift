/** @file live_owner.h
 * @brief Isolated queue witnesses. No VM, holder, restart or publication authority. */
#ifndef RL_ORBIS_LIVE_OWNER_H
#define RL_ORBIS_LIVE_OWNER_H

#include "pm4.h"
#include <stdatomic.h>

typedef enum rl_live_result {
    RL_LIVE_OK, RL_LIVE_OUTSIDE, RL_LIVE_NESTED, RL_LIVE_COMPUTE, RL_LIVE_FOREIGN,
    RL_LIVE_BUSY, RL_LIVE_STALE, RL_LIVE_CANCELLED, RL_LIVE_LOST, RL_LIVE_ACB,
    RL_LIVE_DCB, RL_LIVE_CHANGED, RL_LIVE_EXHAUSTED
} rl_live_result;

typedef struct rl_live_token {
    uint64_t generation, ticket, serial;
} rl_live_token;

rl_live_result rl_ps_live_entry(void);
/** @brief The cancellation flag must remain live and sticky until end or walk exit. */
rl_live_result rl_ps_live_begin(const rl_orbis_pm4 *p, const atomic_bool *cancel, rl_live_token *out);
/** @brief Consume only the matching draw. Success is a point observation, not a lease. */
rl_live_result rl_ps_live_end(const rl_orbis_pm4 *p, rl_live_token token);

#endif
