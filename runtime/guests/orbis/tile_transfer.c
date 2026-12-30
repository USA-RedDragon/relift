/** @file tile_transfer.c
 * @brief Only independent rectangles of host storage cross the worker boundary.
 */
#include "tile_transfer.h"
#include "orbis_int.h"
#include "unchanged.h"
#include <stdlib.h>
#include <string.h>

enum { TILE_BYTES = 65536, BATCH = 32 };

typedef struct tile_task {
    uint64_t address;
    uint8_t *tile, *saved;
    size_t index;
    uint32_t width, height;
    uint16_t origin;
    bool changed;
} tile_task;

typedef struct tile_batch {
    const rl_orbis_gfx10_layout *layout;
    uint8_t *before;
    const uint8_t *after;
    size_t stride;
    uint32_t mode, bytes;
    bool compare;
    tile_task tasks[BATCH];
} tile_batch;

static void convert(void *context, unsigned index)
{
    tile_batch *b = context;
    tile_task *t = &b->tasks[index];
    const rl_orbis_gfx10_layout *layout = b->layout;
    if (!b->before) {
        t->changed = memcmp(t->saved, t->tile, TILE_BYTES) != 0;
        return;
    }
    uint8_t *before = b->before + t->index;
    uint32_t w = t->width, h = t->height;
    if (!b->after) {
        if (t->saved) {
            if (b->compare && !memcmp(t->saved, t->tile, TILE_BYTES))
                return;
            memcpy(t->saved, t->tile, TILE_BYTES);
        }
        t->changed = true;
        rl_orbis_gfx10_detile_64kb(layout, before, b->stride, t->tile, w, h, b->mode, b->bytes, t->origin);
        return;
    }
    const uint8_t *after = b->after + t->index;
    for (uint32_t row = 0; row < h; row++) {
        size_t offset = row * b->stride;
        if (memcmp(before + offset, after + offset, w * b->bytes)) {
            t->changed = true;
            break;
        }
    }
    if (!t->changed)
        return;
    uint8_t *next = t->tile + TILE_BYTES;
    if (w != layout->width || h != layout->height) {
        if (t->saved)
            memcpy(next, t->saved, TILE_BYTES);
        else
            memset(t->tile, 0, 2 * TILE_BYTES);
    }
    if (!t->saved)
        rl_orbis_gfx10_tile_64kb(layout, t->tile, before, b->stride, w, h, b->mode, b->bytes, t->origin);
    rl_orbis_gfx10_tile_64kb(layout, next, after, b->stride, w, h, b->mode, b->bytes, t->origin);
}

void rl_orbis_tile_workers_free(rl_orbis_tile_workers *workers)
{
    rl_work_pool_free(workers->pool);
    free(workers->scratch);
    *workers = (rl_orbis_tile_workers){ 0 };
}

static rl_work_pool *prepare_workers(rl_orbis_tile_workers *workers, uint64_t count)
{
    if (!workers || count < BATCH)
        return NULL;
    if (!workers->initialized) {
        workers->initialized = true;
        workers->pool = rl_work_pool_create();
        if (workers->pool) {
            workers->scratch = malloc(BATCH * 2 * TILE_BYTES);
            if (!workers->scratch) {
                rl_work_pool_free(workers->pool);
                workers->pool = NULL;
            }
        }
    }
    return workers->pool;
}

bool rl_orbis_transfer_tiles(rl_orbis_tile_io *io, const rl_orbis_attachment *a, const rl_orbis_gfx10_layout *layout,
                             uint8_t *before, const uint8_t *after, uint8_t *scratch)
{
    if (!before && (after || !io->saved || !io->reuse))
        return false;
    uint64_t columns = ((uint64_t)a->width + layout->width - 1) / layout->width;
    uint64_t count = columns * (((uint64_t)a->height + layout->height - 1) / layout->height);
    io->skipped = false;
    if (io->version) {
        if (!io->saved || !before || io->locked || io->kind != SH_TARGET || io->read != rl_orbis_agc_read ||
            io->publish != rl_orbis_draw_publish || a->mode != RL_ORBIS_64KB_R_X || a->bytes_per_pixel != 4 ||
            !count || count > SIZE_MAX / TILE_BYTES || columns * layout->width != layout->pitch) {
            *io->version = 0;
        } else if (!after) {
            size_t bytes = (size_t)count * TILE_BYTES;
            if (io->reuse && *io->version && rl_orbis_unchanged(a->address, bytes, *io->version)) {
                io->skipped = true;
                return true;
            }
            *io->version = rl_orbis_before_copy(a->address, bytes);
        }
    }
    rl_work_pool *pool = prepare_workers(io->workers, count);
    unsigned capacity = pool ? BATCH : 1;
    if (pool)
        scratch = io->workers->scratch;
    tile_batch b = { .layout = layout, .before = before, .after = after, .compare = io->reuse,
                     .mode = a->mode, .bytes = a->bytes_per_pixel, .stride = (size_t)a->width * a->bytes_per_pixel };
    for (uint64_t first = 0; first < count;) {
        unsigned n = 0;
        bool failed = false;
        for (; n < capacity && first + n < count; n++) {
            uint64_t id = first + n, offset;
            uint32_t left = (id % columns) * layout->width, top = (id / columns) * layout->height;
            if (!rl_orbis_gfx10_address(layout, left, top, &offset) ||
                a->address > UINT64_MAX - (offset | UINT64_C(65535))) {
                failed = true;
                break;
            }
            tile_task *t = &b.tasks[n];
            *t = (tile_task){ .address = a->address + (offset & ~UINT64_C(65535)), .origin = (uint16_t)offset,
                .tile = scratch + n * (after ? 2 : 1) * TILE_BYTES, .saved = io->saved ? io->saved + id * TILE_BYTES : NULL,
                .index = top * b.stride + left * b.bytes,
                .width = a->width - left < layout->width ? a->width - left : layout->width,
                .height = a->height - top < layout->height ? a->height - top : layout->height };
            if (!after)
                rl_shadow_access(io->kind, t->address, TILE_BYTES, false);
            if (!after && !io->read(t->address, t->tile, TILE_BYTES)) {
                failed = true;
                break;
            }
        }
        rl_work_pool_run(pool, n, convert, &b);
        for (unsigned i = 0; i < n; i++) {
            tile_task *t = &b.tasks[i];
            if (!t->changed)
                continue;
            if (!after) {
                io->reuse = false;
                if (!before)
                    return true;
                continue;
            }
            uint8_t *next = t->tile + TILE_BYTES;
            rl_shadow_access(io->kind, t->address, TILE_BYTES, true);
            const uint8_t *old = t->saved ? t->saved : t->tile;
            const char *reason = io->version && *io->version ?
                rl_orbis_version_publish(io->version, t->address, old, next, TILE_BYTES) :
                io->publish(t->address, old, next, TILE_BYTES, io->locked);
            if (reason)
                return false;
            if (t->saved)
                memcpy(t->saved, next, TILE_BYTES);
        }
        if (failed)
            return false;
        first += n;
    }
    return true;
}
