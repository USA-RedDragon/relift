#include "orbis_int.h"
#include "hle_handlers.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t contexts;
static uint32_t registered;

void rl_orbis_ajm_reset(void)
{
    pthread_mutex_lock(&lock);
    contexts = registered = 0;
    pthread_mutex_unlock(&lock);
}

uint64_t h_sceAjmInitialize(rl_orbis_call *k)
{
    if (k->a[0] || !k->a[1] || !rl_orbis_guest_accessible(k->a[1], 4, RL_VM_W))
        rl_orbis_stop("orbis-ajm", "sceAjmInitialize: unsupported options or invalid output");
    pthread_mutex_lock(&lock);
    uint32_t id = contexts + 1;
    uint32_t value = RL_HOST_BE ? __builtin_bswap32(id) : id;
    bool ok = id <= 32 && rl_orbis_write(k->a[1], &value, sizeof value);
    if (ok)
        contexts = id;
    pthread_mutex_unlock(&lock);
    if (!ok)
        rl_orbis_stop("orbis-ajm", "sceAjmInitialize: context limit or unwritable output");
    return 0;
}

uint64_t h_sceAjmModuleRegister(rl_orbis_call *k)
{
    uint32_t id = (uint32_t)k->a[0];
    if (!id || id > 32 || (uint32_t)k->a[1] || k->a[2])
        rl_orbis_stop("orbis-ajm", "sceAjmModuleRegister: unsupported context, codec or reserved word");
    uint32_t bit = UINT32_C(1) << (id - 1);
    pthread_mutex_lock(&lock);
    bool ok = id <= contexts && !(registered & bit);
    if (ok)
        registered |= bit;
    pthread_mutex_unlock(&lock);
    if (!ok)
        rl_orbis_stop("orbis-ajm", "sceAjmModuleRegister: unknown context or repeated registration");
    return 0;
}
