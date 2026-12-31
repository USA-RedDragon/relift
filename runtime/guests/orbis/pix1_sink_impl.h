/** @file pix1_sink_impl.h
 * @brief Included by mem.c after the span writer. Never create a version,
 * reset the version table or install a backing mapping during preflight. */
#include "pix1_sink.h"
#include "pix1_color.h"
#include "ps_packed_locked.h"

struct rl_pix1_sink {
    ps_plane plane;
    rl_ps_draw_owner owner;
};

static void pix1_free(rl_pix1_sink *s)
{
    free(s->plane.original);
    free(s->plane.changes);
    free(s);
}

const char *rl_pix1_sink_begin(rl_pix1_sink **out, rl_ps_ownership mode, const rl_ps_draw_owner *owner,
                               const rl_ps_colors *set, unsigned samples, uint8_t *seed, size_t bytes)
{
    if (!out || *out || !owner || !seed || mode != RL_PS_ISOLATED_FIXTURE || !set || set->count != 1 ||
        set->depth || samples != 1 || set->format != 4 || set->shader_mask != 15)
        return "PIX1 isolated color";
    const rl_orbis_color *color = &set->colors[0];
    rl_orbis_color_sizes sizes;
    const char *reason = pix1_linear_color(color);
    if (reason)
        return reason;
    if ((color->format == RL_ORBIS_RGBA16F && !pix1_color_extent(&color->image)) ||
        color->image.pitch % color->image.bytes_per_pixel ||
        rl_orbis_color_set_size(color, 1, &sizes) != RL_COLOR_OK || sizes.tight != bytes)
        return color->format == RL_ORBIS_RGBA8 ? "PIX1 linear RGBA8" : "PIX1 linear RGBA16F";
    rl_pix1_sink *s = calloc(1, sizeof *s);
    if (!s)
        return "PIX1 storage";
    s->owner = *owner;
    ps_plane *p = &s->plane;
    reason = ps_plane_image(p, color->image, RL_ORBIS_64KB_R_X);
    if (!reason)
        reason = pix1_lock();
    if (!reason) {
        uint8_t *guest;
        reason = pix1_target_locked(&s->owner, p->image.address, p->bytes, &guest);
        if (!reason)
            memcpy(p->original, guest, p->bytes);
        rl_ps_versions_unlock();
    }
    if (!reason && rl_orbis_color_unpack(color, p->original, p->bytes, seed, bytes) != RL_COLOR_OK)
        reason = "PIX1 seed";
    if (reason)
        pix1_free(s);
    else
        *out = s;
    return reason;
}

const char *rl_pix1_sink_finish(rl_pix1_sink **handle, bool clean, const atomic_bool *cancelled,
                                const uint8_t *pixels, size_t bytes)
{
    if (!handle || !*handle)
        return "PIX1 closed";
    rl_pix1_sink *s = *handle;
    *handle = NULL;
    ps_plane *p = &s->plane;
    const char *reason = NULL;
    if (!clean || !cancelled)
        reason = "PIX1 incomplete";
    else if (!ps_plane_pack(p, pixels, bytes))
        reason = "PIX1 result size";
    else
        reason = ps_plane_stage(p);
    if (!reason)
        reason = pix1_lock();
    if (!reason) {
        uint8_t *guest;
        reason = pix1_target_locked(&s->owner, p->image.address, p->bytes, &guest);
        if (!reason && atomic_load_explicit(cancelled, memory_order_acquire))
            reason = "PIX1 cancelled";
        if (!reason && rl_vkdev_lost())
            reason = "PIX1 device lost";
        if (!reason)
            ps_plane_store_locked(p, guest);
        rl_ps_versions_unlock();
    }
    pix1_free(s);
    return reason;
}
