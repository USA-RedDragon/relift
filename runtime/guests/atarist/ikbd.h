/**
 * @file ikbd.h
 * @brief The ST's intelligent keyboard controller (HD6301 with Atari's ROM)
 * as a high-level model of its documented serial protocol. Atari's ROM is not
 * shipped, so nothing here executes it.
 *
 * Commands arrive from the keyboard ACIA's transmitter (rl_ikbd_command_byte
 * with the time the start bit went out; the byte is complete 1.28 ms later,
 * 10 bits at 7812.5 baud). Output bytes wait in a queue and are handed to the
 * ACIA's receiver one per 1.28 ms. Implemented: reset ($80 $01, answered by
 * $F1 after RL_IKBD_RESET_NS), the mouse in relative, absolute and keycode
 * modes with button action, threshold, scale, origin, position load and
 * interrogation, joysticks in event and interrogation modes (monitoring and
 * keycode modes are accepted and answered as interrogation), time of day,
 * pause and resume, mouse and joystick disable, the status inquiries
 * ($87-$9A), memory read (answered with zeros) and the ignored memory load
 * and execute.
 *
 * Unmeasured: RL_IKBD_RESET_NS is a stand-in for the HD6301's self-test
 * time, and the response delay of a command is zero.
 */
#ifndef RELIFT_ATARIST_IKBD_H
#define RELIFT_ATARIST_IKBD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "acia6850.h"
#include "ser.h"

#define RL_IKBD_BYTE_NS 1280000u
#define RL_IKBD_RESET_NS 20000000u
#define RL_IKBD_FIFO 256u
#define RL_IKBD_RX 32u

#define RL_IKBD_JOY_UP 0x01u
#define RL_IKBD_JOY_DOWN 0x02u
#define RL_IKBD_JOY_LEFT 0x04u
#define RL_IKBD_JOY_RIGHT 0x08u
#define RL_IKBD_JOY_FIRE 0x80u

#define RL_IKBD_BUTTON_RIGHT 0x01u
#define RL_IKBD_BUTTON_LEFT 0x02u

typedef enum rl_ikbd_mouse_mode {
    RL_IKBD_MOUSE_RELATIVE = 0,
    RL_IKBD_MOUSE_ABSOLUTE = 1,
    RL_IKBD_MOUSE_KEYCODE = 2,
} rl_ikbd_mouse_mode;

typedef enum rl_ikbd_joy_mode {
    RL_IKBD_JOY_EVENT = 0,
    RL_IKBD_JOY_INTERROGATE = 1,
    RL_IKBD_JOY_MONITOR = 2,
    RL_IKBD_JOY_KEYCODE = 3,
    RL_IKBD_JOY_DISABLED = 4,
} rl_ikbd_joy_mode;

typedef struct rl_ikbd {
    uint8_t fifo[RL_IKBD_FIFO];
    unsigned head, count;
    uint64_t next_tx;
    struct {
        uint64_t ready;
        uint8_t byte;
    } rx[RL_IKBD_RX];
    unsigned rx_head, rx_count;
    bool reset_pending;
    uint64_t reset_at;
    uint8_t cmd, have, want;
    uint8_t args[134];
    uint8_t mouse_mode;
    bool mouse_off;
    uint8_t joy_mode;
    uint8_t joy_rate;
    uint8_t btn_action;
    uint8_t th[2], scale[2], delta[2];
    uint16_t abs_max[2], abs_pos[2];
    bool origin_top;
    int32_t acc[2];
    uint8_t buttons;
    uint8_t btn_events;
    bool btn_changed;
    uint8_t joy[2];
    bool paused;
    uint8_t tod[6];
    uint64_t tod_at;
} rl_ikbd;

/** Power on: defaults, and the $F1 of the self test is queued after RL_IKBD_RESET_NS from ns. */
void rl_ikbd_reset(rl_ikbd *k, uint64_t ns);
/** A byte whose start bit left the keyboard ACIA at ns. */
void rl_ikbd_command_byte(rl_ikbd *k, uint64_t ns, uint8_t byte);
/** Runs to ns: finishes received bytes, hands queued output to the ACIA's receiver. */
void rl_ikbd_run(rl_ikbd *k, uint64_t ns, rl_acia *kbd);
/** The earliest time after ns the IKBD does something by itself, UINT64_MAX when idle. */
uint64_t rl_ikbd_next_event(const rl_ikbd *k, uint64_t ns);

/** Host input. scancode is the ST key code (1-$72); a release sends it with bit 7 set. */
void rl_ikbd_key(rl_ikbd *k, uint64_t ns, uint8_t scancode, bool down);
/** Relative mouse movement in counts, y down. */
void rl_ikbd_mouse_move(rl_ikbd *k, uint64_t ns, int dx, int dy);
/** Mouse buttons, RL_IKBD_BUTTON_*. */
void rl_ikbd_mouse_buttons(rl_ikbd *k, uint64_t ns, uint8_t buttons);
/** Joystick port 0 or 1, RL_IKBD_JOY_* bits. */
void rl_ikbd_joystick(rl_ikbd *k, uint64_t ns, unsigned port, uint8_t bits);

void rl_ikbd_save(const rl_ikbd *k, rl_stw *w);
bool rl_ikbd_load(rl_ikbd *k, rl_str *r);

#endif
