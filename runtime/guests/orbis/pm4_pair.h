#ifndef RELIFT_ORBIS_PM4_PAIR_H
#define RELIFT_ORBIS_PM4_PAIR_H

#include "pm4_shadow.h"
#include "orbis_int.h"

#define PAIR_ADDRESS (UINT64_C(1) << 0)
#define PAIR_EXTENT (UINT64_C(1) << 1)
#define PAIR_PITCH (UINT64_C(1) << 2)
#define PAIR_ROWS (UINT64_C(1) << 3)
#define PAIR_MODE (UINT64_C(1) << 4)
#define PAIR_XOR (UINT64_C(1) << 5)
#define PAIR_FORMAT (UINT64_C(1) << 6)
#define PAIR_SRGB (UINT64_C(1) << 7)
#define PAIR_ORDER (UINT64_C(1) << 8)
#define PAIR_LAYER (UINT64_C(1) << 9)
#define PAIR_METADATA (UINT64_C(1) << 10)
#define PAIR_DEPTH (UINT64_C(1) << 11)
#define PAIR_OWNER (UINT64_C(1) << 12)
#define PAIR_COLORS (UINT64_C(1) << 13)
#define PAIR_LAYOUT (UINT64_C(1) << 14)
#define PAIR_BEFORE (UINT64_C(1) << 15)
#define PAIR_AFTER (UINT64_C(1) << 16)
#define PAIR_CHANGED (UINT64_C(1) << 17)
#define PAIR_GAP_KEYS (UINT64_C(1) << 18)
#define PAIR_PARTIAL (UINT64_C(1) << 19)
#define PAIR_CPU (UINT64_C(1) << 20)
#define PAIR_RIGHTS (UINT64_C(1) << 21)
#define PAIR_EXEC (UINT64_C(1) << 22)
#define PAIR_WATCH (UINT64_C(1) << 23)
#define PAIR_BUSY (UINT64_C(1) << 24)
#define PAIR_PLANES (UINT64_C(1) << 25)
#define PAIR_TOPOLOGY (UINT64_C(1) << 26)
#define PAIR_IDENTITY (UINT64_C(1) << 27)
#define PAIR_BOUNDARY (UINT64_C(1) << 28)
#define PAIR_OVERLAP (UINT64_C(1) << 29)
#define PAIR_UNKNOWN (UINT64_C(1) << 30)
#define PAIR_FRAGMENTED (UINT64_C(1) << 31)
#define PAIR_SERIAL (UINT64_C(1) << 32)
#define PAIR_MASK (UINT64_C(1) << 33)
#define PAIR_SCISSOR (UINT64_C(1) << 34)

typedef struct rl_pair_plane {
    unsigned runs, duplicates, partial, cpu, rights, executable, watched;
    rl_orbis_direct_result status;
} rl_pair_plane;

typedef struct rl_pair_keys {
    uint32_t active, unused, unused_other, origin, constant, other, after_other, changed;
} rl_pair_keys;

typedef struct rl_pair_result {
    uint64_t fail, producer, consumer;
    rl_pair_plane payload, meta, next_payload, next_meta;
    rl_pair_keys first, second;
    uint32_t block[SH_COUNT], hit[SH_COUNT], unknown[SH_COUNT], disjoint[SH_COUNT];
    unsigned mask, gap_changed;
    bool full, blend, joint;
} rl_pair_result;

enum { PAIR_LIMIT = 1024 };
typedef struct rl_pair_maps {
    rl_orbis_direct_run runs[2][PAIR_LIMIT];
    rl_pair_plane plane[2];
    uint64_t fail;
} rl_pair_maps;

typedef struct rl_pair_job rl_pair_job;
extern atomic_bool rl_pair_enabled;
static inline bool rl_pair_on(void)
{
    return atomic_load_explicit(&rl_pair_enabled, memory_order_relaxed);
}
void rl_pair_enable(bool report);
void rl_pair_report(void);
rl_pair_result rl_pair_last(void);
void rl_pair_event(rl_shadow_kind kind, uint64_t addr, uint64_t bytes, bool write, bool boundary);
bool rl_pair_read_keys(const rl_orbis_pm4 *p, uint64_t addr, uint8_t *dst);
rl_pair_job *rl_pair_load(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors, const uint8_t *keys);
void rl_pair_finish(rl_pair_job *job, const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, unsigned colors, const uint8_t *keys);
void rl_pair_vm(rl_pair_job *job, const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, bool finish);
void rl_pair_snapshot(rl_pair_job *job, const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, bool finish, const rl_pair_maps *maps);
const char *rl_shadow_name(rl_shadow_kind kind);

#endif
