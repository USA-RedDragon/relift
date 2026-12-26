#ifndef RELIFT_ORBIS_AGC_TESS_H
#define RELIFT_ORBIS_AGC_TESS_H

#include <stdint.h>

typedef struct rl_orbis_agc_tess_state {
    uint64_t factor_base;
    uint32_t factor_size;
    uint16_t granularity, buffering;
} rl_orbis_agc_tess_state;

/** @brief Restore the base PS5 tessellation configuration at process start. */
void rl_orbis_agc_tess_reset(void);
/** @brief Retrieve a synchronized copy of the guest's tessellation settings. */
rl_orbis_agc_tess_state rl_orbis_agc_tess_get(void);

#endif
