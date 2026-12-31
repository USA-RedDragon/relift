/** @file ps_spans_impl.h
 * @brief Included by mem.c to keep locked backing pointers private to the VM. */
#include "ps_spans.h"
#include "ps_spans_dcc.h"
#include "ps_spans_htile.h"
#include "surface_gfx10.h"

typedef struct ps_change {
    size_t start, bytes;
} ps_change;

typedef struct ps_plane {
    rl_orbis_attachment image;
    rl_orbis_gfx10_layout layout;
    size_t bytes, count;
    uint64_t lifetime, view, offset, token;
    uint8_t *original, *packed, *resolved;
    ps_change *changes;
    struct ps_plane *keys;
    bool ready, read_only;
} ps_plane;

enum { PS_SPAN_PLANES = 8 + 8 + 3 };

struct rl_ps_spans {
    ps_plane planes[PS_SPAN_PLANES];
    uint64_t topology, map;
    unsigned colors, depth, count;
    ps_plane *htile;
    rl_orbis_depth z;
    uint32_t depth_clear, stencil_clear;
    bool closed;
};

void rl_ps_spans_free(rl_ps_spans *s)
{
    if (!s)
        return;
    for (unsigned i = 0; i < s->count; ++i) {
        free(s->planes[i].original);
        free(s->planes[i].resolved);
        free(s->planes[i].changes);
    }
    free(s);
}

static bool ps_plane_storage(ps_plane *p, size_t bytes)
{
    p->bytes = bytes;
    p->original = malloc(2 * bytes);
    if (!p->original)
        return false;
    p->packed = p->original + bytes;
    return true;
}

static const char *ps_plane_image(ps_plane *p, rl_orbis_attachment image, uint32_t tile_mode)
{
    p->image = image;
    const rl_orbis_attachment *a = &p->image;
    uint32_t b = a->bytes_per_pixel;
    uint64_t bytes = (uint64_t)a->pitch * a->storage_rows;
    if (!b || b > 16 || (b & (b - 1)) || !a->width || !a->height || a->width > 16384 || a->height > 16384 ||
        a->width > a->pitch / b || a->height > a->storage_rows || bytes > SIZE_MAX / 2 ||
        a->address > UINT64_MAX - bytes)
        return "PS spans extent";
    if (a->mode == tile_mode) {
        if ((a->address & 65535) || a->pitch % b ||
            !rl_orbis_gfx10_layout_init(&p->layout, a->mode, b, a->pitch / b, a->pipe_bank_xor) ||
            a->storage_rows % p->layout.height)
            return "PS spans tile layout";
    } else if (a->mode || a->pipe_bank_xor) {
        return "PS spans layout";
    }
    return ps_plane_storage(p, (size_t)bytes) ? NULL : "PS spans storage";
}

static const char *ps_plane_prepare(rl_ps_spans *s, ps_plane *p, const rl_orbis_color *color)
{
    if (color->extra_layers)
        return "PS spans layers";
    const rl_orbis_attachment *a = &color->image;
    const char *reason = ps_plane_image(p, *a, RL_ORBIS_64KB_R_X);
    if (reason)
        return reason;
    if (color->dcc_bytes || color->dcc_base) {
        if (a->mode != RL_ORBIS_64KB_R_X || color->format != RL_ORBIS_RGBA8 || a->bytes_per_pixel != 4 ||
            !color->dcc_base || (color->dcc_base & 4095) || color->dcc_base > (UINT64_C(1) << 48) - color->dcc_bytes ||
            color->dcc_bytes != rl_orbis_gfx10_dcc_bytes(a->width, a->height))
            return "PS spans DCC layout";
        p->keys = &s->planes[s->count++];
        p->keys->image.address = color->dcc_base;
        if (!ps_plane_storage(p->keys, color->dcc_bytes))
            return "PS spans storage";
    }
    return NULL;
}

static const char *ps_depth_prepare(rl_ps_spans *s, const rl_orbis_depth *z)
{
    const rl_orbis_attachment *a = &z->image, *st = &z->stencil;
    if (!z->test || z->extra_layers || (a->bytes_per_pixel != 2 && a->bytes_per_pixel != 4) ||
        a->pitch % a->bytes_per_pixel || (z->stencil_write && !z->stencil_test))
        return "PS spans depth layout";
    for (unsigned i = 0; i < s->colors; ++i)
        if (s->planes[i].image.width != a->width || s->planes[i].image.height != a->height)
            return "PS spans depth extent";
    ps_plane *p = &s->planes[s->count++];
    p->read_only = !z->write;
    const char *reason = ps_plane_image(p, *a, RL_ORBIS_64KB_Z_X);
    if (reason || !z->stencil_test)
        return reason;
    if (a->bytes_per_pixel != 4 || a->mode != RL_ORBIS_64KB_Z_X || st->mode != a->mode ||
        st->bytes_per_pixel != 1 || st->width != a->width || st->height != a->height)
        return "PS spans stencil layout";
    p = &s->planes[s->count++];
    p->read_only = !z->stencil_write;
    return ps_plane_image(p, *st, RL_ORBIS_64KB_Z_X);
}

static const char *ps_htile_prepare(rl_ps_spans *s, const rl_ps_colors *set, const rl_orbis_depth *z,
                                     const rl_orbis_pm4 *ctx, const rl_orbis_pm4_packet *k)
{
    const rl_orbis_attachment *ht = &z->htile;
    if (!ctx || ctx->profile != &rl_orbis_pm4_gfx10 || !k || ctx->error[0] ||
        !ctx->regs[RL_PM4_CONTEXT] || !ctx->written[RL_PM4_CONTEXT])
        return "PS spans HTILE";
    if (z->image.pipe_bank_xor || (z->stencil_test && z->stencil.pipe_bank_xor))
        return "unsupported HTILE pipe/bank XOR";
    if ((z->image.width | z->image.height) & 7)
        return "unsupported HTILE partial edge block";
    if (z->htile_zs && !z->zrange_precision)
        return "unsupported HTILE DB_STENCIL_INFO or ZRANGE_PRECISION";
    if (!ht->address || (ht->address & 32767) || ht->address > (UINT64_C(1) << 48) - ht->pitch)
        return "invalid DB_HTILE_DATA_BASE or metadata span";
    if (ht->storage_rows != 1 || ht->mode || ht->pipe_bank_xor || ht->width || ht->height || ht->bytes_per_pixel)
        return "invalid HTILE layout";
    const char *reason = rl_htile_layout(z, set->colors, set->count);
    if (reason)
        return reason;
    s->z = *z;
    s->depth_clear = rl_orbis_pm4_reg(ctx, 0xA00B);
    s->stencil_clear = rl_orbis_pm4_reg(ctx, 0xA00A);
    return NULL;
}

static const char *ps_spans_capture_locked(rl_ps_spans *s)
{
    s->topology = g_pixel_topology;
    s->map = g_versions_map;
    if (s->topology == UINT64_MAX)
        return "PS spans topology";
    for (unsigned i = 0; i < s->count; ++i) {
        ps_plane *p = &s->planes[i];
        rl_orbis_direct_run run;
        uint8_t *guest;
        const char *reason = ps_output_locked(p->image.address, p->bytes, &run, &guest);
        if (reason)
            return reason;
        for (unsigned j = 0; j < i; ++j) {
            const ps_plane *q = &s->planes[j];
            if (run.lifetime == q->lifetime && run.offset < q->offset + q->bytes && q->offset < run.offset + p->bytes)
                return "PS spans overlap";
        }
        p->lifetime = run.lifetime;
        p->view = run.view;
        p->offset = run.offset;
        p->token = rl_versions_record_locked(p->image.address, p->bytes, &run, 1);
        if (!p->token)
            return "PS spans witness";
        memcpy(p->original, guest, p->bytes);
    }
    return NULL;
}

static bool ps_plane_tiles(ps_plane *p, const uint8_t *pixels)
{
    const rl_orbis_attachment *a = &p->image;
    size_t stride = (size_t)a->width * a->bytes_per_pixel;
    const rl_orbis_gfx10_layout *l = &p->layout;
    for (uint32_t y = 0; y < a->height; y += l->height) {
        for (uint32_t x = 0; x < a->width; x += l->width) {
            uint64_t off;
            if (!rl_orbis_gfx10_address(l, x, y, &off) || off >= p->bytes)
                return false;
            uint32_t w = a->width - x < l->width ? a->width - x : l->width;
            uint32_t h = a->height - y < l->height ? a->height - y : l->height;
            size_t tile = (size_t)off & ~(size_t)65535;
            size_t at = y * stride + x * a->bytes_per_pixel;
            if (pixels)
                rl_orbis_gfx10_tile_64kb(l, p->packed + tile, pixels + at, stride, w, h,
                                         a->mode, a->bytes_per_pixel, (uint16_t)off);
            else
                rl_orbis_gfx10_detile_64kb(l, p->packed + at, stride, p->original + tile, w, h,
                                           a->mode, a->bytes_per_pixel, (uint16_t)off);
        }
    }
    return true;
}

static size_t ps_plane_changes(const ps_plane *p, ps_change *out)
{
    size_t n = 0;
    for (size_t at = 0; at < p->bytes;) {
        if (p->original[at] == p->packed[at]) {
            ++at;
            continue;
        }
        size_t start = at++;
        while (at < p->bytes && p->original[at] != p->packed[at])
            ++at;
        if (out)
            out[n] = (ps_change){ start, at - start };
        ++n;
    }
    return n;
}

static const char *ps_plane_stage(ps_plane *p)
{
    p->count = ps_plane_changes(p, NULL);
    if (p->count) {
        if (p->count > SIZE_MAX / sizeof *p->changes)
            return "PS spans storage";
        p->changes = malloc(p->count * sizeof *p->changes);
        if (!p->changes)
            return "PS spans storage";
        ps_plane_changes(p, p->changes);
    }
    p->ready = true;
    return NULL;
}

const char *rl_ps_spans_begin(rl_ps_spans **out, rl_ps_ownership ownership, const rl_ps_colors *set)
{
    return rl_ps_spans_begin_depth(out, ownership, set, NULL);
}

const char *rl_ps_spans_begin_depth(rl_ps_spans **out, rl_ps_ownership ownership, const rl_ps_colors *set,
                                    const rl_orbis_depth *z)
{
    return rl_ps_spans_begin_htile(out, ownership, set, z, NULL, NULL);
}

const char *rl_ps_spans_begin_htile(rl_ps_spans **out, rl_ps_ownership ownership, const rl_ps_colors *set,
                                    const rl_orbis_depth *z, rl_orbis_pm4 *ctx, const rl_orbis_pm4_packet *k)
{
    if (!out || *out || ownership != RL_PS_ISOLATED_FIXTURE || !set || !set->count || set->count > 8 ||
        set->depth != (z != NULL) || (!z && (ctx || k)))
        return "PS spans needs isolated colors";
    rl_ps_spans *s = calloc(1, sizeof *s);
    if (!s)
        return "PS spans storage";
    s->colors = s->count = set->count;
    const char *reason = NULL;
    for (unsigned i = 0; !reason && i < s->colors; ++i)
        reason = ps_plane_prepare(s, &s->planes[i], &set->colors[i]);
    s->depth = s->count;
    if (!reason && z && (z->htile.pitch || z->htile.address || z->htile_zs || z->htile_tc || ctx || k))
        reason = ps_htile_prepare(s, set, z, ctx, k);
    if (!reason && z)
        reason = ps_depth_prepare(s, z);
    if (!reason && s->z.htile.pitch) {
        s->htile = &s->planes[s->count++];
        s->htile->image = s->z.htile;
        s->htile->read_only = !z->write && !z->stencil_write;
        if (!ps_plane_storage(s->htile, z->htile.pitch))
            reason = "PS spans storage";
    }
    if (!reason) {
        if (rl_ps_versions_lock()) {
            reason = ps_spans_capture_locked(s);
            rl_ps_versions_unlock();
        } else {
            reason = "PS spans writers";
        }
    }
    for (unsigned i = 0; !reason && i < s->colors; ++i) {
        ps_plane *p = &s->planes[i], *keys = p->keys;
        if (!keys)
            continue;
        if (!ps_plane_tiles(p, NULL)) {
            reason = "PS spans DCC conversion";
            break;
        }
        memcpy(keys->packed, keys->original, keys->bytes);
        reason = rl_ps_resolve_dcc(&p->image, p->packed, keys->packed);
        if (!reason)
            reason = ps_plane_stage(keys);
    }
    for (unsigned i = s->depth; !reason && i < s->count && &s->planes[i] != s->htile; ++i) {
        ps_plane *p = &s->planes[i];
        const rl_orbis_attachment *a = &p->image;
        if (a->mode) {
            if (!ps_plane_tiles(p, NULL))
                reason = "PS spans depth conversion";
        } else {
            size_t stride = (size_t)a->width * a->bytes_per_pixel;
            for (size_t y = 0; y < a->height; ++y)
                memcpy(p->packed + y * stride, p->original + y * a->pitch, stride);
        }
        if (!reason && s->htile) {
            size_t bytes = (size_t)a->width * a->height * a->bytes_per_pixel;
            p->resolved = malloc(bytes);
            if (!p->resolved)
                reason = "PS spans storage";
            else
                memcpy(p->resolved, p->packed, bytes);
        }
    }
    if (!reason && s->htile) {
        ps_plane *depth = &s->planes[s->depth];
        memcpy(s->htile->packed, s->htile->original, s->htile->bytes);
        if (!rl_ps_load_htile(ctx, k, &s->z, s->htile->packed, depth->resolved,
                              z->stencil_test ? depth[1].resolved : NULL))
            reason = ctx->error;
    }
    if (reason)
        rl_ps_spans_free(s);
    else
        *out = s;
    return reason;
}

static unsigned ps_plane_index(const rl_ps_spans *s, unsigned slot)
{
    if (slot == RL_PS_SPANS_DEPTH || slot == RL_PS_SPANS_STENCIL)
        return s->depth + (slot - RL_PS_SPANS_DEPTH);
    return slot < s->colors ? slot : s->count;
}

bool rl_ps_spans_seed(const rl_ps_spans *s, unsigned slot, uint8_t *pixels, size_t bytes)
{
    if (!s || s->closed || !pixels)
        return false;
    unsigned i = ps_plane_index(s, slot);
    if (i >= s->count || &s->planes[i] == s->htile)
        return false;
    const ps_plane *p = &s->planes[i];
    if ((i < s->colors && !p->keys) || p->ready ||
        bytes != (size_t)p->image.width * p->image.height * p->image.bytes_per_pixel)
        return false;
    memcpy(pixels, p->resolved ? p->resolved : p->packed, bytes);
    return true;
}

static bool ps_plane_pack(ps_plane *p, const uint8_t *pixels, size_t bytes)
{
    const rl_orbis_attachment *a = &p->image;
    size_t stride = (size_t)a->width * a->bytes_per_pixel;
    if (!pixels || bytes != stride * a->height)
        return false;
    memcpy(p->packed, p->original, p->bytes);
    if (!a->mode) {
        for (size_t y = 0; y < a->height; ++y)
            memcpy(p->packed + y * a->pitch, pixels + y * stride, stride);
        return true;
    }
    return ps_plane_tiles(p, pixels);
}

static const char *ps_htile_collect(rl_ps_spans *s, ps_plane *p, const uint8_t *pixels, size_t bytes)
{
    if (!pixels || bytes != (size_t)p->image.width * p->image.height * p->image.bytes_per_pixel)
        return "PS spans conversion";
    memcpy(p->resolved, pixels, bytes);
    p->ready = true;
    ps_plane *depth = &s->planes[s->depth];
    for (ps_plane *a = depth; a != s->htile; ++a)
        if (!a->read_only && !a->ready)
            return NULL;
    rl_htile_aspect stencil = { 0 };
    if (s->z.stencil_test)
        stencil = (rl_htile_aspect){ depth[1].packed, depth[1].resolved, s->stencil_clear };
    rl_htile_update(&s->z, s->htile->packed,
                    (rl_htile_aspect){ depth->packed, depth->resolved, s->depth_clear }, stencil);
    for (ps_plane *a = depth; a != s->htile; ++a) {
        if (a->read_only)
            continue;
        size_t n = (size_t)a->image.width * a->image.height * a->image.bytes_per_pixel;
        if (!ps_plane_pack(a, a->resolved, n))
            return "PS spans conversion";
        const char *reason = ps_plane_stage(a);
        if (reason)
            return reason;
    }
    return ps_plane_stage(s->htile);
}

const char *rl_ps_spans_collect(rl_ps_spans *s, unsigned slot, const uint8_t *pixels, size_t bytes)
{
    if (!s || s->closed)
        return "PS spans closed";
    s->closed = true;
    unsigned i = ps_plane_index(s, slot);
    if (i >= s->count || &s->planes[i] == s->htile || s->planes[i].ready || s->planes[i].read_only)
        return "PS spans slot";
    ps_plane *p = &s->planes[i];
    const char *reason;
    if (p->resolved)
        reason = ps_htile_collect(s, p, pixels, bytes);
    else if (!ps_plane_pack(p, pixels, bytes))
        return "PS spans conversion";
    else
        reason = ps_plane_stage(p);
    if (!reason)
        s->closed = false;
    return reason;
}

static const char *ps_spans_current_locked(const rl_ps_spans *s, uint8_t **guest)
{
    if (s->topology != g_pixel_topology || s->map != __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE))
        return "PS spans remapped";
    for (unsigned i = 0; i < s->count; ++i) {
        const ps_plane *p = &s->planes[i];
        rl_orbis_direct_run run;
        const char *reason = ps_output_locked(p->image.address, p->bytes, &run, &guest[i]);
        if (reason)
            return reason;
        if (run.lifetime != p->lifetime || run.view != p->view || run.offset != p->offset ||
            !rl_versions_match_locked(p->image.address, p->bytes, p->token))
            return "PS spans version";
    }
    return NULL;
}

static void ps_plane_store_locked(const ps_plane *p, uint8_t *guest)
{
    for (size_t i = 0; i < p->count; ++i) {
        ps_change c = p->changes[i];
        write_backstop_locked(p->image.address + c.start, c.bytes);
        memcpy(guest + c.start, p->packed + c.start, c.bytes);
    }
}

static const char *ps_spans_close(rl_ps_spans *s)
{
    if (!s || s->closed)
        return "PS spans closed";
    s->closed = true;
    for (unsigned i = 0; i < s->count; ++i)
        if (!s->planes[i].ready && !s->planes[i].read_only)
            return "PS spans incomplete";
    return NULL;
}

static const char *ps_spans_store_locked(rl_ps_spans *s, const atomic_bool *cancelled)
{
    uint8_t *guest[PS_SPAN_PLANES];
    const char *reason = ps_spans_current_locked(s, guest);
    if (!reason && atomic_load_explicit(cancelled, memory_order_acquire))
        reason = "PS spans cancelled";
    if (!reason && rl_vkdev_lost())
        reason = "PS submit device lost";
    if (!reason)
        for (unsigned i = 0; i < s->count; ++i)
            ps_plane_store_locked(&s->planes[i], guest[i]);
    return reason;
}

const char *rl_ps_spans_commit(rl_ps_spans *s, const atomic_bool *cancelled)
{
    const char *reason = ps_spans_close(s);
    if (reason)
        return reason;
    if (!cancelled || !rl_ps_versions_lock())
        return "PS spans writers";
    reason = ps_spans_store_locked(s, cancelled);
    rl_ps_versions_unlock();
    return reason;
}

static bool ps_plane_covered(const ps_plane *p, const rl_ps_draw_owner *owner, bool *used)
{
    for (unsigned i = 0; i < owner->count; ++i) {
        rl_ps_draw_range range = owner->ranges[i].range;
        if (range.target == p->read_only || range.addr > p->image.address || range.bytes < p->bytes)
            continue;
        if (p->image.address - range.addr <= range.bytes - p->bytes) {
            used[i] = true;
            return true;
        }
    }
    return false;
}

const char *rl_ps_spans_publish_locked(void *arg, const rl_ps_draw_owner *owner, const atomic_bool *cancelled)
{
    rl_ps_spans *s = arg;
    const char *reason = ps_spans_close(s);
    if (reason)
        return reason;
    if (!ps_versions_held || !cancelled || !owner || !owner->count || owner->count > RL_PS_DRAW_RANGES)
        return "PS spans writers";
    bool used[RL_PS_DRAW_RANGES] = {0};
    for (unsigned i = 0; i < s->count; ++i) {
        const ps_plane *p = &s->planes[i];
        if (p->token <= owner->ranges[owner->count - 1].token)
            return "PS spans epoch";
        if (!ps_plane_covered(p, owner, used)) {
            if (p->read_only)
                return "PS spans input";
            if (p == s->htile)
                return "PS spans HTILE target";
            if (i >= s->colors && i < s->depth)
                return "PS spans DCC target";
            return "PS spans target";
        }
    }
    for (unsigned i = 0; i < owner->count; ++i)
        if (owner->ranges[i].range.target && !used[i])
            return "PS spans unused target";
    reason = rl_ps_draw_owned_locked(owner);
    return reason ? reason : ps_spans_store_locked(s, cancelled);
}
