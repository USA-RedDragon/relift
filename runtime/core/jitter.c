/**
 * @file jitter.c
 * @brief The temporal upscaler's camera jitter (relift/jitter.h): the sequence, and the offer a stage makes, kept in
 * one atomic word so hooks read it without a lock.
 */
#include "core.h"

#include <relift/frame.h>
#include <relift/jitter.h>
#include <relift/settings.h>
#include <relift/upscale.h>

#include <string.h>

/** @brief Guest frames an offer lasts: the guest runs a few frames ahead of the stage that upscales them. */
#define OFFER_FRAMES 30u

/** @brief The offer: the render size (16 bits each) and the phases; 0 for none. */
static uint64_t g_offer;
/** @brief rl_frame_count when the offer was last made. */
static uint64_t g_offered_at;

float rl_jitter_halton(uint32_t index, uint32_t base)
{
    if (base < 2)
        return 0.0f;
    float f = 1.0f, r = 0.0f;
    for (uint32_t i = index; i > 0; i /= base) {
        f /= (float)base;
        r += f * (float)(i % base);
    }
    return r;
}

void rl_jitter_pixels(uint64_t frame, uint32_t phases, float out[2])
{
    uint32_t i = (uint32_t)(frame % (phases ? phases : 1u)) + 1u;
    out[0] = rl_jitter_halton(i, 2) - 0.5f;
    out[1] = rl_jitter_halton(i, 3) - 0.5f;
}

uint32_t rl_jitter_phases(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh)
{
    if (!rw || !rh)
        return 8;
    double area = (double)ow * (double)oh / ((double)rw * (double)rh);
    double n = 8.0 * area + 0.5;
    return n < 8.0 ? 8u : n > 64.0 ? 64u : (uint32_t)n;
}

void rl_jitter_offer(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh)
{
    if (!rw || !rh || rw > 0xffffu || rh > 0xffffu) {
        rl_jitter_withdraw();
        return;
    }
    uint32_t choice = rl_upscale_resolve(rl_setting_enum("picture.upscaler"), true, false);
    uint32_t phases = choice == RL_UPSCALE_SMAA_T2X ? 2 : rl_jitter_phases(rw, rh, ow, oh);
    uint64_t v = (uint64_t)rw | (uint64_t)rh << 16 | (uint64_t)phases << 32;
    __atomic_store_n(&g_offered_at, rl_frame_count(), __ATOMIC_RELAXED);
    __atomic_store_n(&g_offer, v, __ATOMIC_RELEASE);
}

void rl_jitter_withdraw(void) { __atomic_store_n(&g_offer, 0, __ATOMIC_RELEASE); }

bool rl_jitter_now(rl_jitter *out)
{
    memset(out, 0, sizeof *out);
    uint64_t v = __atomic_load_n(&g_offer, __ATOMIC_ACQUIRE);
    uint64_t now = rl_frame_count(), at = __atomic_load_n(&g_offered_at, __ATOMIC_RELAXED);
    if (!v || (now > at && now - at > OFFER_FRAMES))
        return false;
    out->width = (uint32_t)(v & 0xffffu);
    out->height = (uint32_t)(v >> 16 & 0xffffu);
    out->phases = (uint32_t)(v >> 32);
    if (out->phases == 2)
        out->pixels[0] = out->pixels[1] = now & 1 ? -0.25f : 0.25f;
    else
        rl_jitter_pixels(now, out->phases, out->pixels);
    out->ndc[0] = 2.0f * out->pixels[0] / (float)out->width;
    out->ndc[1] = 2.0f * out->pixels[1] / (float)out->height;
    return true;
}
