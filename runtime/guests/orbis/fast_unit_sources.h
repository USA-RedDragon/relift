/** @file fast_unit_sources.h
 * @brief Detached input provenance, never a launch record. */
#ifndef RL_ORBIS_FAST_UNIT_SOURCES_H
#define RL_ORBIS_FAST_UNIT_SOURCES_H

#include "fast_unit_event.h"

/** @brief USER names an ordered SPI_SHADER_USER_DATA_GS slot, not a physical
 * SGPR. SPECIAL covers other flags and system inputs, including EXEC halves.
 * One item per demanded word and lane, lane zero for scalars. No truncation. */
enum { RL_UNIT_USER = 1, RL_UNIT_SGPR, RL_UNIT_VGPR, RL_UNIT_EXECZ, RL_UNIT_SPECIAL };
enum { RL_UNIT_DEMAND_LIMIT = 64 };

typedef struct {
    uint32_t kind, reg, lane;
} rl_fast_unit_demand;

typedef struct {
    uint32_t user_count, count;
    rl_fast_unit_demand item[RL_UNIT_DEMAND_LIMIT];
} rl_fast_unit_demands;

/** @brief UNKNOWN has no value. RDNA2 is conditional, not PS5 evidence. */
typedef enum { RL_UNIT_UNKNOWN, RL_UNIT_WRITTEN, RL_UNIT_RDNA2 } rl_fast_unit_origin;

typedef struct {
    rl_fast_unit_origin origin;
    uint32_t value;
    const char *stop;
} rl_fast_unit_source;

typedef struct {
    const char *stop;
    uint32_t user_count, count;
    rl_fast_unit_word user[32];
    rl_fast_unit_source item[RL_UNIT_DEMAND_LIMIT];
} rl_fast_unit_sources;

/** @brief AMD RDNA 2 ISA 70648 §3.12.1 Table 6: combined ES+GS gets a
 * nonzero placeholder EXEC. Only its full-width zero test follows. Neither
 * the physical user mapping nor the incoming vertex lanes follow from PM4. */
static inline const char *rl_fast_unit_source_of(const rl_fast_unit_event *e, rl_fast_unit_demand d,
                                                 rl_fast_unit_source *out)
{
    *out = (rl_fast_unit_source){ 0 };
    if (d.kind != RL_UNIT_VGPR && d.lane)
        return "unit input scalar lane";
    switch (d.kind) {
    case RL_UNIT_USER:
        if (d.reg >= 32 || d.reg >= e->user_count)
            return "unit input user range";
        if (!e->user[d.reg].written)
            return "unit input user unwritten";
        out->origin = RL_UNIT_WRITTEN;
        out->value = e->user[d.reg].value;
        return NULL;
    case RL_UNIT_SGPR:
        return d.reg > 105 ? "unit input SGPR range" : "unit input SGPR unknown";
    case RL_UNIT_VGPR:
        if (d.lane >= 64)
            return "unit input lane range";
        return d.reg > 255 ? "unit input VGPR range" : "unit input VGPR unknown";
    case RL_UNIT_EXECZ:
        if (d.reg)
            return "unit input flag range";
        if (!e->stages.written || e->stages.value != 0x82030)
            return "unit input merged stages";
        out->origin = RL_UNIT_RDNA2;
        out->value = 0;
        return NULL;
    case RL_UNIT_SPECIAL:
        return "unit input special unknown";
    default:
        return "unit input kind";
    }
}

/** @brief Consume a successful prepared event and complete program demand list.
 * Malformed counts refuse the list. Otherwise preserve slot and demand order,
 * reporting all unknowns and the first refusal even when later items resolve.
 * No match, delivery, allocation, address or execution authority. */
static inline rl_fast_unit_sources rl_orbis_fast_unit_sources(rl_fast_unit_event e, rl_fast_unit_demands d)
{
    rl_fast_unit_sources r = { 0 };
    uint32_t users = ((e.rsrc2.value >> 1) & 31) | ((e.rsrc2.value >> 22) & 32);
    if (d.count > RL_UNIT_DEMAND_LIMIT)
        r.stop = "unit input demand count";
    else if (!e.rsrc2.written)
        r.stop = "unit input RSRC2 unwritten";
    else if (users > 32 || users != e.user_count || users != d.user_count)
        r.stop = "unit input user count";
    if (r.stop)
        return r;
    r.user_count = users;
    for (unsigned i = 0; i < users; ++i)
        r.user[i] = e.user[i];
    r.count = d.count;
    for (unsigned i = 0; i < d.count; ++i) {
        r.item[i].stop = rl_fast_unit_source_of(&e, d.item[i], &r.item[i]);
        if (!r.stop)
            r.stop = r.item[i].stop;
    }
    return r;
}

#endif
