#include "agc_tess.h"
#include "hle_handlers.h"
#include "orbis_int.h"

static pthread_mutex_t tess_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_orbis_agc_tess_state tess;

void rl_orbis_agc_tess_reset(void)
{
    pthread_mutex_lock(&tess_lock);
    tess = (rl_orbis_agc_tess_state){ .factor_base = UINT64_C(0xff0000000), .factor_size = 0x20000 };
    pthread_mutex_unlock(&tess_lock);
}

rl_orbis_agc_tess_state rl_orbis_agc_tess_get(void)
{
    pthread_mutex_lock(&tess_lock);
    rl_orbis_agc_tess_state value = tess;
    pthread_mutex_unlock(&tess_lock);
    return value;
}

/** @brief Stores a mapped factor ring in a known configuration.
 * obSCEne de5efc40 report-20261013-172400.log:19548-19562 records retail
 * acceptance at sizes 0x3fff8 and 0x40000 without changing the ring prefix.
 */
uint64_t h_sceAgcDriverSetTFRing(rl_orbis_call *k)
{
    uint64_t base = k->a[0];
    uint32_t size = (uint32_t)k->a[1];
    bool known_size = size == 0x20000 || size == 0x1b000 || size == 0x3fff8 || size == 0x40000;
    if (!base || (base & 255) || !known_size || !rl_orbis_guest_accessible(base, size, RL_VM_R | RL_VM_W))
        rl_orbis_stop("orbis-agc", "sceAgcDriverSetTFRing: unsupported ring size, alignment or mapping");
    pthread_mutex_lock(&tess_lock);
    tess.factor_base = base;
    tess.factor_size = size;
    pthread_mutex_unlock(&tess_lock);
    return 0;
}

uint64_t h_sceAgcDriverSetHsOffchipParam(rl_orbis_call *k)
{
    pthread_mutex_lock(&tess_lock);
    tess.granularity = (uint16_t)(k->a[0] & 3);
    tess.buffering = (uint16_t)(k->a[1] & 511);
    pthread_mutex_unlock(&tess_lock);
    return 0;
}
