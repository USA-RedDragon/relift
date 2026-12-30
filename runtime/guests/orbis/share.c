#include "orbis_int.h"
#include "hle_handlers.h"
#include <string.h>

enum share_phase { SHARE_COLD, SHARE_IDLE, SHARE_REGISTERED, SHARE_DUPLICATE, SHARE_UNREGISTER_REFUSED, SHARE_DONE };

static pthread_mutex_t share_lock = PTHREAD_MUTEX_INITIALIZER;
static enum share_phase share_phase;
static bool share_single_callback;
static unsigned share_init_repeats;
static uint64_t share_record_addr;
static uint64_t share_callbacks[2];
static uint32_t share_prohibited;
static unsigned share_warnings;

void rl_orbis_share_reset(void)
{
    pthread_mutex_lock(&share_lock);
    share_phase = SHARE_COLD;
    share_single_callback = false;
    share_init_repeats = 0;
    share_prohibited = 0;
    share_warnings = 0;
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
    const bool main_shape = k->a[0] == 0x20000 && k->a[1] == 700 && k->a[2] == 0x1fff;
    const bool local_shape = k->a[0] == 0x20000 && (uint32_t)k->a[1] == 0x258 && k->a[2] == 15;
    if (main_shape)
        share_require_local(k, api);
    else if (!local_shape || !rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share initialization options");
    pthread_mutex_lock(&share_lock);
    if (share_phase == SHARE_COLD) {
        share_single_callback = local_shape;
        share_phase = SHARE_IDLE;
        pthread_mutex_unlock(&share_lock);
        rl_log(RL_LOG_WARN, "orbis-share", "%s: assuming offline Share startup without callback delivery", api);
        return 0;
    }
    if (main_shape && !share_single_callback && share_phase == SHARE_IDLE && share_init_repeats < 2) {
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
    pthread_mutex_lock(&share_lock);
    if (share_single_callback) {
        bool ok = rl_orbis_local_control(api) && share_phase == SHARE_IDLE && k->a[0] &&
                  rl_orbis_guest_accessible(k->a[0], 1, RL_VM_X);
        if (ok) {
            share_callbacks[0] = k->a[0];
            share_callbacks[1] = k->a[1];
            share_phase = SHARE_REGISTERED;
        }
        pthread_mutex_unlock(&share_lock);
        if (!ok)
            rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified local callback or registration sequence");
        return 0;
    }
    pthread_mutex_unlock(&share_lock);
    share_require_local(k, api);
    uint64_t record[6];
    const uint64_t addr = k->a[0];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof record, RL_VM_R) || !rl_orbis_read(addr, record, sizeof record) ||
        !record[0] || !record[1] || record[2] || record[3] || record[4] || record[5] ||
        !rl_orbis_guest_accessible(record[0], 1, RL_VM_X) || !rl_orbis_guest_accessible(record[1], 1, RL_VM_X))
        rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share callback record");
    pthread_mutex_lock(&share_lock);
    if (!share_single_callback && share_phase == SHARE_IDLE) {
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
    pthread_mutex_lock(&share_lock);
    if (share_single_callback) {
        bool ok = rl_orbis_local_control(api) && share_phase == SHARE_REGISTERED && share_callbacks[0] == k->a[0];
        if (ok) {
            memset(share_callbacks, 0, sizeof share_callbacks);
            share_phase = SHARE_IDLE;
        }
        pthread_mutex_unlock(&share_lock);
        if (!ok)
            rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified local callback or unregistration sequence");
        return 0;
    }
    if (!rl_orbis_local_control("share-offline")) {
        pthread_mutex_unlock(&share_lock);
        rl_orbis_stop_import_args(k->a, "orbis-share", api, "requires RELIFT_ORBIS_ASSUME=share-offline");
    }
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
    pthread_mutex_lock(&share_lock);
    if (share_single_callback) {
        bool ok = rl_orbis_local_control(api) && share_phase == SHARE_IDLE;
        if (ok) {
            share_single_callback = false;
            share_prohibited = 0;
            share_phase = SHARE_COLD;
        }
        pthread_mutex_unlock(&share_lock);
        if (!ok)
            rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified local termination sequence");
        return 0;
    }
    if (!rl_orbis_local_control("share-offline")) {
        pthread_mutex_unlock(&share_lock);
        rl_orbis_stop_import_args(k->a, "orbis-share", api, "requires RELIFT_ORBIS_ASSUME=share-offline");
    }
    if (share_phase == SHARE_UNREGISTER_REFUSED) {
        share_phase = SHARE_DONE;
        share_prohibited = 0;
        share_record_addr = 0;
        memset(share_callbacks, 0, sizeof share_callbacks);
        pthread_mutex_unlock(&share_lock);
        return 0;
    }
    pthread_mutex_unlock(&share_lock);
    rl_orbis_stop_import_args(k->a, "orbis-share", api, "unverified Share termination sequence");
}

enum { SHARE_WARN_PERMIT = 1, SHARE_WARN_PROHIBIT = 2, SHARE_WARN_CAPTURE = 4 };

static void share_lock_active(const char *api)
{
    pthread_mutex_lock(&share_lock);
    const char *control = share_single_callback ? api : "share-offline";
    if (!rl_orbis_local_control(control)) {
        pthread_mutex_unlock(&share_lock);
        rl_orbis_stop("orbis-share", "%s: requires RELIFT_ORBIS_ASSUME=%s", api, control);
    }
    if (share_phase == SHARE_COLD || share_phase == SHARE_DONE) {
        pthread_mutex_unlock(&share_lock);
        rl_orbis_stop("orbis-share", "%s: offline Share is not initialized", api);
    }
}

static uint64_t share_assumed_result(const char *api, unsigned bit, uint32_t result, const char *assumption)
{
    bool warn = !(share_warnings & bit);
    share_warnings |= bit;
    pthread_mutex_unlock(&share_lock);
    if (warn)
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: %s", api, assumption);
    return result;
}

static uint64_t share_feature(rl_orbis_call *k, bool permit, const char *api)
{
    uint32_t flags = (uint32_t)k->a[0];
    share_lock_active(api);
    if (!flags) {
        pthread_mutex_unlock(&share_lock);
        rl_orbis_stop("orbis-share", "%s: unsupported zero feature mask", api);
    }
    const uint32_t updated = permit ? share_prohibited & ~flags : share_prohibited | flags;
    if (updated != share_prohibited)
        share_prohibited = updated;
    return share_assumed_result(api, permit ? SHARE_WARN_PERMIT : SHARE_WARN_PROHIBIT, 0,
                                "assuming local feature policy without host sharing");
}

uint64_t h_sceShareFeaturePermit(rl_orbis_call *k)
{
    return share_feature(k, true, "sceShareFeaturePermit");
}

uint64_t h_sceShareFeatureProhibit(rl_orbis_call *k)
{
    return share_feature(k, false, "sceShareFeatureProhibit");
}

uint64_t h_sceShareCaptureScreenshot(rl_orbis_call *k)
{
    const char *api = "sceShareCaptureScreenshot";
    const uint32_t invalid = UINT32_MAX;
    uint64_t out = k->a[1];
    share_lock_active(api);
    if (out && (!rl_orbis_guest_accessible(out, sizeof invalid, RL_VM_W) || !rl_orbis_write(out, &invalid, sizeof invalid))) {
        pthread_mutex_unlock(&share_lock);
        rl_orbis_stop("orbis-share", "%s: unwritable offline screenshot request ID", api);
    }
    return share_assumed_result(api, SHARE_WARN_CAPTURE, UINT32_C(0x81960007),
                                "assuming capture refusal without creating a screenshot");
}
