#ifndef RELIFT_ORBIS_SHADOW_H
#define RELIFT_ORBIS_SHADOW_H

#include "pm4.h"
#include <stdatomic.h>

typedef enum rl_shadow_kind {
    SH_UNKNOWN, SH_COMMAND, SH_REGISTER, SH_INDIRECT, SH_SHADER, SH_DESCRIPTOR,
    SH_CONSTANT, SH_VERTEX, SH_INDEX, SH_TEXTURE, SH_TARGET, SH_DEPTH,
    SH_STENCIL, SH_METADATA, SH_STORE, SH_DMA, SH_COMPUTE, SH_LABEL,
    SH_WRITE, SH_EVENT, SH_RELEASE, SH_ACQUIRE, SH_SYNC, SH_WAIT,
    SH_REWIND, SH_FLIP, SH_VIDEO, SH_HOOK, SH_FAILURE, SH_END,
    SH_ACB, SH_QUEUE, SH_MAP, SH_ATTACH, SH_AMM, SH_RESET,
    SH_FREE, SH_VIEW, SH_CHAIN, SH_RANGE, SH_NOT_DIRECT, SH_AMM_OWNED,
    SH_NO_ID, SH_INCONSISTENT, SH_CAPACITY, SH_NO_MEMORY, SH_BUSY, SH_CPU,
    SH_RIGHTS, SH_ALIAS, SH_FRAGMENTED, SH_OBSERVER, SH_BACKSTOP, SH_OPEN, SH_SCANOUT,
    SH_COUNT
} rl_shadow_kind;

typedef struct rl_shadow_stats {
    uint64_t producers, singles, chains, reads[SH_COUNT], writes[SH_COUNT], first[SH_COUNT], events[SH_COUNT];
    rl_shadow_kind last;
} rl_shadow_stats;

extern atomic_bool rl_shadow_enabled;
void rl_shadow_enable(bool report);
void rl_shadow_start(void);
void rl_shadow_report(void);
rl_shadow_stats rl_shadow_get(void);
void rl_shadow_record(rl_shadow_kind kind, uint64_t addr, uint64_t bytes, bool write, bool boundary);
void rl_shadow_produce(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors);
void rl_shadow_load(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors);
void rl_shadow_snapshot(const rl_orbis_pm4 *p, const rl_orbis_color *c, uint64_t bytes);
void rl_shadow_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors, uint64_t lifetime, uint64_t offset);
void rl_shadow_admit(const rl_orbis_pm4 *p, const rl_orbis_color *c, uint64_t bytes, rl_shadow_kind reason,
                     uint64_t lifetime, uint64_t offset);

static inline bool rl_shadow_on(void)
{
    return atomic_load_explicit(&rl_shadow_enabled, memory_order_relaxed);
}

static inline void rl_shadow_access(rl_shadow_kind kind, uint64_t addr, uint64_t bytes, bool write)
{
    if (rl_shadow_on())
        rl_shadow_record(kind, addr, bytes, write, false);
}

static inline void rl_shadow_stop(rl_shadow_kind kind)
{
    if (rl_shadow_on())
        rl_shadow_record(kind, 0, 0, false, true);
}

static inline bool rl_shadow_read(const rl_orbis_pm4 *p, rl_shadow_kind kind, uint64_t addr, void *dst, size_t n)
{
    rl_shadow_access(kind, addr, n, false);
    return p->read(addr, dst, n);
}

static inline bool rl_shadow_write(const rl_orbis_pm4 *p, rl_shadow_kind kind, uint64_t addr, const void *src, size_t n)
{
    rl_shadow_access(kind, addr, n, true);
    return p->write(addr, src, n);
}

#endif
