/**
 * @file srv_hid.h
 * @brief hid:USER's shared memory as the input layer feeds it (srv_hid.c).
 */
#ifndef RELIFT_3DS_SRV_HID_H
#define RELIFT_3DS_SRV_HID_H

#include "ctr.h"

#include <relift/ports.h>
#include <relift/screens.h>

/** @brief Copy CFG block 0x40000 if hid:SPVR wrote it during this boot. */
bool ctr_hid_touch_calibration(uint8_t data[16]);

/** @brief The native ports of the 3DS (ports_gen.c, generated from relift-input): p1 and touch. */
extern const rl_port_decl rl_3ds_ports[];
/** @brief Number of entries of rl_3ds_ports. */
extern const uint32_t rl_3ds_ports_count;

/** @name The console's button bits in the pad state (3dbrew, HID Shared Memory). */
/** @{ */
enum {
    CTR_KEY_A = 1u << 0,
    CTR_KEY_B = 1u << 1,
    CTR_KEY_SELECT = 1u << 2,
    CTR_KEY_START = 1u << 3,
    CTR_KEY_DRIGHT = 1u << 4,
    CTR_KEY_DLEFT = 1u << 5,
    CTR_KEY_DUP = 1u << 6,
    CTR_KEY_DDOWN = 1u << 7,
    CTR_KEY_R = 1u << 8,
    CTR_KEY_L = 1u << 9,
    CTR_KEY_X = 1u << 10,
    CTR_KEY_Y = 1u << 11,
    CTR_KEY_ZL = 1u << 14,
    CTR_KEY_ZR = 1u << 15,
    CTR_KEY_CSTICK_RIGHT = 1u << 24,
    CTR_KEY_CSTICK_LEFT = 1u << 25,
    CTR_KEY_CSTICK_UP = 1u << 26,
    CTR_KEY_CSTICK_DOWN = 1u << 27,
    CTR_KEY_EXTRA = CTR_KEY_ZL | CTR_KEY_ZR | CTR_KEY_CSTICK_LEFT | CTR_KEY_CSTICK_RIGHT | CTR_KEY_CSTICK_UP | CTR_KEY_CSTICK_DOWN,
    CTR_KEY_CPAD_RIGHT = 1u << 28,
    CTR_KEY_CPAD_LEFT = 1u << 29,
    CTR_KEY_CPAD_UP = 1u << 30,
    CTR_KEY_CPAD_DOWN = 1u << 31
};
/** @} */

/** @brief What the player holds in one HID sample. */
typedef struct ctr_hid_input {
    /** @brief CTR_KEY_* pressed, the Circle Pad and C-stick direction bits included. */
    uint32_t keys;
    /** @brief The Circle Pad, -156 to 156 on each axis (up and right positive). */
    int16_t circle_x, circle_y;
    int16_t cstick_x, cstick_y;
    /** @brief The pen on the bottom screen at pixel (touch_x, touch_y) of 320 by 240. */
    bool touch;
    uint16_t touch_x, touch_y;
} ctr_hid_input;

/**
 * @brief The pen the screens mapped from the window (rl_screens_touch): down on the bottom screen it is the touch of
 * the next polls, active elsewhere it holds the touch port off, idle it leaves the touch port to the input layer.
 */
void ctr_hid_pen(rl_screens_pen pen);

/** @brief The HID sample of the input layer now (relift's ports p1 and touch, and the pen ctr_hid_pen gave). */
ctr_hid_input ctr_hid_poll(void);
ctr_hid_input ctr_hid_extra(void);

/**
 * @brief One HID sample into the shared memory: the pad and touch rings, and the accelerometer and gyroscope rings
 * when enabled, with their tick stamps, then the pad, accelerometer and gyroscope events. Called with the kernel lock
 * held, by the HID clock, or by a test.
 */
void ctr_hid_sample(const ctr_hid_input *in);

/** @brief Whether the HID clock (a host thread at the console's frame rate) starts at GetIPCHandles; tests turn it off. */
void ctr_hid_set_clock(bool on);

/** @brief The service's copy of the HID shared memory (what the last sample wrote), NULL before GetIPCHandles. */
uint8_t *ctr_hid_shared(void);

#endif
