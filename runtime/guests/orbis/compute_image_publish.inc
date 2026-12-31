/** @file compute_image_publish.inc
 * @brief Included by mem.c. Only the span writer sees a guest pointer. */
#include "compute_image_publish.h"
#include "ps_packed_locked.h"

static const char *ci_publish_locked(const rl_ci_request *r, const ps_plane *plane)
{
    uint8_t *guest;
    const char *why = pix1_target_locked(&r->witness->owner, plane->image.address, plane->bytes, &guest);
    if (why)
        return why;
    if (memcmp(guest, r->snapshot[1], plane->bytes))
        return "image_target_snapshot";
    if (r->cancelled())
        return "image_cancelled";
    if (rl_vkdev_lost())
        return "image_device_lost";
    ps_plane_store_locked(plane, guest);
    return NULL;
}

const char *rl_ci_run_publish(const rl_ci_request *r, rl_ps_ownership mode, rl_ci_position position)
{
    if (!r || !r->storage || mode != RL_PS_ISOLATED_FIXTURE)
        return "image_publication_owner";
    bool local = position == RL_CI_LOCAL_XY && r->grid[0] == 1 && r->grid[1] == 1;
    bool group = position == RL_CI_GROUP_XY && r->local_size == 1;
    if ((!local && !group) || r->grid[2] != 1)
        return "image_store_position";
    rl_ci_result result;
    const char *why = rl_ci_run(r, &result);
    if (why)
        return why;
    ps_plane plane = {
        .image.address = r->witness->level[1].view.address,
        .bytes = result.size, .packed = result.bytes
    };
    if (!result.bytes || result.size != r->bytes[1])
        why = "image_result";
    else
        why = ps_plane_stage_from(&plane, r->snapshot[1]);
    if (!why)
        why = pix1_lock();
    if (!why) {
        why = ci_publish_locked(r, &plane);
        rl_ps_versions_unlock();
    }
    free(plane.changes);
    free(result.bytes);
    return why;
}
