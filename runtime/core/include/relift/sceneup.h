/**
 * @file sceneup.h
 * @brief The scene upscale stage: a temporal upscaler (`picture.upscaler` fsr2, fsr3, fsr4, dlss, xess) run by a guest
 * GPU layer on its 3D scene before the game's UI, for a game that has no upscaler call of its own but whose camera the
 * layer found (relift/camfind.h). It reads the scene's colour and depth and the camera motion field frame generation
 * also reads (one field a frame), and writes the scene at the window's size; the layer then draws the UI there.
 * Without a camera the window's own spatial stage (post.h) runs as before.
 */
#ifndef RELIFT_SCENEUP_H
#define RELIFT_SCENEUP_H

#include <relift/abi_core.h>
#include <relift/post.h>
#include <relift/upscale.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The temporal choice the stage runs (the setting as it is), or RL_UPSCALE_OFF for none. */
RL_RUNTIME_API uint32_t rl_sceneup_choice(void);

/**
 * @brief The size the stage writes for a w by h scene shown in a window win_w by win_h (the picture's size where the
 * window shows it, 0 when unknown): the window's at `picture.upscale_scale` 0, else the scene times the scale. False
 * when that is no larger than the scene (nothing to upscale).
 */
RL_RUNTIME_API bool rl_sceneup_size(uint32_t w, uint32_t h, uint32_t win_w, uint32_t win_h, uint32_t *out_w,
                                    uint32_t *out_h);

/** @brief The size the window last showed the picture at (post.h's presenter sets it), 0 by 0 before. */
RL_RUNTIME_API void rl_sceneup_window(uint32_t *w, uint32_t *h);

/**
 * @brief Save the original scene crop just before UI that cannot draw at native size. Only that fallback needs
 * this copy. guest is the UNORM view of the sRGB target, in GENERAL layout with transfer reads ordered.
 */
RL_RUNTIME_API bool rl_sceneup_save_ui(rl_upscaler *u, uint64_t cmd, const rl_upscale_image *guest, rl_upscale_rect crop);

/**
 * @brief After native UI blending, replace the game's last sRGB-to-UNORM draw in place. The view of native is
 * RGBA8 UNORM, in GENERAL layout; the caller orders it after UI and before presentation. Pass the same guest
 * view after a successful save to composite just the changed pixels, or NULL for native UI alone.
 */
RL_RUNTIME_API bool rl_sceneup_finish(rl_upscaler *u, uint64_t cmd, const rl_upscale_image *native,
                                      const rl_upscale_image *guest);

/** @brief Whether anything wants the camera motion field this frame: frame generation or the scene upscale stage. */
RL_RUNTIME_API bool rl_motion_wanted(void);

#ifdef __cplusplus
}
#endif

#endif
