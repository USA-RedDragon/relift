/** @file wii_remote.h
 * @brief State of one emulated Wii Remote, independent of its transport.
 */
#ifndef RL_WII_REMOTE_H
#define RL_WII_REMOTE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum rl_wii_extension { RL_WII_BARE, RL_WII_NUNCHUK, RL_WII_CLASSIC };
typedef struct rl_wii_input {
    uint16_t buttons, classic;
    uint16_t accel[3], nunchuk[3];
    uint8_t lx, ly, rx, ry, lt, rt, cz;
    bool visible;
    int x, y;
} rl_wii_input;

typedef struct rl_wii_remote {
    rl_wii_input input;
    enum rl_wii_extension extension;
    uint8_t mode, leds, last[22];
    bool continuous, rumble, ir, speaker, muted, legacy;
    uint8_t eeprom[0x1700], ext[256], camera[256], sound[256];
    uint16_t address, remaining;
    uint8_t bank;
    int predictor, step;
    unsigned rate, frames;
    int16_t samples[40];
} rl_wii_remote;

void rl_wii_remote_init(rl_wii_remote *r, enum rl_wii_extension ext);
/** @brief Input and output start with the report ID. Zero means no reply. */
size_t rl_wii_remote_output(rl_wii_remote *r, const uint8_t *p, size_t n, uint8_t out[22]);
size_t rl_wii_remote_poll(rl_wii_remote *r, uint8_t out[22]);
#endif