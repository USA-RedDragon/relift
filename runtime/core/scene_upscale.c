/**
 * @file scene_upscale.c
 * @brief The ask to replace a game's own upscale pass (relift/scene_upscale.h): two copies of the description and an
 * atomic word naming the one published, so a hook's ask and the guest layer's read take no lock.
 */
#include "core.h"

#include <relift/frame.h>
#include <relift/scene_upscale.h>

#include <string.h>

/** @brief Guest frames an ask lasts. */
#define ASK_FRAMES 30u

static rl_scene_upscale g_copy[2];
/** @brief The published copy's index plus one, 0 for none; bit 8 set while a writer fills the other copy. */
static uint32_t g_published;
/** @brief rl_frame_count at the last ask. */
static uint64_t g_asked_at;

void rl_scene_upscale_ask(const rl_scene_upscale *d)
{
    __atomic_store_n(&g_asked_at, rl_frame_count(), __ATOMIC_RELAXED);
    uint32_t p = __atomic_load_n(&g_published, __ATOMIC_ACQUIRE);
    if ((p & 0xffu) && !memcmp(&g_copy[(p & 0xffu) - 1], d, sizeof *d))
        return;
    if (p & 0x100u)
        return;
    if (!__atomic_compare_exchange_n(&g_published, &p, p | 0x100u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    uint32_t next = (p & 0xffu) == 1 ? 1u : 0u;
    memcpy(&g_copy[next], d, sizeof *d);
    g_copy[next].program[sizeof g_copy[next].program - 1] = 0;
    __atomic_store_n(&g_published, next + 1, __ATOMIC_RELEASE);
}

bool rl_scene_upscale_asked(rl_scene_upscale *out)
{
    uint32_t p = __atomic_load_n(&g_published, __ATOMIC_ACQUIRE) & 0xffu;
    uint64_t now = rl_frame_count(), at = __atomic_load_n(&g_asked_at, __ATOMIC_RELAXED);
    if (!p || (now > at && now - at > ASK_FRAMES)) {
        memset(out, 0, sizeof *out);
        return false;
    }
    memcpy(out, &g_copy[p - 1], sizeof *out);
    return true;
}

void rl_scene_upscale_drop(void) { __atomic_store_n(&g_published, 0, __ATOMIC_RELEASE); }
