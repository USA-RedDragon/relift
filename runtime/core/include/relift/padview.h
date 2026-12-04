/**
 * @file padview.h
 * @brief What a settings page needs to show a binding on a controller picture (padart.h): which control of the
 * picture a binding's host inputs name, and the words the picture's own pad uses for them. A presenter draws the
 * picture itself; this is the part every presenter shares.
 */
#ifndef RELIFT_PADVIEW_H
#define RELIFT_PADVIEW_H

#include <relift/padart.h>

#include <stdbool.h>
#include <stddef.h>

/** @brief The most controls one binding can point at on a picture. */
#define RL_PADVIEW_TARGETS 8

/** @brief A control of a picture a binding points at. */
typedef struct rl_padview_target {
    /** @brief The control (the id after `ctl-`): what to highlight. It has shapes when the picture's control has_hit. */
    char id[32];
    /** @brief The control whose anchor a callout starts at (the id after `anchor-`); the same as id unless the picture has no shape for it. */
    char anchor[32];
} rl_padview_target;

/**
 * @brief The controls of model's picture that the host inputs of a binding text name, in the order the text gives
 * them, without repeats. The keyboard and mouse picture reads `key:` and `mouse:` inputs; every other picture reads
 * `gamepad` inputs (a stick's axes and its press are one control, a d-pad direction is the picture's own arm when it
 * has one and the whole d-pad when it does not). Inputs the picture has no control for are left out. Returns how many
 * it wrote (at most max).
 */
RL_RUNTIME_API unsigned rl_padview_targets(unsigned model, const char *binding, rl_padview_target *out, unsigned max);

/**
 * @brief The word for a `gamepad:` input in the picture's own names ("B" for east on an Xbox pad, "Circle" on a
 * DualShock 4, "A" on a Pro pad); the generic word when the picture has no such control. token is the input's
 * name ("east", "left_x-"). Always writes a word.
 */
RL_RUNTIME_API void rl_padview_pad_word(unsigned model, const char *token, char *out, size_t n);

/**
 * @brief The word for a `mouse:` input of a binding ("Left click", "Mouse back"); mouse movement (look_x, look_y) is
 * "Mouse". An unknown name gives "Mouse <name>". Always writes a word.
 */
RL_RUNTIME_API void rl_padview_mouse_word(const char *name, char *out, size_t n);

/** @brief The picture's name on its card: "Xbox One pad", "Xbox Series pad", "Keyboard and mouse". */
RL_RUNTIME_API const char *rl_padview_name(unsigned model);

#endif
