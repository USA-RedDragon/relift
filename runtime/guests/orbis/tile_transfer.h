/** @file tile_transfer.h
 * @brief Ordered transfer between guest memory and a private linear surface.
 */
#ifndef RELIFT_ORBIS_TILE_TRANSFER_H
#define RELIFT_ORBIS_TILE_TRANSFER_H

#include "pm4.h"
#include "pm4_shadow.h"
#include "surface_gfx10.h"
#include "work_pool.h"

typedef struct rl_orbis_tile_workers {
    rl_work_pool *pool;
    uint8_t *scratch;
    bool initialized;
} rl_orbis_tile_workers;

/** @brief Differences between the two private linear images, one bit per 128x128 tile. */
typedef struct rl_orbis_tile_changes {
    uint64_t rows[64];
    bool valid, dense, record;
} rl_orbis_tile_changes;

/** @brief Refresh a complete 32-bit R_X image. A valid incoming mask describes
 * the same two buffers in reverse order, without intervening edits. A dense
 * copy returns true with an invalid mask for normal output comparison. */
bool rl_orbis_snapshot_tiles(rl_work_pool *pool, const rl_orbis_attachment *a, const uint8_t *before,
                             uint8_t *after, const uint8_t *mapped, rl_orbis_tile_changes *changes);

/** @brief Finish a tile-aligned 32-bit R_X overlay, at most 64 by 64 tiles.
 * Outside the overlay the swapped pair must either have a valid difference
 * mask or have already been repaired. Bounds are exclusive at right and bottom. */
void rl_orbis_finish_clip(rl_work_pool *pool, unsigned width, unsigned height, const uint8_t *before,
                          uint8_t *after, rl_orbis_tile_changes *changes, unsigned left, unsigned top,
                          unsigned right, unsigned bottom);

typedef struct rl_orbis_tile_io {
    /** @brief Optional private witness paired with these exact saved tiles.
     * Only for isolated, ordered AGC transfers. Discard on any failure. */
    uint64_t *version;
    bool skipped;
    bool (*read)(uint64_t, void *, size_t);
    const char *(*publish)(uint64_t, const uint8_t *, const uint8_t *, size_t, bool);
    rl_orbis_tile_workers *workers;
    uint8_t *saved;
    bool locked, reuse;
    rl_shadow_kind kind;
    rl_orbis_tile_changes *changes;
} rl_orbis_tile_io;

void rl_orbis_tile_workers_free(rl_orbis_tile_workers *workers);
/** @brief With both linear pointers null, only compare the saved tiles and report equality in reuse. */
bool rl_orbis_transfer_tiles(rl_orbis_tile_io *io, const rl_orbis_attachment *a, const rl_orbis_gfx10_layout *layout,
                             uint8_t *before, const uint8_t *after, uint8_t *scratch);

#endif
