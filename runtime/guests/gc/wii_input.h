/** @file wii_input.h
 * @brief Wii controls in runtime port and snapshot terms.
 */
#ifndef RL_WII_INPUT_H
#define RL_WII_INPUT_H
#include "wii_remote.h"
#include <relift/ports.h>

typedef struct rl_wii_controls {
    rl_control_ref refs[4][32];
    float x[4], y[4];
    uint64_t last[4];
} rl_wii_controls;
void rl_wii_controls_init(rl_wii_controls *c);
enum rl_wii_extension rl_wii_controls_extension(unsigned player);
/** @brief Whether player's Wii Remote is turned on (setting wii.pN.remote; only Remote 1 by default). */
bool rl_wii_controls_remote(unsigned player);
void rl_wii_controls_sample(rl_wii_controls *c, unsigned player, const rl_input_snapshot *s, uint64_t ms,
                            rl_wii_input *out);
#endif
