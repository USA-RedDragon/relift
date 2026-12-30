#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"

static pthread_mutex_t uds_lock = PTHREAD_MUTEX_INITIALIZER;
static struct uds_state {
    uint64_t pool_size, event;
    uint32_t handles, contexts, handle_floor;
    uint64_t live_contexts[1024], live_handles[1024];
    uint32_t live_count;
    bool initialized;
} uds;

void rl_orbis_uds_reset(void)
{
    pthread_mutex_lock(&uds_lock);
    uds = (struct uds_state){0};
    pthread_mutex_unlock(&uds_lock);
}

static _Noreturn void uds_stop(const char *name)
{
    rl_orbis_stop("orbis-np-uds", "%s: unsupported local UDS state or arguments", name);
}

uint64_t h_sceNpUniversalDataSystemInitialize(rl_orbis_call *k)
{
    const char *name = "sceNpUniversalDataSystemInitialize";
    if (!(k->a[0] | k->a[1] | k->a[2] | k->a[3] | k->a[4] | k->a[5]))
        return UINT32_C(0x80553118);
    if (!k->a[0] || (k->a[0] & 7) || !rl_orbis_guest_accessible(k->a[0], 16, RL_VM_R) ||
        rl_orbis_ld64(k->a[0]) != 16)
        uds_stop(name);
    uint64_t size = rl_orbis_ld64(k->a[0] + 8);
    if (size != 0x40000 && !rl_orbis_local_control(name))
        uds_stop(name);
    pthread_mutex_lock(&uds_lock);
    bool repeat = uds.initialized;
    if (!repeat) {
        uds.initialized = true;
        uds.pool_size = size;
    }
    pthread_mutex_unlock(&uds_lock);
    return repeat ? UINT32_C(0x80553118) : 0;
}

static uint64_t uds_id(rl_orbis_call *k, bool context, const char *name)
{
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], 4, RL_VM_W))
        uds_stop(name);
    pthread_mutex_lock(&uds_lock);
    uint32_t *count = context ? &uds.contexts : &uds.handles;
    if (!uds.initialized || *count == UINT16_MAX) {
        pthread_mutex_unlock(&uds_lock);
        uds_stop(name);
    }
    if (context && !rl_orbis_user_service_initialized()) {
        pthread_mutex_unlock(&uds_lock);
        return UINT32_C(0x80960002);
    }
    uint32_t id = (context ? 0x40000u : 0x20000u) + *count + 1;
    if (RL_HOST_BE)
        id = __builtin_bswap32(id);
    bool ok = rl_orbis_write(k->a[0], &id, sizeof id);
    if (ok) {
        uint64_t *live = context ? uds.live_contexts : uds.live_handles;
        live[*count / 64] |= UINT64_C(1) << (*count % 64);
        ++uds.live_count;
        ++*count;
    }
    pthread_mutex_unlock(&uds_lock);
    if (!ok)
        uds_stop(name);
    return 0;
}

uint64_t h_sceNpUniversalDataSystemCreateContext(rl_orbis_call *k)
{
    const char *name = "sceNpUniversalDataSystemCreateContext";
    if ((uint32_t)k->a[1] != RL_ORBIS_LOCAL_USER_ID || (uint32_t)k->a[2] || k->a[3])
        uds_stop(name);
    return uds_id(k, true, name);
}

uint64_t h_sceNpUniversalDataSystemCreateHandle(rl_orbis_call *k)
{
    return uds_id(k, false, "sceNpUniversalDataSystemCreateHandle");
}

uint64_t h_sceNpUniversalDataSystemDestroyHandle(rl_orbis_call *k)
{
    uint64_t index = k->a[0] - 0x20001u;
    pthread_mutex_lock(&uds_lock);
    if (!uds.initialized || index < uds.handle_floor || index >= uds.handles) {
        pthread_mutex_unlock(&uds_lock);
        uds_stop("sceNpUniversalDataSystemDestroyHandle");
    }
    uint64_t bit = UINT64_C(1) << (index % 64);
    bool live = (uds.live_handles[index / 64] & bit) != 0;
    if (live) {
        uds.live_handles[index / 64] &= ~bit;
        --uds.live_count;
    }
    pthread_mutex_unlock(&uds_lock);
    return live ? 0 : UINT32_C(0x80553106);
}

static uint64_t uds_invalid_context(rl_orbis_call *k, bool post, const char *name)
{
    uint32_t index = (uint32_t)k->a[1] - 0x20001u;
    pthread_mutex_lock(&uds_lock);
    bool invalid = uds.initialized && !(uint32_t)k->a[0] && index < uds.handles &&
                   (uds.live_handles[index / 64] & (UINT64_C(1) << (index % 64))) &&
                   (post ? uds.event && k->a[2] == uds.event && !k->a[3] : !k->a[2]);
    pthread_mutex_unlock(&uds_lock);
    if (!invalid)
        uds_stop(name);
    return UINT32_C(0x80553104);
}

uint64_t h_sceNpUniversalDataSystemRegisterContext(rl_orbis_call *k)
{
    return uds_invalid_context(k, false, "sceNpUniversalDataSystemRegisterContext");
}

uint64_t h_sceNpUniversalDataSystemCreateEvent(rl_orbis_call *k)
{
    const char *name = "sceNpUniversalDataSystemCreateEvent";
    char event[sizeof "activityTerminate"];
    if (!k->a[0] || k->a[1] || !k->a[2] || k->a[3] || !rl_orbis_guest_accessible(k->a[2], 8, RL_VM_W) ||
        !rl_orbis_guest_accessible(k->a[0], sizeof event, RL_VM_R) || !rl_orbis_read(k->a[0], event, sizeof event) ||
        memcmp(event, "activityTerminate", sizeof event))
        uds_stop(name);
    pthread_mutex_lock(&uds_lock);
    if (!uds.initialized || uds.event) {
        pthread_mutex_unlock(&uds_lock);
        uds_stop(name);
    }
    uds.event = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    uint64_t out = RL_HOST_BE ? __builtin_bswap64(uds.event) : uds.event;
    bool ok = out && rl_orbis_write(k->a[2], &out, sizeof out);
    pthread_mutex_unlock(&uds_lock);
    if (!ok)
        uds_stop(name);
    return 0;
}

uint64_t h_sceNpUniversalDataSystemDestroyContext(rl_orbis_call *k)
{
    uint32_t index = (uint32_t)k->a[0] - 0x40001u;
    uint64_t bit = UINT64_C(1) << (index % 64);
    pthread_mutex_lock(&uds_lock);
    if (!uds.initialized || index >= uds.contexts || !(uds.live_contexts[index / 64] & bit)) {
        pthread_mutex_unlock(&uds_lock);
        uds_stop("sceNpUniversalDataSystemDestroyContext");
    }
    uds.live_contexts[index / 64] &= ~bit;
    --uds.live_count;
    pthread_mutex_unlock(&uds_lock);
    return 0;
}

uint64_t h_sceNpUniversalDataSystemDestroyEvent(rl_orbis_call *k)
{
    pthread_mutex_lock(&uds_lock);
    if (!uds.initialized || !uds.event || uds.event != k->a[0]) {
        pthread_mutex_unlock(&uds_lock);
        uds_stop("sceNpUniversalDataSystemDestroyEvent");
    }
    rl_orbis_release(uds.event, RL_ORBIS_PAGE);
    uds.event = 0;
    pthread_mutex_unlock(&uds_lock);
    return 0;
}

uint64_t h_sceNpUniversalDataSystemTerminate(rl_orbis_call *k)
{
    (void)k;
    pthread_mutex_lock(&uds_lock);
    if (!uds.initialized || uds.live_count || uds.event) {
        pthread_mutex_unlock(&uds_lock);
        uds_stop("sceNpUniversalDataSystemTerminate");
    }
    uds.initialized = false;
    uds.handle_floor = uds.handles;
    uds.pool_size = 0;
    pthread_mutex_unlock(&uds_lock);
    return 0;
}

uint64_t h_sceNpUniversalDataSystemPostEvent(rl_orbis_call *k)
{
    return uds_invalid_context(k, true, "sceNpUniversalDataSystemPostEvent");
}
