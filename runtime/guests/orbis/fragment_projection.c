#include "fragment_projection.h"
#include "surface_gfx10.h"

#include <stdlib.h>
#include <string.h>

typedef rl_orbis_direct_run run;
enum { GPU_RW = RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE };

typedef struct {
    uint64_t lifetime, offset, end;
    unsigned plane;
} backing;

static int by_offset(const void *a, const void *b)
{
    const backing *x = a, *y = b;
    if (x->lifetime != y->lifetime)
        return x->lifetime < y->lifetime ? -1 : 1;
    return (x->offset > y->offset) - (x->offset < y->offset);
}

static int by_va(const void *a, const void *b)
{
    const rl_fragment_region *x = a, *y = b;
    return (x->mapping.addr > y->mapping.addr) - (x->mapping.addr < y->mapping.addr);
}

static rl_fragment_result access_check(const rl_fragment_region *v, unsigned plane, uint64_t end, bool vm_only)
{
    const run *r = &v->mapping;
    if (!v->direct || !r->view)
        return RL_FRAG_UNKNOWN_ID;
    if (!r->gpu_only || r->perm != RL_VM_NONE)
        return RL_FRAG_CPU_VISIBLE_ALIAS;
    if (r->protection != GPU_RW)
        return RL_FRAG_UNKNOWN_RIGHTS;
    if (!v->isolated)
        return RL_FRAG_SHARED_EDGE;
    if (!vm_only && !v->unobserved)
        return RL_FRAG_OBSERVER;
    if (!plane && (end > v->delta_view_size || (uint64_t)(size_t)end != end))
        return RL_FRAG_FALLIBLE_READ;
    return RL_FRAG_OK;
}

static bool same_attributes(const run *a, const run *b)
{
    return a->lifetime == b->lifetime && a->view == b->view && a->perm == b->perm &&
           a->protection == b->protection && a->gpu_only == b->gpu_only;
}

static rl_fragment_result append_run(rl_fragment_projection *p, unsigned k, run r)
{
    size_t n = p->count[k];
    if (n) {
        run *last = &p->storage[k][n - 1];
        if (last->addr + last->size == r.addr && last->offset + last->size == r.offset && same_attributes(last, &r)) {
            last->size += r.size;
            return RL_FRAG_OK;
        }
    }
    if (n == RL_FRAG_LIMIT)
        return RL_FRAG_CAPACITY;
    p->storage[k][p->count[k]++] = r;
    return RL_FRAG_OK;
}

static rl_fragment_result invert(rl_fragment_projection *out, const rl_fragment_region *v, const backing *index, size_t used,
                                 bool vm_only)
{
    const run *r = &v->mapping;
    size_t lo = 0, hi = used;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const backing *b = &index[mid];
        if (b->lifetime < r->lifetime || (b->lifetime == r->lifetime && b->end <= r->offset))
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < used; ++lo) {
        const backing *b = &index[lo];
        if (b->lifetime != r->lifetime || b->offset >= r->offset + r->size)
            break;
        uint64_t begin = b->offset > r->offset ? b->offset : r->offset;
        uint64_t end = b->end < r->offset + r->size ? b->end : r->offset + r->size;
        rl_fragment_result status = access_check(v, b->plane, end, vm_only);
        if (status != RL_FRAG_OK)
            return status;
        run clipped = *r;
        clipped.addr += begin - r->offset;
        clipped.offset = begin;
        clipped.size = end - begin;
        status = append_run(out, b->plane, clipped);
        if (status != RL_FRAG_OK)
            return status;
    }
    return RL_FRAG_OK;
}

static rl_fragment_result collect(rl_fragment_projection *out, const rl_fragment_span plane[2],
                                  rl_fragment_region *rows, size_t n, backing *index, bool vm_only)
{
    qsort(rows, n, sizeof *rows, by_va);
    uint64_t cursor[2] = { plane[0].addr, plane[1].addr };
    size_t used = 0;
    for (size_t i = 0; i < n; ++i) {
        const run *r = &rows[i].mapping;
        if (!r->lifetime)
            return RL_FRAG_UNKNOWN_ID;
        if (!r->size || r->addr > UINT64_MAX - r->size || r->offset > rows[i].allocation_size ||
            r->size > rows[i].allocation_size - r->offset)
            return RL_FRAG_BAD_RANGE;
        if (i && rows[i - 1].mapping.addr + rows[i - 1].mapping.size > r->addr)
            return RL_FRAG_VA_OVERLAP;
        for (unsigned k = 0; k < 2; ++k) {
            uint64_t begin = plane[k].addr, end = begin + plane[k].size;
            if (begin < r->addr)
                begin = r->addr;
            if (end > r->addr + r->size)
                end = r->addr + r->size;
            if (begin >= end)
                continue;
            if (cursor[k] != begin)
                return RL_FRAG_INCOMPLETE;
            cursor[k] = end;
            index[used++] = (backing){ r->lifetime, r->offset + (begin - r->addr), r->offset + (end - r->addr), k };
        }
    }
    for (unsigned k = 0; k < 2; ++k)
        if (cursor[k] != plane[k].addr + plane[k].size)
            return RL_FRAG_INCOMPLETE;
    qsort(index, used, sizeof *index, by_offset);
    for (size_t i = 1; i < used; ++i)
        if (index[i - 1].lifetime == index[i].lifetime && index[i - 1].end > index[i].offset)
            return RL_FRAG_BACKING_ALIAS;
    for (size_t i = 0; i < n; ++i) {
        rl_fragment_result status = invert(out, &rows[i], index, used, vm_only);
        if (status != RL_FRAG_OK)
            return status;
    }
    return RL_FRAG_OK;
}

static rl_fragment_result checked_planes(const rl_fragment_span plane[2])
{
    if (!plane[0].size || plane[0].addr > UINT64_MAX - plane[0].size || plane[1].addr > UINT64_MAX - plane[1].size)
        return RL_FRAG_BAD_RANGE;
    if (plane[1].size && plane[0].addr < plane[1].addr + plane[1].size && plane[1].addr < plane[0].addr + plane[0].size)
        return RL_FRAG_VA_OVERLAP;
    return RL_FRAG_OK;
}

static rl_fragment_result project(rl_fragment_projection *out, const rl_fragment_span plane[2],
                                  const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete, bool vm_only)
{
    out->epoch = 0;
    for (unsigned k = 0; k < 2; ++k) {
        out->count[k] = 0;
        out->inverse[k] = NULL;
    }
    if (!epoch || epoch == UINT64_MAX || !complete || !vm || !n)
        return RL_FRAG_INCOMPLETE;
    if (n > RL_FRAG_LIMIT)
        return RL_FRAG_CAPACITY;
    rl_fragment_result bounds = checked_planes(plane);
    if (bounds != RL_FRAG_OK)
        return bounds;
    rl_fragment_region *rows = malloc(n * sizeof *rows);
    backing *index = malloc(2 * n * sizeof *index);
    rl_fragment_result status = RL_FRAG_NO_MEMORY;
    if (rows && index) {
        memcpy(rows, vm, n * sizeof *rows);
        status = collect(out, plane, rows, n, index, vm_only);
    }
    free(index);
    free(rows);
    if (status != RL_FRAG_OK) {
        out->count[0] = out->count[1] = 0;
        return status;
    }
    for (unsigned k = 0; k < 2; ++k) {
        out->plane[k] = plane[k];
        out->inverse[k] = out->count[k] ? out->storage[k] : NULL;
    }
    out->epoch = epoch;
    return RL_FRAG_OK;
}

rl_fragment_result rl_fragment_project(rl_fragment_projection *out, const rl_fragment_span plane[2],
                                       const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete)
{
    return project(out, plane, vm, n, epoch, complete, false);
}

bool rl_fragment_identical(const rl_fragment_projection *a, const rl_fragment_projection *b)
{
    if (!a->epoch || a->epoch != b->epoch)
        return false;
    for (unsigned k = 0; k < 2; ++k) {
        if (a->plane[k].addr != b->plane[k].addr || a->plane[k].size != b->plane[k].size || a->count[k] != b->count[k])
            return false;
        for (size_t i = 0; i < a->count[k]; ++i) {
            const run *x = &a->inverse[k][i], *y = &b->inverse[k][i];
            if (x->addr != y->addr || x->size != y->size || x->offset != y->offset || !same_attributes(x, y))
                return false;
        }
    }
    return true;
}

rl_fragment_result rl_fragment_surface(const rl_orbis_color *c, rl_fragment_span plane[2])
{
    const rl_orbis_attachment *a = &c->image;
    rl_orbis_gfx10_layout layout;
    if (!a->width || !a->height || a->width > 16384 || a->height > 16384 || !a->address ||
        c->extra_layers || c->format != RL_ORBIS_RGBA8 || a->mode != RL_ORBIS_64KB_R_X || a->bytes_per_pixel != 4 ||
        a->pitch != ((a->width + 127) / 128) * 512 || a->storage_rows != ((a->height + 127) / 128) * 128 ||
        !rl_orbis_gfx10_layout_init(&layout, a->mode, 4, a->pitch / 4, a->pipe_bank_xor))
        return RL_FRAG_BAD_LAYOUT;
    if ((c->dcc_base || c->dcc_bytes) && (!c->dcc_base || c->dcc_base % 4096 ||
        c->dcc_bytes != rl_orbis_gfx10_dcc_bytes(a->width, a->height)))
        return RL_FRAG_BAD_LAYOUT;
    uint64_t saved = 0;
    for (uint32_t y = 0; y < a->height; y += layout.height) {
        for (uint32_t x = 0; x < a->width; x += layout.width) {
            uint64_t offset;
            if (!rl_orbis_gfx10_address(&layout, x, y, &offset) || offset / 65536 != saved)
                return RL_FRAG_BAD_LAYOUT;
            ++saved;
        }
    }
    if (saved * 65536 != (uint64_t)a->pitch * a->storage_rows)
        return RL_FRAG_BAD_LAYOUT;
    plane[0] = (rl_fragment_span){ a->address, saved * 65536 };
    plane[1] = (rl_fragment_span){ c->dcc_base, c->dcc_bytes };
    return checked_planes(plane);
}

static bool matches(const rl_orbis_color *key, const rl_orbis_color *c)
{
    const rl_orbis_attachment *a = &key->image, *b = &c->image;
    if (key->format != c->format || key->extra_layers != c->extra_layers ||
        key->srgb != c->srgb || key->swap_rb != c->swap_rb || key->dcc_base != c->dcc_base ||
        key->dcc_bytes != c->dcc_bytes || a->address != b->address || a->width != b->width || a->height != b->height ||
        a->pitch != b->pitch || a->bytes_per_pixel != b->bytes_per_pixel || a->mode != b->mode ||
        a->pipe_bank_xor != b->pipe_bank_xor || a->storage_rows != b->storage_rows)
        return false;
    return true;
}

const rl_fragment_projection *rl_fragment_lookup(const rl_fragment_cache *cache, const rl_orbis_color *c, uint64_t epoch)
{
    return epoch && cache->value.epoch == epoch && matches(&cache->key, c) ? &cache->value : NULL;
}

const rl_fragment_projection *rl_fragment_lookup_vm(const rl_fragment_vm_cache *cache, const rl_orbis_color *c,
                                                     uint64_t epoch)
{
    return epoch && cache->value.epoch == epoch && matches(&cache->key, c) ? &cache->value : NULL;
}

static rl_fragment_result rebuild(rl_fragment_projection *out, rl_orbis_color *key, const rl_orbis_color *c,
                                  const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete, bool vm_only)
{
    rl_fragment_span plane[2];
    out->epoch = 0;
    rl_fragment_result status = rl_fragment_surface(c, plane);
    if (status != RL_FRAG_OK)
        return status;
    *key = *c;
    return project(out, plane, vm, n, epoch, complete, vm_only);
}

rl_fragment_result rl_fragment_rebuild(rl_fragment_cache *cache, const rl_orbis_color *c,
                                       const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete)
{
    return rebuild(&cache->value, &cache->key, c, vm, n, epoch, complete, false);
}

rl_fragment_result rl_fragment_rebuild_vm(rl_fragment_vm_cache *cache, const rl_orbis_color *c,
                                          const rl_fragment_region *vm, size_t n, uint64_t epoch, bool complete)
{
    return rebuild(&cache->value, &cache->key, c, vm, n, epoch, complete, true);
}
