/** @file pix1_sink_impl.h
 * @brief Included by mem.c after the span writer. Never create a version,
 * reset the version table or install a backing mapping during preflight. */
#include "pix1_sink.h"
#include "pix1_depth.h"
#include "ps_packed_locked.h"

struct rl_pix1_sink {
    ps_plane planes[2];
    unsigned count;
    size_t color_bytes, bytes;
    rl_ps_draw_owner owner;
};

static void pix1_free(rl_pix1_sink *s)
{
    for (unsigned i = 0; i < s->count; ++i) {
        free(s->planes[i].original);
        free(s->planes[i].changes);
    }
    free(s);
}

static const char *pix1_seed(rl_pix1_sink **out, rl_ps_ownership mode, const rl_ps_draw_owner *owner,
                              const rl_ps_colors *set, unsigned samples, const rl_orbis_depth *depth,
                              uint8_t *seed, size_t bytes)
{
    if (!out || *out || !owner || !seed || mode != RL_PS_ISOLATED_FIXTURE || !set || set->count != 1 ||
        set->depth != !!depth || samples != 1 || set->format != 4 || set->shader_mask != 15)
        return "PIX1 isolated color";
    const rl_orbis_color *color = &set->colors[0];
    rl_orbis_color_sizes sizes;
    const char *reason = pix1_linear_color(color);
    if (reason)
        return reason;
    size_t zbytes = 0;
    if (depth) {
        reason = pix1_depth_shape(depth, &color->image);
        if (reason)
            return reason;
        zbytes = (size_t)depth->image.width * depth->image.height * 4;
    }
    if ((color->format == RL_ORBIS_RGBA16F && !pix1_color_extent(&color->image)) ||
        color->image.pitch % color->image.bytes_per_pixel ||
        rl_orbis_color_set_size(color, 1, &sizes) != RL_COLOR_OK || zbytes > bytes || sizes.tight != bytes - zbytes)
        return color->format == RL_ORBIS_RGBA8 ? "PIX1 linear RGBA8" : "PIX1 linear RGBA16F";
    rl_pix1_sink *s = calloc(1, sizeof *s);
    if (!s)
        return "PIX1 storage";
    s->owner = *owner;
    s->count = depth ? 2 : 1;
    s->color_bytes = sizes.tight;
    s->bytes = bytes;
    ps_plane *p = s->planes;
    reason = ps_plane_image(p, color->image, RL_ORBIS_64KB_R_X);
    if (!reason && depth)
        reason = ps_plane_image(p + 1, depth->image, RL_ORBIS_64KB_Z_X);
    if (!reason)
        reason = pix1_lock();
    if (!reason) {
        uint8_t *guest[2];
        reason = pix1_targets_locked(&s->owner, s->planes, s->count, guest);
        for (unsigned i = 0; !reason && i < s->count; ++i)
            memcpy(p[i].original, guest[i], p[i].bytes);
        rl_ps_versions_unlock();
    }
    if (!reason && rl_orbis_color_unpack(color, p->original, p->bytes, seed, sizes.tight) != RL_COLOR_OK)
        reason = "PIX1 seed";
    if (!reason && depth) {
        size_t stride = (size_t)depth->image.width * 4;
        for (size_t y = 0; y < depth->image.height; ++y)
            memcpy(seed + sizes.tight + y * stride, p[1].original + y * depth->image.pitch, stride);
    }
    if (reason)
        pix1_free(s);
    else
        *out = s;
    return reason;
}

const char *rl_pix1_sink_begin(rl_pix1_sink **out, rl_ps_ownership mode, const rl_ps_draw_owner *owner,
                               const rl_ps_colors *set, unsigned samples, uint8_t *seed, size_t bytes)
{
    return pix1_seed(out, mode, owner, set, samples, NULL, seed, bytes);
}

const char *rl_pix1_sink_pair(rl_pix1_sink **out, rl_ps_ownership mode, const rl_ps_draw_owner *owner,
                              const rl_ps_colors *set, const rl_orbis_depth *depth, uint8_t *seed, size_t bytes)
{
    if (!depth)
        return "PIX1 depth extent";
    return pix1_seed(out, mode, owner, set, 1, depth, seed, bytes);
}

const char *rl_pix1_sink_finish(rl_pix1_sink **handle, bool clean, const atomic_bool *cancelled,
                                const uint8_t *pixels, size_t bytes)
{
    if (!handle || !*handle)
        return "PIX1 closed";
    rl_pix1_sink *s = *handle;
    *handle = NULL;
    const char *reason = NULL;
    if (!clean || !cancelled)
        reason = "PIX1 incomplete";
    else if (!pixels || bytes != s->bytes)
        reason = "PIX1 result size";
    for (unsigned i = 0; !reason && i < s->count; ++i) {
        size_t n = i ? bytes - s->color_bytes : s->color_bytes;
        ps_plane *p = &s->planes[i];
        if (!ps_plane_pack(p, pixels + (i ? s->color_bytes : 0), n))
            reason = "PIX1 result size";
        else
            reason = ps_plane_stage(p);
    }
    if (!reason)
        reason = pix1_lock();
    if (!reason) {
        uint8_t *guest[2];
        reason = pix1_targets_locked(&s->owner, s->planes, s->count, guest);
        if (!reason && atomic_load_explicit(cancelled, memory_order_acquire))
            reason = "PIX1 cancelled";
        if (!reason && rl_vkdev_lost())
            reason = "PIX1 device lost";
        for (unsigned i = 0; !reason && i < s->count; ++i)
            ps_plane_store_locked(&s->planes[i], guest[i]);
        rl_ps_versions_unlock();
    }
    pix1_free(s);
    return reason;
}
