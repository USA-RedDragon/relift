/**
 * @file scenein.h
 * @brief What a temporal upscaler needs from a game that has no upscaler of its own to give it (upscale.h's
 * camera_motion and color_transfer): the camera's motion vectors made from depth (shaders/cammotion.comp), and the
 * result decoded into the game's output for a colour transfer other than linear (shaders/decode.comp). Private to
 * the core.
 */
#ifndef RELIFT_CORE_SCENEIN_H
#define RELIFT_CORE_SCENEIN_H

#include "ffx.h"

#include <relift/upscale.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief The two passes and their images on one device. */
typedef struct rl_scenein rl_scenein;

/** @brief Whether in's colour transfer needs the decode pass (a known transfer other than linear). */
static inline bool rl_scenein_decodes(const rl_upscale_inputs *in)
{
    return in->color_transfer != RL_UPSCALE_TRANSFER_LINEAR && in->color_transfer < RL_UPSCALE_TRANSFERS;
}

/** @brief Starts the passes on device d; NULL when they cannot (the log says why). */
rl_scenein *rl_scenein_new(const rl_post_device *d);

/**
 * @brief Records what in asks for ahead of the upscaler into cmd, with barriers after it, and fills *stage with the
 * inputs the upscaler then takes: in itself, with the camera's motion vectors as its motion (in->camera_motion
 * with depth and no motion vectors), a sampled RGBA16F copy of the colour when expand is true, and, for a
 * colour transfer other than linear, an image of the out rectangle's size as its output. False
 * when it recorded nothing (no descriptor set left, or the sizes changed while records are pending): retire after
 * the GPU is done.
 */
bool rl_scenein_before(rl_scenein *s, uint64_t cmd, const rl_upscale_inputs *in, rl_upscale_inputs *stage, bool expand);

/**
 * @brief Records what comes after the upscaler for in into cmd: for a colour transfer other than linear, the barrier after the upscaler's
 * writes and the decoded picture into in->out over in->out_rect. False when it recorded nothing.
 */
bool rl_scenein_after(rl_scenein *s, uint64_t cmd, const rl_upscale_inputs *in);

/** @brief The final sRGB sample after native UI draws (sceneup.h). */
bool rl_scenein_finish(rl_scenein *s, uint64_t cmd, const rl_upscale_image *native, const rl_upscale_image *guest);
/** @brief Save the crop for the optional UI difference (sceneup.h). */
bool rl_scenein_save_ui(rl_scenein *s, uint64_t cmd, const rl_upscale_image *guest, rl_upscale_rect crop);

/** @brief Says the GPU has finished everything recorded so far. */
void rl_scenein_retire(rl_scenein *s);

/** @brief The records that follow go into batch slot's descriptor pool (made on first use). */
void rl_scenein_slot(rl_scenein *s, uint32_t slot);

/** @brief The GPU has finished the batch of slot: resets only that slot's pool. */
void rl_scenein_retire_slot(rl_scenein *s, uint32_t slot);

/** @brief Frees s (the device must be idle for it); NULL does nothing. */
void rl_scenein_free(rl_scenein *s);

#endif
