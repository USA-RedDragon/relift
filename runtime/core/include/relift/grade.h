/**
 * @file grade.h
 * @brief The picture grade: one pass of the core picture pipeline (post.c) that changes the window's picture the way a
 * colour grade does, in display (sRGB) values: sharpening, exposure with a shoulder that keeps white at white, levels,
 * lift, gain and gamma per channel, contrast, a film curve, saturation and vibrance. The player picks a built-in look
 * with the setting `picture.grade`; a game's mod supplies its own looks by asking for a grade each frame
 * (rl_grade_ask), which wins over the setting while it keeps asking. Every grade changes the picture from the
 * console's; neutral parameters leave it as it is.
 */
#ifndef RELIFT_GRADE_H
#define RELIFT_GRADE_H

#include <relift/abi_core.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Choices of the `picture.grade` setting. */
enum { RL_GRADE_OFF, RL_GRADE_WARM, RL_GRADE_COOL };

/** @brief The numbers of a grade. rl_grade_neutral gives the ones that change nothing. */
typedef struct rl_grade {
    /** @brief Display-space exposure: 1 none; above 1 brightens with a shoulder (white stays white). */
    float exposure;
    /** @brief Input levels in 0..255 steps: black point and white point. */
    float levels[2];
    /** @brief Per-channel lift (1 none): raises darks toward the channel's white. */
    float lift[3];
    /** @brief Per-channel gamma (1 none): above 1 brightens midtones. */
    float gamma[3];
    /** @brief Per-channel gain (1 none): a multiplier. */
    float gain[3];
    /** @brief Contrast around mid grey (0 none, negative flattens). */
    float contrast;
    /** @brief Saturation (1 none). */
    float saturation;
    /** @brief Vibrance (0 none): extra saturation where a pixel is least saturated. */
    float vibrance;
    /** @brief A film curve's share (0 none): midtones toward an S curve. */
    float film;
    /** @brief Sharpening (0 none), from the four neighbours. */
    float sharpness;
} rl_grade;

/** @brief Sets g to the grade that changes nothing. */
static inline void rl_grade_neutral(rl_grade *g)
{
    *g = (rl_grade){ .exposure = 1, .levels = { 0, 255 }, .lift = { 1, 1, 1 }, .gamma = { 1, 1, 1 },
                     .gain = { 1, 1, 1 }, .saturation = 1 };
}

/**
 * @brief Asks for the grade g from this frame on (copied); it lapses 30 guest frames after the last ask, so a mod whose
 * look is switched off stops asking and the player's `picture.grade` applies again. Cheap when g is the one asked for
 * last: a mod may call it from a hook every frame. Any thread.
 */
RL_RUNTIME_API void rl_grade_ask(const rl_grade *g);

/** @brief Forgets the ask at once (tests, a guest layer's reset). */
RL_RUNTIME_API void rl_grade_drop(void);

#ifdef __cplusplus
}
#endif

#endif
