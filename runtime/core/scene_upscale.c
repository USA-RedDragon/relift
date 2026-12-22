/**
 * @file scene_upscale.c
 * @brief The ask to replace a game's own upscale pass (relift/scene_upscale.h): two copies of the description and an
 * atomic word naming the one published, so a hook's ask and the guest layer's read take no lock.
 */
#include "core.h"

#include <relift/frame.h>
#include <relift/hwprofile.h>
#include <relift/jitter.h>
#include <relift/scene_upscale.h>
#include <relift/settings.h>
#include <relift/upscale.h>

#include <math.h>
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
    rl_log(RL_LOG_INFO, "upscale", "a mod asks for the game's upscale pass %.*s to be replaced (game share %.2f)",
           (int)sizeof d->program, d->program, (double)d->game_share);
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

float rl_upscale_lod_bias_for(uint32_t choice, float share, float game_share)
{
    if (!(game_share > 0.0f) || !(share > 0.0f))
        return 0.0f;
    float b = log2f(share / game_share);
    if (choice == RL_UPSCALE_DLSS)
        return b - 1.0f;
    if (choice == RL_UPSCALE_FSR2 || choice == RL_UPSCALE_FSR3 || choice == RL_UPSCALE_TAA ||
        choice == RL_UPSCALE_ASR || choice == RL_UPSCALE_SGSR2 || choice == RL_UPSCALE_SMAA_T2X)
        return share < game_share ? b : 0.0f;
    return 0.0f;
}

float rl_upscale_lod_bias(void)
{
    rl_scene_upscale d;
    rl_jitter j;
    if (!rl_scene_upscale_asked(&d) || !(d.game_share > 0.0f) || !rl_jitter_now(&j))
        return 0.0f;
    float share = rl_upscale_share();
    if (!(share > 0.0f))
        share = d.game_share;
    return rl_upscale_lod_bias_for(rl_setting_enum("picture.upscaler"), share, d.game_share);
}

void rl_scene_upscale_drop(void) { __atomic_store_n(&g_published, 0, __ATOMIC_RELEASE); }
