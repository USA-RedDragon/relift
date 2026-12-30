#ifndef RELIFT_ORBIS_FRAGMENT_PROJECTION_H
#define RELIFT_ORBIS_FRAGMENT_PROJECTION_H

#include "orbis_int.h"
#include "pm4.h"

enum { RL_FRAG_LIMIT = 8192 };

typedef enum {
    RL_FRAG_OK, RL_FRAG_BAD_RANGE, RL_FRAG_BAD_LAYOUT, RL_FRAG_INCOMPLETE, RL_FRAG_VA_OVERLAP,
    RL_FRAG_BACKING_ALIAS, RL_FRAG_UNKNOWN_ID, RL_FRAG_UNKNOWN_RIGHTS, RL_FRAG_CPU_VISIBLE_ALIAS,
    RL_FRAG_OBSERVER, RL_FRAG_SHARED_EDGE, RL_FRAG_FALLIBLE_READ, RL_FRAG_CAPACITY, RL_FRAG_NO_MEMORY
} rl_fragment_result;

typedef struct {
    uint64_t addr, size;
} rl_fragment_span;

/** @brief One disjoint VA region from the same locked snapshot. Split at any change of facts.
 * Supply positive evidence of direct ownership, host-page isolation and exclusion
 * of registered VM observers. External tool and pending writer lifetimes need
 * separate proof before using any projection to omit a read.
 * delta_view_size is the existing infallible memcpy extent from allocation offset zero, or zero.
 */
typedef struct {
    rl_orbis_direct_run mapping;
    uint64_t allocation_size, delta_view_size;
    bool direct, isolated, unobserved;
} rl_fragment_region;

/** @brief Immutable after successful construction. Do not move: inverse points into storage.
 * Plane 0 covers padded color and plane 1 covers DCC, including all external aliases in VA order.
 * Heap allocate. Readers must drain before rebuild or destruction. No content or access grant.
 */
typedef struct {
    const rl_orbis_direct_run *inverse[2];
    size_t count[2];
    uint64_t epoch;
    rl_fragment_span plane[2];
    rl_orbis_direct_run storage[2][RL_FRAG_LIMIT];
} rl_fragment_projection;

typedef struct {
    rl_orbis_color key;
    rl_fragment_projection value;
} rl_fragment_cache;

rl_fragment_result rl_fragment_surface(const rl_orbis_color *c, rl_fragment_span plane[2]);
rl_fragment_result rl_fragment_project(rl_fragment_projection *out, const rl_fragment_span plane[2],
                                       const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete);
bool rl_fragment_identical(const rl_fragment_projection *a, const rl_fragment_projection *b);

/** @brief Cache only complete walks of both planes and all aliases. Caller owns the VM lock,
 * a zero-initialized cache and a nonwrapping epoch covering every input fact. Zero means invalid.
 * A hit proves only mapping identity, never image freshness or permission to omit a read.
 */
rl_fragment_result rl_fragment_rebuild(rl_fragment_cache *cache, const rl_orbis_color *c,
                                       const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete);
const rl_fragment_projection *rl_fragment_lookup(const rl_fragment_cache *cache, const rl_orbis_color *c, uint64_t epoch);

/** @brief VM-local only. With a current generation this proves the same mapping and no
 * intervening write or mapping change through relift. It does not prove absence of
 * observers, freshness of a GPU image, or permission to skip a read. The locked caller
 * must exclude hooks, linked code and guarded mappings before rebuilding.
 */
typedef struct {
    rl_orbis_color key;
    rl_fragment_projection value;
} rl_fragment_vm_cache;

rl_fragment_result rl_fragment_rebuild_vm(rl_fragment_vm_cache *cache, const rl_orbis_color *c,
                                          const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete);
const rl_fragment_projection *rl_fragment_lookup_vm(const rl_fragment_vm_cache *cache, const rl_orbis_color *c,
                                                     uint64_t epoch);

#endif
