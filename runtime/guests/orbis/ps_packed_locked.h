/** @file ps_packed_locked.h
 * @brief VM-private preflight for already mapped targets. Successful
 * pix1_lock requires rl_ps_versions_unlock on the calling thread. Never wait
 * or retain the returned backing pointer across unlock. */
#ifndef RELIFT_ORBIS_PS_PACKED_LOCKED_H
#define RELIFT_ORBIS_PS_PACKED_LOCKED_H

static const char *pix1_lock(void)
{
    if (ps_versions_held || !rl_orbis_versions_allowed())
        return "PIX1 writers";
    pthread_mutex_lock(&g_lock);
    if (!g_vm.host_page || !g_ps5_space || !g_versions || !g_versions_map || g_versions_map == UINT64_MAX ||
        g_pixel_topology == UINT64_MAX || g_versions_map != __atomic_load_n(&g_vm.map_gen, __ATOMIC_ACQUIRE) ||
        !fragment_available_locked()) {
        pthread_mutex_unlock(&g_lock);
        return "PIX1 unavailable";
    }
    ps_versions_held = true;
    return NULL;
}

static const char *pix1_target_locked(const rl_ps_draw_owner *owner, uint64_t addr, size_t bytes, uint8_t **guest)
{
    if (!ps_versions_held || !owner || !owner->count || owner->count > RL_PS_DRAW_RANGES || !guest ||
        owner->map != g_versions_map)
        return "PIX1 owner";
    const rl_ps_draw_witness *target = NULL;
    uint64_t end = 0;
    for (unsigned i = 0; i < owner->count; ++i) {
        const rl_ps_draw_witness *w = &owner->ranges[i];
        if (w->range.addr < end)
            return "PIX1 overlap";
        if (w->range.target) {
            if (target || w->range.addr != addr || w->range.bytes != bytes)
                return "PIX1 target";
            target = w;
        }
        rl_orbis_direct_run run;
        const char *reason = ps_draw_run_locked(w->range, &run);
        if (reason)
            return reason;
        if (w->lifetime != run.lifetime || w->view != run.view || w->offset != run.offset)
            return "PIX1 remapped";
        if (!rl_versions_match_locked(run.addr, run.size, w->token))
            return "PIX1 stale version";
        end = run.addr + run.size;
    }
    if (!target)
        return "PIX1 missing target";
#if defined(__linux__)
    uint8_t *view = direct_view_at(addr)->alloc->delta_view;
    if (view) {
        *guest = view + target->offset;
        return NULL;
    }
#endif
    return "PIX1 cold backing";
}

static const char *pix1_targets_locked(const rl_ps_draw_owner *owner, const ps_plane *planes, unsigned count,
                                       uint8_t *guest[2])
{
    if (!ps_versions_held || !owner || !owner->count || owner->count > RL_PS_DRAW_RANGES || !guest ||
        !planes || !count || count > 2 || owner->map != g_versions_map)
        return "PIX1 owner";
    const rl_ps_draw_witness *target[2] = { NULL, NULL };
    uint64_t end = 0;
    for (unsigned i = 0; i < owner->count; ++i) {
        const rl_ps_draw_witness *w = &owner->ranges[i];
        if (w->range.addr < end)
            return "PIX1 overlap";
        if (w->range.target) {
            unsigned k = w->range.addr == planes[0].image.address ? 0 : 1;
            if (k >= count || target[k] || w->range.addr != planes[k].image.address || w->range.bytes != planes[k].bytes)
                return "PIX1 target";
            target[k] = w;
        }
        rl_orbis_direct_run run;
        const char *reason = ps_draw_run_locked(w->range, &run);
        if (reason)
            return reason;
        if (w->lifetime != run.lifetime || w->view != run.view || w->offset != run.offset)
            return "PIX1 remapped";
        if (!rl_versions_match_locked(run.addr, run.size, w->token))
            return "PIX1 stale version";
        end = run.addr + run.size;
    }
    for (unsigned k = 0; k < count; ++k) {
        const rl_ps_draw_witness *w = target[k];
        if (!w)
            return "PIX1 missing target";
        for (unsigned i = 0; i < owner->count; ++i) {
            const rl_ps_draw_witness *other = &owner->ranges[i];
            if (w != other && w->lifetime == other->lifetime && w->offset < other->offset + other->range.bytes &&
                other->offset < w->offset + w->range.bytes)
                return "PIX1 backing alias";
        }
#if defined(__linux__)
        uint8_t *view = direct_view_at(w->range.addr)->alloc->delta_view;
        if (!view)
            return "PIX1 cold backing";
        guest[k] = view + w->offset;
#else
        return "PIX1 cold backing";
#endif
    }
    return NULL;
}

#endif
