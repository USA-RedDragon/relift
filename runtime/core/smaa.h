/**
 * @file smaa.h
 * @brief SMAA 1x and T2x quality presets (SMAA.hlsl SMAA_PRESET_*) by picture.aa_quality.
 * Low and medium skip the diagonal and corner passes.
 */
#ifndef RELIFT_CORE_SMAA_H
#define RELIFT_CORE_SMAA_H

#include <stdbool.h>
#include <stdint.h>

static const struct {
    float threshold;
    int32_t steps, diag_steps, corner;
    bool fast;
} g_smaa[] = {
    { 0.15f, 4, 0, 0, true },
    { 0.1f, 8, 0, 0, true },
    { 0.1f, 16, 8, 25, false },
    { 0.05f, 32, 16, 25, false },
};

#endif
