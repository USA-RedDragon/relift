/** @file tile_transfer.c
 * @brief Only independent rectangles of host storage cross the worker boundary.
 */
#include "tile_transfer.h"
#include "orbis_int.h"
#include "unchanged.h"
#include "bulk_copy.h"
#include <stdlib.h>
#include <string.h>

enum { TILE_BYTES = 65536, BATCH = 32 };

typedef struct snapshot_batch {
    const uint8_t *before, *mapped;
    uint8_t *after;
    rl_orbis_tile_changes *changes;
    uint32_t width, height;
    uint64_t first;
} snapshot_batch;

/** @brief Each worker owns whole tile rows. Unchanged prefixes need no store
 * when the prior snapshot also found this tile equal. Compare only private
 * bytes so that even the first differing row reads staging just once. */
static void snapshot_band(void *context, unsigned band)
{
    snapshot_batch *b = context;
    uint64_t stale = b->changes->valid ? b->changes->rows[band] : UINT64_MAX;
    uint64_t changed = band ? 0 : b->first;
    size_t stride = b->width * 4;
    unsigned end = (band + 1) * 128 < b->height ? (band + 1) * 128 : b->height;
    for (unsigned y = band ? band * 128 : 1; y < end; y++) {
        size_t row = y * stride;
        if (changed == UINT64_MAX >> (63 - (b->width - 1) / 128)) {
            rl_bulk_copy(b->after + row, b->mapped + row, (end - y) * stride);
            break;
        }
        for (unsigned x = 0; x < b->width; x += 128) {
            uint64_t bit = UINT64_C(1) << (x / 128);
            size_t offset = row + 4 * x;
            size_t n = b->width - x < 128 ? (b->width - x) * 4 : 512;
            if (changed & bit) {
                memcpy(b->after + offset, b->mapped + offset, n);
                continue;
            }
            uint8_t bytes[512];
            memcpy(bytes, b->mapped + offset, n);
            if (memcmp(bytes, b->before + offset, n))
                changed |= bit;
            if ((stale | changed) & bit)
                memcpy(b->after + offset, bytes, n);
        }
    }
    b->changes->rows[band] = changed;
}

bool rl_orbis_snapshot_tiles(rl_work_pool *pool, const rl_orbis_attachment *a, const uint8_t *before,
                             uint8_t *after, const uint8_t *mapped, rl_orbis_tile_changes *changes)
{
    if (a->mode != RL_ORBIS_64KB_R_X || a->bytes_per_pixel != 4 ||
        !a->width || !a->height || a->width > 8192 || a->height > 8192)
        return false;
    /** @brief A changed segment in every column predicts a dense draw. This
     * selects a copy strategy only: ordinary output comparison still checks
     * every tile. Neither path reads the first staging row again. */
    size_t stride = a->width * 4;
    memcpy(after, mapped, stride);
    uint64_t first = 0;
    for (size_t x = 0; x < stride; x += 512)
        if (memcmp(after + x, before + x, stride - x < 512 ? stride - x : 512))
            first |= UINT64_C(1) << (x / 512);
    /** @brief A dense copy leaves the other buffer stale. Require two sparse
     * first rows in succession before paying to refresh it on the workers. */
    bool previous_dense = changes->dense;
    changes->dense = first == UINT64_MAX >> (63 - (a->width - 1) / 128);
    changes->record = previous_dense && !changes->dense;
    if (previous_dense || changes->dense) {
        changes->valid = false;
        rl_bulk_copy(after + stride, mapped + stride, (a->height - 1) * stride);
        return true;
    }
    snapshot_batch b = { before, mapped, after, changes, a->width, a->height, first };
    rl_work_pool_run(pool, (a->height + 127) / 128, snapshot_band, &b);
    changes->valid = true;
    return true;
}

typedef struct clip_batch {
    const uint8_t *before;
    uint8_t *after;
    rl_orbis_tile_changes *changes;
    unsigned width, height, left, top, right, bottom;
} clip_batch;

/** @brief The overlay replaced complete visible tiles. Elsewhere a set bit
 * still refers to the swapped images, so restore that tile before clearing it. */
static void finish_band(void *context, unsigned band)
{
    clip_batch *b = context;
    unsigned y = band * 128, end = y + 128 < b->height ? y + 128 : b->height;
    uint64_t stale = b->changes->valid ? b->changes->rows[band] : 0;
    uint64_t changed = 0;
    size_t stride = b->width * 4;
    for (unsigned x = 0; x < b->width; x += 128) {
        uint64_t bit = UINT64_C(1) << (x / 128);
        size_t offset = y * stride + x * 4;
        size_t n = b->width - x < 128 ? (b->width - x) * 4 : 512;
        if (y >= b->top && y < b->bottom && x >= b->left && x < b->right) {
            for (unsigned row = y; row < end; row++, offset += stride) {
                if (memcmp(b->before + offset, b->after + offset, n)) {
                    changed |= bit;
                    break;
                }
            }
        } else if (stale & bit) {
            for (unsigned row = y; row < end; row++, offset += stride)
                memcpy(b->after + offset, b->before + offset, n);
        }
    }
    b->changes->rows[band] = changed;
}

void rl_orbis_finish_clip(rl_work_pool *pool, unsigned width, unsigned height, const uint8_t *before,
                          uint8_t *after, rl_orbis_tile_changes *changes, unsigned left, unsigned top,
                          unsigned right, unsigned bottom)
{
    clip_batch b = { before, after, changes, width, height, left, top, right, bottom };
    rl_work_pool_run(pool, (height + 127) / 128, finish_band, &b);
    changes->valid = true;
}

typedef struct tile_task {
    uint64_t address;
    uint8_t *tile, *saved;
    size_t index;
    uint32_t width, height;
    uint16_t origin;
    bool changed, equal;
} tile_task;

typedef struct tile_batch {
    const rl_orbis_gfx10_layout *layout;
    uint8_t *before;
    const uint8_t *after;
    size_t stride;
    uint32_t mode, bytes;
    bool compare, classified;
    tile_task tasks[BATCH];
} tile_batch;

static void convert(void *context, unsigned index)
{
    tile_batch *b = context;
    tile_task *t = &b->tasks[index];
    const rl_orbis_gfx10_layout *layout = b->layout;
    if (t->equal)
        return;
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
    for (uint32_t row = 0; !b->classified && row < h; row++) {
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
    bool eligible = after && io->changes && layout->width == 128 && layout->height == 128 &&
                    columns <= 64 && a->height <= 8192;
    b.classified = eligible && io->changes->valid;
    /** @brief The first sparse draw after a dense one uses ordinary comparison.
     * Save its exact results for the next swap, never a failed prefix. */
    bool record = eligible && !b.classified && io->changes->record;
    if (record)
        memset(io->changes->rows, 0, sizeof io->changes->rows);
    for (uint64_t first = 0; first < count;) {
        unsigned n = 0;
        bool failed = false, convert_batch = !b.classified;
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
        if (!after && before && io->saved && io->reuse && !io->version && io->kind == SH_TARGET &&
            io->read == rl_orbis_agc_read && !io->locked)
            convert_batch = false;
#endif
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
            if (b.classified) {
                t->changed = (io->changes->rows[id / columns] >> (id % columns)) & 1;
                convert_batch |= t->changed;
            }
            if (!after)
                rl_shadow_access(io->kind, t->address, TILE_BYTES, false);
#if defined(__x86_64__) && defined(__linux__) && !defined(__ANDROID__)
            if (!after && !convert_batch) {
                if (!rl_orbis_agc_read_tile(t->address, t->tile, t->saved, &t->equal)) {
                    failed = true;
                    break;
                }
                convert_batch = !t->equal;
                continue;
            }
#endif
            if (!after && !io->read(t->address, t->tile, TILE_BYTES)) {
                failed = true;
                break;
            }
        }
        if (convert_batch)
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
            if (record) {
                uint64_t id = first + i;
                io->changes->rows[id / columns] |= UINT64_C(1) << (id % columns);
            }
            if (t->saved)
                memcpy(t->saved, next, TILE_BYTES);
        }
        if (failed)
            return false;
        first += n;
    }
    if (record) {
        io->changes->record = false;
        io->changes->valid = true;
    }
    return true;
}
