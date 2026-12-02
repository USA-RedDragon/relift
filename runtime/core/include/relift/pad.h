/**
 * @file pad.h
 * @brief The game pads: the guest layer publishes each player's pad when it makes the state the game reads (after key
 * bindings and the input script, before pad filters), and anyone (a mod's hook) reads it, lock-free. Pad filters
 * (rl_pad_filter_add) change the state the guest gets, so a mod can keep a button from the game.
 *
 * The button names are a game pad's with four face buttons, two shoulders, two triggers, two sticks that click,
 * plus, minus and a d-pad. A guest whose pad has fewer controls publishes the ones it has under the nearest names
 * (start as RL_PAD_PLUS, select as RL_PAD_MINUS).
 */
#ifndef RELIFT_PAD_H
#define RELIFT_PAD_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Players whose pads are published. */
#define RL_PAD_PLAYERS 8

/** @brief Buttons, bits of rl_pad_state.buttons. */
enum rl_pad_button {
    RL_PAD_A = 1u << 0,
    RL_PAD_B = 1u << 1,
    RL_PAD_X = 1u << 2,
    RL_PAD_Y = 1u << 3,
    /** @brief The left stick pressed in. */
    RL_PAD_LSTICK = 1u << 4,
    /** @brief The right stick pressed in. */
    RL_PAD_RSTICK = 1u << 5,
    RL_PAD_L = 1u << 6,
    RL_PAD_R = 1u << 7,
    RL_PAD_ZL = 1u << 8,
    RL_PAD_ZR = 1u << 9,
    RL_PAD_PLUS = 1u << 10,
    RL_PAD_MINUS = 1u << 11,
    RL_PAD_LEFT = 1u << 12,
    RL_PAD_UP = 1u << 13,
    RL_PAD_RIGHT = 1u << 14,
    RL_PAD_DOWN = 1u << 15
};

/** @brief Every button bit. */
#define RL_PAD_ALL 0xffffu

/** @brief One player's pad. */
typedef struct rl_pad_state {
    /** @brief The guest sees a pad connected for this player. */
    bool connected;
    /** @brief Buttons held, a mask of enum rl_pad_button. */
    uint32_t buttons;
    /** @brief The left stick, -1 to 1, right and up positive. */
    float lx, ly;
    /** @brief The right stick, -1 to 1, right and up positive. */
    float rx, ry;
} rl_pad_state;

/** @brief Publishes player's pad (0 is player 1) as the guest now reads it. Called by the guest layer; one writer. */
RL_RUNTIME_API void rl_pad_publish(uint32_t player, const rl_pad_state *s);
/** @brief The pad of player (0 is player 1) last published; all zero (not connected) before any or for no such player. Lock-free. */
RL_RUNTIME_API rl_pad_state rl_pad_read(uint32_t player);

/**
 * @brief A pad filter: changes the state pad of player before the guest sees it, so a mod can take a button or a
 * stick for itself (clear it) or press one. pad holds what the key bindings and the input script give, after the
 * filters added before this one. It runs on the guest layer's input thread each time the guest layer makes a pad
 * state, not on a guest thread: it must not block or touch guest memory, and shares state with hooks through atomics.
 */
typedef void rl_pad_filter_fn(uint32_t player, rl_pad_state *pad, void *user);

/** @brief Most pad filters. */
#define RL_PAD_FILTERS_MAX 32u

/**
 * @brief Adds a pad filter. With mod 0 or more, the filter runs only while the bundled mod of that index is on
 * (rl_mod_on); with -1 always. Returns 0, or -1 when RL_PAD_FILTERS_MAX are added.
 */
RL_RUNTIME_API int rl_pad_filter_add(rl_pad_filter_fn *fn, void *user, int32_t mod);

/**
 * @brief Runs the pad filters that are on, in the order they were added, on s, the state the guest layer is about to
 * give the guest for player. rl_pad_publish keeps the state before the filters: rl_pad_read is what the player holds.
 */
RL_RUNTIME_API void rl_pad_filter(uint32_t player, rl_pad_state *s);

/** @brief Removes every pad filter (tests). */
RL_RUNTIME_API void rl_pad_filters_reset(void);

#ifdef __cplusplus
}
#endif

#endif
