/**
 * @file input.h
 * @brief Host input onto the Atari 8-bit machine: the keyboard (POKEY's
 * scan, SHIFT, CONTROL and BREAK on KR2), the console keys (GTIA CONSOL),
 * joysticks (direction lines on the PIA, buttons on GTIA triggers), paddles
 * (POKEY pots, buttons on joystick lines). Joystick ports 3 and 4 and pots
 * 4-7 exist on the 400/800 only.
 *
 * Key codes are POKEY's KBCODE values without the SHIFT (bit 6) and
 * CONTROL (bit 7) bits (Atari OS manual keyboard code table).
 */
#ifndef RELIFT_A8_INPUT_H
#define RELIFT_A8_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#include "machine.h"

/** @brief Joystick direction bits (1 = pushed), the order of the PIA lines. */
enum rl_a8_stick { RL_A8_UP = 1u << 0, RL_A8_DOWN = 1u << 1, RL_A8_LEFT = 1u << 2, RL_A8_RIGHT = 1u << 3 };

/** @brief Some keys that have no ASCII character. */
enum rl_a8_key_code {
    RL_A8_KEY_RETURN = 0x0C, RL_A8_KEY_ESC = 0x1C, RL_A8_KEY_TAB = 0x2C, RL_A8_KEY_BACKSPACE = 0x34,
    RL_A8_KEY_HELP = 0x11, RL_A8_KEY_CAPS = 0x3C, RL_A8_KEY_INVERSE = 0x27
};

/** @brief Presses or releases the key with scan code (0-63) at cycle. */
void rl_a8_key(rl_a8_machine *m, uint64_t cycle, uint8_t code, bool down);
/** @brief Sets SHIFT and CONTROL at cycle. */
void rl_a8_modifiers(rl_a8_machine *m, uint64_t cycle, bool shift, bool control);
/** @brief Presses or releases BREAK at cycle (POKEY raises the BREAK IRQ on its next scan). */
void rl_a8_break(rl_a8_machine *m, uint64_t cycle, bool down);
/** @brief Sets the held console keys (RL_GTIA_START, RL_GTIA_SELECT, RL_GTIA_OPTION bits) at cycle. */
void rl_a8_console(rl_a8_machine *m, uint64_t cycle, uint8_t keys);
/** @brief Sets joystick port (0-3) directions (rl_a8_stick bits) and its button at cycle. */
void rl_a8_joystick(rl_a8_machine *m, uint64_t cycle, unsigned port, uint8_t dirs, bool button);
/** @brief Sets paddle index (0-7) to count (0-228; 228 = turned fully). */
void rl_a8_paddle(rl_a8_machine *m, unsigned index, uint8_t count);
/** @brief Presses or releases paddle index's button (0-7) at cycle. */
void rl_a8_paddle_button(rl_a8_machine *m, uint64_t cycle, unsigned index, bool down);
/**
 * @brief The key code and SHIFT state that type ASCII character ch, or -1
 * when no key types it. Letters type upper case unshifted (the OS default).
 */
int rl_a8_key_for_ascii(char ch, bool *shift);

#endif
