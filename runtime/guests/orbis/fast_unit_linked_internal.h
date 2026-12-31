/** @file fast_unit_linked_internal.h
 * @brief Exact v2 flat PARAM0 shape, not a general catalog extension. */
#ifndef RL_ORBIS_FAST_UNIT_LINKED_INTERNAL_H
#define RL_ORBIS_FAST_UNIT_LINKED_INTERNAL_H

#include "fast_unit_linked.h"
#include <string.h>

/** @brief Neither a linked seal nor a linked publication can authorize a store. */
static inline bool rl_fast_unit_mixed(const rl_fast_unit_pin *pin, const rl_fast_unit_pin *offer, bool linked)
{
    bool store = pin->adapter == RL_FAST_UNIT_STORE || offer->adapter == RL_FAST_UNIT_STORE;
    return store && (linked || pin->candidate.publication_abi == 2 || offer->candidate.publication_abi == 2 ||
                     pin->candidate.link_key[0] || offer->candidate.link_key[0]);
}

static inline const char *rl_fast_unit_control(uint32_t control, bool last)
{
    if (last)
        return "FAST unit provoking vertex";
    if (control & 0x320)
        return "FAST unit default input";
    if (control & 31)
        return "FAST unit input slot";
    if (!(control & 0x400))
        return "FAST unit smooth input";
    return control == 0x400 ? NULL : "FAST unit input control";
}

static inline const char *rl_fast_unit_link_check(const rl_fast_unit_link *link, const rl_fast_unit_pin *pin)
{
    if (!link || link->version != RL_FAST_UNIT_LINKED_V1 || !pin || pin != link->geometry || !link->pixel ||
        !link->pixel->pixel)
        return "FAST unit linked profile";
    const rl_fast_candidate *c = &pin->candidate;
    uint32_t mask = link->key[3];
    const uint32_t key[] = { 2, 0, 1, mask, 0, 1, 1, mask, 0 }, zero[4] = { 0 };
    if ((mask != 1 && mask != 15) || link->key[7] != mask || c->link_key[3] != mask || c->link_key[7] != mask)
        return "FAST unit channel mask";
    if (memcmp(link->key, key, sizeof key) || memcmp(c->link_key, key, sizeof key) ||
        memcmp(c->link_extension, zero, sizeof zero) || c->publication_abi != 2 ||
        c->publication_words != RL_FAST_UNIT_LINKED_WORDS || c->out_config || c->row_count != (mask == 1 ? 6u : 9u))
        return "FAST unit link key";
    return rl_fast_unit_control(link->control, link->provoking_last != 0);
}

#endif
