#ifndef RELIFT_NEOGEO_YM2610_TABLES_H
#define RELIFT_NEOGEO_YM2610_TABLES_H

#include <stdint.h>

extern const uint16_t ym2610_sin_table[256];
extern const uint16_t ym2610_power_table[256];
extern const uint32_t ym2610_increment_table[64];
extern const uint8_t ym2610_detune_table[128];
extern const uint8_t ym2610_lfo_pm_shifts[64];
extern const int16_t ym2610_ssg_amplitudes[32];
extern const uint16_t ym2610_adpcm_a_steps[49];

#endif
