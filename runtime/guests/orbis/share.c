#include "orbis_int.h"
#include "hle_handlers.h"
#include <string.h>

enum share_phase { SHARE_COLD, SHARE_IDLE, SHARE_REGISTERED, SHARE_DUPLICATE, SHARE_UNREGISTER_REFUSED, SHARE_DONE };

static pthread_mutex_t share_lock = PTHREAD_MUTEX_INITIALIZER;
static enum share_phase share_phase;
static unsigned share_init_repeats;
static uint64_t share_record_addr;
static uint64_t share_callbacks[2];

void rl_orbis_share_reset(void)
{
    pthread_mutex_lock(&share_lock);
    share_phase = SHARE_COLD;
    share_init_repeats = 0;
    share_record_addr = 0;
    memset(share_callbacks, 0, sizeof share_callbacks);
    pthread_mutex_unlock(&share_lock);
}

static void share_require_local(const rl_orbis_call *k, const char *api)
{
    if (!rl_orbis_local_control("share-offline"))
        rl_orbis_stop_import_args(k->a, "orbis-share", api, "requires RELIFT_ORBIS_ASSUME=share-offline");
}

uint64_t h_sceShareInitialize(rl_orbis_call *k)
{
    const char *api = "sceShareInitialize";
    share_require_local(k, api);
    if (k->a[0] != 0x20000 || k->a[1] != 700 || k->a[2] != 0x1fff)
        rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share initialization options");
    pthread_mutex_lock(&share_lock);
    if (share_phase == SHARE_COLD) {
        share_phase = SHARE_IDLE;
        pthread_mutex_unlock(&share_lock);
        rl_log(RL_LOG_WARN, "orbis-share", "%s: assuming offline Share startup without callback delivery", api);
        return 0;
    }
    if (share_phase == SHARE_IDLE && share_init_repeats < 2) {
        ++share_init_repeats;
        pthread_mutex_unlock(&share_lock);
        return UINT32_C(0x8196000d);
    }
    pthread_mutex_unlock(&share_lock);
    rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share initialization sequence");
}

uint64_t h_sceShareRegisterContentEventCallback(rl_orbis_call *k)
{
    const char *api = "sceShareRegisterContentEventCallback";
    share_require_local(k, api);
    uint64_t record[6];
    const uint64_t addr = k->a[0];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof record, RL_VM_R) || !rl_orbis_read(addr, record, sizeof record) ||
        !record[0] || !record[1] || record[2] || record[3] || record[4] || record[5] ||
        !rl_orbis_guest_accessible(record[0], 1, RL_VM_X) || !rl_orbis_guest_accessible(record[1], 1, RL_VM_X))
        rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share callback record");
    pthread_mutex_lock(&share_lock);
    if (share_phase == SHARE_IDLE) {
        share_phase = SHARE_REGISTERED;
        share_record_addr = addr;
        memcpy(share_callbacks, record, sizeof share_callbacks);
        pthread_mutex_unlock(&share_lock);
        return 0;
    }
    if (share_phase == SHARE_REGISTERED && share_record_addr == addr && !memcmp(share_callbacks, record, sizeof share_callbacks)) {
        share_phase = SHARE_DUPLICATE;
        pthread_mutex_unlock(&share_lock);
        return UINT32_C(0x81960002);
    }
    pthread_mutex_unlock(&share_lock);
    rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share callback registration sequence");
}

uint64_t h_sceShareUnregisterContentEventCallback(rl_orbis_call *k)
{
    const char *api = "sceShareUnregisterContentEventCallback";
    share_require_local(k, api);
    pthread_mutex_lock(&share_lock);
    if (share_phase == SHARE_DUPLICATE) {
        share_phase = SHARE_UNREGISTER_REFUSED;
        pthread_mutex_unlock(&share_lock);
        return UINT32_C(0x81960002);
    }
    pthread_mutex_unlock(&share_lock);
    rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share callback unregistration sequence");
}

uint64_t h_sceShareTerminate(rl_orbis_call *k)
{
    const char *api = "sceShareTerminate";
    share_require_local(k, api);
    pthread_mutex_lock(&share_lock);
    if (share_phase == SHARE_UNREGISTER_REFUSED) {
        share_phase = SHARE_DONE;
        share_record_addr = 0;
        memset(share_callbacks, 0, sizeof share_callbacks);
        pthread_mutex_unlock(&share_lock);
        return 0;
    }
    pthread_mutex_unlock(&share_lock);
    rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share termination sequence");
}
